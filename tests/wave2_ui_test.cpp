// SPDX-License-Identifier: GPL-3.0-or-later
// Wave 2 UI: instant keystroke echo, frame-clock idle stop, resize coalescing, lazy GL.
#include "sanitizer.hpp"
#include "terminal_view.hpp"
#include "terminal_window.hpp"

#include <gtkmm.h>

#include <cstdio>
#include <functional>
#include <string>

using namespace lterm;

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

static void pump(int ms) {
    const gint64 end = g_get_monotonic_time() + ms * 1000;
    auto ctx = Glib::MainContext::get_default();
    while (g_get_monotonic_time() < end) {
        if (!ctx->iteration(false)) g_usleep(1000);
    }
}

static bool waitFor(const std::function<bool()>& pred, int ms) {
    const gint64 end = g_get_monotonic_time() + ms * 1000;
    auto ctx = Glib::MainContext::get_default();
    while (g_get_monotonic_time() < end) {
        if (pred()) return true;
        if (!ctx->iteration(false)) g_usleep(500);
    }
    return pred();
}

static bool gridHas(const Grid& g, char ch) {
    for (int r = 0; r < g.rows; ++r)
        for (int c = 0; c < g.cols; ++c)
            if (!g.at(r, c).text.empty() && g.at(r, c).text[0] == ch) return true;
    return false;
}

int main(int argc, char** argv) {
    if (!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) {
        std::printf("wave2-ui: skip (no display)\n");
        return 77;
    }
    auto app = Gtk::Application::create(argc, argv, "org.lunduke.TerminalWave2Test", Gio::APPLICATION_NON_UNIQUE);

    {
        ViewOptions o;
        o.profile = "amber";
        o.crtAnimation = false;
        o.effectsQuality = EffectsQuality::Static;
        o.command = {"/bin/sh", "-c", "exec cat"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(400);
        CHECK(v);
        if (v) {
            CHECK(v->glAreaLive());
            const long frames0 = v->stats().contentFrames;
            const long interactive0 = v->interactiveFrames();
            GdkEventKey ev{};
            ev.type = GDK_KEY_PRESS;
            ev.keyval = GDK_KEY_Q;
            ev.hardware_keycode = 24;
            const gint64 t0 = g_get_monotonic_time();
            v->testKey(&ev);
            CHECK(waitFor([&] { return v->stats().contentFrames > frames0 && gridHas(v->shownGrid(), 'Q'); }, 400));
            const double ms = (g_get_monotonic_time() - t0) / 1000.0;
            std::printf("echo latency %.2f ms interactiveFrames %ld -> %ld\n", ms, interactive0, v->interactiveFrames());
            CHECK(v->interactiveFrames() > interactive0);
            CHECK(ms < 33.0);  // bypasses the 30 fps CRT cap
            pump(250);
            CHECK(!v->frameClockActive() || v->animating());
            // Static quality: after burn-in fades the clock should stop.
            pump(800);
            std::printf("idle clock active %d animating %d\n", v->frameClockActive() ? 1 : 0, v->animating() ? 1 : 0);
            CHECK(!v->animating());
            CHECK(!v->frameClockActive());
        }
        w.hide();
        pump(100);
    }

    {
        ViewOptions o;
        o.profile = "plain";
        o.crtAnimation = false;
        o.command = {"/bin/sh", "-c", "printf '$ '; exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(400);
        CHECK(v && !v->glAreaLive());
        const long alloc0 = v ? v->surfaceAllocs() : 0;
        for (int i = 0; i < 12; ++i) {
            w.resize(640 + i * 7, 400 + i * 5);
            pump(8);
        }
        pump(80);
        const long alloc1 = v ? v->surfaceAllocs() : 0;
        std::printf("resize coalesce: allocs %ld -> %ld\n", alloc0, alloc1);
        CHECK(alloc1 - alloc0 < 12);  // not one realloc per intermediate pixel size
        w.hide();
        pump(80);
    }

    {
        ViewOptions o;
        o.profile = "modern";
        o.crtAnimation = false;
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(400);
        CHECK(v && !v->glAreaLive());
        CHECK(v && !v->gpuAtlasLive());
        w.hide();
    }

    {
        ViewOptions o;
        o.profile = "amber";
        o.crtAnimation = false;
        o.effectsQuality = EffectsQuality::Static;
        o.command = {"/bin/sh", "-c", "exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(800, 500);
        w.show();
        TerminalView* v = w.start();
        pump(400);
        CHECK(v && v->glAreaLive());
        if (v) {
            CHECK(waitFor([&] { return !v->gpuDirtyForTest(); }, 800));
            v->session().feed("\x1b[1;1HTOP-DIRTY-ROW");
            CHECK(v->updateContentForTest());
            CHECK(!v->gpuPaintFullForTest());
            const auto first = v->paintRowsForTest();
            CHECK(!first.empty() && first[0]);
            CHECK(v->gpuDirtyForTest());
            v->session().feed("\x1b[12;1HBOTTOM-DIRTY-ROW");
            CHECK(v->updateContentForTest());
            const auto merged = v->paintRowsForTest();
            CHECK(v->gpuDirtyForTest());
            CHECK(!v->gpuPaintFullForTest());
            CHECK(merged.size() > 11 && merged[0] && merged[11]);
            std::printf("deferred GPU dirty rows: row0=%d row11=%d full=%d\n", merged[0] ? 1 : 0,
                        merged.size() > 11 && merged[11] ? 1 : 0, v->gpuPaintFullForTest() ? 1 : 0);
            v->queueGlRenderForTest();
            CHECK(waitFor([&] { return !v->gpuDirtyForTest(); }, 800));
        }
        w.hide();
    }

    if (failures) std::fprintf(stderr, "wave2_ui_test: %d failure(s)\n", failures);
    else std::printf("wave2_ui_test: OK\n");
    return failures ? 1 : 0;
}
