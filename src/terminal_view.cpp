// SPDX-License-Identifier: GPL-3.0-or-later
#include "terminal_view.hpp"
#include "terminal_window.hpp"

#include <epoxy/gl.h>
#include <gdk/gdkkeysyms.h>
#include <ghostty/vt.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <malloc.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <csignal>

namespace lterm {

static double processCpuMs() {
    timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

namespace {
int modsOf(guint state) {
    int m = ModNone;
    if (state & GDK_SHIFT_MASK) m |= ModShift;
    if (state & GDK_CONTROL_MASK) m |= ModCtrl;
    if (state & GDK_MOD1_MASK) m |= ModAlt;
    return m;
}

bool mapKey(guint keyval, TermKey& out) {
    switch (keyval) {
    case GDK_KEY_Return: out = TermKey::Enter; return true;
    case GDK_KEY_KP_Enter: out = TermKey::KpEnter; return true;
    case GDK_KEY_Tab: case GDK_KEY_ISO_Left_Tab: out = TermKey::Tab; return true;
    case GDK_KEY_BackSpace: out = TermKey::Backspace; return true;
    case GDK_KEY_Escape: out = TermKey::Escape; return true;
    case GDK_KEY_Up: out = TermKey::Up; return true;
    case GDK_KEY_KP_Up: out = TermKey::Up; return true;
    case GDK_KEY_Down: case GDK_KEY_KP_Down: out = TermKey::Down; return true;
    case GDK_KEY_Left: case GDK_KEY_KP_Left: out = TermKey::Left; return true;
    case GDK_KEY_Right: case GDK_KEY_KP_Right: out = TermKey::Right; return true;
    case GDK_KEY_Insert: out = TermKey::Insert; return true;
    case GDK_KEY_Delete: case GDK_KEY_KP_Delete: out = TermKey::Delete; return true;
    case GDK_KEY_Home: case GDK_KEY_KP_Home: out = TermKey::Home; return true;
    case GDK_KEY_End: case GDK_KEY_KP_End: out = TermKey::End; return true;
    case GDK_KEY_Page_Up: case GDK_KEY_KP_Page_Up: out = TermKey::PageUp; return true;
    case GDK_KEY_Page_Down: case GDK_KEY_KP_Page_Down: out = TermKey::PageDown; return true;
    case GDK_KEY_KP_0: out = TermKey::Kp0; return true;
    case GDK_KEY_KP_1: out = TermKey::Kp1; return true;
    case GDK_KEY_KP_2: out = TermKey::Kp2; return true;
    case GDK_KEY_KP_3: out = TermKey::Kp3; return true;
    case GDK_KEY_KP_4: out = TermKey::Kp4; return true;
    case GDK_KEY_KP_5: out = TermKey::Kp5; return true;
    case GDK_KEY_KP_6: out = TermKey::Kp6; return true;
    case GDK_KEY_KP_7: out = TermKey::Kp7; return true;
    case GDK_KEY_KP_8: out = TermKey::Kp8; return true;
    case GDK_KEY_KP_9: out = TermKey::Kp9; return true;
    case GDK_KEY_KP_Multiply: out = TermKey::KpMultiply; return true;
    case GDK_KEY_KP_Add: out = TermKey::KpAdd; return true;
    case GDK_KEY_KP_Subtract: out = TermKey::KpSubtract; return true;
    case GDK_KEY_KP_Decimal: out = TermKey::KpDecimal; return true;
    case GDK_KEY_KP_Divide: out = TermKey::KpDivide; return true;
    default: break;
    }
    if (keyval >= GDK_KEY_F1 && keyval <= GDK_KEY_F12) {
        out = static_cast<TermKey>(static_cast<int>(TermKey::F1) + static_cast<int>(keyval - GDK_KEY_F1));
        return true;
    }
    return false;
}
}  // namespace
TerminalView::TerminalView(const ViewOptions& opts)
    // Horizontal: the scrollback bar sits at the right of the terminal (vertical put it under it).
    : Gtk::Box(Gtk::ORIENTATION_HORIZONTAL), opts_(opts) {
    const Profile* p = findProfile(opts_.profile);
    if (!p) {
        std::fprintf(stderr, "lunduke-terminal: unknown profile '%s', using %s\n", opts_.profile.c_str(), kDefaultProfile);
        p = findProfile(kDefaultProfile);
    }
    profile_ = *p;
    {
        const std::string m = applyTubeOverrides(profile_, opts_.tube);
        if (!m.empty()) std::fprintf(stderr, "lunduke-terminal: %s\n", m.c_str());
    }
    effectsOn_ = opts_.effects < 0 ? profile_.effects : opts_.effects != 0;
    glFailed_ = opts_.renderer == "cpu";
    // The profile's grid (or --geometry's): the command sees that size from its first line,
    // before the widget gets an allocation (stty size in "-e" used to report 24 80).
    session_.reset(new VtermSession(profile_.termRows > 0 ? profile_.termRows : kDefaultRows,
                                    profile_.termCols > 0 ? profile_.termCols : kDefaultCols));
    session_->onTitle = [this] { signalTitle.emit(session_->title()); };
    session_->onBell = [this] { onBell(); };
    session_->onSyncHold = [this](bool held) { onSyncHold(held); };
    session_->onOsc52 = [](const std::string& text) {
        if (!g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr)) return;
        Gtk::Clipboard::get(GDK_SELECTION_CLIPBOARD)->set_text(text);
    };
    const size_t sb = clampScrollbackLines(opts_.scrollbackLines);
    if (opts_.scrollbackLines > static_cast<long long>(kMaxScrollbackLines))
        std::fprintf(stderr, "lunduke-terminal: scrollback-lines %lld is too large, using %zu\n", opts_.scrollbackLines, sb);
    session_->setScrollbackLimit(sb);
    sel_.setWordChars(opts_.wordChars);
    t0_ = g_get_monotonic_time();

    im_ = gtk_im_multicontext_new();
    gtk_im_context_set_use_preedit(im_, FALSE);
    g_signal_connect(im_, "commit", G_CALLBACK(+[](GtkIMContext*, const char* text, gpointer self) {
        static_cast<TerminalView*>(self)->onImCommit(text);
    }), this);
    g_signal_connect(im_, "preedit-changed", G_CALLBACK(+[](GtkIMContext* im, gpointer self) {
        gchar* s = nullptr;
        gtk_im_context_get_preedit_string(im, &s, nullptr, nullptr);
        static_cast<TerminalView*>(self)->noteImPreedit(s && *s);
        g_free(s);
    }), this);
    wireDrawWidget(area_);
    pack_start(area_, true, true);
    // M3 governor: an effects frame's cost is the process CPU time of a frame-clock paint cycle
    // in which this view drew (before-paint .. after-paint: layout, the effects pass with
    // llvmpipe's or the C++ fallback's threads, GtkGLArea's readback, the blit), minus the
    // source upload. Parsing terminal output and painting glyphs happen outside it.
    area_.signal_draw().connect(sigc::mem_fun(*this, &TerminalView::onPaintBegin), false);
    signal_realize().connect([this] {
        if (Gtk::Widget* top = get_toplevel())
            if (top->get_window()) gtk_im_context_set_client_window(im_, top->get_window()->gobj());
        disconnectAfterPaint();
        if (contentDirty_ || animationWanted()) ensureFrameClock();
        if (GdkFrameClock* fc = gtk_widget_get_frame_clock(GTK_WIDGET(gobj()))) {
            afterPaintClock_ = GDK_FRAME_CLOCK(g_object_ref(fc));
            beforePaintId_ = g_signal_connect(fc, "before-paint", G_CALLBACK(+[](GdkFrameClock*, gpointer self) {
                static_cast<TerminalView*>(self)->onBeforePaint();
            }), this);
            afterPaintId_ = g_signal_connect(fc, "after-paint", G_CALLBACK(+[](GdkFrameClock*, gpointer self) {
                static_cast<TerminalView*>(self)->onAfterPaint();
            }), this);
        }
    });
    signal_unrealize().connect([this] { disconnectAfterPaint(); }, false);
    area_.signal_draw().connect(sigc::mem_fun(*this, &TerminalView::onDraw));
    buildContextMenu();
    // G14: drop files (their quoted paths are typed) or text.
    {
        const std::vector<Gtk::TargetEntry> targets{Gtk::TargetEntry("text/uri-list"), Gtk::TargetEntry("UTF8_STRING"),
                                                    Gtk::TargetEntry("text/plain;charset=utf-8"), Gtk::TargetEntry("text/plain"),
                                                    Gtk::TargetEntry("STRING")};
        area_.drag_dest_set(targets, Gtk::DEST_DEFAULT_ALL, Gdk::ACTION_COPY | Gdk::ACTION_MOVE | Gdk::ACTION_LINK);
        area_.signal_drag_data_received().connect(
            [this](const Glib::RefPtr<Gdk::DragContext>& ctx, int, int, const Gtk::SelectionData& data, guint, guint time) {
                std::vector<std::string> uris;
                std::string text;
                if (data.get_target() == "text/uri-list") {
                    for (const auto& u : data.get_uris()) uris.push_back(u);
                } else {
                    text = data.get_text();
                }
                onDrop(uris, text);
                ctx->drag_finish(!uris.empty() || !text.empty(), false, time);
            });
    }
    property_scale_factor().signal_changed().connect(sigc::mem_fun(*this, &TerminalView::onScaleChanged));
    applyProfile();
    chooseMode();
    // A bar beside a 4:3 CRT changes the screen, so retro profiles leave it off.
    // Plain and modern (no tube) show it. set_no_show_all keeps show_all from
    // overriding that.
    scrollbar_.set_no_show_all(true);
    scrollbar_.set_tooltip_text("Scrollback");
    pack_end(scrollbar_, false, false);
    scrollbar_.get_adjustment()->signal_value_changed().connect(sigc::mem_fun(*this, &TerminalView::onScrollbar));
    applyScrollbar();
}

void TerminalView::wireDrawWidget(Gtk::Widget& w) {
    w.set_can_focus(true);
    w.set_no_show_all(true);  // chooseMode() shows exactly one of the two
    w.add_events(Gdk::KEY_PRESS_MASK | Gdk::KEY_RELEASE_MASK | Gdk::BUTTON_PRESS_MASK | Gdk::BUTTON_RELEASE_MASK |
                 Gdk::POINTER_MOTION_MASK | Gdk::SCROLL_MASK | Gdk::SMOOTH_SCROLL_MASK);
    w.signal_key_press_event().connect(sigc::mem_fun(*this, &TerminalView::onKey), false);
    w.signal_key_release_event().connect(sigc::mem_fun(*this, &TerminalView::onKeyRelease), false);
    w.signal_focus_in_event().connect([this](GdkEventFocus*) {
        gtk_im_context_focus_in(im_);
        return false;
    });
    w.signal_focus_out_event().connect([this](GdkEventFocus*) {
        gtk_im_context_focus_out(im_);
        return false;
    });
    w.signal_button_press_event().connect(sigc::mem_fun(*this, &TerminalView::onButtonPress), false);
    w.signal_button_release_event().connect(sigc::mem_fun(*this, &TerminalView::onButtonRelease), false);
    w.signal_motion_notify_event().connect(sigc::mem_fun(*this, &TerminalView::onMotion), false);
    w.signal_scroll_event().connect(sigc::mem_fun(*this, &TerminalView::onScroll), false);
    w.set_hexpand(true);
    w.set_vexpand(true);
}

bool TerminalView::wantsGlArea() const {
    if (!effectsOn_ || glFailed_ || opts_.renderer == "cpu") return false;
    // plain, modern and teletype stay on the DrawingArea so software GL is not loaded.
    if (profile_.id == "plain" || profile_.id == "modern" || profile_.id == "teletype") return false;
    return true;
}

bool TerminalView::keepsGlArea() const {
    if (glFailed_ || opts_.renderer == "cpu") return false;
    // Keep a realized GtkGLArea (and its Mesa/llvmpipe context) while this profile can
    // turn GL back on. Destroying and recreating it on every Ctrl+Shift+E reallocates
    // LLVM JIT shader arenas and ratchets RSS. plain/modern/teletype stay GL-free.
    if (profile_.id == "plain" || profile_.id == "modern" || profile_.id == "teletype") return false;
    return true;
}

void TerminalView::ensureGlArea() {
    if (gl_) return;
    gl_.reset(new Gtk::GLArea);
    wireDrawWidget(*gl_);
    gl_->set_required_version(3, 3);
    gl_->set_has_alpha(false);
    gl_->set_has_depth_buffer(false);
    gl_->set_auto_render(false);
    gl_->signal_realize().connect(sigc::mem_fun(*this, &TerminalView::onGlRealize));
    gl_->signal_unrealize().connect(sigc::mem_fun(*this, &TerminalView::onGlUnrealize), false);
    gl_->signal_render().connect(sigc::mem_fun(*this, &TerminalView::onGlRender), false);
    // auto_render is off, so a GtkGLArea resize must request the next frame itself.
    gl_->signal_resize().connect([this](int, int) {
        if (!gl_) return;
        gl_->queue_render();
        gl_->queue_draw();
    });
    gl_->signal_draw().connect(sigc::mem_fun(*this, &TerminalView::onPaintBegin), false);
    const std::vector<Gtk::TargetEntry> targets{Gtk::TargetEntry("text/uri-list"), Gtk::TargetEntry("UTF8_STRING"),
                                                Gtk::TargetEntry("text/plain;charset=utf-8"), Gtk::TargetEntry("text/plain"),
                                                Gtk::TargetEntry("STRING")};
    gl_->drag_dest_set(targets, Gtk::DEST_DEFAULT_ALL, Gdk::ACTION_COPY | Gdk::ACTION_MOVE | Gdk::ACTION_LINK);
    gl_->signal_drag_data_received().connect(
        [this](const Glib::RefPtr<Gdk::DragContext>& ctx, int, int, const Gtk::SelectionData& data, guint, guint time) {
            std::vector<std::string> uris;
            std::string text;
            if (data.get_target() == "text/uri-list") {
                for (const auto& u : data.get_uris()) uris.push_back(u);
            } else {
                text = data.get_text();
            }
            onDrop(uris, text);
            ctx->drag_finish(!uris.empty() || !text.empty(), false, time);
        });
    pack_start(*gl_, true, true);
}

void TerminalView::releaseGlArea() {
    if (!gl_) return;
    // unique_ptr::reset clears gl_ before the widget destructor runs, so onGlUnrealize
    // would see a null area and skip GPU teardown. Release while the context is current.
    if (gl_->get_realized()) {
        gl_->make_current();
        if (!gl_->has_error() && gdk_gl_context_get_current()) {
            if (gpu_) gpu_->release();
            if (glPipe_) glPipe_->release();
        }
    }
    gpu_.reset();
    glPipe_.reset();
    gl_->hide();
    remove(*gl_);
    gl_.reset();
    glRenderer_.clear();
}

// M3 item 1c: background reaping of hung-up children.
namespace {
int pendingReaps_ = 0;
struct Reap {
    pid_t pid;
    guint timer = 0;
    guint watch = 0;
};
std::vector<Reap*> reaps_;

void dropReap(Reap* r) {
    if (!r) return;
    if (r->timer) {
        g_source_remove(r->timer);
        r->timer = 0;
    }
    if (r->watch) {
        g_source_remove(r->watch);
        r->watch = 0;
    }
    g_spawn_close_pid(r->pid);
    reaps_.erase(std::remove(reaps_.begin(), reaps_.end(), r), reaps_.end());
    --pendingReaps_;
    delete r;
}

bool childStillRunning(pid_t pid) {
    siginfo_t si{};
    return waitid(P_PID, static_cast<id_t>(pid), &si, WEXITED | WNOHANG | WNOWAIT) == 0 && si.si_pid == 0;
}

void killReap(Reap* r) {
    if (!r) return;
    if (childStillRunning(r->pid)) {
        kill(-r->pid, SIGKILL);
        kill(r->pid, SIGKILL);
    }
}
}  // namespace

int TerminalView::pendingReaps() { return pendingReaps_; }

void TerminalView::reapInBackground(pid_t pid, unsigned killAfterMs) {
    auto* r = new Reap{pid};
    ++pendingReaps_;
    reaps_.push_back(r);
    r->timer = g_timeout_add(killAfterMs, [](gpointer d) -> gboolean {
        auto* r = static_cast<Reap*>(d);
        r->timer = 0;
        // Still ours and not reaped yet (WNOWAIT leaves a zombie for the child watch): kill the
        // process group the child leads, and the child.
        killReap(r);
        return G_SOURCE_REMOVE;
    }, r);
    r->watch = g_child_watch_add(pid, [](GPid, gint, gpointer d) {
        auto* r = static_cast<Reap*>(d);
        r->watch = 0;
        dropReap(r);
    }, r);
}

void TerminalView::finishPendingReaps(unsigned timeoutMs) {
    if (pendingReaps_ <= 0) return;
    std::vector<pid_t> pids;
    pids.reserve(reaps_.size());
    for (Reap* r : reaps_) {
        pids.push_back(r->pid);
        if (r->timer) {
            g_source_remove(r->timer);
            r->timer = 0;
        }
        killReap(r);
    }
    const gint64 deadline = g_get_monotonic_time() + static_cast<gint64>(timeoutMs) * 1000;
    while (pendingReaps_ > 0 && g_get_monotonic_time() < deadline) {
        if (!g_main_context_iteration(nullptr, FALSE)) g_usleep(2000);
    }
    // Child watches may not run after Gtk::Application::run() returns. Reap ourselves.
    for (pid_t pid : pids) {
        Reap* r = nullptr;
        for (Reap* cand : reaps_)
            if (cand->pid == pid) {
                r = cand;
                break;
            }
        if (!r) continue;
        int st = 0;
        pid_t w = waitpid(r->pid, &st, WNOHANG);
        if (w == 0) {
            killReap(r);
            for (int i = 0; i < 50 && w == 0; ++i) {
                g_usleep(2000);
                w = waitpid(r->pid, &st, WNOHANG);
            }
        }
        if (w == r->pid || (w < 0 && errno == ECHILD)) dropReap(r);
    }
}

TerminalView::~TerminalView() {
    g_signal_handlers_disconnect_by_data(im_, this);
    gtk_im_context_set_client_window(im_, nullptr);
    g_object_unref(im_);
    alive_.reset();  // pending clipboard replies must not touch this object any more
    if (childWatch_) {
        g_source_remove(childWatch_);
        childWatch_ = 0;
        // The window closed while the child still runs: hang up without waiting (M3: M2 polled
        // for up to 50 ms here, on the main thread, for every tab). A GLib child watch reaps it
        // whenever it exits; if it ignores SIGHUP, it gets SIGKILL after kHangupGraceMs.
        const pid_t left = session_->hangup(0);
        if (left > 0) reapInBackground(left, kHangupGraceMs);
    }
    saverIdle_.disconnect();
    writeWatch_.disconnect();
    searchRefresh_.disconnect();
    searchWork_.disconnect();
    probeTimer_.disconnect();
    disconnectAfterPaint();
    bellTimer_.disconnect();
    blink_.disconnect();
    textBlink_.disconnect();
    io_.disconnect();
    ptyIdle_.disconnect();
    compressIdle_.disconnect();
    stopFrameClock();
    resizeTimer_.disconnect();
    freeHidden_.disconnect();
    if (opts_.stats) {
        auto med = [](std::vector<double> v) {
            if (v.empty()) return 0.0;
            std::sort(v.begin(), v.end());
            return v[v.size() / 2];
        };
        std::printf("stats: backend=\"%s\" content-frames=%ld full-repaints=%ld rows-painted=%ld ticks=%ld "
                    "median paint %.2f ms, median effects-source %.2f ms, median tick %.2f ms, glyphs cached %zu\n",
                    backendName().c_str(), stats_.contentFrames, stats_.fullRepaints, stats_.rowsPainted,
                    stats_.ticks, med(stats_.paintMs), med(stats_.effectsSourceMs), med(stats_.tickMs),
                    painter_ ? painter_->cachedGlyphs() : size_t(0));
        std::printf("stats: quality=%s software=%d tick-interval %.1f ms\n", effectsQualityName(quality_),
                    software_ ? 1 : 0, tickIntervalMs_);
        std::fflush(stdout);
    }
    if (glPipe_) {
        // Normally released in onGlUnrealize; if the widget is still realized, release with its context.
        if (gl_ && gl_->get_realized()) {
            gl_->make_current();
            if (!gl_->has_error() && gdk_gl_context_get_current()) {
                if (gpu_) gpu_->release();
                if (glPipe_) glPipe_->release();
            }
        }
        gpu_.reset();
        glPipe_.reset();  // the destructor itself never touches GL
    }
    if (src_) cairo_surface_destroy(src_);
    if (out_) cairo_surface_destroy(out_);
}

double TerminalView::nowMs() const { return (g_get_monotonic_time() - t0_) / 1000.0; }

ViewMemory TerminalView::memory() const {
    ViewMemory m;
    if (session_) {
        m.scrollbackLines = session_->scrollbackSize();
        m.scrollbackBytes = session_->scrollbackBytes();
    }
    if (painter_) {
        m.glyphs = painter_->cachedGlyphs();
        m.glyphBytes = painter_->cachedGlyphBytes();
    }
    if (glPipe_) {
        m.textures = glPipe_->liveTextures();
        m.textureBytes = glPipe_->liveTextureBytes();
    }
    for (cairo_surface_t* s : {src_, out_})
        if (s)
            m.surfaceBytes += static_cast<size_t>(cairo_image_surface_get_stride(s)) *
                              static_cast<size_t>(cairo_image_surface_get_height(s));
    m.statSamples = stats_.paintMs.size() + stats_.effectsSourceMs.size() + stats_.tickMs.size();
    return m;
}

std::string TerminalView::backendName() const {
    switch (mode_) {
    case Mode::Plain: return profile_.id + ", no effects";
    case Mode::Cpu:
        return profile_.id + ", effects: C++ fallback (" + std::to_string(opts_.threads) + " threads), quality " +
               effectsQualityName(quality_);
    case Mode::Gl:
        return profile_.id + ", effects: GLSL on " + (glRenderer_.empty() ? "GtkGLArea" : glRenderer_) +
               ", quality " + effectsQualityName(quality_) + (software_ ? " (software rendering)" : "");
    }
    return "?";
}

bool TerminalView::start() {
    if (!session_->spawn(SpawnOptions{opts_.command, opts_.loginShell, opts_.cwd})) return false;
    connectPtyWatch();
    blinkSinceMs_ = nowMs();
    // GLib reaps the child (SIGCHLD) and reports the wait status on the main loop.
    childWatch_ = g_child_watch_add(
        session_->childPid(),
        [](GPid, gint status, gpointer user) { static_cast<TerminalView*>(user)->onChildExit(status); }, this);
    requestFrame();
    updateAnimation();
    updateBlink();
    return true;
}

void TerminalView::onChildExit(int status) {
    childWatch_ = 0;
    exited_ = true;
    session_->markExited();
    if (io_.connected() || ptyIdle_.connected()) {  // drain what the child wrote last
        session_->readAvailable();
        io_.disconnect();
        ptyIdle_.disconnect();
    }
    signalExitStatus.emit(status);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    const bool hold = opts_.onExit == "hold" || (opts_.onExit == "hold-on-error" && !ok);
    if (!hold) {
        signalChildExited.emit();
        return;
    }
    holding_ = true;
    char msg[256];
    if (WIFSIGNALED(status))
        std::snprintf(msg, sizeof msg, "\r\n\033[0;7m[process killed by signal %d (%s)]\033[0m press Enter to close",
                      WTERMSIG(status), strsignal(WTERMSIG(status)));
    else
        std::snprintf(msg, sizeof msg, "\r\n\033[0;7m[process exited with status %d]\033[0m press Enter to close",
                      WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    session_->feed(msg, std::strlen(msg));
    snapToBottom();
    session_->takeDamage();
    contentDirty_ = true;
    requestFrame();
    updateBlink();
}

void TerminalView::onBell() {
    const double t = nowMs();
    if (t - lastBellMs_ < 200.0) return;  // rate limit: `yes $'\a'` must not strobe
    lastBellMs_ = t;
    if (opts_.retroAudio && opts_.bellSound != "off") RetroAudio::instance().playBell();
    else if (opts_.bellAudible && get_window()) get_window()->beep();
    if (opts_.bellVisual) {
        bellFlash_ = true;
        contentDirty_ = true;
        requestFrame();
        bellTimer_.disconnect();
        bellTimer_ = Glib::signal_timeout().connect(
            [this] {
                bellFlash_ = false;
                contentDirty_ = true;
                requestFrame();
                return false;
            },
            120);
    }
    if (opts_.bellUrgent) signalBell.emit();
}

void TerminalView::updateBlink() {
    int b = session_->cursorBlink();
    const bool blink = b < 0 ? opts_.cursorBlink : b != 0;
    const bool want = blink && active_ && visible_ && !holding_ && scrollOffset_ == 0 && !blinkExpired_;
    if (want && !blink_.connected()) {
        blink_ = Glib::signal_timeout().connect(
            [this] {
                // Review item 5: each toggle is a content frame, and with effects the whole
                // effects pass. Stop with the cursor shown after the timeout.
                const int timeout = blinkTimeoutMs();
                if (timeout >= 0 && nowMs() - blinkSinceMs_ >= timeout) {
                    blinkExpired_ = true;
                    if (blinkOff_) {
                        blinkOff_ = false;
                        contentDirty_ = true;
                        requestFrame();
                    }
                    return false;
                }
                ++stats_.blinkToggles;
                blinkOff_ = !blinkOff_;
                contentDirty_ = true;
                requestFrame();
                return true;
            },
            530);
    } else if (!want && blink_.connected()) {
        blink_.disconnect();
    }
    if (!want && blinkOff_) {
        blinkOff_ = false;
        contentDirty_ = true;
        requestFrame();
    }
}

int TerminalView::blinkTimeoutMs() const {
    if (opts_.cursorBlinkTimeoutMs >= 0) return opts_.cursorBlinkTimeoutMs;
    int s = 10;
    if (auto settings = Gtk::Settings::get_default()) s = settings->property_gtk_cursor_blink_timeout().get_value();
    if (s <= 0 || s >= 1000000) return -1;  // G_MAXINT: blink forever
    return s * 1000;
}

void TerminalView::noteBlinkActivity() {
    blinkSinceMs_ = nowMs();
    blinkExpired_ = false;
    updateBlink();
}

bool TerminalView::animationsEnabled() const {
    if (auto s = Gtk::Settings::get_default()) return s->property_gtk_enable_animations().get_value();
    return true;
}

void TerminalView::updateTextBlink() {
    const bool want = visibleBlink_ && visible_ && animationsEnabled();
    if (want && !textBlink_.connected()) {
        textBlinkOff_ = false;
        textBlink_ = Glib::signal_timeout().connect(
            [this] {
                textBlinkOff_ = !textBlinkOff_;
                blinkPhaseDirty_ = contentDirty_ = true;
                requestFrame();
                return true;
            },
            550);
    } else if (!want && textBlink_.connected()) {
        textBlink_.disconnect();
    }
    if (!want && textBlinkOff_) {
        textBlinkOff_ = false;
        blinkPhaseDirty_ = contentDirty_ = true;
    }
}

void TerminalView::applyProfile() {
    // A user font that is not installed falls back to the profile's fonts, never to the
    // proportional default sans that fontconfig would substitute (resolveViewFont).
    const FontPick pick = resolveViewFont(profile_, opts_.fontFamily);
    if (!opts_.fontFamily.empty() && pick.fallback && fontWarned_ != opts_.fontFamily) {
        const auto names = splitFamilies(opts_.fontFamily);
        std::fprintf(stderr, "lunduke-terminal: font '%s' is not installed, using '%s'\n",
                     (names.empty() ? opts_.fontFamily : names.front()).c_str(), pick.family.c_str());
        fontWarned_ = opts_.fontFamily;
    }
    if (!pick.monospace)
        std::fprintf(stderr, "lunduke-terminal: font '%s' is not monospaced\n", pick.family.c_str());
    autoFontPx_ = pick.px;
    int base = opts_.fontPx > 0 ? opts_.fontPx : pick.px;
    if (opts_.fontScale > 0 && opts_.fontScale != 1.0) base = std::max(4, static_cast<int>(std::lround(base * opts_.fontScale)));
    const int px = zoomedFontPx(base, zoomPx_);
    fontPxInUse_ = px;
    // The same cell box defaultWindowSize used, so a 4:3 window (or a tight one) holds the
    // profile's grid. px stays logical; the box is in device pixels at this scale.
    const bool menubar = isMenubarShown ? isMenubarShown() : opts_.menubar;
    const LaunchGrid launch = launchGrid(profile_, pick.family, px, effectsOn_, scale_,
                                         launchChrome(menubar ? -1 : 0));
    painter_.reset(new GridPainter(pick.family, px, scale_, launch.cellW, launch.cellH));
    if (gpu_) {
        gpu_->setPainter(painter_.get());
        gpu_->invalidateAtlas();
    }
    gpuDirty_ = true;
    applyColors();
    cpu_.reset();
    glParamsStale_ = true;
    if (w_ > 0) layoutGrid();
    fullRepaint_ = contentDirty_ = effectsSourceStale_ = true;
}

void TerminalView::applyColors() {
    const bool fxPal = effectsOn_ && profile_.hasEffectsPalette;
    session_->setColors(profile_.fg, profile_.bg, fxPal ? profile_.effectsPalette : profile_.palette,
                        fxPal ? profile_.effectsMinFgGrey : profile_.minFgGrey);
    session_->setCursorColor(profile_.cursor);
    session_->setDefaultCursor(opts_.cursorShape == "underline" ? CursorShape::Underline
                                : opts_.cursorShape == "bar"    ? CursorShape::Bar
                                                                 : CursorShape::Block,
                               opts_.cursorBlink);
    applyFunOptions(opts_);
}

void TerminalView::setProfile(const std::string& id) {
    const Profile* p = findProfile(id);
    if (!p) return;
    const bool switched = profile_.id != id;
    // The window decides (after signalProfileSwitched) whether it resizes to the new preset;
    // either way the grid change comes from the preset, not from the user dragging an edge.
    if (switched) resizeHudSuppressed_ = true;
    profile_ = *p;
    opts_.profile = profile_.id;
    applyTubeOverrides(profile_, opts_.tube);
    zoomPx_ = 0;  // perf step 1: a new profile starts at its own size
    if (opts_.effects < 0) effectsOn_ = profile_.effects;
    if (opts_.scrollbar < 0) applyScrollbar();
    applyProfile();
    applyColors();
    chooseMode();
    if (w_ > 0) layoutGrid();  // the bezel (if any) takes room
    updateContent();
    requestFrame();
    updateAnimation();
    if (switched) startChannelStatic();
    signalStateChanged.emit();
    if (switched) signalProfileSwitched.emit();
}

void TerminalView::setEffects(bool on) {
    effectsOn_ = on;
    applyColors();
    chooseMode();
    if (w_ > 0) layoutGrid();  // the bezel (if any) takes room
    fullRepaint_ = contentDirty_ = effectsSourceStale_ = true;
    updateContent();
    requestFrame();
    updateAnimation();
    signalStateChanged.emit();
}

void TerminalView::setEffectsIntensity(int percent) {
    percent = std::clamp(percent, 0, 100);
    if (percent == opts_.effectsIntensity) return;
    opts_.effectsIntensity = percent;
    updateQuality();
    if (w_ > 0) layoutGrid();
    fullRepaint_ = contentDirty_ = effectsSourceStale_ = true;
    updateContent();
    requestFrame();
    updateAnimation();
    signalStateChanged.emit();
}

Gtk::Widget& TerminalView::drawWidget() {
    return mode_ == Mode::Gl && gl_ ? static_cast<Gtk::Widget&>(*gl_) : static_cast<Gtk::Widget&>(area_);
}

void TerminalView::glassRect(int& x, int& y, int& w, int& h) const {
    const int s = std::max(1, scale_);
    x = y = 0;
    w = lw_;
    h = lh_;
    if (frameActive() && w_ > 0 && h_ > 0) {
        const FrameGeometry g = frameGeometry(fx_, w_, h_);
        const int inset = static_cast<int>(std::lround(g.inset / s));
        x = y = inset;
        w = std::max(0, lw_ - 2 * inset);
        h = std::max(0, lh_ - 2 * inset);
    }
}

Rgb TerminalView::phosphorColor() const {
    if (effectsOn_ && profile_.fx.chromaColor < 0.5f) return profile_.fx.fontColor;
    return Rgb{profile_.fg.r / 255.0f, profile_.fg.g / 255.0f, profile_.fg.b / 255.0f};
}

void TerminalView::chooseMode() {
    Mode m = Mode::Plain;
    if (effectsOn_) {
        if (wantsGlArea()) m = Mode::Gl;
        else m = Mode::Cpu;
    }
    mode_ = m;
    updateQuality();
    if (m == Mode::Gl) ensureGlArea();
    if (m == Mode::Cpu && !cpu_) {
        cpu_.reset(new CpuEffects(fx_, opts_.threads));
        cpuOutValid_ = false;
        if (w_ > 0) cpu_->resize(w_, h_);
    }
    if (m != Mode::Cpu) cpu_.reset();  // frees ~45 MB of float buffers when not in use
    if (m != Mode::Gl) ensureSrcSurface();
    syncCpuOutput();
    const bool hadFocus = area_.has_focus() || (gl_ && gl_->has_focus());
    // LCOS#220 & #37: while a menu or a separate dialog (Profile Gallery / Preferences) is up,
    // neither drawing widget has_focus(), yet the toplevel still remembers one of them (or
    // nothing, if it was just hidden) as its focus widget. Move that focus widget to the
    // newly shown drawing widget unless another widget in this window (the Find entry) holds it.
    bool preserveTerminalFocus = false;
    if (!hadFocus) {
        if (auto* top = dynamic_cast<Gtk::Window*>(get_toplevel())) {
            Gtk::Widget* f = top->get_focus();
            const bool onDraw = !f || f == &area_ || (gl_ && f == static_cast<Gtk::Widget*>(gl_.get()));
            const bool onMenu = f && menu_.get_visible() &&
                                (f->is_ancestor(menu_) || dynamic_cast<Gtk::MenuItem*>(f) != nullptr);
            preserveTerminalFocus = onDraw || onMenu;
        }
    }
    const bool refocus = hadFocus || preserveTerminalFocus;
    mode_ = m;
    if (m == Mode::Gl && gl_) {
        gl_->show();
        area_.hide();
        if (refocus || !get_realized()) gl_->grab_focus();
    } else {
        area_.show();
        if (gl_) gl_->hide();
        if (refocus || !get_realized()) area_.grab_focus();
        if (!keepsGlArea()) releaseGlArea();
    }
    effectsSourceStale_ = true;
    signalBackend.emit(backendName());
}

void TerminalView::fallbackToCpu(const std::string& why) {
    if (glFailed_) return;
    glFailed_ = true;
    glError_ = why;
    std::fprintf(stderr, "lunduke-terminal: GL effects unavailable (%s); using the C++ fallback\n", why.c_str());
    Glib::signal_idle().connect_once([this] {
        chooseMode();
        requestFrame();
        updateAnimation();
    });
}

void TerminalView::onGlRealize() {
    if (!gl_) return;
    gl_->make_current();
    if (gl_->has_error()) {
        GError* err = gtk_gl_area_get_error(gl_->gobj());
        fallbackToCpu(std::string("GtkGLArea: ") + (err && err->message ? err->message : "context creation failed"));
        return;
    }
    const auto* r = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    glRenderer_ = r ? r : "?";
    glParamsStale_ = true;
    updateQuality();
    // Compile/load CRT programs now (disk shader cache) so the first content frame
    // does not pay the cold-compile hitch after the shell prompt arrives.
    if (!glPipe_) {
        glPipe_.reset(new GlPipeline(fx_));
        glParamsStale_ = false;
        if (!glPipe_->ok()) {
            fallbackToCpu(glPipe_->error());
            glPipe_->release();
            glPipe_.reset();
        }
    }
    if (glPipe_ && glPipe_->ok() && !gpu_) {
        gpu_.reset(new GpuGridRenderer);
        if (!gpu_->init()) {
            gpu_->release();
            gpu_.reset();
        } else if (painter_) {
            gpu_->setPainter(painter_.get());
        }
    }
    signalBackend.emit(backendName());
    updateAnimation();
}

void TerminalView::onGlUnrealize() {
    if (!gl_) return;
    gl_->make_current();
    if (!gl_->has_error() && gdk_gl_context_get_current()) {
        if (gpu_) gpu_->release();
        if (glPipe_) glPipe_->release();
    }
    gpu_.reset();
    glPipe_.reset();
}

bool TerminalView::onGlRender(const Glib::RefPtr<Gdk::GLContext>&) {
    if (glFailed_ || mode_ != Mode::Gl) return true;
    // GtkGLArea's framebuffer: read it before updateSource() binds the pipeline's own FBOs
    // (M1 read it afterwards, so a content frame landed in an internal FBO and only the next
    // effects tick showed it; with nothing animating, the window stayed black).
    GLint fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (glPipe_ && glParamsStale_) {
        // M5 item 1c: a quality switch (a governor probe and its re-demotion, a profile or scale
        // change) only changes uniforms and sized objects; keep the compiled programs.
        glPipe_->setParams(fx_);
        glParamsStale_ = false;
        effectsSourceStale_ = true;
    }
    if (!glPipe_) {
        glPipe_.reset(new GlPipeline(fx_));
        glParamsStale_ = false;
        effectsSourceStale_ = true;
        if (!glPipe_->ok()) {
            fallbackToCpu(glPipe_->error());
            glPipe_->release();
            glPipe_.reset();
            return true;
        }
    }
    if (!gpu_) {
        gpu_.reset(new GpuGridRenderer);
        if (!gpu_->init()) {
            std::fprintf(stderr, "lunduke-terminal: GPU glyph atlas unavailable (%s); painting on the CPU\n",
                         gpu_->error().c_str());
            gpu_->release();
            gpu_.reset();
        }
    }
    if (gpu_ && painter_) gpu_->setPainter(painter_.get());
    const double t = nowMs();
    // GtkGLArea binds its framebuffer and sets the viewport to the live allocation
    // before this handler. Using that viewport fills a grow even if w_/h_ still
    // hold the pre-resize size (container allocate can queue a render first).
    GLint vp[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, vp);
    int viewW = vp[2] > 0 ? vp[2] : w_;
    int viewH = vp[3] > 0 ? vp[3] : h_;
    if (gl_) {
        const int s = std::max(1, scale_);
        viewW = std::max(viewW, gl_->get_allocated_width() * s);
        viewH = std::max(viewH, gl_->get_allocated_height() * s);
    }
    if (glPipe_->width() != w_ || glPipe_->height() != h_) {
        glPipe_->resize(w_, h_);
        if (gpu_) gpu_->resize(w_, h_);
        effectsSourceStale_ = true;
        gpuDirty_ = true;
        gpuPaintFull_ = true;
    }
    const bool content = effectsSourceStale_ || gpuDirty_ || srcDirtyY1_ > srcDirtyY0_;
    if (content) {
        const auto e0 = std::chrono::steady_clock::now();
        const double u0 = frameCpu0_ >= 0 ? processCpuMs() : 0;
        if (gpu_ && gpu_->ok()) {
            gpu_->resize(w_, h_);
            const bool inverse = session_->reverseVideo() != bellFlash_;
            const Color8 clearColor = inverse ? session_->foregroundColor() : session_->backgroundColor();
            const Color8 cursor = inverse ? session_->backgroundColor() : session_->cursorColor();
            if (pendingGpuScroll_ != 0 && !gpuPaintFull_) {
                const int gridH = (session_ ? session_->rows() : 0) * painter_->cellHeight();
                gpu_->scrollScene(pendingGpuScroll_, marginY_, painter_->cellHeight(), clearColor, gridH);
                pendingGpuScroll_ = 0;
            } else {
                pendingGpuScroll_ = 0;
            }
            gpu_->paint(cur_, marginX_, marginY_, cursor, clearColor, textBlinkOff_,
                        gpuPaintFull_ ? nullptr : &paintRows_);
            const int y0 = (effectsSourceStale_ || gpuPaintFull_) ? 0 : srcDirtyY0_;
            const int y1 = (effectsSourceStale_ || gpuPaintFull_) ? h_ : srcDirtyY1_;
            glPipe_->updateSourceFromTexture(gpu_->sceneTexture(), static_cast<float>(t), y0, y1);
        } else {
            ensureSrcSurface();
            if (src_) {
                cairo_surface_flush(src_);
                const int y0 = effectsSourceStale_ ? 0 : srcDirtyY0_, y1 = effectsSourceStale_ ? h_ : srcDirtyY1_;
                glPipe_->updateSource(cairo_image_surface_get_data(src_), cairo_image_surface_get_stride(src_),
                                      PixelOrder::BGRA, static_cast<float>(t), y0, y1);
            }
        }
        if (opts_.stats) glFinish();
        if (frameCpu0_ >= 0) uploadCpuMs_ += processCpuMs() - u0;
        recordStat(stats_.effectsSourceMs, 
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - e0).count());
        effectsSourceStale_ = false;
        gpuDirty_ = false;
        gpuPaintFull_ = false;
        srcDirtyY0_ = srcDirtyY1_ = 0;
    }
    const auto r0 = std::chrono::steady_clock::now();
    glPipe_->renderToViewport(static_cast<float>(t), static_cast<unsigned>(fbo), true, viewW, viewH);
    if (opts_.stats) glFinish();
    if (!content) {
        ++stats_.ticks;
        recordStat(stats_.tickMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count());
    }
    lastFrameMs_ = t;
    return true;
}

bool TerminalView::onDraw(const Cairo::RefPtr<Cairo::Context>& cr) {
    if (!src_) return true;
    if (mode_ == Mode::Cpu && cpu_) {
        const double t = nowMs();
        const bool content = effectsSourceStale_ || srcDirtyY1_ > srcDirtyY0_;
        if (content) {
            const auto e0 = std::chrono::steady_clock::now();
            cairo_surface_flush(src_);
            const int y0 = effectsSourceStale_ ? 0 : srcDirtyY0_, y1 = effectsSourceStale_ ? h_ : srcDirtyY1_;
            const double u0 = frameCpu0_ >= 0 ? processCpuMs() : 0;
            cpu_->updateSource(cairo_image_surface_get_data(src_), cairo_image_surface_get_stride(src_),
                               PixelOrder::BGRA, static_cast<float>(t), y0, y1);
            if (frameCpu0_ >= 0) uploadCpuMs_ += processCpuMs() - u0;
            recordStat(stats_.effectsSourceMs, 
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - e0).count());
            effectsSourceStale_ = false;
            srcDirtyY0_ = srcDirtyY1_ = 0;
        }
        const auto r0 = std::chrono::steady_clock::now();
        // Nothing animates (static quality, or a profile without time-based effects): the
        // output is a pure function of the source, so an expose just repaints the last one.
        const bool timeless = !fx_.animated() && fx_.burnIn <= 0;
        const bool rerender = content || !cpuOutValid_ || !timeless;
        if (rerender) {
            cairo_surface_flush(out_);
            cpu_->renderTo(static_cast<float>(t), cairo_image_surface_get_data(out_),
                           cairo_image_surface_get_stride(out_), PixelOrder::BGRA);
            cairo_surface_mark_dirty(out_);
            cpuOutValid_ = true;
        }
        if (!content && rerender) {
            ++stats_.ticks;
            recordStat(stats_.tickMs, 
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count());
        }
        lastFrameMs_ = t;
        gpuDirty_ = false;  // CPU path never consumes the GL atlas flag
    }
    // The surfaces are in device pixels; GTK's context is in logical ones (device scale).
    cairo_t* c = cr->cobj();
    cairo_save(c);
    if (scale_ > 1) cairo_scale(c, 1.0 / scale_, 1.0 / scale_);
    cairo_surface_t* blit = mode_ == Mode::Cpu && cpu_ ? out_ : src_;
    // Mid-resize: keep glyphs at 1:1 (stretching blurs them) and fill any newly exposed
    // margin with the profile background until the debounce reallocates.
    if (resizePending_ && session_) {
        const Color8 bg = session_->backgroundColor();
        cairo_set_source_rgb(c, bg.r / 255.0, bg.g / 255.0, bg.b / 255.0);
        cairo_paint(c);
    }
    cairo_set_source_surface(c, blit, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(c), CAIRO_FILTER_NEAREST);
    cairo_paint(c);
    cairo_restore(c);
    // Once a GtkGLArea has been realized in this toplevel, GDK composites every later frame
    // through GL, reading the cairo paint surface back with GLX_EXT_texture_from_pixmap
    // without flushing it first. cairo-xlib may still hold this blit (an image-surface
    // upload) unsubmitted, so the frame shows only the theme background (M6 item 2:
    // Plain profile / Ctrl+Shift+E blank after GL). Flush it to the X server here.
    cairo_surface_flush(cairo_get_target(c));
    return true;
}

void TerminalView::layoutGrid() {
    // A bezel takes its width on every side; the profile's margins are then inside the glass.
    const int inset = frameActive()
                          ? static_cast<int>(std::ceil(frameGeometry(fx_, w_, h_).inset / std::max(1, scale_)))
                          : 0;
    const GridLayout g = computeGridLayout(w_, h_, scale_, painter_->cellWidth(), painter_->cellHeight(),
                                           profile_.marginMinPx, profile_.marginFrac, inset);
    marginX_ = g.marginX;
    marginY_ = g.marginY;
    const int rows = g.rows, cols = g.cols;
    if (rows != session_->rows() || cols != session_->cols()) {
        session_->resize(rows, cols);
        sel_.clear();  // reflow moves text around
        scrollOffset_ = std::min(scrollOffset_, static_cast<int>(session_->scrollbackSize()));
        if (!searchQuery_.empty()) refreshSearch();  // reflow moved the matches too
        invalidateHoverScan();
        if (hadGridLayout_ && !resizeHudSuppressed_) signalGridResized.emit(cols, rows);
    }
    hadGridLayout_ = true;
}

void TerminalView::allocateSurfaces() {
    if (src_) cairo_surface_destroy(src_);
    if (out_) cairo_surface_destroy(out_);
    out_ = nullptr;
    src_ = nullptr;
    cpuOutValid_ = false;
    ++surfaceAllocs_;
    // GL + GPU atlas paints into the scene texture; the Cairo source is only for
    // plain/CPU and for a Cairo-to-GL fallback.
    if (mode_ != Mode::Gl) ensureSrcSurface();
    syncCpuOutput();
}

void TerminalView::ensureSrcSurface() {
    if (src_ || w_ <= 0 || h_ <= 0) return;
    src_ = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w_, h_);
}

bool TerminalView::shiftCairoSurface(int rows) {
    if (!src_ || !painter_ || rows == 0) return false;
    cairo_surface_flush(src_);
    const int cellH = painter_->cellHeight();
    const int dy = rows * cellH;
    const int stride = cairo_image_surface_get_stride(src_);
    uint8_t* data = cairo_image_surface_get_data(src_);
    const int y0 = std::max(0, marginY_);
    const int y1 = std::min(h_, marginY_ + (session_ ? session_->rows() : 0) * cellH);
    if (y1 <= y0 || std::abs(dy) >= (y1 - y0)) return false;
    if (dy > 0) {
        const int bytes = (y1 - y0 - dy) * stride;
        if (bytes > 0) std::memmove(data + static_cast<size_t>(y0) * stride, data + static_cast<size_t>(y0 + dy) * stride,
                                    static_cast<size_t>(bytes));
    } else {
        const int up = -dy;
        const int bytes = (y1 - y0 - up) * stride;
        if (bytes > 0) std::memmove(data + static_cast<size_t>(y0 + up) * stride, data + static_cast<size_t>(y0) * stride,
                                    static_cast<size_t>(bytes));
    }
    cairo_surface_mark_dirty(src_);
    return true;
}

// The GL path paints src_ and uploads it. out_ is only the target of CpuEffects::renderTo, so it
// is created when the C++ renderer is chosen and dropped on a resize (or a mode change) that
// stays on GL or plain.
void TerminalView::syncCpuOutput() {
    if (mode_ == Mode::Cpu && w_ > 0 && h_ > 0) {
        if (!out_) {
            out_ = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w_, h_);
            cpuOutValid_ = false;
        }
        return;
    }
    if (out_) {
        cairo_surface_destroy(out_);
        out_ = nullptr;
        cpuOutValid_ = false;
    }
}

void TerminalView::on_size_allocate(Gtk::Allocation& a) {
    Gtk::Box::on_size_allocate(a);
    relayout(std::max(1, a.get_width()), std::max(1, a.get_height()));
}

// HiDPI: notify::scale-factor (moved to a monitor with another scale, GDK_SCALE) comes without
// a new allocation, because the logical size stays the same.
void TerminalView::onScaleChanged() {
    if (lw_ > 0) relayout(lw_, lh_);
}

void TerminalView::relayout(int lw, int lh) {
    const int scale = std::max(1, get_scale_factor());
    const bool rescale = scale != scale_;
    if (rescale) {
        scale_ = scale;
        w_ = h_ = 0;  // no layout at the old device size with the new cell size
        applyScale();
    }
    lw_ = lw;
    lh_ = lh;
    // Everything below works in device pixels: the logical allocation times the GTK scale.
    const int w = lw * scale_, h = lh * scale_;
    if (w == w_ && h == h_ && !rescale) return;
    // Live drag-resize: keep the current surfaces until the size settles. A maximize or
    // other large jump snaps immediately so GL does not leave a stale corner frame.
    if (!rescale && w_ > 0 && h_ > 0) {
        pendingLw_ = lw;
        pendingLh_ = lh;
        const int dw = std::abs(w - w_), dh = std::abs(h - h_);
        const bool jump = dw >= 64 || dh >= 64 || w * 2 >= w_ * 3 || h * 2 >= h_ * 3 ||
                          w_ * 2 >= w * 3 || h_ * 2 >= h * 3;
        if (!jump) {
            if (!resizePending_) {
                resizePending_ = true;
                resizeTimer_.disconnect();
                resizeTimer_ = Glib::signal_timeout().connect(
                    [this] {
                        applyPendingResize();
                        return false;
                    },
                    32);
            }
            if (mode_ == Mode::Gl && gl_) {
                gl_->queue_render();
                gl_->queue_draw();
            } else area_.queue_draw();
            return;
        }
        resizePending_ = false;
        resizeTimer_.disconnect();
    }
    w_ = w;
    h_ = h;
    allocateSurfaces();
    if (cpu_) cpu_->resize(w_, h_);
    layoutGrid();
    fullRepaint_ = contentDirty_ = effectsSourceStale_ = gpuDirty_ = true;
    updateContent();
    if (mode_ == Mode::Gl && gl_) {
        gl_->queue_render();
        gl_->queue_draw();
    } else {
        area_.queue_draw();
    }
}

void TerminalView::applyPendingResize() {
    resizePending_ = false;
    resizeTimer_.disconnect();
    if (pendingLw_ <= 0 || pendingLh_ <= 0) return;
    const int w = pendingLw_ * scale_, h = pendingLh_ * scale_;
    if (w == w_ && h == h_) return;
    w_ = w;
    h_ = h;
    allocateSurfaces();
    if (cpu_) cpu_->resize(w_, h_);
    layoutGrid();
    fullRepaint_ = contentDirty_ = effectsSourceStale_ = gpuDirty_ = true;
    updateContent();
    if (mode_ == Mode::Gl && gl_) {
        gl_->queue_render();
        gl_->queue_draw();
    } else area_.queue_draw();
}

void TerminalView::applyScale() {
    // New glyph rasterisation and pixel-sized effect parameters; the caller resizes.
    applyProfile();  // drops the C++ effects; chooseMode() makes new ones with the scaled parameters
    chooseMode();
}

void TerminalView::copyGridRow(Grid& dst, const Grid& src, int r) {
    if (r < 0 || r >= src.rows || r >= dst.rows || dst.cols != src.cols) return;
    for (int c = 0; c < src.cols; ++c) dst.at(r, c) = src.at(r, c);
}

void TerminalView::markPaintRow(int r) {
    if (r < 0) return;
    if (static_cast<int>(paintRows_.size()) <= r) paintRows_.resize(static_cast<size_t>(r) + 1, 0);
    paintRows_[static_cast<size_t>(r)] = 1;
}

void TerminalView::applyRowOverlays(int r, const Grid& src, long top, bool inverse) {
    (void)inverse;
    copyGridRow(cur_, src, r);
    if (hoverRow_ == r && hoverRow_ >= 0) {
        for (int c = std::max(0, hoverCol0_); c <= std::min(cur_.cols - 1, hoverCol1_); ++c) {
            Cell& cell = cur_.at(r, c);
            if (cell.underline() == Underline::None) cell.setUnderline(Underline::Single);
        }
    }
    if (sel_.active()) {
        for (int c = 0; c < cur_.cols; ++c)
            if (sel_.contains(top + r, c)) {
                Cell& cell = cur_.at(r, c);
                cell.setSelected(true);
                std::swap(cell.fg, cell.bg);
            }
    }
    if (!matches_.empty()) {
        const long line = top + r;
        auto it = std::lower_bound(matches_.begin(), matches_.end(), line,
                                   [](const SearchMatch& m, long l) { return m.end.line < l; });
        for (; it != matches_.end() && it->start.line <= line; ++it) {
            if (it->end.line < line) continue;
            const bool current = (it - matches_.begin()) == matchIndex_;
            const Color8 bg = current ? Color8{0xf5, 0x79, 0x00} : Color8{0xc4, 0xa0, 0x00};
            const int c0 = line == it->start.line ? it->start.col : 0;
            const int c1 = line == it->end.line ? it->end.col : cur_.cols - 1;
            for (int c = std::max(0, c0); c <= std::min(cur_.cols - 1, c1); ++c) {
                Cell& cell = cur_.at(r, c);
                cell.bg = bg;
                cell.fg = Color8{0, 0, 0};
            }
        }
    }
    if (bellFlash_)
        for (int c = 0; c < cur_.cols; ++c) std::swap(cur_.at(r, c).fg, cur_.at(r, c).bg);
    if (profile_.id == "teletype" && (r % 2) == 0) {
        for (int c = 0; c < cur_.cols; ++c) {
            Cell& cell = cur_.at(r, c);
            if (cell.bg.r > 200 && cell.bg.g > 180) {
                cell.bg.r = static_cast<uint8_t>(cell.bg.r * 0.82f + 0x8a * 0.18f);
                cell.bg.g = static_cast<uint8_t>(cell.bg.g * 0.82f + 0xc4 * 0.18f);
                cell.bg.b = static_cast<uint8_t>(cell.bg.b * 0.82f + 0x6a * 0.18f);
            }
        }
    }
}

bool TerminalView::updateContent() {
    if (mode_ != Mode::Gl) ensureSrcSurface();
    if ((mode_ != Mode::Gl && !src_) || (!contentDirty_ && !fullRepaint_)) return false;
    const auto t0 = std::chrono::steady_clock::now();
    // GPU paint is deferred to onGlRender. Hold any unconsumed dirty mask / scroll so a
    // later updateContent cannot drop rows that are still waiting for that paint.
    const bool gpuHold = mode_ == Mode::Gl && gpuDirty_;
    std::vector<char> heldPaintRows;
    bool heldGpuFull = false;
    int heldGpuScroll = 0;
    if (gpuHold) {
        heldPaintRows = paintRows_;
        heldGpuFull = gpuPaintFull_;
        heldGpuScroll = pendingGpuScroll_;
    }
    const Grid& src = session_->filledGrid(scrollOffset_);
    if (session_->takeColorsChanged()) fullRepaint_ = true;
    const bool sizeChanged = raw_.rows != src.rows || raw_.cols != src.cols || cur_.rows != src.rows || cur_.cols != src.cols;
    const int shiftRows = (!fullRepaint_ && !sizeChanged) ? viewportShiftRows(raw_, src) : 0;
    std::vector<char> termDirty;
    if (sizeChanged) {
        raw_ = src;
        cur_.resize(src.rows, src.cols);
        fullRepaint_ = true;
        termDirty.assign(static_cast<size_t>(src.rows), 1);
    } else {
        termDirty = changedRows(raw_, src);
        for (int r = 0; r < src.rows; ++r)
            if (termDirty[static_cast<size_t>(r)]) copyGridRow(raw_, src, r);
        raw_.cursorRow = src.cursorRow;
        raw_.cursorCol = src.cursorCol;
        raw_.cursorVisible = src.cursorVisible;
        raw_.cursorShape = src.cursorShape;
        raw_.cursorHollow = src.cursorHollow;
    }
    const bool inverse = session_->reverseVideo() != bellFlash_;
    if (inverse != inverseShown_) {
        inverseShown_ = inverse;
        fullRepaint_ = true;
    }
    if (profile_.id == "teletype") fullRepaint_ = true;
    const bool overlayChanged = hoverRow_ != paintedHoverRow_ || hoverCol0_ != paintedHoverCol0_ ||
                                hoverCol1_ != paintedHoverCol1_ || sel_.active() != paintedSelActive_ ||
                                (sel_.active() && (!(sel_.start() == paintedSelStart_) || !(sel_.end() == paintedSelEnd_))) ||
                                matches_.size() != paintedMatchCount_ || matchIndex_ != paintedMatchIndex_ ||
                                bellFlash_ != paintedBell_ || inverse != paintedInverse_ || blinkPhaseDirty_ ||
                                textBlinkOff_ != paintedBlinkOff_;
    paintRows_.assign(static_cast<size_t>(src.rows), 0);
    bool full = fullRepaint_ || sizeChanged;
    if (!full) {
        for (int r = 0; r < src.rows; ++r)
            if (termDirty[static_cast<size_t>(r)]) markPaintRow(r);
        const bool wantVisible = raw_.cursorVisible && !blinkOff_ && !holding_;
        const bool wantHollow = !active_;
        if (wantVisible != cur_.cursorVisible || raw_.cursorRow != cur_.cursorRow || raw_.cursorCol != cur_.cursorCol ||
            wantHollow != cur_.cursorHollow) {
            markPaintRow(cur_.cursorRow);
            markPaintRow(raw_.cursorRow);
        }
        if (overlayChanged) {
            markPaintRow(paintedHoverRow_);
            markPaintRow(hoverRow_);
            const long top = session_->topLine() - scrollOffset_;
            auto markSel = [&](SelPos a, SelPos b, bool on) {
                if (!on) return;
                if (b < a) std::swap(a, b);
                for (long l = std::max(top, a.line); l <= std::min(top + src.rows - 1, b.line); ++l)
                    markPaintRow(static_cast<int>(l - top));
            };
            markSel(paintedSelStart_, paintedSelEnd_, paintedSelActive_);
            markSel(sel_.start(), sel_.end(), sel_.active());
            if (matches_.size() != paintedMatchCount_ || matchIndex_ != paintedMatchIndex_) {
                // Clearing a search drops matches_, so the previously highlighted rows must
                // still be recomposed from the un-overlaid cache.
                for (int r = 0; r < src.rows; ++r) markPaintRow(r);
            }
            if (blinkPhaseDirty_ || textBlinkOff_ != paintedBlinkOff_ || bellFlash_ != paintedBell_) {
                for (int r = 0; r < src.rows; ++r)
                    for (int c = 0; c < src.cols; ++c)
                        if (raw_.at(r, c).blink() || bellFlash_ != paintedBell_) {
                            markPaintRow(r);
                            break;
                        }
            }
        }
        int dirtyN = 0;
        for (char d : paintRows_) dirtyN += d ? 1 : 0;
        dirtyN = 0;
        for (char d : paintRows_) dirtyN += d ? 1 : 0;
        if (dirtyN == 0 && !overlayChanged && wantVisible == cur_.cursorVisible && raw_.cursorRow == cur_.cursorRow &&
            raw_.cursorCol == cur_.cursorCol && wantHollow == cur_.cursorHollow) {
            contentDirty_ = false;
            blinkPhaseDirty_ = false;
            if (gpuHold) {
                paintRows_ = std::move(heldPaintRows);
                gpuPaintFull_ = heldGpuFull;
                pendingGpuScroll_ = heldGpuScroll;
            }
            return false;
        }
        if (dirtyN >= src.rows && shiftRows == 0) full = true;
    }
    if (full) paintRows_.assign(static_cast<size_t>(src.rows), 1);

    bool scrolled = false;
    if (!full && shiftRows != 0 && std::abs(shiftRows) < src.rows && painter_) {
        scrolled = true;
        if (mode_ != Mode::Gl || !(gpu_ && gpu_->ok())) shiftCairoSurface(shiftRows);
        else pendingGpuScroll_ = shiftRows;
        paintRows_.assign(static_cast<size_t>(src.rows), 0);
        if (shiftRows > 0) {
            for (int r = src.rows - shiftRows; r < src.rows; ++r) markPaintRow(r);
        } else {
            for (int r = 0; r < -shiftRows; ++r) markPaintRow(r);
        }
        markPaintRow(cur_.cursorRow);
        markPaintRow(src.cursorRow);
        if (cur_.cursorRow - shiftRows >= 0) markPaintRow(cur_.cursorRow - shiftRows);
        if (sel_.active() || hoverRow_ >= 0 || !matches_.empty() || visibleBlink_ || textBlinkOff_) {
            for (int r = 0; r < src.rows; ++r) markPaintRow(r);
            scrolled = false;
            pendingGpuScroll_ = 0;
            full = true;
            paintRows_.assign(static_cast<size_t>(src.rows), 1);
        }
    }

    const long top = session_->topLine() - scrollOffset_;
    for (int r = 0; r < src.rows; ++r)
        if (full || paintRows_[static_cast<size_t>(r)]) applyRowOverlays(r, raw_, top, inverse);

    const Color8 clearColor = inverse ? session_->foregroundColor() : session_->backgroundColor();
    const int shape = session_->cursorShape();
    if (shape == static_cast<int>(CursorShape::Underline)) cur_.cursorShape = Grid::CursorShape::Underline;
    else if (shape == static_cast<int>(CursorShape::Bar)) cur_.cursorShape = Grid::CursorShape::Bar;
    else if (shape == static_cast<int>(CursorShape::Block)) cur_.cursorShape = Grid::CursorShape::Block;
    else
        cur_.cursorShape = opts_.cursorShape == "underline" ? Grid::CursorShape::Underline
                           : opts_.cursorShape == "bar"     ? Grid::CursorShape::Bar
                                                            : Grid::CursorShape::Block;
    cur_.cursorHollow = !active_;
    cur_.cursorRow = raw_.cursorRow;
    cur_.cursorCol = raw_.cursorCol;
    cur_.cursorVisible = raw_.cursorVisible;
    if (blinkOff_ || holding_) cur_.cursorVisible = false;
    visibleBlink_ = false;
    for (int r = 0; r < cur_.rows && !visibleBlink_; ++r)
        for (int c = 0; c < cur_.cols; ++c)
            if (raw_.at(r, c).blink() && raw_.at(r, c).width != 0) {
                visibleBlink_ = true;
                break;
            }
    updateTextBlink();
    int r0 = -1, r1 = -1, n = 0;
    for (int r = 0; r < cur_.rows; ++r)
        if (full || paintRows_[static_cast<size_t>(r)]) {
            if (r0 < 0) r0 = r;
            r1 = r;
            ++n;
        }
    contentDirty_ = false;
    blinkPhaseDirty_ = false;
    paintedBlinkOff_ = textBlinkOff_;
    paintedHoverRow_ = hoverRow_;
    paintedHoverCol0_ = hoverCol0_;
    paintedHoverCol1_ = hoverCol1_;
    paintedSelActive_ = sel_.active();
    paintedSelStart_ = sel_.start();
    paintedSelEnd_ = sel_.end();
    paintedMatchCount_ = matches_.size();
    paintedMatchIndex_ = matchIndex_;
    paintedBell_ = bellFlash_;
    paintedInverse_ = inverse;
    if (n == 0 && !full) return false;
    const Color8 cursor = inverse ? session_->backgroundColor() : session_->cursorColor();
    if (mode_ != Mode::Gl || !(gpu_ && gpu_->ok())) {
        ensureSrcSurface();
        cairo_t* c = cairo_create(src_);
        if (full) {
            cairo_set_source_rgb(c, clearColor.r / 255.0, clearColor.g / 255.0, clearColor.b / 255.0);
            cairo_paint(c);
        }
        painter_->paintRows(c, cur_, marginX_, marginY_, cursor, clearColor, full ? nullptr : &paintRows_, w_,
                            textBlinkOff_);
        cairo_destroy(c);
    }
    fun_.noteCursor(cur_.cursorRow, cur_.cursorCol, nowMs());
    if (fun_.animating()) {
        ensureFrameClock();
        signalFunChanged.emit();
    }
    if (gpuHold) {
        const bool sizeMismatch = heldPaintRows.size() != paintRows_.size();
        if (heldGpuFull || full || heldGpuScroll != 0 || pendingGpuScroll_ != 0 || sizeMismatch) {
            // Scroll plus a later dirty cannot be composed against an unshifted scene.
            full = true;
            scrolled = false;
            pendingGpuScroll_ = 0;
            paintRows_.assign(static_cast<size_t>(src.rows), 1);
        } else {
            for (size_t i = 0; i < paintRows_.size(); ++i)
                if (heldPaintRows[i]) paintRows_[i] = 1;
            r0 = -1;
            r1 = -1;
            n = 0;
            for (int r = 0; r < cur_.rows; ++r)
                if (paintRows_[static_cast<size_t>(r)]) {
                    if (r0 < 0) r0 = r;
                    r1 = r;
                    ++n;
                }
        }
    }
    gpuDirty_ = true;
    gpuPaintFull_ = full;
    fullRepaint_ = false;
    int y0 = 0, y1 = h_;
    if (!full && !scrolled) {
        y0 = std::max(0, marginY_ + r0 * painter_->cellHeight());
        y1 = std::min(h_, marginY_ + (r1 + 1) * painter_->cellHeight());
    }
    if (srcDirtyY1_ > srcDirtyY0_) {
        srcDirtyY0_ = std::min(srcDirtyY0_, y0);
        srcDirtyY1_ = std::max(srcDirtyY1_, y1);
        if (!full && !gpuPaintFull_) {
            // Union the GPU dirty-row mask with any rows still waiting for the CRT pass.
            // paintRows_ already holds this frame; a previous unpainted mask is covered by y0/y1.
        }
    } else {
        srcDirtyY0_ = y0;
        srcDirtyY1_ = y1;
    }
    ++stats_.contentFrames;
    stats_.rowsPainted += n;
    if (full) ++stats_.fullRepaints;
    recordStat(stats_.paintMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    lastContentMs_ = nowMs();
    if (mode_ == Mode::Plain) {
        const int ly0 = y0 / scale_, ly1 = (y1 + scale_ - 1) / scale_;  // logical
        area_.queue_draw_area(0, ly0, lw_, ly1 - ly0);
        srcDirtyY0_ = srcDirtyY1_ = 0;  // the plain view reads src_ directly
        gpuDirty_ = false;
        effectsSourceStale_ = false;
    }
    return true;
}

void TerminalView::onSyncHold(bool held) {
    syncTimer_.disconnect();
    if (!held) {
        syncHold_ = false;
        contentDirty_ = true;
        requestFrame();
        return;
    }
    syncHold_ = true;
    // A program that forgets to end the synchronized update must not freeze
    // the screen. One second is long enough for a normal redraw (neovim, tmux).
    syncTimer_ = Glib::signal_timeout().connect(
        [this] {
            syncHold_ = false;
            contentDirty_ = true;
            requestFrame();
            return false;
        },
        1000);
}

void TerminalView::ensureFrameClock() {
    if (frameTickId_ != 0) return;
    if (!get_realized()) return;
    frameTickId_ = add_tick_callback(sigc::mem_fun(*this, &TerminalView::onFrameClock));
}

void TerminalView::stopFrameClock() {
    if (frameTickId_ == 0) return;
    remove_tick_callback(frameTickId_);
    frameTickId_ = 0;
}

void TerminalView::requestFrame(bool interactive) {
    if (interactive) interactiveEcho_ = true;
    if (syncHold_) return;  // one present when the synchronized update ends
    // Review item 7: a hidden tab (or minimised window) only parses; contentDirty_ stays set and
    // setWindowVisible(true) paints the changed rows once.
    if (!visible_) {
        if (contentDirty_) ++stats_.framesHidden;
        return;
    }
    if (interactive) {
        // Keystroke echo: paint now instead of waiting for the 30 fps CRT cap or the next
        // frame-clock tick. Ambient animation and bulk floods still follow the clock.
        ++stats_.interactiveFrames;
        interactiveEcho_ = false;
        onFrameTimer();
        if (animationWanted() || funTickWanted()) ensureFrameClock();
        return;
    }
    ensureFrameClock();
    // Not realized yet: paint as soon as the first allocation lands.
    if (frameTickId_ == 0) onFrameTimer();
}

bool TerminalView::onFrameClock(const Glib::RefPtr<Gdk::FrameClock>&) {
    if (syncHold_) return contentDirty_ || animationWanted() || funTickWanted();
    if (!visible_) {
        frameTickId_ = 0;
        return false;
    }
    bool painted = false;
    const bool needPresent = contentDirty_ || fullRepaint_ || interactiveEcho_ || effectsSourceStale_ || gpuDirty_;
    if (needPresent) {
        int fps = std::max(1, mode_ == Mode::Plain ? opts_.maxFps : std::min(opts_.maxFps, 30));
        if (mode_ != Mode::Plain && nowMs() - lastSliceCutMs_ < 100.0) fps = std::min(fps, kFloodFps);
        const bool echo = interactiveEcho_ || nowMs() < interactiveUntilMs_;
        const double minGap = echo ? 0.0 : 1000.0 / fps;
        if (echo || nowMs() - lastFrameMs_ >= minGap) {
            if (echo) ++stats_.interactiveFrames;
            interactiveEcho_ = false;
            onFrameTimer();
            painted = true;
        }
    }
    if (animationWanted()) {
        animTickOn_ = true;
        if (nowMs() - lastAnimTickMs_ >= tickIntervalMs_) {
            lastAnimTickMs_ = nowMs();
            onTick();
        }
    } else {
        animTickOn_ = false;
    }
    if (funTickWanted()) {
        fun_.tick(nowMs());
        signalFunChanged.emit();
    }
    const bool waitingContent =
        (contentDirty_ || fullRepaint_ || effectsSourceStale_ || gpuDirty_) && visible_;
    if (!waitingContent && !animationWanted() && !funTickWanted() && !interactiveEcho_) {
        frameTickId_ = 0;
        return false;  // idle: stop ticking so CPU stays at zero
    }
    (void)painted;
    return true;
}

void TerminalView::onFrameTimer() {
    if (syncHold_) return;  // the timer was queued before the hold; present on release
    if (!visible_) return;  // hidden since the request: paint on show (contentDirty_ stays set)
    if (mode_ == Mode::Plain) lastFrameMs_ = nowMs();
    const bool changed = updateContent();
    if (mode_ == Mode::Cpu && (changed || effectsSourceStale_)) area_.queue_draw();
    if (mode_ == Mode::Gl && gl_ && (changed || effectsSourceStale_ || gpuDirty_)) gl_->queue_render();
    if (changed) updateAnimation();  // burn-in needs ticks until the ghost has faded
}

bool TerminalView::animationWanted() const {
    if (!effectsOn_ || mode_ == Mode::Plain || !visible_) return false;
    if (fx_.animated() && (active_ || !opts_.pauseWhenUnfocused)) return true;
    const float fade = fx_.burnInFadeMs();
    return fade > 0 && nowMs() < lastContentMs_ + fade + 100.0;
}

bool TerminalView::funTickWanted() const { return visible_ && fun_.animating(); }

double TerminalView::baseTickIntervalMs() const {
    const double base = 1000.0 / std::max(1, opts_.effectsFps);
    return quality_ == EffectsQuality::Reduced ? 2.0 * base : base;  // reduced: half-rate animation
}


void TerminalView::updateAnimation() {
    const bool want = animationWanted();
    if (want && !animTickOn_) {
        gov_.restart(nowMs());
        animTickOn_ = true;
        ensureFrameClock();
    } else if (!want) {
        animTickOn_ = false;
    }
}

void TerminalView::updateQuality() {
    // GL: known once the GtkGLArea is realized; until then only the environment tells.
    software_ = mode_ == Mode::Cpu || softwareRenderingForced() ||
                (mode_ == Mode::Gl && isSoftwareRendererName(glRenderer_));
    const EffectsQuality q =
        qualityDemoted_ ? EffectsQuality::Static : resolveEffectsQuality(opts_.effectsQuality, software_);
    const EffectParams fx =
        scaleEffectParams(applyEffectsQuality(applyEffectsIntensity(profile_.fx, opts_.effectsIntensity), q), scale_);
    const bool changed = q != quality_ || !sameEffectParams(fx, fx_);
    quality_ = q;
    fx_ = fx;
    tickIntervalMs_ = baseTickIntervalMs();
    GovernorConfig gc = gov_.config();
    gc.budget = opts_.cpuBudget;
    gc.baseIntervalMs = tickIntervalMs_;
    gov_.configure(gc);
    gov_.restart(nowMs());
    if (!changed) return;
    if (cpu_) {
        cpu_.reset(new CpuEffects(fx_, opts_.threads));
        if (w_ > 0) cpu_->resize(w_, h_);
        cpuOutValid_ = false;
    }
    glParamsStale_ = true;
    effectsSourceStale_ = true;
    animTickOn_ = false;  // restarted at the new rate by updateAnimation()
}

bool TerminalView::governed() const {
    return software_ && opts_.cpuBudget > 0 && quality_ != EffectsQuality::Static && mode_ != Mode::Plain;
}

void TerminalView::onBeforePaint() {
    frameCpu0_ = governed() ? processCpuMs() : -1;
    uploadCpuMs_ = 0;
    painted_ = false;
}

bool TerminalView::onPaintBegin(const Cairo::RefPtr<Cairo::Context>&) {
    painted_ = true;
    return false;  // the widget's own handler draws
}

void TerminalView::disconnectAfterPaint() {
    if (afterPaintClock_) {
        g_signal_handler_disconnect(afterPaintClock_, beforePaintId_);
        g_signal_handler_disconnect(afterPaintClock_, afterPaintId_);
        g_object_unref(afterPaintClock_);
        afterPaintClock_ = nullptr;
        afterPaintId_ = beforePaintId_ = 0;
    }
}

void TerminalView::onAfterPaint() {
    if (frameCpu0_ < 0 || !painted_) return;
    const double cost = processCpuMs() - frameCpu0_ - uploadCpuMs_;
    frameCpu0_ = -1;
    painted_ = false;
    if (governed()) gov_.addFrame(cost + testRenderCostMs_);
}

bool TerminalView::governTick() {
    if (!governed()) return false;
    double next = tickIntervalMs_;
    const EffectsGovernor::Action a = gov_.evaluate(nowMs(), next);
    if (a == EffectsGovernor::Action::Demote) {
        if (opts_.effectsQuality != EffectsQuality::Auto) return false;  // explicit: stays at 1 fps
        // Even one frame per second costs more than the budget (e.g. llvmpipe in a VM without
        // KVM): stop animating and show the static picture; probe again later.
        gov_.demoted(nowMs());
        std::fprintf(stderr,
                     "lunduke-terminal: animation needs %.0f%% of a core at 1 fps (%.0f ms per frame); "
                     "effects-quality auto -> static, retry in %.1f s\n",
                     gov_.lastLoad() * 100.0, gov_.lastFrameMs(), gov_.probeDelayMs() / 1000.0);
        qualityDemoted_ = true;
        updateQuality();
        signalBackend.emit(backendName());
        if (mode_ == Mode::Gl && gl_) gl_->queue_render();
        else if (mode_ == Mode::Cpu) area_.queue_draw();
        probeTimer_.disconnect();
        probeTimer_ = Glib::signal_timeout().connect(sigc::mem_fun(*this, &TerminalView::onProbeTimer), 250);
        return true;  // updateQuality() stopped the timer
    }
    if (a == EffectsGovernor::Action::Interval) {
        tickIntervalMs_ = next;
        return false;  // the frame-clock callback keeps running at the new interval
    }
    return false;
}

bool TerminalView::probeWanted() const {
    // M5 item 1c: a probe renders animated frames; nobody sees them while the window is hidden
    // or (with pause-when-unfocused) unfocused, and the animation would pause there anyway.
    return effectsOn_ && mode_ != Mode::Plain && visible_ && (active_ || !opts_.pauseWhenUnfocused);
}

bool TerminalView::onProbeTimer() {
    if (!qualityDemoted_) return false;
    if (!gov_.probeDue(nowMs())) return true;
    if (!probeWanted()) {
        ++stats_.probesDeferred;
        return true;  // due; starts once the window is visible/focused again (polled every 250 ms)
    }
    // Try the auto level again; the governor demotes once more (with a longer wait) if it
    // is still too expensive.
    qualityDemoted_ = false;
    gov_.startProbe(nowMs());
    std::fprintf(stderr, "lunduke-terminal: effects-quality auto: probing the animation again\n");
    updateQuality();
    if (w_ > 0) layoutGrid();
    fullRepaint_ = contentDirty_ = effectsSourceStale_ = true;
    updateContent();
    requestFrame();
    updateAnimation();
    signalBackend.emit(backendName());
    return false;
}

bool TerminalView::onTick() {
    if (!animationWanted()) return false;  // paused (unfocused/hidden) or burn-in settled
    if (mode_ == Mode::Gl && gl_) gl_->queue_render();
    else if (mode_ == Mode::Cpu) area_.queue_draw();
    const bool replaced = governTick();  // new rate (new timer) or animation stopped
    stats_.finalTickIntervalMs = tickIntervalMs_;
    return !replaced;
}

std::string TerminalView::foregroundJob() const {
    const pid_t child = session_->childPid();
    const int fd = session_->masterFd();
    if (exited_ || child <= 0 || fd < 0) return "";
    const pid_t fg = tcgetpgrp(fd);
    if (fg <= 0 || fg == getpgid(child)) return "";
    std::string name;
    try {
        name = Glib::file_get_contents("/proc/" + std::to_string(fg) + "/comm");
    } catch (const Glib::Error&) {
    }
    while (!name.empty() && (name.back() == '\n' || name.back() == ' ')) name.pop_back();
    return name.empty() ? "a program" : name;
}

void TerminalView::setWindowActive(bool active) {
    if (active == active_) return;
    active_ = active;
    if (!exited_) session_->focus(active);  // DECSET 1004 focus reports
    contentDirty_ = true;                   // hollow <-> solid cursor (one row)
    requestFrame();
    updateAnimation();
    if (active) noteBlinkActivity();  // focus-in restarts the blink timeout
    else updateBlink();
}

void TerminalView::setWindowVisible(bool visible) {
    if (visible == visible_) return;
    visible_ = visible;
    freeHidden_.disconnect();
    if (!visible && opts_.effectsFreeHiddenMs >= 0)
        freeHidden_ = Glib::signal_timeout().connect(
            [this] {
                freeHiddenEffects();
                return false;
            },
            static_cast<unsigned>(opts_.effectsFreeHiddenMs));
    if (visible && effectsFreed_) {
        effectsFreed_ = false;
        if (mode_ == Mode::Cpu && !cpu_) {
            cpu_.reset(new CpuEffects(fx_, opts_.threads));
            if (w_ > 0) cpu_->resize(w_, h_);
            cpuOutValid_ = false;
        }
        fullRepaint_ = contentDirty_ = effectsSourceStale_ = true;  // GL: resized on the next render
        updateContent();
    }
    if (visible) requestFrame();
    updateAnimation();
    updateBlink();
}

void TerminalView::freeHiddenEffects() {
    if (visible_ || effectsFreed_) return;
    bool freed = false;
    if (cpu_) {
        cpu_.reset();
        freed = true;
    }
    if (glPipe_ && gl_ && gl_->get_realized()) {
        gl_->make_current();
        if (!gl_->has_error() && gdk_gl_context_get_current()) {
            glPipe_->releaseSized();
            freed = true;
        }
    }
    if (!freed) return;
    effectsFreed_ = true;
    ++stats_.effectsFreed;
}

void TerminalView::connectPtyWatch() {
    io_ = Glib::signal_io().connect(sigc::mem_fun(*this, &TerminalView::onPtyIo), session_->masterFd(),
                                    Glib::IO_IN | Glib::IO_HUP | Glib::IO_ERR);
}

bool TerminalView::onPtyIo(Glib::IOCondition) {
    bool more = false;
    const bool alive = readSlice(&more);
    if (alive && more) {
        ++stats_.ptySlicesCut;
        // Flood: the fd stays readable, and a watch at default priority would starve the redraw
        // (priority 120) for as long as the child writes. Read on from an idle below the redraw
        // instead; key events (default priority) get through between slices, so Ctrl+C works.
        ptyIdle_ = Glib::signal_idle().connect(
            [this] {
                bool more = false;
                const bool alive = readSlice(&more);
                if (!alive) return false;
                if (more) {
                    ++stats_.ptySlicesCut;
                    return true;
                }
                connectPtyWatch();
                return false;
            },
            Glib::PRIORITY_DEFAULT_IDLE);
        return false;  // disconnects io_
    }
    return alive;
}

bool TerminalView::readSlice(bool* more) {
    const long top0 = session_->topLine();
    const bool alive = session_->readAvailable(kPtySliceUs, more);
    if (*more) lastSliceCutMs_ = nowMs();  // flooding: content frames are capped lower
    const long pushed = session_->topLine() - top0;
    const bool damaged = session_->takeDamage();
    if (pushed != 0 && scrollOffset_ > 0)  // keep a scrolled-back view still while output arrives
        scrollOffset_ = std::clamp(scrollOffset_ + static_cast<int>(pushed), 0,
                                   static_cast<int>(session_->scrollbackSize()));
    scrollOffset_ = std::min(scrollOffset_, static_cast<int>(session_->scrollbackSize()));  // ED 3
    if (sel_.active() && sel_.start().line < session_->firstLine()) sel_.clear();  // history dropped
    if (session_->altScreen() != lastAlt_) {
        lastAlt_ = session_->altScreen();
        sel_.clear();
        scrollOffset_ = 0;
    }
    if (damaged) {
        invalidateHoverScan();
        contentDirty_ = true;
        const bool echo = nowMs() < interactiveUntilMs_ && !*more;
        if (!searchQuery_.empty() && !searchRefresh_.connected())  // debounced: 250 ms after output
            searchRefresh_ = Glib::signal_timeout().connect(
                [this] {
                    refreshSearch();
                    return false;
                },
                250);
        if (*more && !echo) {
            // Flood: keep parsing; paint the latest viewport on the flood cadence.
            ensureFrameClock();
        } else {
            requestFrame(echo);
        }
        noteBlinkActivity();  // output restarts the blink timeout; DECSCUSR / ?12 may change it
        noteUserActivity();   // streaming PTY output keeps the idle screensaver awake
        // Output overwrote the selected text (clear, an editor redraw): drop the selection. A
        // selection that merely scrolled keeps its text and stays (it is anchored to lines).
        if (sel_.active() && !selecting_ && sel_.end().line >= session_->topLine() && selectionOverwritten())
            sel_.clear();
    }
    ensureWriteWatch();  // replies (DA, DSR) that did not fit
    if (!*more) {
        if (contentDirty_) requestFrame(false);  // flood subsided: present the latest viewport now
        scheduleCompress();  // flood is over: compress idle scrollback, then return freed pages
    }
    updateScrollbar();
    return alive;  // false: EOF/HUP; the child watch decides what happens to the window
}

void TerminalView::scheduleCompress() {
    if (compressIdle_.connected()) return;
    // Below redraw and input. Each turn is one bounded compression step.
    compressIdle_ = Glib::signal_idle().connect(
        [this] {
            const bool more = session_->compressScrollback(false);
            if (more) return true;
            session_->takeFedBytes();
            // Idle, not only after a >1 MiB flood: a search decompresses
            // scrollback and then frees its index, and glibc keeps those
            // pages until something asks for them back.
            malloc_trim(0);
            return false;
        },
        Glib::PRIORITY_DEFAULT_IDLE + 30);
}

bool TerminalView::selectionOverwritten() {
    const long from = std::max(sel_.start().line, session_->topLine());
    for (long l = from; l <= sel_.end().line; ++l) {
        const long i = l - selLinesBase_;
        ++stats_.selLinesCompared;
        if (i < 0 || i >= static_cast<long>(selLines_.size()) || sel_.text(*session_, l, l) != selLines_[static_cast<size_t>(i)])
            return true;
    }
    return false;
}

void TerminalView::ensureWriteWatch() {
    if (writeWatch_.connected() || !session_->wantsWrite() || session_->masterFd() < 0) return;
    writeWatch_ = Glib::signal_io().connect(
        [this](Glib::IOCondition) {
            session_->flushWrites();
            return session_->wantsWrite() && !exited_;
        },
        session_->masterFd(), Glib::IO_OUT | Glib::IO_ERR | Glib::IO_HUP);
}

void TerminalView::sendKeyInput() {
    if (sel_.active()) clearSelection();
    snapToBottom();
    noteBlinkActivity();
    noteUserActivity();
    RetroAudio::instance().playKeyClick();
    interactiveUntilMs_ = nowMs() + 80.0;
    interactiveEcho_ = true;
    if (blinkOff_) {  // typing shows the cursor immediately
        blinkOff_ = false;
        contentDirty_ = true;
    }
    requestFrame(true);
    ensureWriteWatch();
}

void TerminalView::setScrollbar(int mode) {
    opts_.scrollbar = mode;
    applyScrollbar();
}

void TerminalView::applyScrollbar() {
    const bool on = opts_.scrollbar < 0 ? !profile_.crtAspect : opts_.scrollbar > 0;
    if (on) scrollbar_.show();
    else scrollbar_.hide();
    if (on) updateScrollbar();
}

void TerminalView::updateScrollbar() {
    if (!scrollbar_.get_visible() || !session_) return;
    auto adj = scrollbar_.get_adjustment();
    const int sb = static_cast<int>(session_->scrollbackSize());
    const int rows = std::max(1, session_->rows());
    scrollbarAdjusting_ = true;
    adj->configure(sb - scrollOffset_, 0, sb + rows, 1, std::max(1, rows - 1), rows);
    scrollbarAdjusting_ = false;
}

void TerminalView::onScrollbar() {
    if (scrollbarAdjusting_ || !session_) return;
    const int sb = static_cast<int>(session_->scrollbackSize());
    int off = sb - static_cast<int>(scrollbar_.get_adjustment()->get_value() + 0.5);
    off = std::clamp(off, 0, sb);
    if (off == scrollOffset_) return;
    scrollOffset_ = off;
    contentDirty_ = true;
    requestFrame();
    updateBlink();
}

void TerminalView::openLink(const std::string& uri) {
    auto bad = [](unsigned char c) { return c < 32 || c == 127; };
    if (uri.empty() || std::any_of(uri.begin(), uri.end(), bad)) return;
    const bool http = uri.compare(0, 7, "http://") == 0 || uri.compare(0, 8, "https://") == 0;
    const bool mail = uri.compare(0, 7, "mailto:") == 0;
    const bool file = uri.compare(0, 7, "file://") == 0;
    if (!http && !mail && !file) return;
    gchar* argv[] = {const_cast<gchar*>("xdg-open"), const_cast<gchar*>(uri.c_str()), nullptr};
    GError* err = nullptr;
    if (!g_spawn_async(nullptr, argv, nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err) && err) {
        std::fprintf(stderr, "lunduke-terminal: %s\n", err->message);
        g_error_free(err);
    }
}

void TerminalView::invalidateHoverScan() {
    hoverScanRow_ = hoverScanCol_ = -2;
    hoverScanLine_ = -1;
}

void TerminalView::scrollBy(int lines) {
    const int off = std::clamp(scrollOffset_ + lines, 0, static_cast<int>(session_->scrollbackSize()));
    if (off == scrollOffset_) return;
    scrollOffset_ = off;
    invalidateHoverScan();
    contentDirty_ = true;
    requestFrame();
    updateBlink();
    updateScrollbar();
}

void TerminalView::snapToBottom() {
    if (scrollOffset_ > 0) scrollBy(-scrollOffset_);
}

void TerminalView::selectionChanged() {
    contentDirty_ = true;
    requestFrame();
}

void TerminalView::copyClipboard() {
    const std::string t = sel_.text(*session_);
    if (!t.empty()) Gtk::Clipboard::get(GDK_SELECTION_CLIPBOARD)->set_text(t);
}

void TerminalView::pasteClipboard(bool primary) {
    if (holding_) return;
    std::weak_ptr<char> alive = alive_;
    Gtk::Clipboard::get(primary ? GDK_SELECTION_PRIMARY : GDK_SELECTION_CLIPBOARD)
        ->request_text([this, alive](const Glib::ustring& t) {
            if (alive.expired()) return;  // the view was destroyed while the request was pending
            if (t.empty() || holding_ || exited_) return;
            pasteText(t.raw(), true);
        });
}

void TerminalView::pasteText(const std::string& text, bool confirm) {
            if (text.empty() || holding_ || exited_) return;
            if (confirm && pasteNeedsConfirm(text, session_->bracketedPaste(), opts_.confirmPaste)) {
                Gtk::Window* top = dynamic_cast<Gtk::Window*>(get_toplevel());
                const bool sudo = pasteNeedsConfirm(text, true, true);
                Gtk::MessageDialog dlg(*top, sudo ? "This paste contains sudo." : "This paste is more than one line.",
                                       false, Gtk::MESSAGE_WARNING, Gtk::BUTTONS_NONE, true);
                std::string preview = text.size() > 500 ? text.substr(0, 500) + "…" : text;
                dlg.set_secondary_text(preview);
                dlg.add_button("_Cancel", Gtk::RESPONSE_CANCEL);
                dlg.add_button("_Paste", Gtk::RESPONSE_OK);
                dlg.set_default_response(Gtk::RESPONSE_CANCEL);
                Gtk::CheckButton again("Don't ask again");
                dlg.get_content_area()->pack_start(again, false, false);
                again.show();
                const int response = dlg.run();
                if (response != Gtk::RESPONSE_OK) return;
                if (again.get_active()) {
                    opts_.confirmPaste = false;
                    signalPasteConfirmOff.emit();
                }
            }
            snapToBottom();
            session_->paste(text);
            ensureWriteWatch();
}

void TerminalView::testButton(bool press, int button, double x, double y, guint state) {
    GdkEventButton ev{};
    ev.type = press ? GDK_BUTTON_PRESS : GDK_BUTTON_RELEASE;
    ev.button = static_cast<guint>(button);
    ev.x = x;
    ev.y = y;
    ev.state = state;
    // As from GTK: on the drawing widget's window, from the pointer (menus pop up from these).
    Gtk::Widget& target = drawWidget();
    if (auto win = target.get_window()) {
        ev.window = win->gobj();
        ev.x_root = x;
        ev.y_root = y;
        if (GdkSeat* seat = gdk_display_get_default_seat(win->get_display()->gobj()))
            ev.device = gdk_seat_get_pointer(seat);
    }
    if (press) onButtonPress(&ev);
    else onButtonRelease(&ev);
}

void TerminalView::testMotion(double x, double y, guint state) {
    GdkEventMotion ev{};
    ev.type = GDK_MOTION_NOTIFY;
    ev.x = x;
    ev.y = y;
    ev.state = state;
    onMotion(&ev);
}

bool TerminalView::frameActive() const { return effectsOn_ && mode_ != Mode::Plain && fx_.frame; }

bool TerminalView::cellAt(double x, double y, int& row, int& col) const {
    const float curvature = effectsOn_ && mode_ != Mode::Plain ? fx_.screenCurvature * 0.4f : 0.0f;
    const FrameGeometry frame = frameActive() ? frameGeometry(fx_, w_, h_) : FrameGeometry{};
    // Event coordinates are logical pixels; the layout is in device pixels.
    return pointToCell(x * scale_, y * scale_, w_, h_, curvature, marginX_, marginY_, painter_->cellWidth(), painter_->cellHeight(),
                       session_->rows(), session_->cols(), row, col, frame);
}

bool TerminalView::mouseReporting(guint state) const {
    return session_->mouseMode() != static_cast<int>(MouseMode::None) && !(state & GDK_SHIFT_MASK) && !holding_ && !exited_;
}

bool TerminalView::onButtonPress(GdkEventButton* ev) {
    noteUserActivity();
    if (mode_ == Mode::Gl && gl_) gl_->grab_focus();
    else area_.grab_focus();
    int row, col;
    const bool inside = cellAt(ev->x, ev->y, row, col);
    // A press on the bezel (or the glass's rounded corners) is not on the terminal: it neither
    // starts a selection nor reaches a mouse-reporting application. Middle-click paste still works.
    if (!inside && frameActive() && ev->button != 2) {
        if (ev->button == 3 && ev->type == GDK_BUTTON_PRESS) showContextMenu(ev);
        return true;
    }
    if (ev->button == 1 && (ev->state & GDK_CONTROL_MASK) && inside && ev->type == GDK_BUTTON_PRESS) {
        const long line = session_->topLine() - scrollOffset_ + row;
        const std::string uri = session_->linkAt(line, col);
        if (!uri.empty()) {
            openLink(uri);
            return true;
        }
    }
    const int mod = modsOf(ev->state);
    if (mouseReporting(ev->state)) {
        if (ev->type != GDK_BUTTON_PRESS) return true;  // GTK's extra 2/3-click events
        if (ev->button >= 1 && ev->button <= 3) {
            pressedButtons_ |= 1 << ev->button;
            session_->mouseButton(row, col, static_cast<int>(ev->button), true, mod);
            ensureWriteWatch();
        }
        return true;
    }
    const SelPos p{session_->topLine() - scrollOffset_ + row, col};
    if (ev->button == 1) {
        if (ev->type == GDK_2BUTTON_PRESS) sel_.begin(*session_, p, SelectMode::Word);
        else if (ev->type == GDK_3BUTTON_PRESS) sel_.begin(*session_, p, SelectMode::Line);
        else if ((ev->state & GDK_SHIFT_MASK) && sel_.active()) sel_.extend(*session_, p);
        else sel_.begin(*session_, p, SelectMode::Char);
        selecting_ = true;
        selectionChanged();
        return true;
    }
    if (ev->button == 2 && ev->type == GDK_BUTTON_PRESS) {
        pasteClipboard(true);
        return true;
    }
    noteUserActivity();
    if (ev->button == 3 && ev->type == GDK_BUTTON_PRESS) {
        showContextMenu(ev);
        return true;
    }
    return false;
}

void TerminalView::buildContextMenu() {
    auto sep = [this] { menu_.append(*Gtk::manage(new Gtk::SeparatorMenuItem)); };
    menu_.append(menuOpenLink_);
    menu_.append(menuCopyLink_);
    menu_.append(menuLinkSep_);
    for (Gtk::MenuItem* m : {&menuCopy_, &menuPaste_, &menuSelectAll_, &menuSelectAllBuffer_}) menu_.append(*m);
    sep();
    menu_.append(menuNewWindow_);
    menu_.append(menuFind_);
    sep();
    menuProfile_.set_submenu(menuProfiles_);
    menuIntensityItem_.set_submenu(menuIntensity_);
    for (Gtk::MenuItem* m : {&menuProfile_, static_cast<Gtk::MenuItem*>(&menuEffects_), &menuIntensityItem_}) menu_.append(*m);
    sep();
    for (Gtk::MenuItem* m : {&menuZoomIn_, &menuZoomOut_, &menuZoomReset_}) menu_.append(*m);
    sep();
    menu_.append(menuFullscreen_);
    menu_.append(menuMenubar_);
    sep();
    menu_.append(menuSettings_);
    auto* degaussItem = Gtk::manage(new Gtk::MenuItem("_Degauss", true));
    menu_.append(*degaussItem);
    degaussItem->signal_activate().connect([this] { startDegauss(); });
    menu_.show_all();
    menu_.attach_to_widget(*this);
    menuOpenLink_.signal_activate().connect([this] {
        if (!contextUri_.empty()) openLink(contextUri_);
    });
    menuCopyLink_.signal_activate().connect([this] {
        if (!contextUri_.empty()) Gtk::Clipboard::get(GDK_SELECTION_CLIPBOARD)->set_text(contextUri_);
    });
    menuCopy_.signal_activate().connect([this] { copyClipboard(); });
    menuPaste_.signal_activate().connect([this] { pasteClipboard(false); });
    menuSelectAll_.signal_activate().connect([this] { selectAllInWindow(); });
    menuSelectAllBuffer_.signal_activate().connect([this] { selectAllInBuffer(); });
    menuNewWindow_.signal_activate().connect([this] { signalNewWindowRequested.emit(); });
    menuFind_.signal_activate().connect([this] { signalFindRequested.emit(); });
    menuEffects_.signal_toggled().connect([this] {
        if (!menuSyncing_ && menuEffects_.get_active() != effectsOn_) setEffects(menuEffects_.get_active());
    });
    menuZoomIn_.signal_activate().connect([this] { zoomFont(1); });
    menuZoomOut_.signal_activate().connect([this] { zoomFont(-1); });
    menuZoomReset_.signal_activate().connect([this] { resetFontZoom(); });
    menuFullscreen_.signal_toggled().connect([this] {
        if (!menuSyncing_) signalFullscreenRequested.emit();
    });
    menuMenubar_.signal_toggled().connect([this] {
        if (!menuSyncing_) signalMenubarRequested.emit(menuMenubar_.get_active());
    });
    menuSettings_.signal_activate().connect([this] { signalSettingsRequested.emit(); });
}

void TerminalView::setContextCell(int row, int col) {
    contextRow_ = row;
    contextCol_ = col;
    contextUri_.clear();
    if (session_ && row >= 0 && col >= 0) {
        const long line = session_->topLine() - scrollOffset_ + row;
        contextUri_ = session_->linkAt(line, col);
    }
}

void TerminalView::prepareContextMenu() {
    menuSyncing_ = true;
    const bool haveLink = !contextUri_.empty();
    menuOpenLink_.set_visible(haveLink);
    menuCopyLink_.set_visible(haveLink);
    menuLinkSep_.set_visible(haveLink);
    menuCopy_.set_sensitive(sel_.hasText(*session_));  // Copy needs a selection (no text built)
    menuPaste_.set_sensitive(!holding_ && !exited_);
    menuEffects_.set_active(effectsOn_);
    menuIntensityItem_.set_sensitive(effectsOn_);
    menuFullscreen_.set_active(isFullscreen && isFullscreen());
    menuMenubar_.set_active(!isMenubarShown || isMenubarShown());
    fillProfileMenu(menuProfiles_, profile_.id, [this](const std::string& id) { setProfile(id); });
    fillIntensityMenu(menuIntensity_, opts_.effectsIntensity, [this](int pct) { setEffectsIntensity(pct); });
    menuSyncing_ = false;
}

void TerminalView::showContextMenu(GdkEventButton* ev) {
    int row = -1, col = -1;
    if (ev && cellAt(ev->x, ev->y, row, col)) setContextCell(row, col);
    else setContextCell(-1, -1);
    prepareContextMenu();
    menu_.popup_at_pointer(reinterpret_cast<GdkEvent*>(ev));
}

void fillProfileMenu(Gtk::Menu& menu, const std::string& currentId, const std::function<void(const std::string&)>& pick) {
    // Managed items: removing one from the menu destroys it.
    for (Gtk::Widget* c : menu.get_children()) menu.remove(*c);
    Gtk::RadioMenuItem::Group group;
    auto add = [&](const Profile& p) {
        auto* i = Gtk::manage(new Gtk::RadioMenuItem(group, p.label));
        i->set_active(p.id == currentId);
        const std::string id = p.id;
        i->signal_toggled().connect([i, id, pick] {
            if (i->get_active()) pick(id);
        });
        menu.append(*i);
    };
    for (const auto& p : builtinProfiles()) add(p);
    if (!customProfiles().empty()) menu.append(*Gtk::manage(new Gtk::SeparatorMenuItem));
    for (const auto& p : customProfiles()) add(p);
    menu.show_all();
}

void fillIntensityMenu(Gtk::Menu& menu, int currentPct, const std::function<void(int)>& pick) {
    // Managed items: removing one from the menu destroys it.
    for (Gtk::Widget* c : menu.get_children()) menu.remove(*c);
    Gtk::RadioMenuItem::Group group;
    for (int pct : {25, 50, 75, 100}) {
        auto* i = Gtk::manage(new Gtk::RadioMenuItem(group, std::to_string(pct) + " %"));
        i->set_active(pct == currentPct);
        i->signal_toggled().connect([i, pct, pick] {
            if (i->get_active()) pick(pct);
        });
        menu.append(*i);
    }
    if (currentPct != 25 && currentPct != 50 && currentPct != 75 && currentPct != 100) {
        auto* i = Gtk::manage(new Gtk::RadioMenuItem(group, std::to_string(currentPct) + " % (Preferences)"));
        i->set_active(true);
        i->set_sensitive(false);
        menu.append(*i);
    }
    menu.show_all();
}

std::string droppedUrisText(const std::vector<std::string>& uris) {
    std::string out;
    for (const auto& u : uris) {
        std::string piece;
        if (u.compare(0, 7, "file://") == 0) {
            try {
                piece = Glib::shell_quote(Glib::filename_from_uri(u));
            } catch (const Glib::Error&) {
                piece = Glib::shell_quote(u);
            }
        } else {
            piece = u;
        }
        if (piece.empty()) continue;
        out += piece;
        out += ' ';
    }
    return out;
}

void TerminalView::onDrop(const std::vector<std::string>& uris, const std::string& text) {
    if (!uris.empty()) {
        const std::string t = droppedUrisText(uris);
        if (!t.empty()) pasteText(t, false);  // paths on one line: nothing to confirm
    } else if (!text.empty()) {
        pasteText(text, true);
    }
    grabTerminalFocus();
}

bool TerminalView::hasSelection() const { return sel_.active() && sel_.hasText(*session_); }

void TerminalView::clearSelection() {
    if (!sel_.active() && selSnapshot_.empty() && selLines_.empty()) return;
    sel_.clear();
    selSnapshot_.clear();
    selLines_.clear();
    selLinesBase_ = 0;
    selectionChanged();
}

void TerminalView::selectLineRange(long first, long last) {
    if (!session_ || last < first) return;
    sel_.begin(*session_, SelPos{first, 0}, SelectMode::Line);
    sel_.extend(*session_, SelPos{last, std::max(0, session_->cols() - 1)});
    selSnapshot_ = sel_.text(*session_);
    selLinesBase_ = sel_.start().line;
    selLines_.clear();
    for (long l = sel_.start().line; l <= sel_.end().line; ++l) selLines_.push_back(sel_.text(*session_, l, l));
    if (!selSnapshot_.empty()) Gtk::Clipboard::get(GDK_SELECTION_PRIMARY)->set_text(selSnapshot_);
    else sel_.clear();
    selectionChanged();
}

void TerminalView::selectAllInWindow() {
    if (!session_) return;
    const long first = std::max(session_->firstLine(), session_->topLine() - scrollOffset_);
    const long last = std::min(session_->endLine() - 1, first + std::max(1, session_->rows()) - 1);
    selectLineRange(first, last);
}

void TerminalView::selectAllInBuffer() {
    if (!session_) return;
    selectLineRange(session_->firstLine(), session_->endLine() - 1);
}

void TerminalView::selectAll() { selectAllInWindow(); }

bool TerminalView::onButtonRelease(GdkEventButton* ev) {
    int row, col;
    cellAt(ev->x, ev->y, row, col);
    if (ev->button >= 1 && ev->button <= 3 && (pressedButtons_ & (1 << ev->button))) {
        pressedButtons_ &= ~(1 << ev->button);
        session_->mouseButton(row, col, static_cast<int>(ev->button), false, modsOf(ev->state));
        ensureWriteWatch();
        return true;
    }
    if (ev->button == 1 && selecting_) {
        selecting_ = false;
        if (sel_.active()) {
            selSnapshot_ = sel_.text(*session_);
            selLinesBase_ = sel_.start().line;
            selLines_.clear();
            for (long l = sel_.start().line; l <= sel_.end().line; ++l) selLines_.push_back(sel_.text(*session_, l, l));
            if (!selSnapshot_.empty()) Gtk::Clipboard::get(GDK_SELECTION_PRIMARY)->set_text(selSnapshot_);
            else sel_.clear();  // only blanks: nothing to copy, do not leave a highlight behind
            selectionChanged();
        }
        return true;
    }
    return false;
}

bool TerminalView::onMotion(GdkEventMotion* ev) {
    int row, col;
    cellAt(ev->x, ev->y, row, col);
    if (pressedButtons_ || mouseReporting(ev->state)) {
        // The encoder emits motion for ?1002 only while a button is held, and for ?1003 always,
        // and only when the cell changes.
        session_->mouseMove(row, col, modsOf(ev->state));
        ensureWriteWatch();
        return true;
    }
    if (selecting_ && (ev->state & GDK_BUTTON1_MASK)) {
        // Dragging past the top/bottom edge scrolls the history.
        const double dy = ev->y * scale_;
        if (dy < marginY_) scrollBy(1);
        else if (dy >= h_ - marginY_) scrollBy(-1);
        sel_.extend(*session_, SelPos{session_->topLine() - scrollOffset_ + row, col});
        selectionChanged();
        return true;
    }
    int a = -1, b = -1;
    std::string uri;
    if (cellAt(ev->x, ev->y, row, col)) {
        const long line = session_->topLine() - scrollOffset_ + row;
        if (row == hoverScanRow_ && col == hoverScanCol_ && line == hoverScanLine_ &&
            session_->contentEpoch() == hoverScanEpoch_ && scrollOffset_ == hoverScanScroll_) {
            return false;  // same cell: keep the cached hover hit
        }
        hoverScanRow_ = row;
        hoverScanCol_ = col;
        hoverScanLine_ = line;
        hoverScanEpoch_ = session_->contentEpoch();
        hoverScanScroll_ = scrollOffset_;
        uri = session_->linkAt(line, col, &a, &b);
    } else {
        invalidateHoverScan();
    }
    if (uri != hoverUri_ || row != hoverRow_) {
        hoverUri_ = std::move(uri);
        hoverRow_ = hoverUri_.empty() ? -1 : row;
        hoverCol0_ = a;
        hoverCol1_ = b;
        contentDirty_ = true;
        requestFrame();
        auto win = get_window();
        if (win) win->set_cursor(hoverRow_ >= 0 ? Gdk::Cursor::create(Gdk::HAND2) : Glib::RefPtr<Gdk::Cursor>());
    }
    return false;
}

bool TerminalView::onScroll(GdkEventScroll* ev) {
    int steps = 0;  // + = up / back
    if (ev->direction == GDK_SCROLL_UP) steps = 1;
    else if (ev->direction == GDK_SCROLL_DOWN) steps = -1;
    else if (ev->direction == GDK_SCROLL_SMOOTH) {
        wheelAccum_ -= ev->delta_y;
        steps = static_cast<int>(wheelAccum_);
        wheelAccum_ -= steps;
    }
    if (steps == 0) return true;
    int row, col;
    cellAt(ev->x, ev->y, row, col);
    if (mouseReporting(ev->state)) {
        for (int i = 0; i < std::abs(steps); ++i)
            session_->mouseButton(row, col, steps > 0 ? 4 : 5, true, modsOf(ev->state));
        ensureWriteWatch();
        return true;
    }
    if (session_->altScreen() && !exited_) {
        // Alternate scroll: full-screen programs without mouse mode (less, man) get arrow keys.
        for (int i = 0; i < 3 * std::abs(steps); ++i)
            session_->sendKey(steps > 0 ? TermKey::Up : TermKey::Down, ModNone);
        ensureWriteWatch();
        return true;
    }
    scrollBy(3 * steps);
    return true;
}

bool TerminalView::onKey(GdkEventKey* ev) {
    noteUserActivity();
    const guint ctrlShift = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
    const guint mods = ev->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK);
    if (mods == ctrlShift) {
        const guint k = gdk_keyval_to_lower(ev->keyval);
        if (k == GDK_KEY_e) {  // toggle effects
            setEffects(!effectsOn_);
            return true;
        }
        if (k == GDK_KEY_p) {  // next profile: the built-ins, then the custom ones (PR #7 review)
            setProfile(nextProfileId(profile_.id));
            return true;
        }
        if (k == GDK_KEY_d) {  // Wave 3: manual CRT degauss
            startDegauss();
            return true;
        }
        if (k == GDK_KEY_c) {
            copyClipboard();
            return true;
        }
        if (k == GDK_KEY_v) {
            pasteClipboard(false);
            return true;
        }
    }
    // Perf step 1: font zoom. Ctrl+= and Ctrl++ (Shift+= on most layouts, or the keypad +)
    // bigger, Ctrl+- (or keypad -) smaller, Ctrl+0 (or keypad 0) back to the configured size.
    // These are taken from the program (on master Ctrl+- sent ESC[45;5u; Ctrl+_ still sends 0x1f, ^_).
    if (mods == GDK_CONTROL_MASK || mods == ctrlShift) {
        switch (ev->keyval) {
        case GDK_KEY_equal: case GDK_KEY_plus: case GDK_KEY_KP_Add: zoomFont(1); return true;
        default: break;
        }
    }
    if (mods == GDK_CONTROL_MASK) {
        switch (ev->keyval) {
        case GDK_KEY_minus: case GDK_KEY_KP_Subtract: zoomFont(-1); return true;
        case GDK_KEY_0: case GDK_KEY_KP_0: resetFontZoom(); return true;
        default: break;
        }
    }
    if (mods == GDK_SHIFT_MASK && !session_->altScreen()) {
        const int page = std::max(1, session_->rows() - 1);
        switch (ev->keyval) {
        case GDK_KEY_Page_Up: case GDK_KEY_KP_Page_Up: scrollBy(page); return true;
        case GDK_KEY_Page_Down: case GDK_KEY_KP_Page_Down: scrollBy(-page); return true;
        case GDK_KEY_Home: case GDK_KEY_KP_Home: scrollBy(1 << 30); return true;
        case GDK_KEY_End: case GDK_KEY_KP_End: snapToBottom(); return true;
        default: break;
        }
    }
    if (mods == GDK_SHIFT_MASK && (ev->keyval == GDK_KEY_Insert || ev->keyval == GDK_KEY_KP_Insert)) {
        pasteClipboard(true);
        return true;
    }
    if (holding_ || exited_) {
        if (holding_ && (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter ||
                         ev->keyval == GDK_KEY_Escape || ev->keyval == GDK_KEY_q))
            signalChildExited.emit();
        return true;
    }
    // The input method sees the key first (it may start or end a compose sequence, or pick a
    // CJK candidate with Space/Return), except Ctrl/Alt chords (sent as they are) and keypad
    // keys (application keypad mode). Synthetic events without a window skip it.
    const bool keypad = ev->keyval >= GDK_KEY_KP_Space && ev->keyval <= GDK_KEY_KP_9;
    if (ev->window && !(ev->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK)) && !keypad) {
        updateImCursor();
        // A second key before the previous one committed is a composition
        // (dead acute, then e). The commit must not be reported as that key.
        if (imKeyValid_) imComposing_ = true;
        imKey_ = *ev;
        imKeyValid_ = true;
        if (gtk_im_context_filter_keypress(im_, ev)) return true;
        imKeyValid_ = false;
    } else if (ev->window && !ev->is_modifier) {
        // PR #6 review N3: a pending dead key or compose sequence must not survive a chord
        // (dead acute, Ctrl+C, q sent "^C" then "´q"); drop it before the chord goes out.
        gtk_im_context_reset(im_);
        imKeyValid_ = false;
        imComposing_ = false;
    }
    return deliverKey(ev, false);
}

namespace {
int ghostFromKeyval(guint keyval) {
    if (keyval >= GDK_KEY_a && keyval <= GDK_KEY_z) return GHOSTTY_KEY_A + static_cast<int>(keyval - GDK_KEY_a);
    if (keyval >= GDK_KEY_A && keyval <= GDK_KEY_Z) return GHOSTTY_KEY_A + static_cast<int>(keyval - GDK_KEY_A);
    if (keyval >= GDK_KEY_0 && keyval <= GDK_KEY_9) return GHOSTTY_KEY_DIGIT_0 + static_cast<int>(keyval - GDK_KEY_0);
    switch (keyval) {
    case GDK_KEY_space: return GHOSTTY_KEY_SPACE;
    case GDK_KEY_minus: case GDK_KEY_underscore: return GHOSTTY_KEY_MINUS;
    case GDK_KEY_equal: case GDK_KEY_plus: return GHOSTTY_KEY_EQUAL;
    case GDK_KEY_bracketleft: case GDK_KEY_braceleft: return GHOSTTY_KEY_BRACKET_LEFT;
    case GDK_KEY_bracketright: case GDK_KEY_braceright: return GHOSTTY_KEY_BRACKET_RIGHT;
    case GDK_KEY_backslash: case GDK_KEY_bar: return GHOSTTY_KEY_BACKSLASH;
    case GDK_KEY_semicolon: case GDK_KEY_colon: return GHOSTTY_KEY_SEMICOLON;
    case GDK_KEY_apostrophe: case GDK_KEY_quotedbl: return GHOSTTY_KEY_QUOTE;
    case GDK_KEY_comma: case GDK_KEY_less: return GHOSTTY_KEY_COMMA;
    case GDK_KEY_period: case GDK_KEY_greater: return GHOSTTY_KEY_PERIOD;
    case GDK_KEY_slash: case GDK_KEY_question: return GHOSTTY_KEY_SLASH;
    case GDK_KEY_grave: case GDK_KEY_asciitilde: return GHOSTTY_KEY_BACKQUOTE;
    case GDK_KEY_Shift_L: return GHOSTTY_KEY_SHIFT_LEFT;
    case GDK_KEY_Shift_R: return GHOSTTY_KEY_SHIFT_RIGHT;
    case GDK_KEY_Control_L: return GHOSTTY_KEY_CONTROL_LEFT;
    case GDK_KEY_Control_R: return GHOSTTY_KEY_CONTROL_RIGHT;
    case GDK_KEY_Alt_L: return GHOSTTY_KEY_ALT_LEFT;
    case GDK_KEY_Alt_R: case GDK_KEY_ISO_Level3_Shift: return GHOSTTY_KEY_ALT_RIGHT;
    default: return -1;
    }
}

uint32_t unshiftedOf(GdkEventKey* ev) {
    if (ev->window && ev->hardware_keycode) {
        GdkKeymap* map = gdk_keymap_get_for_display(gdk_window_get_display(ev->window));
        guint base = 0;
        const auto keep = static_cast<GdkModifierType>(ev->state & (GDK_MOD2_MASK | GDK_LOCK_MASK));
        if (gdk_keymap_translate_keyboard_state(map, ev->hardware_keycode, keep, ev->group, &base, nullptr, nullptr,
                                                nullptr)) {
            const guint32 u = gdk_keyval_to_unicode(base);
            if (u) return u;
        }
    }
    const guint32 u = gdk_keyval_to_unicode(ev->keyval);
    if (u >= 'A' && u <= 'Z') return u - 'A' + 'a';
    return u;
}
}  // namespace

bool TerminalView::deliverKey(GdkEventKey* ev, bool release) {
    int mod = modsOf(ev->state);
    const guint kv = ev->keyval;
    const bool shiftKey = kv == GDK_KEY_Shift_L || kv == GDK_KEY_Shift_R;
    const bool ctrlKey = kv == GDK_KEY_Control_L || kv == GDK_KEY_Control_R;
    const bool altKey = kv == GDK_KEY_Alt_L || kv == GDK_KEY_Alt_R || kv == GDK_KEY_ISO_Level3_Shift;
    // state is the modifiers from before this event. The Alt or Ctrl key's own
    // press does not include itself yet, so a fresh modifier press was encoded
    // with that modifier missing. The release still has it; drop it so the
    // event describes the key going up.
    if (shiftKey) mod = release ? (mod & ~ModShift) : (mod | ModShift);
    if (ctrlKey) mod = release ? (mod & ~ModCtrl) : (mod | ModCtrl);
    if (altKey) mod = release ? (mod & ~ModAlt) : (mod | ModAlt);

    KeyAction action = KeyAction::Press;
    if (release) {
        heldKeys_.erase(ev->hardware_keycode);
        action = KeyAction::Release;
    } else if (ev->hardware_keycode && !heldKeys_.insert(ev->hardware_keycode).second) {
        action = KeyAction::Repeat;
    }

    const uint32_t unshifted = unshiftedOf(ev);
    const guint32 uc = gdk_keyval_to_unicode(kv);
    TermKey key;
    if (mapKey(kv, key)) {
        session_->sendKey(key, mod, action);
        if (!release) sendKeyInput();
        return true;
    }
    if (const int gk = ghostFromKeyval(kv); gk >= 0 && uc == 0) {
        // Modifier keys encode only when the app asked for every key. Otherwise
        // leave the event for GTK accelerators; the modifier is still in the
        // state of the next key press.
        if (!release && !session_->reportsAllKeys()) return false;
        session_->sendPhysical(gk, mod, nullptr, 0, 0, action);
        if (!release) sendKeyInput();
        return true;
    }
    if (uc || unshifted) {
        const uint32_t cp = uc ? uc : unshifted;
        session_->sendChar(cp, mod, unshifted, action);
        if (!release) sendKeyInput();
        return true;
    }
    return false;
}

bool TerminalView::onKeyRelease(GdkEventKey* ev) {
    heldKeys_.erase(ev->hardware_keycode);
    if (holding_ || exited_) return true;
    const bool keypad = ev->keyval >= GDK_KEY_KP_Space && ev->keyval <= GDK_KEY_KP_9;
    if (ev->window && !(ev->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK)) && !keypad) {
        if (gtk_im_context_filter_keypress(im_, ev)) return true;
    }
    if (!session_->reportsKeyEvents()) return false;
    return deliverKey(ev, true);
}

void TerminalView::noteImPreedit(bool active) {
    if (active) imComposing_ = true;
}

void TerminalView::onImCommit(const char* text) {
    if (holding_ || exited_ || !text || !*text || !g_utf8_validate(text, -1, nullptr)) return;
    ++imCommits_;
    // Kitty mode encodes Shift+a as the unshifted key plus the Shift modifier
    // (ESC[97;2u). The input method commits the shifted character and would
    // otherwise drop Shift, so a direct one-character commit is re-encoded
    // from the key event. A composition (dead key, CJK) does not match the
    // key's own character and is still sent as text.
    const bool direct = imKeyValid_ && !imComposing_ && session_->kittyKeyboard() && g_utf8_strlen(text, -1) == 1;
    if (direct) {
        const uint32_t cp = g_utf8_get_char(text);
        const uint32_t keyCp = gdk_keyval_to_unicode(imKey_.keyval);
        if (cp && cp == keyCp) {
            const uint32_t uns = unshiftedOf(&imKey_);
            session_->sendChar(cp, modsOf(imKey_.state), uns ? uns : cp);
            imKeyValid_ = false;
            imComposing_ = false;
            sendKeyInput();
            return;
        }
    }
    imKeyValid_ = false;
    imComposing_ = false;
    for (const char* p = text; *p; p = g_utf8_next_char(p)) session_->sendChar(g_utf8_get_char(p), ModNone);
    sendKeyInput();
}

void TerminalView::updateImCursor() {
    Gtk::Widget* top = get_toplevel();
    if (!top || !get_realized() || !painter_) return;
    const int s = std::max(1, scale_);
    const int cx = (marginX_ + cur_.cursorCol * painter_->cellWidth()) / s;
    const int cy = (marginY_ + cur_.cursorRow * painter_->cellHeight()) / s;
    int tx = 0, ty = 0;
    if (!translate_coordinates(*top, cx, cy, tx, ty)) return;
    GdkRectangle r{tx, ty, std::max(1, painter_->cellWidth() / s), std::max(1, painter_->cellHeight() / s)};
    gtk_im_context_set_cursor_location(im_, &r);
}

// ---- M2 stage 3: search ----

namespace {
constexpr long long kSearchSliceUs = 4000;  // longest main-thread piece of a search
}

void TerminalView::noteSearchTime(gint64 t0) {
    searchMaxMainMs_ = std::max(searchMaxMainMs_, (g_get_monotonic_time() - t0) / 1000.0);
}

bool TerminalView::searchCacheSensitive() const {
    // Regex needs the original case so classes such as [A-Z] still match; the engine
    // applies G_REGEX_CASELESS when Match case is off.
    return searchOpt_.regex || searchCase_;
}

bool TerminalView::searchIndexStep(long long deadlineUs) {
    const bool done = searchIndex_.update(*session_, searchCacheSensitive(), deadlineUs);
    // Reading history decompresses pages. Put them back after each slice so a
    // 100k-line search does not hold the whole decompressed scrollback in RAM.
    session_->compressScrollback(false);
    return done;
}

void TerminalView::startSearchWork() {
    if (searchWork_.connected()) return;
    // Below redraws and input: a slice runs only when the main loop has nothing else to do.
    searchWork_ = Glib::signal_idle().connect(sigc::mem_fun(*this, &TerminalView::onSearchWork),
                                              Glib::PRIORITY_DEFAULT_IDLE);
}

bool TerminalView::onSearchWork() {
    const gint64 t0 = g_get_monotonic_time();
    if (!searchIndexStep(t0 + kSearchSliceUs)) {
        noteSearchTime(t0);
        return true;  // more next turn
    }
    if (searchPending_) {
        searchPending_ = false;
        finishSearch(pendingKeep_);
    }
    noteSearchTime(t0);
    // Building the index reads every row and decompresses scrollback. Put it
    // back once the build is idle; the index itself stays until the search closes.
    scheduleCompress();
    return false;
}

void TerminalView::prepareSearch(bool caseSensitive) {
    SearchOptions opt = searchOpt_;
    opt.caseSensitive = caseSensitive;
    prepareSearch(opt);
}

void TerminalView::prepareSearch(const SearchOptions& opt) {
    if (searchQuery_.empty()) {
        searchOpt_ = opt;
        searchCase_ = opt.caseSensitive;
    }
    if (!searchIndex_.complete(*session_, searchCacheSensitive())) startSearchWork();
}

int TerminalView::setSearch(const std::string& query, bool caseSensitive) {
    SearchOptions opt = searchOpt_;
    opt.caseSensitive = caseSensitive;
    return setSearch(query, opt);
}

int TerminalView::setSearch(const std::string& query, const SearchOptions& opt) {
    const gint64 t0 = g_get_monotonic_time();
    searchQuery_ = query;
    searchOpt_ = opt;
    searchCase_ = opt.caseSensitive;
    searchPatternOk_ = searchPatternValid(query, opt);
    searchRefresh_.disconnect();
    if (!query.empty() && !searchIndexStep(t0 + kSearchSliceUs)) {
        // The cache is not complete yet (big scrollback, search just opened): finish from idle.
        searchPending_ = true;
        pendingKeep_ = false;
        matches_.clear();
        matchIndex_ = -1;
        startSearchWork();
        contentDirty_ = true;
        requestFrame();
        signalSearchChanged.emit();
        noteSearchTime(t0);
        return 0;
    }
    searchPending_ = false;
    finishSearch(false);
    noteSearchTime(t0);
    return searchCount();
}

void TerminalView::finishSearch(bool keepCurrent) {
    const bool had = keepCurrent && matchIndex_ >= 0 && matchIndex_ < searchCount();
    const SelPos cur = had ? matches_[matchIndex_].start : SelPos{};
    matches_ = (searchQuery_.empty() || !searchPatternOk_) ? std::vector<SearchMatch>{}
                                                         : searchIndex_.find(*session_, searchQuery_, searchOpt_);
    if (session_->altScreen()) {  // full-screen apps: only what is on the screen
        const long top = session_->topLine();
        matches_.erase(std::remove_if(matches_.begin(), matches_.end(),
                                      [top](const SearchMatch& m) { return m.start.line < top; }),
                       matches_.end());
    }
    if (!keepCurrent) {
        // Start at the newest match at or above the bottom of what is shown.
        const SelPos from{session_->topLine() - scrollOffset_ + session_->rows(), 0};
        matchIndex_ = stepMatch(matches_, from, true);
        if (matchIndex_ >= 0) revealMatch(matchIndex_);
    } else {
        matchIndex_ = -1;
        if (had)
            for (int i = 0; i < searchCount(); ++i)
                if (!(matches_[i].start < cur)) {  // the same match, or the next one if it went away
                    matchIndex_ = i;
                    break;
                }
        if (matchIndex_ < 0 && !matches_.empty()) matchIndex_ = searchCount() - 1;
    }
    contentDirty_ = true;
    requestFrame();
    signalSearchChanged.emit();
}

bool TerminalView::searchStep(bool backward) {
    if (matches_.empty()) return false;
    const SelPos from = matchIndex_ >= 0 ? matches_[matchIndex_].start
                                         : SelPos{session_->topLine() - scrollOffset_ + session_->rows(), 0};
    matchIndex_ = stepMatch(matches_, from, backward);
    revealMatch(matchIndex_);
    contentDirty_ = true;
    requestFrame();
    signalSearchChanged.emit();
    return true;
}

void TerminalView::clearSearch() {
    searchRefresh_.disconnect();
    searchWork_.disconnect();
    searchIndex_.reset();  // the cache is rebuilt when the search bar opens again
    scheduleCompress();    // recompress the rows the search decompressed, then malloc_trim
    const bool had = !matches_.empty() || !searchQuery_.empty() || searchPending_;
    searchPending_ = false;
    searchQuery_.clear();
    matches_.clear();
    matchIndex_ = -1;
    if (!had) return;
    contentDirty_ = true;
    requestFrame();
    signalSearchChanged.emit();
}

void TerminalView::refreshSearch() {
    if (searchQuery_.empty()) return;
    const gint64 t0 = g_get_monotonic_time();
    if (!searchIndexStep(t0 + kSearchSliceUs)) {  // e.g. after a reflow: rebuilt from idle
        if (!searchPending_) pendingKeep_ = true;
        searchPending_ = true;
        startSearchWork();
        noteSearchTime(t0);
        return;
    }
    if (searchPending_) {
        searchPending_ = false;
        finishSearch(pendingKeep_);
    } else {
        finishSearch(true);
    }
    noteSearchTime(t0);
}

void TerminalView::revealMatch(int index) {
    if (index < 0 || index >= searchCount()) return;
    const SearchMatch& m = matches_[index];
    const int rows = session_->rows();
    const long top = session_->topLine() - scrollOffset_;
    if (m.start.line >= top && m.end.line < top + rows) return;
    const long newTop = m.start.line - rows / 3;
    const long off = std::clamp<long>(session_->topLine() - newTop, 0, static_cast<long>(session_->scrollbackSize()));
    scrollBy(static_cast<int>(off) - scrollOffset_);
}

void TerminalView::grabTerminalFocus() {
    if (mode_ == Mode::Gl && gl_) gl_->grab_focus();
    else area_.grab_focus();
}

bool TerminalView::terminalHasFocus() const { return area_.has_focus() || (gl_ && gl_->has_focus()); }

// ---- M2 stage 3: live settings ----

void TerminalView::setFont(const std::string& family, int px) {
    if (family == opts_.fontFamily && px == opts_.fontPx) return;
    opts_.fontFamily = family;
    opts_.fontPx = std::max(0, px);
    zoomPx_ = 0;  // perf step 1: an explicit size replaces the zoom
    applyProfile();  // new painter, cell size and grid
    chooseMode();
    updateContent();
    requestFrame();
}

void TerminalView::zoomFont(int steps) {
    const int base = opts_.fontPx > 0 ? opts_.fontPx : autoFontPx_;
    if (base <= 0 || steps == 0) return;
    const int cur = zoomedFontPx(base, zoomPx_);
    const int want = zoomedFontPx(base, cur - base + steps);
    if (want == cur) return;  // at the limit (or a base outside the range, stepped further out)
    zoomPx_ = want - base;
    applyProfile();
    chooseMode();
    updateContent();
    requestFrame();
}

void TerminalView::resetFontZoom() {
    if (zoomPx_ == 0) return;
    zoomPx_ = 0;
    applyProfile();
    chooseMode();
    updateContent();
    requestFrame();
}

void TerminalView::setEffectsQuality(EffectsQuality q) {
    opts_.effectsQuality = q;
    qualityDemoted_ = false;  // an explicit choice; auto may demote again
    gov_.reset();
    probeTimer_.disconnect();
    updateQuality();
    if (w_ > 0) layoutGrid();
    fullRepaint_ = contentDirty_ = effectsSourceStale_ = true;
    updateContent();
    requestFrame();
    updateAnimation();
    signalBackend.emit(backendName());
}

void TerminalView::setScrollbackLines(long long lines) {
    opts_.scrollbackLines = lines;
    const size_t want = clampScrollbackLines(lines);
    // Review item 10 / PR #6 review N2: lowering it never drops history at once (a slip of the
    // spin button in Settings, or "100" typed for "10000", then back up, loses nothing, even in
    // a tab that keeps printing); the trim waits for commitScrollbackLimit(), which Settings
    // calls when its dialog is closed.
    if (want < session_->scrollbackSize()) {
        pendingSbLimit_ = static_cast<long long>(want);
        return;
    }
    pendingSbLimit_ = -1;
    applyScrollbackLimit(want);
}

void TerminalView::commitScrollbackLimit() {
    if (pendingSbLimit_ < 0) return;
    const size_t want = static_cast<size_t>(pendingSbLimit_);
    pendingSbLimit_ = -1;
    applyScrollbackLimit(want);
}

void TerminalView::applyScrollbackLimit(size_t want) {
    session_->setScrollbackLimit(want);
    scrollOffset_ = std::min(scrollOffset_, static_cast<int>(session_->scrollbackSize()));
    if (sel_.active() && sel_.start().line < session_->firstLine()) sel_.clear();
    if (!searchQuery_.empty()) refreshSearch();
    contentDirty_ = true;
    requestFrame();
}

void TerminalView::applyLiveExtras(const std::string& cursorShape, bool cursorBlink, int effects,
                                   const std::string& wordChars) {
    opts_.cursorShape = cursorShape;
    opts_.cursorBlink = cursorBlink;
    opts_.wordChars = wordChars;
    sel_.setWordChars(wordChars);
    if (effects != opts_.effects) {
        opts_.effects = effects;
        setEffects(effects < 0 ? profile_.effects : effects != 0);
    }
    applyColors();
    updateBlink();
    requestFrame();
}

void TerminalView::setFrame(int frame) {
    opts_.tube.frame = frame;
    setProfile(profile_.id);  // re-applies the tube overrides
}

void TerminalView::syncFunAudio() {
    RetroAudioConfig c;
    c.enabled = opts_.retroAudio;
    c.volume = opts_.retroVolume;
    parseKeyClickStyle(opts_.keyClick, c.keyClick);
    parseBellSound(opts_.bellSound, c.bell);
    c.crtSounds = opts_.crtSounds;
    RetroAudio::instance().configure(c);
}

void TerminalView::armScreensaverWatch() {
    saverIdle_.disconnect();
    if (opts_.screensaverMin <= 0) {
        fun_.wakeScreensaver();
        return;
    }
    saverIdle_ = Glib::signal_timeout().connect(sigc::mem_fun(*this, &TerminalView::onSaverIdle), 1000);
}

bool TerminalView::onSaverIdle() {
    bool reduced = false;
    if (auto s = Gtk::Settings::get_default())
        reduced = !s->property_gtk_enable_animations().get_value();
    fun_.setReducedMotion(reduced);
    if (fun_.idleDue(nowMs()) && visible_) {
        fun_.tick(nowMs());
        ensureFrameClock();
        signalFunChanged.emit();
    }
    return opts_.screensaverMin > 0;
}

void TerminalView::applyFunOptions(const ViewOptions& o) {
    opts_.retroAudio = o.retroAudio;
    opts_.retroVolume = o.retroVolume;
    opts_.keyClick = o.keyClick;
    opts_.bellSound = o.bellSound;
    opts_.crtSounds = o.crtSounds;
    opts_.channelStatic = o.channelStatic;
    opts_.cursorTrail = o.cursorTrail;
    opts_.screensaverMin = o.screensaverMin;
    bool reduced = false;
    if (auto s = Gtk::Settings::get_default())
        reduced = !s->property_gtk_enable_animations().get_value();
    fun_.setReducedMotion(reduced);
    fun_.setCursorTrail(opts_.cursorTrail);
    fun_.setChannelStatic(opts_.channelStatic);
    fun_.setScreensaverMinutes(opts_.screensaverMin);
    fun_.noteActivity(nowMs());
    syncFunAudio();
    armScreensaverWatch();
}

void TerminalView::startDegauss() {
    if (!effectsOn_) return;
    bool reduced = false;
    if (auto s = Gtk::Settings::get_default())
        reduced = !s->property_gtk_enable_animations().get_value();
    fun_.setReducedMotion(reduced);
    fun_.startDegauss(nowMs());
    RetroAudio::instance().playDegaussHum();
    noteUserActivity();
    if (fun_.animating()) {
        ensureFrameClock();
        signalFunChanged.emit();
    }
}

void TerminalView::startChannelStatic() {
    bool reduced = false;
    if (auto s = Gtk::Settings::get_default())
        reduced = !s->property_gtk_enable_animations().get_value();
    fun_.setReducedMotion(reduced);
    fun_.startChannelStatic(nowMs());
    if (fun_.animating()) {
        ensureFrameClock();
        signalFunChanged.emit();
    }
}

void TerminalView::noteUserActivity() {
    const bool wasSaver = fun_.screensaverActive();
    fun_.noteActivity(nowMs());
    if (wasSaver) signalFunChanged.emit();
}

void TerminalView::cellPixelOrigin(int& x, int& y, int& cellW, int& cellH) const {
    const int s = std::max(1, scale_);
    cellW = painter_ ? std::max(1, painter_->cellWidth() / s) : 8;
    cellH = painter_ ? std::max(1, painter_->cellHeight() / s) : 16;
    x = marginX_ / s;
    y = marginY_ / s;
}

}  // namespace lterm
