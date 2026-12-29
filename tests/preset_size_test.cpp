// SPDX-License-Identifier: GPL-3.0-or-later
// 1.1.0-7: preset window sizes. Every built-in preset opens at a reasonable size that fits a
// 1280x720 screen with its chrome and keeps its authentic cols x rows; the screen clamp takes
// the menubar and WM frame off the work area and shrinks pixel fonts in whole divisions; a
// preset switch resizes an untouched window to the new preset's default size, but not a
// maximized, fullscreen or user-resized one. Needs an X display; skipped without one.
#include "sanitizer.hpp"
#include "cli.hpp"
#include "grid_painter.hpp"
#include "profiles.hpp"
#include "selection.hpp"
#include "terminal_view.hpp"
#include "terminal_window.hpp"

#include <gtkmm.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>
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

static bool waitFor(const std::function<bool()>& f, int ms) {
    const gint64 end = g_get_monotonic_time() + ms * 1000;
    while (g_get_monotonic_time() < end) {
        if (f()) return true;
        pump(20);
    }
    return f();
}

static void workArea(int& w, int& h) {
    w = h = 0;
    auto display = Gdk::Display::get_default();
    if (!display) return;
    auto mon = display->get_primary_monitor();
    if (!mon && display->get_n_monitors() > 0) mon = display->get_monitor(0);
    if (!mon) return;
    Gdk::Rectangle r;
    mon->get_workarea(r);
    w = r.get_width();
    h = r.get_height();
}

static int gridCols(const Profile& p) { return p.termCols > 0 ? p.termCols : kDefaultCols; }
static int gridRows(const Profile& p) { return p.termRows > 0 ? p.termRows : kDefaultRows; }

// ---- 1. every built-in preset: reasonable default size, authentic grid ----
static void testDefaultSizes() {
    int workW = 0, workH = 0;
    workArea(workW, workH);
    const LaunchChrome chrome = launchChrome(-1);
    std::printf("work area %dx%d, %zu built-in presets\n", workW, workH, builtinProfiles().size());
    CHECK(builtinProfiles().size() == 22);
    for (const Profile& p : builtinProfiles()) {
        ViewOptions o;
        o.profile = p.id;
        o.menubar = true;
        const WindowSize term = defaultWindowSize(o);
        const WindowSize client = defaultClientSize(o, kMenubarAllowancePx);
        const int outerW = client.width + chrome.frameWPx, outerH = client.height + chrome.frameHPx;
        const FontPick f = profileFont(p);
        const LaunchGrid g = launchGrid(p, f.family, f.px, p.effects, 1, chrome);
        // The grid the terminal area gives with the launch cell box is the preset's grid.
        int inset = 0;
        if (p.effects && p.fx.frame && p.fx.frameSize > 0) {
            EffectParams fx = p.fx;
            fx.pixelScale = 1.0f;
            inset = static_cast<int>(std::ceil(frameGeometry(fx, term.width, term.height).inset));
        }
        const GridLayout lay = computeGridLayout(term.width, term.height, 1, g.cellW, g.cellH, p.marginMinPx,
                                                 p.marginFrac, inset);
        std::printf("%-16s %-18s %3d px  client %4dx%-4d outer %4dx%-4d  grid %dx%d (preset %dx%d)\n", p.id.c_str(),
                    f.family.c_str(), f.px, client.width, client.height, outerW, outerH, lay.cols, lay.rows,
                    gridCols(p), gridRows(p));
        CHECK(g.cols == gridCols(p) && g.rows == gridRows(p));
        CHECK(lay.cols == gridCols(p) && lay.rows == gridRows(p));
        // Reasonable: fits a 1280x720 screen with the titlebar, when the test screen is that big.
        if (workW >= 1280 && workH >= 720) CHECK(outerW <= 1280 && outerH <= 720);
        if (workW > 0 && workH > 0) CHECK(outerW <= workW && outerH <= workH);
    }
    // The six presets that used to open ~1390-1456 px wide now use the smaller integer scale.
    const struct { const char* id; int px; int cols; int rows; } want[] = {
        {"commodore-1702", 16, 40, 25}, {"pixel-40col", 16, 40, 25}, {"pixel-8bit", 16, 80, 24},
        {"pixel-hires-mono", 16, 80, 24}, {"pixel-16bit", 16, 80, 24}, {"trs-80", 8, 80, 24}};
    for (const auto& w : want) {
        const Profile* p = findProfile(w.id);
        CHECK(p != nullptr);
        if (!p) continue;
        CHECK(!p->fonts.empty() && p->fonts.front().px == w.px);
        CHECK(gridCols(*p) == w.cols && gridRows(*p) == w.rows);
    }
}

// ---- 2. chrome-aware clamp ----
static void testClamp() {
    const Profile* pc = findProfile("commodore-1702");
    CHECK(pc != nullptr);
    if (!pc) return;
    const Profile& p = *pc;
    const FontPick f = profileFont(p);
    GridPainter gp(f.family, 32, 1);  // the old 4x size: a cell box that cannot fit a small screen
    const int inset = 28;
    auto gridOf = [&](const CellBox& b, int& cols, int& rows) {
        const WindowSize s = windowSizeForGrid(40, 25, b.cellW, b.cellH, 1, p.marginMinPx, p.marginFrac, inset);
        const GridLayout l = computeGridLayout(s.width, s.height, 1, b.cellW, b.cellH, p.marginMinPx, p.marginFrac, inset);
        cols = l.cols;
        rows = l.rows;
        return s;
    };
    // Small work areas, minus chrome (as launchGrid computes them).
    const struct { int w; int h; } screens[] = {{1280, 800}, {1366, 768}, {1280, 720}, {1024, 600}};
    for (const auto& sc : screens) {
        const LaunchChrome c = launchChrome(-1);
        const int limW = std::min(sc.w - c.frameWPx - c.marginPx, sc.w * c.comfortPercent / 100 - c.frameWPx);
        const int limH = std::min(sc.h - c.menubarPx - c.frameHPx - c.marginPx,
                                  sc.h * c.comfortPercent / 100 - c.frameHPx - c.menubarPx);
        const CellBox frac = fitCellBox(gp.cellWidth(), gp.cellHeight(), 1, 40, 25, p.marginMinPx, p.marginFrac, inset,
                                        p.crtAspect, limW, limH, false);
        const CellBox pix = fitCellBox(gp.cellWidth(), gp.cellHeight(), 1, 40, 25, p.marginMinPx, p.marginFrac, inset,
                                       p.crtAspect, limW, limH, true);
        int fc = 0, fr = 0, pc2 = 0, pr = 0;
        const WindowSize sf = gridOf(frac, fc, fr);
        const WindowSize sp = gridOf(pix, pc2, pr);
        std::printf("clamp %dx%d limit %dx%d: fractional cell %dx%d window %dx%d grid %dx%d; pixel cell %dx%d window %dx%d grid %dx%d\n",
                    sc.w, sc.h, limW, limH, frac.cellW, frac.cellH, sf.width, sf.height, fc, fr, pix.cellW, pix.cellH,
                    sp.width, sp.height, pc2, pr);
        CHECK(sf.width <= limW && sf.height <= limH);
        CHECK(sp.width <= limW && sp.height <= limH);
        // Chrome stays on screen: terminal + menubar + frame within the work area.
        CHECK(sp.height + c.menubarPx + c.frameHPx <= sc.h);
        CHECK(sp.width + c.frameWPx <= sc.w);
        CHECK(fc == 40 && fr == 25 && pc2 == 40 && pr == 25);
        // Integer down-scaling: the pixel cell divides the font's own cell evenly.
        CHECK(gp.cellWidth() % pix.cellW == 0);
    }
    // The chrome-aware limit is smaller than the bare work area.
    const LaunchChrome c = launchChrome(-1);
    CHECK(c.menubarPx > 0 && c.frameHPx > 0 && c.frameWPx > 0);
    CHECK(launchChrome(0).menubarPx == 0);
}

// ---- 3. preset switch resizes ----
struct Win {
    std::unique_ptr<TerminalWindow> w;
    TerminalView* v = nullptr;
};

static void openWin(Win& o, const std::string& profile) {
    ViewOptions opts;
    opts.profile = profile;
    opts.crtAnimation = false;
    opts.command = {"/bin/sh", "-c", "exec sleep 60"};
    o.w = std::make_unique<TerminalWindow>(opts);
    o.w->settingsFile = "/dev/null";
    const WindowSize s = defaultClientSize(opts, o.w->menubarHeight());
    o.w->set_default_size(s.width, s.height);
    o.w->show();
    o.v = o.w->start();
    pump(400);
}

static void target(TerminalWindow& w, TerminalView& v, int& width, int& height) {
    ViewOptions o = v.options();
    o.profile = v.profile().id;
    const WindowSize s = defaultClientSize(o, w.menubarHeight());
    width = s.width;
    height = s.height;
}

static bool maxedSeen = false;  // a WM honoured maximize(): it also handles fullscreen

static void testSwitchResize() {
    const int waitMs = ltermWaitMs(3000, 10000);
    {
        Win o;
        openWin(o, "amber");
        CHECK(o.v != nullptr);
        if (!o.v) return;
        TerminalWindow& w = *o.w;
        TerminalView& v = *o.v;
        int aw = 0, ah = 0;
        w.get_size(aw, ah);
        std::printf("switch: amber opens %dx%d, grid %dx%d\n", aw, ah, v.session().cols(), v.session().rows());
        CHECK(!w.userSized());

        v.setProfile("commodore-1702");
        int tw = 0, th = 0;
        target(w, v, tw, th);
        CHECK(waitFor([&] {
            int cw = 0, ch = 0;
            w.get_size(cw, ch);
            return cw == tw && ch == th;
        }, waitMs));
        pump(300);
        int cw = 0, ch = 0;
        w.get_size(cw, ch);
        std::printf("switch: -> commodore-1702 window %dx%d (target %dx%d) grid %dx%d hud=%d\n", cw, ch, tw, th,
                    v.session().cols(), v.session().rows(), w.resizeHudVisible() ? 1 : 0);
        CHECK(cw == tw && ch == th);
        CHECK(v.session().cols() == 40 && v.session().rows() == 25);
        CHECK(!w.resizeHudVisible());
        CHECK(!w.userSized());  // our own resize is not a user resize

        // Back to amber (GL -> ... ) and to plain (Cairo): default sizes and grids again.
        for (const char* id : {"amber", "plain", "commodore-1702", "trs-80", "pixel-40col", "amber"}) {
            v.setProfile(id);
            target(w, v, tw, th);
            waitFor([&] {
                int x = 0, y = 0;
                w.get_size(x, y);
                return x == tw && y == th;
            }, waitMs);
            pump(300);
            w.get_size(cw, ch);
            const Profile* p = findProfile(id);
            std::printf("switch: -> %-15s window %dx%d (target %dx%d) grid %dx%d\n", id, cw, ch, tw, th,
                        v.session().cols(), v.session().rows());
            CHECK(cw == tw && ch == th);
            CHECK(p && v.session().cols() == gridCols(*p) && v.session().rows() == gridRows(*p));
            CHECK(!w.userSized());
        }

        pump(600);  // let the preset switch release the resize-HUD suppression
        // A manual resize: the next preset switch keeps the user's size.
        w.resize(900, 600);
        CHECK(waitFor([&] {
            int x = 0, y = 0;
            w.get_size(x, y);
            return x == 900 && y == 600;
        }, waitMs));
        pump(300);
        CHECK(w.userSized());
        CHECK(waitFor([&] { return w.resizeHudVisible(); }, waitMs));  // a user resize still shows the HUD
        v.setProfile("commodore-1702");
        pump(600);
        w.get_size(cw, ch);
        std::printf("switch after manual resize: -> commodore-1702 window %dx%d\n", cw, ch);
        CHECK(cw == 900 && ch == 600);
        w.closeTerminal();
        pump(100);
    }
    {
        // --size: counted as the user's size.
        Win o;
        openWin(o, "amber");
        if (o.v) {
            o.w->noteExplicitSize(true);
            o.v->setProfile("commodore-1702");
            pump(600);
            int cw = 0, ch = 0;
            o.w->get_size(cw, ch);
            int tw = 0, th = 0;
            target(*o.w, *o.v, tw, th);
            std::printf("switch with --size: window %dx%d (commodore default %dx%d)\n", cw, ch, tw, th);
            CHECK(cw != tw || ch != th || tw == 0);
        }
        o.w->closeTerminal();
        pump(100);
    }
    {
        // Maximized: no resize, stays maximized.
        Win o;
        openWin(o, "amber");
        if (o.v) {
            o.w->maximize();
            pump(500);
            const bool maxed = o.w->is_maximized();
            maxedSeen = maxed;
            o.v->setProfile("commodore-1702");
            pump(600);
            std::printf("switch while maximized: maximized before=%d after=%d\n", maxed ? 1 : 0,
                        o.w->is_maximized() ? 1 : 0);
            if (maxed) CHECK(o.w->is_maximized());
        }
        o.w->closeTerminal();
        pump(100);
    }
    {
        // Fullscreen: no resize, stays fullscreen.
        Win o;
        openWin(o, "amber");
        if (o.v) {
            o.w->fullscreen();
            pump(500);
            o.v->setProfile("commodore-1702");
            pump(600);
            auto gw = o.w->get_window();
            const bool full = gw && (gw->get_state() & GDK_WINDOW_STATE_FULLSCREEN);
            std::printf("switch while fullscreen: fullscreen after=%d state=%d\n", o.w->fullscreenState() ? 1 : 0,
                        full ? 1 : 0);
            // Without a window manager nobody answers the fullscreen request (see ux_test).
            if (o.w->fullscreenState() || full || maxedSeen) CHECK(o.w->fullscreenState() || full);
            else std::printf("switch while fullscreen: no window manager answered, state not checked\n");
        }
        o.w->closeTerminal();
        pump(100);
    }
}

// ---- 4. 1.1.0-8: restoring, --geometry, and internal bar changes ----
static bool hasSize(TerminalWindow& w, int width, int height) {
    int cw = 0, ch = 0;
    w.get_size(cw, ch);
    return cw == width && ch == height;
}

static void expectCommodore(Win& o, const char* label) {
    TerminalWindow& w = *o.w;
    TerminalView& v = *o.v;
    v.setProfile("commodore-1702");
    int tw = 0, th = 0;
    target(w, v, tw, th);
    const bool ok = waitFor([&] {
        return hasSize(w, tw, th) && v.session().cols() == 40 && v.session().rows() == 25;
    }, ltermWaitMs(3000, 10000));
    pump(100);
    int cw = 0, ch = 0;
    w.get_size(cw, ch);
    std::printf("%s: -> commodore-1702 window %dx%d (target %dx%d) grid %dx%d userSized=%d\n", label, cw, ch,
                tw, th, v.session().cols(), v.session().rows(), w.userSized() ? 1 : 0);
    CHECK(ok);
    CHECK(!w.userSized());
    const FontPick f = profileFont(*findProfile("commodore-1702"));
    if (!f.fallback) CHECK(cw == 750 && ch == 598);
}

static void testRestoreAndManualResize() {
    const int waitMs = ltermWaitMs(3000, 10000);
    for (const bool full : {false, true}) {
        const char* label = full ? "fullscreen then restore" : "maximize then restore";
        Win o;
        openWin(o, "amber");
        CHECK(o.v != nullptr);
        if (!o.v) continue;
        TerminalWindow& w = *o.w;
        int aw = 0, ah = 0;
        w.get_size(aw, ah);
        auto expanded = [&] { return full ? w.fullscreenState() : w.is_maximized(); };
        if (full) w.fullscreen();
        else w.maximize();
        const bool entered = waitFor([&] { return expanded() && !hasSize(w, aw, ah); },
                                     maxedSeen ? waitMs : 800);
        if (!entered && !maxedSeen) {
            std::printf("%s: no window manager answered, skipped\n", label);
            w.closeTerminal();
            pump(100);
            continue;
        }
        CHECK(entered);
        pump(200);
        // Switching while still expanded must leave the window expanded.
        o.v->setProfile("green");
        pump(300);
        CHECK(expanded());

        if (full) w.unfullscreen();
        else w.unmaximize();
        CHECK(waitFor([&] { return !expanded() && hasSize(w, aw, ah); }, waitMs));
        pump(300);
        CHECK(!w.userSized());
        expectCommodore(o, label);

        // A genuine manual resize after restoring still fixes the user's size.
        w.resize(900, 600);
        CHECK(waitFor([&] { return hasSize(w, 900, 600) && w.userSized(); }, waitMs));
        pump(200);
        CHECK(w.userSized());
        o.v->setProfile("amber");
        pump(600);
        CHECK(hasSize(w, 900, 600));

        // Maximizing or fullscreening and restoring keeps that manual choice.
        if (full) w.fullscreen();
        else w.maximize();
        CHECK(waitFor([&] { return expanded() && !hasSize(w, 900, 600); }, waitMs));
        pump(200);
        if (full) w.unfullscreen();
        else w.unmaximize();
        CHECK(waitFor([&] { return !expanded() && hasSize(w, 900, 600); }, waitMs));
        pump(200);
        CHECK(w.userSized());
        o.v->setProfile("commodore-1702");
        pump(600);
        CHECK(hasSize(w, 900, 600));
        w.closeTerminal();
        pump(100);
    }
    {
        // A genuine manual resize on a fresh window.
        Win o;
        openWin(o, "amber");
        CHECK(o.v != nullptr);
        if (o.v) {
            TerminalWindow& w = *o.w;
            w.resize(860, 560);
            CHECK(waitFor([&] { return hasSize(w, 860, 560) && w.userSized(); }, waitMs));
            CHECK(w.userSized());
            for (const char* id : {"commodore-1702", "amber"}) {
                o.v->setProfile(id);
                pump(500);
                CHECK(hasSize(w, 860, 560));
                CHECK(w.userSized());
            }
            w.closeTerminal();
            pump(100);
        }
    }
}

static void testGeometrySwitch() {
    for (const char* spec : {"100x30", "100x30+20+20", "+20+20"}) {
        Geometry g;
        CHECK(parseGeometry(spec, g));
        const bool explicitSize = g.cols > 0 && g.rows > 0;
        Win o;
        ViewOptions opts;
        opts.profile = "amber";
        opts.crtAnimation = false;
        opts.command = {"/bin/sh", "-c", "exec sleep 60"};
        if (explicitSize) {
            opts.tube.gridCols = g.cols;
            opts.tube.gridRows = g.rows;
        }
        o.w = std::make_unique<TerminalWindow>(opts);
        o.w->settingsFile = "/dev/null";
        o.w->noteGeometrySize(g.cols, g.rows);
        const WindowSize s = defaultClientSize(opts, o.w->menubarHeight());
        o.w->set_default_size(s.width, s.height);
        if (g.hasPosition) o.w->move(g.x, g.y);
        o.w->show();
        o.v = o.w->start();
        pump(400);
        CHECK(o.v != nullptr);
        if (o.v) {
            TerminalWindow& w = *o.w;
            CHECK(w.userSized() == explicitSize);
            int aw = 0, ah = 0;
            w.get_size(aw, ah);
            if (explicitSize) {
                for (const char* id : {"commodore-1702", "amber"}) {
                    o.v->setProfile(id);
                    pump(600);
                    int cw = 0, ch = 0;
                    w.get_size(cw, ch);
                    std::printf("--geometry %s: -> %-15s window %dx%d (initial %dx%d)\n", spec, id, cw, ch, aw, ah);
                    CHECK(cw == aw && ch == ah);
                    CHECK(w.userSized());
                }
            } else {
                expectCommodore(o, "--geometry position only");
            }
        }
        o.w->closeTerminal();
        pump(100);
    }
}

static void testBarToggleHud() {
    Win o;
    openWin(o, "modern");  // wide enough for the Find bar without widening the window
    CHECK(o.v != nullptr);
    if (!o.v) return;
    TerminalWindow& w = *o.w;
    TerminalView& v = *o.v;
    int aw = 0, ah = 0;
    w.get_size(aw, ah);
    const std::vector<std::pair<const char*, std::function<void()>>> actions = {
        {"hide menubar", [&] { w.setMenubarShown(false, false); }},
        {"show menubar", [&] { w.setMenubarShown(true, false); }},
        {"show find", [&] { w.showSearch(); }},
        {"show find again", [&] { w.showSearch(); }},
        {"hide find", [&] { w.hideSearch(); }},
    };
    for (const auto& action : actions) {
        const int before = v.session().rows();
        action.second();
        bool shown = w.resizeHudVisible();
        const gint64 end = g_get_monotonic_time() + 550 * 1000;
        while (g_get_monotonic_time() < end) {
            pump(10);
            shown = shown || w.resizeHudVisible();
        }
        std::printf("%s: rows %d -> %d hud=%d\n", action.first, before, v.session().rows(), shown ? 1 : 0);
        CHECK(!shown);
        CHECK(hasSize(w, aw, ah));
        if (std::string(action.first) != "show find again") CHECK(v.session().rows() != before);
    }
    CHECK(!w.userSized());
    // Once the brief suppression ends, a real resize shows the HUD again.
    w.resize(900, 600);
    CHECK(waitFor([&] { return w.resizeHudVisible(); }, ltermWaitMs(3000, 10000)));
    CHECK(w.userSized());
    w.closeTerminal();
    pump(100);
}

int main(int argc, char** argv) {
    if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY")) {
        std::printf("preset_size_test: no display, skipped\n");
        return 77;
    }
    auto app = Gtk::Application::create(argc, argv, "org.lunduke.LundukeTerminal.PresetSizeTest",
                                        Gio::APPLICATION_NON_UNIQUE);
    testDefaultSizes();
    testClamp();
    testSwitchResize();
    testRestoreAndManualResize();
    testGeometrySwitch();
    testBarToggleHud();
    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("preset_size_test: all passed\n");
    return failures ? 1 : 0;
}
