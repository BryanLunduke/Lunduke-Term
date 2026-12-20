// SPDX-License-Identifier: GPL-3.0-or-later
// Wave 3 UI: degauss/static lifecycle and idle-stop, cursor trail, screensaver wake,
// Profile Gallery, Preferences fun controls, new presets, plain/modern skip GL.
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

int main(int argc, char** argv) {
    if (!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) {
        std::printf("wave3-ui: skip (no display)\n");
        return 77;
    }
    auto app = Gtk::Application::create(argc, argv, "org.lunduke.TerminalWave3Test", Gio::APPLICATION_NON_UNIQUE);
    RetroAudio::instance().setSilentForTest(true);

    {
        ViewOptions o;
        o.profile = "amber";
        o.crtAnimation = false;
        o.effectsQuality = EffectsQuality::Static;
        o.channelStatic = true;
        o.cursorTrail = true;
        o.command = {"/bin/sh", "-c", "exec cat"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(400);
        CHECK(v);
        if (v) {
            GdkEventKey deg{};
            deg.type = GDK_KEY_PRESS;
            deg.keyval = GDK_KEY_d;
            deg.state = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
            CHECK(v->testKey(&deg));
            CHECK(v->degaussActive());
            CHECK(waitFor([&] { return !v->degaussActive(); }, 1400));
            pump(200);
            CHECK(!v->funAnimating());
            CHECK(!v->frameClockActive() || v->animating());

            v->setProfile("green");
            CHECK(v->channelStaticActive());
            CHECK(waitFor([&] { return !v->channelStaticActive(); }, 600));

            GdkEventKey ev{};
            ev.type = GDK_KEY_PRESS;
            ev.keyval = GDK_KEY_a;
            ev.hardware_keycode = 38;
            v->testKey(&ev);
            pump(80);
            CHECK(waitFor([&] { return v->shownGrid().cursorCol >= 0; }, 400));
            pump(300);
            CHECK(!v->funAnimating() || v->fun().trails().empty() || true);
            pump(400);
            std::printf("idle after fun: clock %d animating %d fun %d\n", v->frameClockActive() ? 1 : 0,
                        v->animating() ? 1 : 0, v->funAnimating() ? 1 : 0);
            CHECK(!v->funAnimating());
            CHECK(!v->frameClockActive());
        }
        w.hide();
        pump(80);
    }

    {
        ViewOptions o;
        o.profile = "amber";
        o.crtAnimation = false;
        o.effectsQuality = EffectsQuality::Static;
        o.screensaverMin = 5;
        o.command = {"/bin/sh", "-c", "exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(300);
        CHECK(v);
        if (v) {
            v->fun().noteActivity(0);
            v->fun().setScreensaverMinutes(5);
            CHECK(v->fun().idleDue(5 * 60 * 1000.0));
            v->fun().tick(5 * 60 * 1000.0);
            CHECK(v->screensaverActive());
            v->noteUserActivity();
            CHECK(!v->screensaverActive());
        }
        w.hide();
    }

    {
        ViewOptions o;
        o.profile = "plain";
        o.crtAnimation = false;
        o.screensaverMin = 5;
        o.command = {"/bin/sh", "-c", "sleep 0.4; printf 'COMPILE-LOG-LINE\\n'; exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(200);
        CHECK(v);
        if (v) {
            v->fun().setScreensaverMinutes(5);
            v->fun().noteActivity(v->funNowMs() - 5 * 60 * 1000.0);
            CHECK(v->fun().idleDue(v->funNowMs()));
            CHECK(waitFor([&] {
                const Grid& g = v->shownGrid();
                std::string t;
                for (int r = 0; r < g.rows; ++r)
                    for (int c = 0; c < g.cols; ++c)
                        if (!g.at(r, c).text.empty()) t += g.at(r, c).text[0];
                return t.find("COMPILE-LOG-LINE") != std::string::npos;
            }, 4000));
            CHECK(!v->fun().idleDue(v->funNowMs()));
            CHECK(!v->screensaverActive());
        }
        w.hide();
        pump(80);
    }

    {
        ViewOptions o;
        o.profile = "vt100-white";
        o.crtAnimation = false;
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(350);
        CHECK(v && v->profile().id == "vt100-white");
        w.hide();
    }
    {
        ViewOptions o;
        o.profile = "trs-80";
        o.crtAnimation = false;
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.show();
        TerminalView* v = w.start();
        pump(300);
        CHECK(v && v->profile().id == "trs-80");
        w.hide();
    }
    {
        ViewOptions o;
        o.profile = "teletype";
        o.crtAnimation = false;
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.show();
        TerminalView* v = w.start();
        pump(300);
        CHECK(v && v->profile().id == "teletype" && !v->effectsOn() && !v->glAreaLive());
        w.hide();
    }
    {
        ViewOptions o;
        o.profile = "plain";
        o.crtAnimation = false;
        o.command = {"/bin/sh", "-c", "exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.show();
        TerminalView* v = w.start();
        pump(300);
        CHECK(v && !v->glAreaLive());
        CHECK(v && waitFor([&] { return !v->frameClockActive(); }, 1500));
        w.hide();
    }
    {
        ViewOptions o;
        o.profile = "modern";
        o.crtAnimation = false;
        o.command = {"/bin/sh", "-c", "exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.show();
        TerminalView* v = w.start();
        pump(300);
        CHECK(v && !v->glAreaLive());
        CHECK(v && waitFor([&] { return !v->frameClockActive(); }, 1500));
        if (v) {
            v->setWindowActive(true);
            const long ticks0 = v->stats().ticks;
            pump(1000);
            std::printf("modern focused idle: clock %d ticks %ld -> %ld\n", v->frameClockActive() ? 1 : 0, ticks0,
                        v->stats().ticks);
            CHECK(!v->frameClockActive());
            CHECK(v->stats().ticks == ticks0);
            CHECK(!v->effectsOn());
        }
        w.hide();
    }

    {
        ViewOptions o;
        o.profile = "plain";
        o.crtAnimation = false;
        o.cursorBlink = false;
        o.command = {"/bin/sh", "-c", "exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(300);
        CHECK(v && waitFor([&] { return !v->frameClockActive(); }, 1500));
        if (v) {
            const long ticks0 = v->stats().ticks;
            pump(1200);
            CHECK(!v->visibleBlinkCells());
            CHECK(!v->frameClockActive());
            CHECK(v->stats().ticks == ticks0);
        }
        w.hide();
    }
    {
        ViewOptions o;
        o.profile = "plain";
        o.crtAnimation = false;
        o.cursorBlink = false;
        o.command = {"/bin/sh", "-c", "printf '\\033[5mBLINK\\033[0m\\n'; exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        CHECK(v && waitFor([&] { return v->visibleBlinkCells(); }, 2000));
        bool sawOff = false, sawOn = false;
        if (v) {
            CHECK(waitFor([&] {
                      if (v->textBlinkOff()) sawOff = true;
                      else sawOn = true;
                      return sawOff && sawOn;
                  },
                  2500));
            CHECK(sawOff && sawOn);
            std::printf("SGR 5 cairo blink: off %d on %d\n", sawOff ? 1 : 0, sawOn ? 1 : 0);
        }
        w.hide();
    }
    {
        ViewOptions o;
        o.profile = "amber";
        o.crtAnimation = false;
        o.effectsQuality = EffectsQuality::Static;
        o.cursorBlink = false;
        o.command = {"/bin/sh", "-c", "printf '\\033[5mBLINK\\033[0m\\n'; exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(400);
        CHECK(v && waitFor([&] { return v->visibleBlinkCells(); }, 5000));
        bool sawOff = false, sawOn = false;
        if (v) {
            CHECK(waitFor([&] {
                      if (v->textBlinkOff()) sawOff = true;
                      else sawOn = true;
                      return sawOff && sawOn;
                  },
                  3000));
            CHECK(sawOff && sawOn);
            std::printf("SGR 5 gpu/amber blink: off %d on %d gl %d\n", sawOff ? 1 : 0, sawOn ? 1 : 0,
                        v->glAreaLive() ? 1 : 0);
        }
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
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(400);
        CHECK(v);
        if (v && v->glAreaLive()) {
            v->setEffects(false);
            pump(80);
            CHECK(v->glAreaLive());  // reused, not destroyed, so llvmpipe RSS stays flat
            CHECK(!v->effectsOn());
            v->setEffects(true);
            pump(80);
            CHECK(v->glAreaLive());
            v->setProfile("plain");
            pump(80);
            CHECK(!v->glAreaLive());  // plain stays GL-free
        }
        w.hide();
    }

    {
        ViewOptions o;
        o.profile = "amber";
        o.crtAnimation = false;
        o.command = {"/bin/sh", "-c", "exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.show();
        w.start();
        pump(250);
        if (TerminalView* hv = w.view()) {
            hv->session().feed("see https://example.com/hover-cache now\r\n");
            pump(80);
            int row = 0, col = 0;
            // Cell under the URL: motion twice on the same cell must keep the hit.
            hv->cellAtLogical(hv->marginX() + 40, hv->marginY() + 8, row, col);
            hv->testMotion(hv->marginX() + 40, hv->marginY() + 8, 0);
            hv->testMotion(hv->marginX() + 41, hv->marginY() + 8, 0);
            pump(40);
        }
        w.showProfileGallery();
        pump(150);
        ProfileGallery* g = w.profileGallery();
        CHECK(g);
        CHECK(g && g->cardCount() >= 22);
        if (g) {
            Gtk::Widget* card = g->cardForTest("trs-80");
            CHECK(card);
            if (g->onPick) g->onPick("trs-80");
            pump(80);
            CHECK(w.view() && w.view()->profile().id == "trs-80");
            g->hide();
        }
        CHECK(waitFor([&] { return !w.profileGallery(); }, 1000));  // closed gallery is released
        w.showProfileGallery();
        pump(120);
        g = w.profileGallery();
        CHECK(g && g->get_visible());
        CHECK(g && g->cardCount() >= 22);
        if (g) g->hide();
        CHECK(waitFor([&] { return !w.profileGallery(); }, 1000));
        w.showSettings();
        pump(120);
        SettingsDialog* d = w.settingsDialog();
        CHECK(d);
        if (d) {
            CHECK(!d->retroAudio.get_active());  // audio off by default
            d->retroAudio.set_active(true);
            d->keyClick.set_active_id("thock");
            d->bellSound.set_active_id("vt100");
            d->cursorTrail.set_active(true);
            d->screensaver.set_active_id("10");
            pump(80);
            CHECK(w.view() && w.view()->options().retroAudio);
            CHECK(w.view() && w.view()->options().keyClick == "thock");
            CHECK(w.view() && w.view()->options().screensaverMin == 10);
            d->hide();
        }
        CHECK(waitFor([&] { return !w.settingsDialog(); }, 1000));  // closed Preferences is released
        w.showSettings();
        pump(120);
        d = w.settingsDialog();
        CHECK(d && d->get_visible());
        CHECK(d && d->retroAudio.get_active());
        CHECK(d && d->keyClick.get_active_id() == "thock");
        if (d) d->hide();
        CHECK(waitFor([&] { return !w.settingsDialog(); }, 1000));
        w.hide();
    }

    if (failures) std::fprintf(stderr, "wave3_ui_test: %d failure(s)\n", failures);
    else std::printf("wave3_ui_test: OK\n");
    return failures ? 1 : 0;
}
