// SPDX-License-Identifier: GPL-3.0-or-later
// M2 item 1, view level (needs an X display; skipped without one). Built with AddressSanitizer
// so a use-after-free in a late clipboard reply fails the test instead of passing silently.
//   (b) scrollback-lines clamp in the view
//   (d) closing the view while a clipboard request is pending
//   (g) the child is reaped after the view hangs up on it
// M2 stage 3: tabs, scrollback search (view + search bar), the settings dialog.
#include "gl_pipeline.hpp"
#include "sanitizer.hpp"
#include "terminal_view.hpp"
#include "terminal_window.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <gdk/gdkx.h>
#include <glib/gstdio.h>
#include <gtkmm.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <functional>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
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
        while (ctx->pending()) ctx->iteration(false);
        g_usleep(2000);
    }
}

static bool gone(pid_t pid) {
    char path[64];
    std::snprintf(path, sizeof path, "/proc/%d", pid);
    return access(path, F_OK) != 0;
}

struct Win {
    Gtk::Window win;
    TerminalView* view;
    explicit Win(const ViewOptions& o) {
        view = new TerminalView(o);
        win.add(*view);
        win.set_default_size(320, 200);
        win.show_all();
        pump(50);
    }
    void dropView() {
        win.remove();
        delete view;
        view = nullptr;
    }
    ~Win() {
        if (view) dropView();
    }
};

// A separate X client that owns CLIPBOARD and PRIMARY and answers each request only after a
// delay, so the request is still pending when the view goes away (an in-process owner can
// answer before we get the chance to close the view).
static pid_t startSlowOwner(int delayMs) {
    int ready[2];
    if (pipe(ready) != 0) return -1;
    pid_t pid = fork();
    if (pid != 0) {
        close(ready[1]);
        char c;
        if (read(ready[0], &c, 1) != 1) pid = -1;
        close(ready[0]);
        return pid;
    }
    close(ready[0]);
    prctl(PR_SET_PDEATHSIG, SIGKILL);  // never outlive the test (e.g. when ASan aborts it)
    if (getppid() == 1) _exit(0);
    const int devnull = open("/dev/null", O_WRONLY);
    dup2(devnull, 1);  // don't hold the test runner's pipes open
    dup2(devnull, 2);
    Display* d = XOpenDisplay(nullptr);
    if (!d) _exit(1);
    Window w = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 1, 1, 0, 0, 0);
    Atom clip = XInternAtom(d, "CLIPBOARD", False), utf8 = XInternAtom(d, "UTF8_STRING", False);
    Atom targets = XInternAtom(d, "TARGETS", False);
    XSetSelectionOwner(d, clip, w, CurrentTime);
    XSetSelectionOwner(d, XA_PRIMARY, w, CurrentTime);
    XSync(d, False);
    if (write(ready[1], "r", 1) != 1) _exit(1);
    const char text[] = "slow paste";
    for (;;) {
        XEvent ev;
        XNextEvent(d, &ev);
        if (ev.type != SelectionRequest) continue;
        XSelectionRequestEvent& rq = ev.xselectionrequest;
        usleep(delayMs * 1000);
        XSelectionEvent reply{};
        reply.type = SelectionNotify;
        reply.requestor = rq.requestor;
        reply.selection = rq.selection;
        reply.target = rq.target;
        reply.time = rq.time;
        reply.property = rq.property ? rq.property : rq.target;
        if (rq.target == targets) {
            Atom list[2] = {targets, utf8};
            XChangeProperty(d, rq.requestor, reply.property, XA_ATOM, 32, PropModeReplace,
                            reinterpret_cast<unsigned char*>(list), 2);
        } else {
            XChangeProperty(d, rq.requestor, reply.property, utf8, 8, PropModeReplace,
                            reinterpret_cast<const unsigned char*>(text), sizeof text - 1);
        }
        XSendEvent(d, rq.requestor, False, 0, reinterpret_cast<XEvent*>(&reply));
        XFlush(d);
    }
}

static void testClipboardAfterClose() {
    const pid_t owner = startSlowOwner(120);
    CHECK(owner > 0);
    pump(50);
    for (int i = 0; i < 5; ++i) {
        ViewOptions o;
        o.profile = "plain";  // M5: the default is amber now
        o.command = {"/bin/cat"};
        o.onExit = "close";
        Win w(o);
        CHECK(w.view->start());
        w.view->pasteClipboard(false);
        w.view->pasteClipboard(true);
        pump(10);
        w.dropView();  // closed while both requests are pending
        pump(400);     // replies arrive now; they must not touch the dead view (ASan checks)
    }
    {   // Control: with the view alive the paste does arrive.
        ViewOptions o;
        o.profile = "plain";  // M5: the default is amber now
        o.command = {"/bin/cat"};
        Win w(o);
        CHECK(w.view->start());
        w.view->pasteClipboard(false);
        bool seen = false;
        for (int i = 0; i < 100 && !seen; ++i) {
            pump(20);
            seen = w.view->session().rowText(0).find("slow paste") != std::string::npos;
        }
        CHECK(seen);
    }
    if (owner > 0) {
        kill(owner, SIGKILL);
        waitpid(owner, nullptr, 0);
    }
}

static void testReapAfterHangup() {
    pid_t pid;
    {
        ViewOptions o;
        o.profile = "plain";  // M5: the default is amber now
        o.command = {"/bin/sleep", "30"};
        Win w(o);
        CHECK(w.view->start());
        pid = w.view->session().childPid();
        CHECK(pid > 0);
        pump(50);
    }  // window closed while the child runs
    pump(100);
    int st;
    errno = 0;
    CHECK(waitpid(pid, &st, WNOHANG) == -1 && errno == ECHILD);
    CHECK(gone(pid));  // not left as a zombie
    {   // A child that ignores SIGHUP and exits a bit later is reaped by the GLib child watch.
        ViewOptions o;
        o.profile = "plain";  // M5: the default is amber now
        o.command = {"/bin/sh", "-c", "trap '' HUP; sleep 0.6"};
        Win w(o);
        CHECK(w.view->start());
        pid = w.view->session().childPid();
        pump(150);
    }
    CHECK(!gone(pid));  // still running right after the close
    for (int i = 0; i < 100 && !gone(pid); ++i) pump(20);
    CHECK(gone(pid));
}

static void testScrollbackClampView() {
    ViewOptions o;
    o.profile = "plain";  // M5: the default is amber now
    o.command = {"/bin/true"};
    o.scrollbackLines = 1LL << 40;
    Win w(o);
    CHECK(w.view->session().scrollbackLimit() == kMaxScrollbackLines);
    ViewOptions n;
    n.profile = "plain";  // M5: the default is amber now
    n.command = {"/bin/true"};
    n.scrollbackLines = -3;
    Win w2(n);
    CHECK(w2.view->session().scrollbackLimit() == 0);
}

// M2 HiDPI: the GTK scale factor changes at run time (as on a move to a monitor with another
// scale): the view follows notify::scale-factor, renders at device resolution and keeps the
// same logical grid and mouse mapping.
static void testScaleChange(const char* profile) {
    GdkDisplay* dpy = gdk_display_get_default();
    if (!GDK_IS_X11_DISPLAY(dpy)) {
        std::printf("scale test skipped: not X11\n");
        return;
    }
    ViewOptions o;
    o.command = {"/bin/cat"};
    o.profile = profile;
    Win w(o);
    w.win.resize(400, 240);
    CHECK(w.view->start());
    pump(200);
    const int s0 = w.view->scaleFactor();
    const int lw = w.view->get_allocated_width(), lh = w.view->get_allocated_height();
    const int rows = w.view->session().rows(), cols = w.view->session().cols();
    CHECK(w.view->deviceWidth() == lw * s0);
    int r1, c1, r2, c2;
    w.view->cellAtLogical(lw * 0.37, lh * 0.61, r1, c1);
    gdk_x11_display_set_window_scale(dpy, 2 * s0);
    for (int i = 0; i < 50 && w.view->scaleFactor() != 2 * s0; ++i) pump(20);
    pump(100);
    std::printf("%s (%s): scale %d -> %d: device %dx%d -> %dx%d, grid %dx%d -> %dx%d\n", profile,
                w.view->backendName().c_str(), s0, w.view->scaleFactor(), lw * s0,
                lh * s0, w.view->deviceWidth(), w.view->deviceHeight(), cols, rows, w.view->session().cols(),
                w.view->session().rows());
    CHECK(w.view->scaleFactor() == 2 * s0);
    const int lw2 = w.view->get_allocated_width(), lh2 = w.view->get_allocated_height();
    CHECK(lw2 == lw && lh2 == lh);  // same logical size
    CHECK(w.view->deviceWidth() == lw2 * 2 * s0 && w.view->deviceHeight() == lh2 * 2 * s0);
    CHECK(w.view->session().rows() == rows && w.view->session().cols() == cols);
    w.view->cellAtLogical(lw * 0.37, lh * 0.61, r2, c2);
    CHECK(r1 == r2 && c1 == c2);
    gdk_x11_display_set_window_scale(dpy, s0);
    for (int i = 0; i < 50 && w.view->scaleFactor() != s0; ++i) pump(20);
    CHECK(w.view->scaleFactor() == s0 && w.view->deviceWidth() == lw * s0);
}

// M2 item 5: amber with the bezel. The grid sits inside the glass; a click on the bezel or in a
// rounded corner selects nothing; a drag that leaves the glass clamps to the edge cells.
static void testBezelPointer(const char* renderer) {
    ViewOptions o;
    o.renderer = renderer;
    o.command = {"/bin/sh", "-c", "printf 'alpha beta gamma\\nsecond line here\\n'; exec cat"};
    o.profile = "amber";
    o.effects = 1;
    o.tube.frame = 1;
    o.tube.frameSize = 24;
    Win w(o);
    w.win.resize(640, 400);
    CHECK(w.view->start());
    pump(400);
    CHECK(w.view->bezelActive());
    const int lw = w.view->get_allocated_width(), lh = w.view->get_allocated_height();
    std::printf("bezel (%s): %dx%d, grid %dx%d, margins %d,%d\n", w.view->backendName().c_str(), lw, lh,
                w.view->session().cols(), w.view->session().rows(), w.view->marginX(), w.view->marginY());
    CHECK(w.view->marginX() >= 24 && w.view->marginY() >= 24);  // the margins include the bezel
    int r, c;
    CHECK(!w.view->cellAtLogical(6, lh / 2.0, r, c));        // left bezel
    CHECK(!w.view->cellAtLogical(lw / 2.0, 4, r, c));        // top bezel
    CHECK(!w.view->cellAtLogical(lw - 3, lh - 3, r, c));     // corner
    CHECK(w.view->cellAtLogical(lw / 2.0, lh / 2.0, r, c));  // glass
    // Click on the bezel: nothing selected (a press + release elsewhere on the bezel).
    w.view->testButton(true, 1, 8, 60);
    w.view->testMotion(8, 120, GDK_BUTTON1_MASK);
    w.view->testButton(false, 1, 8, 120);
    CHECK(!w.view->selection().active());
    // Drag from inside "alpha" out over the left/top bezel: clamps to row 0 col 0.
    int r0, c0;
    CHECK(w.view->cellAtLogical(lw * 0.30, lh * 0.18, r0, c0));
    // Find a point on the first row: walk down from the top edge of the glass.
    double y0 = -1, x0 = -1;
    for (double y = 0; y < lh && y0 < 0; y += 1)
        for (double x = lw * 0.35; x < lw * 0.6; x += 1)
            if (w.view->cellAtLogical(x, y, r, c) && r == 0 && c >= 3) {
                y0 = y + 3;
                x0 = x;
                break;
            }
    CHECK(y0 > 0);
    w.view->cellAtLogical(x0, y0, r0, c0);
    w.view->testButton(true, 1, x0, y0);
    w.view->testMotion(2, 2, GDK_BUTTON1_MASK);  // onto the bezel corner
    w.view->testButton(false, 1, 2, 2);
    std::printf("bezel drag from cell %d,%d to the corner: '%s'\n", r0, c0, w.view->selectionText().c_str());
    CHECK(w.view->selection().active());
    CHECK(w.view->selection().start().col == 0);
    CHECK(w.view->selectionText() == std::string("alpha beta gamma").substr(0, c0 + 1));
}

// ---- M2 stage 3: tabs, search, settings dialog ----

static GdkEventKey keyEv(guint keyval, guint state) {
    GdkEventKey e{};
    e.type = GDK_KEY_PRESS;
    e.keyval = keyval;
    e.state = state;
    return e;
}
static const guint kCS = GDK_CONTROL_MASK | GDK_SHIFT_MASK;

// 1.1: one terminal per window. No tab shortcuts; New Window starts another process.
static void testOneTerminal() {
    setenv("SHELL", "/bin/sh", 1);
    ViewOptions o;
    o.profile = "amber";
    o.onExit = "close";
    o.command = {"/bin/sh", "-c", "echo first; exec sleep 30"};
    {
        TerminalWindow w(o);
        w.set_default_size(480, 320);
        w.show();
        CHECK(w.start() != nullptr);
        CHECK(w.start() == nullptr);  // once per window
        pump(300);
        CHECK(w.hasView() && w.view()->session().rowText(0).find("first") == 0);
        // Tab shortcuts are gone: Ctrl+Shift+T and Ctrl+PgUp go to the program.
        GdkEventKey e = keyEv(GDK_KEY_T, kCS);
        CHECK(!w.handleKey(&e));
        e = keyEv(GDK_KEY_Page_Up, GDK_CONTROL_MASK);
        CHECK(!w.handleKey(&e));
        // Ctrl+Shift+N: a new process with this profile, in the shell's directory.
        std::vector<std::string> spawned;
        w.spawnHook = [&](const std::vector<std::string>& a) { spawned = a; };
        e = keyEv(GDK_KEY_N, kCS);
        CHECK(w.handleKey(&e));
        bool hasProfile = false, hasCwd = false;
        for (size_t i = 0; i + 1 < spawned.size(); ++i) {
            if (spawned[i] == "--profile" && spawned[i + 1] == "amber") hasProfile = true;
            if (spawned[i] == "--working-directory" && !spawned[i + 1].empty()) hasCwd = true;
        }
        CHECK(!spawned.empty() && hasProfile && hasCwd);
        // The child exits: the power-off plays (amber has effects), then the window hides.
        kill(w.view()->childPid(), SIGKILL);
        bool sawPowerOff = false;
        for (int i = 0; i < 200 && w.get_visible(); ++i) {
            sawPowerOff |= w.poweringOff();
            pump(20);
        }
        std::printf("one terminal: power-off seen %d, window hidden %d\n", sawPowerOff, !w.get_visible());
        CHECK(sawPowerOff == w.animationWanted() || sawPowerOff);
        CHECK(!w.get_visible() && !w.hasView());
    }
    {
        // Without the animation the window goes at once.
        ViewOptions q = o;
        q.crtAnimation = false;
        TerminalWindow w(q);
        w.show();
        CHECK(w.start() != nullptr);
        pump(200);
        CHECK(!w.animationWanted());
        w.closeTerminal();
        CHECK(!w.get_visible() && !w.hasView());
    }
    {
        // Destroying a window whose child just died (an idle close pending) is clean.
        TerminalWindow w(o);
        w.show();
        w.start();
        pump(200);
        kill(w.view()->childPid(), SIGKILL);
        pump(5);
    }
    pump(300);  // late idle callbacks must not touch the dead window (ASan)
}

// setSearch() answers at once when the cache is complete; under ASan a slice may not be enough
// for even a few hundred lines, so the search finishes from idle (searchPending()).
static int searchSync(TerminalView& v, const std::string& q, bool cs) {
    int n = v.setSearch(q, cs);
    for (int i = 0; i < 2000 && v.searchPending(); ++i) pump(5);
    return v.searchPending() ? -1 : (n ? n : v.searchCount());
}

static void testSearchView() {
    ViewOptions o;
    o.profile = "plain";  // M5: the default is amber now
    o.command = {"/bin/sh", "-c",
                 "i=0; while [ $i -lt 200 ]; do echo row $i; i=$((i+1)); done; echo 'find ME here';"
                 "i=0; while [ $i -lt 100 ]; do echo after $i; i=$((i+1)); done; echo 'ME again'; exec cat"};
    Win w(o);
    CHECK(w.view->start());
    for (int i = 0; i < 100 && w.view->session().scrollbackSize() < 250; ++i) pump(20);
    pump(200);
    TerminalView& v = *w.view;
    CHECK(searchSync(v, "me", false) == 2);
    CHECK(v.searchIndex() == 1);        // the newest one, on screen
    CHECK(v.scrollOffset() == 0);
    pump(100);
    // Highlighted: the current match is orange, on the row that shows "ME again".
    {
        const auto& m = v.searchMatches()[1];
        const long top = v.session().topLine() - v.scrollOffset();
        const int row = static_cast<int>(m.start.line - top);
        CHECK(row >= 0 && row < v.shownGrid().rows);
        if (row >= 0 && row < v.shownGrid().rows) {
            const Cell& c = v.shownGrid().at(row, m.start.col);
            CHECK(c.bg == (Color8{0xf5, 0x79, 0x00}));
            CHECK(c.text == "M");
            CHECK(v.shownGrid().at(row, m.end.col + 1).bg != (Color8{0xf5, 0x79, 0x00}));
        }
    }
    CHECK(v.searchStep(true));          // older: "find ME here", in history
    CHECK(v.searchIndex() == 0);
    CHECK(v.scrollOffset() > 0);
    {
        const auto& m = v.searchMatches()[0];
        const long top = v.session().topLine() - v.scrollOffset();
        CHECK(m.start.line >= top && m.start.line < top + v.session().rows());
        pump(100);
        const int row = static_cast<int>(m.start.line - top);
        if (row >= 0 && row < v.shownGrid().rows) CHECK(v.shownGrid().at(row, m.start.col).bg == (Color8{0xf5, 0x79, 0x00}));
    }
    CHECK(v.searchStep(true) && v.searchIndex() == 1);   // wraps around to the newest
    CHECK(v.searchStep(false) && v.searchIndex() == 0);  // and back
    // The case switch rebuilds the index; wait for the search to finish (searchSync), or a
    // slow (ASan) run sees a pending 0.
    CHECK(searchSync(v, "me", true) == 0);
    CHECK(!v.searchStep(false));
    CHECK(searchSync(v, "ME", true) == 2);
    CHECK(searchSync(v, "row 1", false) >= 100);  // row 1, row 10.., row 100..
    // Output while the search is open re-runs it (debounced).
    CHECK(v.setSearch("zebra", false) == 0);
    for (char ch : std::string("zebra\r")) v.session().sendChar(static_cast<unsigned char>(ch), ModNone);
    v.session().flushWrites();
    for (int i = 0; i < 100 && v.searchCount() == 0; ++i) pump(20);
    CHECK(v.searchCount() >= 1);
    v.clearSearch();
    CHECK(v.searchCount() == 0 && v.searchIndex() == -1);
    pump(100);
    for (const Cell& c : v.shownGrid().cells) CHECK(c.bg != (Color8{0xf5, 0x79, 0x00}) && c.bg != (Color8{0xc4, 0xa0, 0x00}));
    // A pending debounced refresh when the view goes away (ASan).
    v.setSearch("zebra", false);
    for (char ch : std::string("zebra\r")) v.session().sendChar(static_cast<unsigned char>(ch), ModNone);
    v.session().flushWrites();
    pump(60);
    w.dropView();
    pump(400);
}

// M3 1(a): a 100 000-line scrollback. Typing must not block the main loop: the cache is built in
// short idle slices (the query is pending meanwhile), then each keystroke is a quick find().
static void testSearchBig() {
    ViewOptions o;
    o.profile = "plain";  // M5: the default is amber now
    o.scrollbackLines = 100000;
    Win w(o);
    TerminalView& v = *w.view;
    std::string chunk;
    for (int i = 0; i < 100000; ++i) {
        chunk += "[" + std::to_string(i) + "] build step" + (i % 1000 == 500 ? " Needle" : "") + "\r\n";
        if (chunk.size() > 65536) {
            v.session().feed(chunk);
            chunk.clear();
        }
    }
    v.session().feed(chunk);
    CHECK(v.session().scrollbackSize() >= 99000);
    v.resetSearchStats();
    v.prepareSearch(false);  // the search bar opened
    CHECK(v.setSearch("n", false) == 0 && v.searchPending());  // not cached yet: pending, no block
    const double first = v.searchMaxMainMs();
    int turns = 0;
    for (; turns < 2000 && v.searchPending(); ++turns) pump(2);
    CHECK(!v.searchPending());
    const int n1 = v.searchCount();
    double worstKey = 0;
    for (const char* q : {"ne", "nee", "need", "needl", "needle"}) {
        v.resetSearchStats();
        v.setSearch(q, false);
        CHECK(!v.searchPending());
        worstKey = std::max(worstKey, v.searchMaxMainMs());
    }
    std::printf("view search, 100000 lines (%s): first keystroke %.2f ms (pending, %d turns), "
                "worst later keystroke %.2f ms, 'n' %d / 'needle' %d matches\n",
                ltermBuildLabel(), first, turns, worstKey, n1, v.searchCount());
    CHECK(v.searchCount() == 100);
    CHECK(v.searchIndex() == 99);
    CHECK(v.searchStep(true) && v.searchIndex() == 98);  // Enter: older
    CHECK(v.searchStep(false) && v.searchIndex() == 99); // Shift+Enter: newer
    CHECK(first < 100.0);    // bounded slice (4 ms nominal; ASan and a loaded box get slack)
    CHECK(worstKey < 200.0);
    // A query that is still pending when the view goes away (ASan: the idle worker must stop).
    v.clearSearch();
    CHECK(v.setSearch("needle", false) == 0 && v.searchPending());
    w.dropView();
    pump(100);
}

static void testSearchBar() {
    ViewOptions o;
    o.profile = "plain";  // M5: the default is amber now
    o.command = {"/bin/sh", "-c", "echo alpha; echo beta ALPHA; exec sleep 30"};
    TerminalWindow w(o);
    w.set_default_size(480, 320);
    w.show();
    w.start();
    pump(300);
    GdkEventKey e = keyEv(GDK_KEY_F, kCS);
    CHECK(w.handleKey(&e));
    CHECK(w.searchShown());
    w.searchEntry().set_text("alpha");
    for (int i = 0; i < 50 && w.searchStatus().empty(); ++i) pump(20);  // search-changed is debounced
    std::printf("search bar: '%s'\n", w.searchStatus().c_str());
    CHECK(w.searchStatus() == "2 of 2");
    w.searchEntry().activate();  // Enter: older match
    pump(50);
    CHECK(w.searchStatus() == "1 of 2");
    w.searchCase().set_active(true);
    pump(50);
    CHECK(w.searchStatus() == "1 of 1");
    w.searchEntry().set_text("nothing here");
    for (int i = 0; i < 50 && w.searchStatus() != "No matches"; ++i) pump(20);
    CHECK(w.searchStatus() == "No matches");
    w.searchEntry().set_text("alpha");
    for (int i = 0; i < 50 && w.searchStatus() != "1 of 1"; ++i) pump(20);
    CHECK(w.view()->searchCount() == 1);
    w.hideSearch();
    CHECK(!w.searchShown());
    CHECK(w.view()->searchCount() == 0);
}

static void testSettingsDialog() {
    const std::string dir = Glib::build_filename(Glib::get_tmp_dir(), "lterm-view-test-" + std::to_string(getpid()));
    const std::string ini = Glib::build_filename(dir, "settings.ini");
    g_mkdir_with_parents(dir.c_str(), 0700);
    Glib::file_set_contents(ini, "# kept\n[terminal]\ncursor-shape=bar\nprofile=green\n");
    ViewOptions o;
    o.profile = "plain";  // M5: the default is amber now
    o.command = {"/bin/sh", "-c", "exec sleep 30"};
    TerminalWindow w(o);
    w.settingsFile = ini;
    w.set_default_size(480, 320);
    w.show();
    w.start();
    pump(300);
    GdkEventKey e = keyEv(GDK_KEY_S, kCS);
    CHECK(w.handleKey(&e));
    pump(100);
    SettingsDialog* d = w.settingsDialog();
    CHECK(d != nullptr && d->get_visible());
    if (!d) return;
    CHECK(d->profile.get_active_id() == "plain");
    CHECK(!d->frame.get_sensitive());  // plain has no bezel option
    d->profile.set_active_id("amber");
    pump(100);
    CHECK(d->frame.get_sensitive());
    CHECK(w.view()->profile().id == "amber");
    d->frame.set_active_id("1");
    d->quality.set_active_id("static");
    d->fontPx.set_value(19);
    d->scrollback.set_value(500);
    pump(300);
    {
        TerminalView& v = *w.view();
        CHECK(v.options().tube.frame == 1);
        CHECK(v.profile().id == "amber" && v.profile().fx.frame);
        CHECK(v.effectsQuality() == EffectsQuality::Static);
        CHECK(v.options().fontPx == 19);
        CHECK(v.session().scrollbackLimit() == 500);
    }
    CHECK(w.view()->bezelActive());
    // I10: the intensity slider reaches the terminal and is saved.
    d->intensity.set_value(40);
    pump(100);
    CHECK(w.view()->effectsIntensity() == 40);
    CHECK(w.view()->effectParams().screenCurvature < findProfile("amber")->fx.screenCurvature);
    d->font.set_active_id("DejaVu Sans Mono");
    pump(100);
    CHECK(w.view()->options().fontFamily == "DejaVu Sans Mono");
    // Save as default: the dialog's keys are written, the others kept.
    d->save.clicked();
    Glib::KeyFile kf;
    try {
        kf.load_from_file(ini);
        CHECK(kf.get_string("terminal", "profile") == "amber");
        CHECK(kf.get_string("terminal", "cursor-shape") == "bar");
        CHECK(kf.get_boolean("terminal", "frame"));
        CHECK(kf.get_integer("terminal", "font-px") == 19);
        CHECK(kf.get_string("terminal", "font") == "DejaVu Sans Mono");
        CHECK(kf.get_string("terminal", "effects-quality") == "static");
        CHECK(kf.get_int64("terminal", "scrollback-lines") == 500);
        CHECK(kf.get_integer("terminal", "effects-intensity") == 40);
    } catch (const Glib::Error& err) {
        std::fprintf(stderr, "settings.ini: %s\n", err.what().c_str());
        ++failures;
    }
    std::string text;
    try { text = Glib::file_get_contents(ini); } catch (...) {}
    CHECK(text.find("# kept") != std::string::npos);
    // "Profile default" drops the frame key again; plain keeps its plain look.
    d->profile.set_active_id("plain");
    d->frame.set_active_id("-1");
    d->font.set_active_id("");
    d->fontPx.set_value(0);
    pump(200);
    d->save.clicked();
    try {
        Glib::KeyFile k2;
        k2.load_from_file(ini);
        CHECK(!k2.has_key("terminal", "frame") && !k2.has_key("terminal", "font") && !k2.has_key("terminal", "font-px"));
    } catch (...) { ++failures; }
    CHECK(!w.view()->effectsOn() && !w.view()->bezelActive());
    d->response(Gtk::RESPONSE_CLOSE);
    CHECK(!d->get_visible());
    g_unlink(ini.c_str());
    g_rmdir(dir.c_str());
}

// M3 item 1b: the governor measures only the effects pass. A long burst of output keeps amber
// auto animating at its level; an (injected) expensive renderer demotes it to static, and once
// rendering is cheap again a probe brings auto back up.
static bool waitFor(const std::function<bool()>& f, int ms) {
    for (int t = 0; t < ms && !f(); t += 20) pump(20);
    return f();
}

static void testGovernor(const char* renderer) {
    ViewOptions o;
    o.profile = "amber";
    o.renderer = renderer;
    o.pauseWhenUnfocused = false;
    o.command = {"/bin/sh", "-c", "seq 1 400000; sleep 60"};
    CHECK(o.cpuBudget == 0.15);  // perf step 1: the default budget (was 0.25)
    Win w(o);
    CHECK(w.view->governor().config().budget == 0.15);
    w.view->governor().configure([&] {
        GovernorConfig c = w.view->governor().config();
        c.firstProbeMs = 1500;
        return c;
    }());
    CHECK(w.view->start());
    pump(300);
    const EffectsQuality level = w.view->effectsQuality();
    CHECK(w.view->softwareRendering());
    CHECK(level == EffectsQuality::Reduced);
    // Heavy output (seq) for a few seconds: no demotion, still animating.
    const auto t0 = std::chrono::steady_clock::now();
    pump(4000);
    std::printf("governor %s (%s): after 4 s of output: quality %s, demoted %d, tick %.0f ms, frame %.1f ms\n",
                renderer, w.view->backendName().c_str(), effectsQualityName(w.view->effectsQuality()),
                w.view->qualityDemoted(), w.view->tickIntervalMs(), w.view->governor().lastFrameMs());
    CHECK(!w.view->qualityDemoted());
    CHECK(w.view->effectsQuality() == level);
    CHECK(w.view->animating());
    // M5 item 1c: from here on (demotion, two probes, recovery) no GL program is compiled again;
    // a quality switch only swaps the pipeline's parameters (M4 rebuilt all 7 programs each time).
    const long programs0 = GlPipeline::programsCompiled();
    // A renderer that needs 400 ms per frame: over budget even at 1 fps -> static.
    w.view->setRenderCostForTest(400);
    CHECK(waitFor([&] { return w.view->qualityDemoted(); }, ltermWaitMs(8000, 20000)));
    CHECK(w.view->effectsQuality() == EffectsQuality::Static);
    CHECK(!w.view->animating());
    const double demotedAt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    // M4 item 2: a probe whose first frame is far over budget (3900 ms, like GL in the TCG VM)
    // fails after that one frame, and the back-off doubles (1.5 s -> 3 s).
    w.view->setRenderCostForTest(3900);
    CHECK(waitFor([&] { return w.view->governor().probeAborted() && w.view->qualityDemoted(); }, ltermWaitMs(6000, 15000)));
    CHECK(w.view->governor().probeFrames() == 1);
    CHECK(w.view->governor().probeDelayMs() == 3000);
    std::printf("governor %s: costly probe aborted after %d frame(s), retry in %.1f s\n", renderer,
                w.view->governor().probeFrames(), w.view->governor().probeDelayMs() / 1000.0);
    // Load drops: the next probe (3 s later) brings auto back, and it stays.
    w.view->setRenderCostForTest(0);
    CHECK(waitFor([&] { return !w.view->qualityDemoted(); }, ltermWaitMs(8000, 20000)));
    CHECK(w.view->effectsQuality() == level);
    // M5 item 1a: the probe needs 3 consecutive in-budget 1 s windows; under ASan+UBSan on a busy
    // box one window over budget restarts the count, so build-san waits longer (failed 2/5
    // serial runs with 6 s in M4). 15 s was still tight: one serial run reached Normal after
    // 17.7 s (waitFor counts 20 ms pump steps, and slow main-loop iterations overrun them), so
    // build-san waits up to 30 s (M5 PR #6).
    const auto n0 = std::chrono::steady_clock::now();
    const int normalWait = ltermWaitMs(6000, 30000);
    CHECK(waitFor([&] { return w.view->governor().state() == EffectsGovernor::State::Normal; }, normalWait));
    std::printf("governor %s (%s): probe reached Normal %.0f ms after auto came back (wait limit %d ms)\n",
                renderer, ltermBuildLabel(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - n0).count(), normalWait);
    CHECK(!w.view->qualityDemoted());
    CHECK(w.view->animating());
    // ... and the tick speeds back up. How far depends on the real frame cost (ASan + llvmpipe with
    // other tests running can hold it above the base interval, which is the governor working), so
    // only require clear recovery from the 1 fps floor here; governor_test checks the exact steps.
    CHECK(waitFor([&] { return w.view->tickIntervalMs() <= w.view->governor().config().maxIntervalMs / 2; }, ltermWaitMs(15000, 30000)));
    waitFor([&] { return w.view->tickIntervalMs() <= w.view->governor().config().baseIntervalMs; }, 5000);
    std::printf("governor %s: demoted at %.1f s, back to %s, tick %.0f ms\n", renderer, demotedAt,
                effectsQualityName(w.view->effectsQuality()), w.view->tickIntervalMs());
    std::printf("governor %s: GL programs compiled during demotion + 2 probes: %ld\n", renderer,
                GlPipeline::programsCompiled() - programs0);
    CHECK(GlPipeline::programsCompiled() == programs0);
    // An explicit choice clears the state.
    w.view->setEffectsQuality(EffectsQuality::Full);
    CHECK(w.view->effectsQuality() == EffectsQuality::Full);
}

// M5 item 1c: a due probe waits while the window is hidden or (pause-when-unfocused) unfocused,
// and runs once it is visible and focused again.
static void testProbeDeferred(const char* renderer) {
    ViewOptions o;
    o.profile = "amber";
    o.renderer = renderer;
    o.pauseWhenUnfocused = true;
    o.command = {"/bin/sh", "-c", "printf '$ '; sleep 60"};
    Win w(o);
    w.view->governor().configure([&] {
        GovernorConfig c = w.view->governor().config();
        c.firstProbeMs = 1000;
        c.maxProbeMs = 1000;
        return c;
    }());
    CHECK(w.view->start());
    pump(300);
    CHECK(w.view->softwareRendering());
    w.view->setRenderCostForTest(3900);
    CHECK(waitFor([&] { return w.view->qualityDemoted(); }, ltermWaitMs(8000, 20000)));
    pump(300);
    const auto checkDeferred = [&](const char* why) {
        const long d0 = w.view->stats().probesDeferred;
        pump(2500);  // 2.5x the probe delay
        // M5 PR #6: under ASan+UBSan on a busy box the 1 s probe poll can miss those 2.5 s (failed
        // once in 8 serial runs with 0 polls deferred), so build-san waits up to 7.5 s more for
        // the first deferred poll. The release build checks right after the 2.5 s, as before.
        waitFor([&] { return w.view->stats().probesDeferred > d0; }, ltermWaitMs(0, 7500));
        std::printf("probe deferral %s (%s): %ld due poll(s) deferred, state %d\n", renderer, why,
                    w.view->stats().probesDeferred - d0, static_cast<int>(w.view->governor().state()));
        CHECK(w.view->stats().probesDeferred > d0);
        CHECK(w.view->qualityDemoted());
        CHECK(w.view->governor().state() == EffectsGovernor::State::Demoted);
        CHECK(!w.view->animating());
    };
    w.view->setWindowActive(false);
    checkDeferred("unfocused");
    w.view->setWindowActive(true);
    w.view->setWindowVisible(false);
    checkDeferred("hidden");
    // Visible and focused again: the due probe starts (and, at no cost, brings auto back).
    w.view->setRenderCostForTest(0);
    w.view->setWindowVisible(true);
    CHECK(waitFor([&] { return !w.view->qualityDemoted(); }, ltermWaitMs(3000, 8000)));
}

// M3 item 1e: a settings.ini that is not a valid key file no longer blocks Save: the dialog
// warns, the old text is kept in settings.ini.corrupt and a fresh file is written atomically.
static void testCorruptSettings() {
    const std::string dir = Glib::build_filename(Glib::get_tmp_dir(), "lterm-corrupt-test-" + std::to_string(getpid()));
    const std::string ini = Glib::build_filename(dir, "settings.ini");
    g_mkdir_with_parents(dir.c_str(), 0700);
    const std::string bad = "[terminal\nprofile=green\n\xff\xfe garbage\n";
    Glib::file_set_contents(ini, bad);
    ViewOptions o;
    o.profile = "plain";  // M5: the default is amber now
    o.command = {"/bin/sh", "-c", "exec sleep 30"};
    TerminalWindow w(o);
    w.settingsFile = ini;
    w.set_default_size(480, 320);
    w.show();
    w.start();
    pump(200);
    w.showSettings();
    pump(100);
    SettingsDialog* d = w.settingsDialog();
    CHECK(d != nullptr);
    if (!d) return;
    d->profile.set_active_id("amber");
    pump(100);
    d->save.clicked();
    pump(50);
    const std::string st = d->status.get_text();
    std::printf("corrupt settings: status '%s'\n", st.c_str());
    CHECK(st.rfind("Warning:", 0) == 0);
    CHECK(st.find("Saved") != std::string::npos);
    try {
        Glib::KeyFile kf;
        kf.load_from_file(ini);
        CHECK(kf.get_string("terminal", "profile") == "amber");
    } catch (const Glib::Error& err) {
        std::fprintf(stderr, "settings.ini after save: %s\n", err.what().c_str());
        ++failures;
    }
    std::string kept;
    try { kept = Glib::file_get_contents(ini + ".corrupt"); } catch (...) {}
    CHECK(kept == bad);
    // Saving again: no warning now. And nothing else (no temporary file) is left in the dir.
    d->save.clicked();
    CHECK(d->status.get_text().rfind("Saved to", 0) == 0);
    int entries = 0;
    if (GDir* gd = g_dir_open(dir.c_str(), 0, nullptr)) {
        while (const char* n = g_dir_read_name(gd)) {
            ++entries;
            CHECK(std::string(n) == "settings.ini" || std::string(n) == "settings.ini.corrupt");
        }
        g_dir_close(gd);
    }
    CHECK(entries == 2);
    // Still an error (not a warning) when the file cannot be written at all.
    std::string err, warn;
    CHECK(!saveSettings(o, "/proc/self/lterm-no-such/settings.ini", &err, &warn));
    CHECK(!err.empty());
    d->response(Gtk::RESPONSE_CLOSE);
    g_unlink((ini + ".corrupt").c_str());
    g_unlink(ini.c_str());
    g_rmdir(dir.c_str());
}

static char procState(pid_t pid) {  // 0: gone
    char path[64];
    std::snprintf(path, sizeof path, "/proc/%d/stat", pid);
    std::string st;
    try { st = Glib::file_get_contents(path); } catch (...) { return 0; }
    const size_t p = st.rfind(')');
    return p != std::string::npos && p + 2 < st.size() ? st[p + 2] : '?';
}

// M3 item 1c: closing a window never blocks on the child; one that ignores SIGHUP is killed later.
static void testWindowClose() {
    ViewOptions o;
    o.profile = "plain";  // M5: the default is amber now
    o.crtAnimation = false;
    o.command = {"/bin/sh", "-c", "trap '' HUP; sleep 30"};  // ignores SIGHUP: needs the SIGKILL
    const int n = 12;
    std::vector<std::unique_ptr<TerminalWindow>> wins;
    std::vector<pid_t> pids;
    for (int i = 0; i < n; ++i) {
        wins.push_back(std::make_unique<TerminalWindow>(o));
        wins.back()->set_default_size(320, 200);
        wins.back()->show();
        TerminalView* v = wins.back()->start();
        CHECK(v);
        if (v) pids.push_back(v->childPid());
        pump(5);
    }
    pump(400);
    double worst = 0, second = 0, total = 0;
    for (auto& w : wins) {
        const auto t0 = std::chrono::steady_clock::now();
        w->closeTerminal();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        second = std::max(second, std::min(worst, ms));
        worst = std::max(worst, ms);
        total += ms;
        CHECK(!w->get_visible());
        pump(2);
    }
    CHECK(TerminalView::pendingReaps() == n);
    int running = 0;
    for (pid_t pid : pids) running += procState(pid) != 0;
    const auto c0 = std::chrono::steady_clock::now();
    CHECK(waitFor([&] { return TerminalView::pendingReaps() == 0; }, ltermWaitMs(5000, 12000)));
    const double goneMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
    int left = 0;
    for (pid_t pid : pids) left += procState(pid) != 0;
    CHECK(left == 0);
    // The limits of the M3 tab-close check (second-worst close, the worst may reach twice it).
    // 25 ms was tight on this ASan + slow-unwind view_test once GTK/llvmpipe teardown sits near 30 ms.
    const double closeLimit = ltermTimingLimitMs(50.0, 75.0);
    std::printf("window close (%s): %d closes, worst %.2f ms, total %.2f ms; %d still running right after, "
                "all reaped %.0f ms later (limit %.0f ms for the 2nd worst %.2f ms)\n", ltermBuildLabel(), n, worst, total,
                running, goneMs, closeLimit, second);
    CHECK(second < closeLimit);
    CHECK(worst < 2 * closeLimit);
    wins.clear();
    pump(100);
}

// Deferred closes: the close request twice is one close, and a close pending when the window
// goes away does nothing (ASan).
static void testDeferredClose() {
    ViewOptions o;
    o.profile = "amber";
    o.command = {"/bin/sh", "-c", "exec sleep 30"};
    {
        TerminalWindow w(o);
        w.show();
        w.start();
        pump(200);
        w.requestClose();
        w.requestClose();  // during the power-off: ignored
        for (int i = 0; i < 100 && w.get_visible(); ++i) pump(20);
        CHECK(!w.get_visible() && !w.hasView());
    }
    {
        TerminalWindow w(o);
        w.show();
        w.start();
        pump(200);
        w.requestClose();  // the power-off is running when the window is destroyed
        pump(30);
    }
    pump(800);
    CHECK(waitFor([&] { return TerminalView::pendingReaps() == 0; }, ltermWaitMs(5000, 12000)));
}

// Issue #39: overlay drawing areas must mark their own GdkWindow pass-through (not just the
// GtkOverlay wrapper window) and stay hidden when idle, so mouse wheel and scrollbar interactions
// reach TerminalView.
static void testOverlayPassThroughAndMouseScroll() {
    {
        ViewOptions o;
        o.profile = "plain";
        o.crtAnimation = false;
        o.command = {"/bin/sh", "-c",
                     "i=0; while [ $i -lt 300 ]; do echo sbline_$i; i=$((i+1)); done; exec cat"};
        TerminalWindow w(o);
        w.settingsFile = "/dev/null";
        w.set_default_size(640, 400);
        w.show();
        TerminalView* v = w.start();
        CHECK(v != nullptr);
        if (v) {
            CHECK(waitFor([&] { return v->session().scrollbackSize() >= 250; }, ltermWaitMs(3000, 10000)));
            pump(100);
            // Both overlay children are pass-through and hidden while no overlay animation runs.
            CHECK(w.overlayForTest().get_overlay_pass_through(w.animAreaForTest()));
            CHECK(w.overlayForTest().get_overlay_pass_through(w.funAreaForTest()));
            CHECK(!w.animAreaForTest().get_visible());
            CHECK(!w.funAreaForTest().get_visible());
            // Realize both overlay DrawingAreas and verify their own GdkWindows pass input through.
            gtk_widget_realize(GTK_WIDGET(w.animAreaForTest().gobj()));
            gtk_widget_realize(GTK_WIDGET(w.funAreaForTest().gobj()));
            auto animWin = w.animAreaForTest().get_window();
            auto funWin = w.funAreaForTest().get_window();
            CHECK(animWin && animWin->get_pass_through());
            CHECK(funWin && funWin->get_pass_through());

            // Mouse wheel (discrete + smooth) and scrollbar adjustment drive scrollOffset_.
            CHECK(v->scrollbarVisible());
            auto adj = v->scrollbarForTest().get_adjustment();
            const int sb = static_cast<int>(v->session().scrollbackSize());
            CHECK(sb >= 250);
            CHECK(v->scrollOffset() == 0);
            CHECK(static_cast<int>(adj->get_value() + 0.5) == sb);

            CHECK(v->testScroll(GDK_SCROLL_UP, 40, 40));
            CHECK(v->scrollOffset() == 3);
            CHECK(static_cast<int>(adj->get_value() + 0.5) == sb - 3);

            CHECK(v->testScroll(GDK_SCROLL_SMOOTH, 40, 40, -1.0));
            CHECK(v->scrollOffset() == 6);
            CHECK(static_cast<int>(adj->get_value() + 0.5) == sb - 6);

            CHECK(v->testScroll(GDK_SCROLL_DOWN, 40, 40));
            CHECK(v->scrollOffset() == 3);
            CHECK(static_cast<int>(adj->get_value() + 0.5) == sb - 3);

            adj->set_value(sb - 25);
            CHECK(v->scrollOffset() == 25);
            adj->set_value(0);
            CHECK(v->scrollOffset() == sb);
            adj->set_value(sb);
            CHECK(v->scrollOffset() == 0);
        }
        w.hide();
        pump(80);
    }
    {
        // While a fun overlay animation runs, funArea_ shows with pass-through active and hides again when done.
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
        pump(300);
        CHECK(v != nullptr);
        if (v) {
            CHECK(!w.funAreaForTest().get_visible());
            w.degauss();
            pump(40);
            if (v->degaussActive()) {
                CHECK(w.funAreaForTest().get_visible());
                auto funWin = w.funAreaForTest().get_window();
                CHECK(funWin && funWin->get_pass_through());
                CHECK(waitFor([&] { return !v->degaussActive(); }, 1600));
                CHECK(waitFor([&] { return !w.funAreaForTest().get_visible(); }, 400));
            }
        }
        w.hide();
        pump(80);
    }
    std::printf("overlay pass-through & mouse scroll: ok\n");
}

int main(int argc, char** argv) {
    if (!getenv("DISPLAY") || !*getenv("DISPLAY")) {
        std::printf("view test skipped: no DISPLAY\n");
        return 77;
    }
    signal(SIGPIPE, SIG_IGN);
    auto app = Gtk::Application::create(argc, argv, "org.lunduke.TerminalViewTest", Gio::APPLICATION_NON_UNIQUE);
    app->register_application();
    testScrollbackClampView();
    testClipboardAfterClose();
    testReapAfterHangup();
    testScaleChange("plain");
    testScaleChange("amber");
    testBezelPointer("auto");
    testBezelPointer("cpu");
    testOneTerminal();
    testOverlayPassThroughAndMouseScroll();
    testSearchView();
    testSearchBig();
    testSearchBar();
    testSettingsDialog();
    testCorruptSettings();
    testWindowClose();
    testDeferredClose();
    testGovernor("auto");
    testGovernor("cpu");
    testProbeDeferred("auto");
    testProbeDeferred("cpu");
    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("view tests passed\n");
    return 0;
}
