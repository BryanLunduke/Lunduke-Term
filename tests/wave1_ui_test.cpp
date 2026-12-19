// SPDX-License-Identifier: GPL-3.0-or-later
// Wave 1 UI: lazy GL skip, search toggles, right-click link items, scrollback save.
#include "sanitizer.hpp"
#include "terminal_view.hpp"
#include "terminal_window.hpp"

#include <gtkmm.h>

#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>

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

int main(int argc, char** argv) {
    if (!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) {
        std::printf("wave1-ui: skip (no display)\n");
        return 77;
    }
    auto app = Gtk::Application::create(argc, argv, "org.lunduke.TerminalWave1Test", Gio::APPLICATION_NON_UNIQUE);

    {
        ViewOptions o;
        o.profile = "plain";
        o.crtAnimation = false;
        o.command = {"/bin/sh", "-c", "printf 'visit https://example.com/plain\\n'; exec sleep 20"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        pump(400);
        CHECK(v);
        if (v) {
            CHECK(!v->glAreaLive());
            CHECK(v->backendName().find("no effects") != std::string::npos);
            const double x = v->marginX() + 80, y = v->marginY() + 8;
            int row = 0, col = 0;
            CHECK(v->cellAtLogical(x, y, row, col));
            v->setContextCell(row, col);
            v->popupContextMenuForTest();
            CHECK(v->contextLink().find("https://example.com/plain") != std::string::npos);
            CHECK(v->contextOpenLink().get_visible());
            CHECK(v->contextCopyLink().get_visible());
            v->setContextCell(row, 0);
            v->popupContextMenuForTest();
            CHECK(v->contextLink().empty());
            CHECK(!v->contextOpenLink().get_visible());
        }
        w.hideSearch();
        w.showSearch();
        CHECK(w.searchShown());
        CHECK(w.searchCase().get_label() == "Match case");
        CHECK(w.searchWord().get_label() == "Whole word");
        CHECK(w.searchRegex().get_label() == "Regex");
        w.searchRegex().set_active(true);
        w.searchEntry().set_text("(");
        {
            const gint64 deadline = g_get_monotonic_time() + 3000 * 1000;
            auto ctx = Glib::MainContext::get_default();
            while (g_get_monotonic_time() < deadline && w.searchStatus() != "Invalid regex") {
                if (!ctx->iteration(false)) g_usleep(10000);
            }
        }
        CHECK(w.searchStatus() == "Invalid regex");
        w.searchRegex().set_active(false);
        w.searchEntry().set_text("example");
        pump(300);
        CHECK(w.view() && w.view()->searchCount() >= 1);
        const std::string txt = "/tmp/lterm-wave1-scrollback.txt";
        const std::string html = "/tmp/lterm-wave1-scrollback.html";
        CHECK(w.saveScrollbackTo(txt, false));
        CHECK(w.saveScrollbackTo(html, true));
        std::ifstream in(txt);
        std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(body.find("example.com/plain") != std::string::npos);
        std::ifstream hin(html);
        std::string hbody((std::istreambuf_iterator<char>(hin)), std::istreambuf_iterator<char>());
        CHECK(hbody.find("<html") != std::string::npos);
        unlink(txt.c_str());
        unlink(html.c_str());
        w.closeTerminal();
        pump(100);
    }

    {
        ViewOptions o;
        o.profile = "modern";
        o.crtAnimation = false;
        o.command = {"/bin/sleep", "8"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.show();
        TerminalView* v = w.start();
        pump(400);
        CHECK(v && !v->glAreaLive());
        w.closeTerminal();
        pump(80);
    }

    {
        ViewOptions o;
        o.profile = "amber";
        o.crtAnimation = false;
        o.command = {"/bin/sleep", "8"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.show();
        TerminalView* v = w.start();
        pump(500);
        CHECK(v);
        if (v && v->backendName().find("GLSL") != std::string::npos) CHECK(v->glAreaLive());
        w.closeTerminal();
        pump(80);
    }

    if (failures) std::fprintf(stderr, "wave1-ui: %d failure(s)\n", failures);
    else std::printf("wave1-ui: OK\n");
    return failures ? 1 : 0;
}
