// SPDX-License-Identifier: GPL-3.0-or-later
#include "terminal_window.hpp"

#include "settings_style.hpp"
#include "settings_load.hpp"

#include "crt_animation.hpp"
#include "custom_profiles.hpp"
#include "fun_effects.hpp"
#include "grid_painter.hpp"
#include "retro_audio.hpp"

#include <gdk/gdkkeysyms.h>
#include <glib/gstdio.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <unistd.h>

#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <set>
#include <glib.h>
#include <sys/wait.h>

#ifndef LTERM_VERSION
#define LTERM_VERSION "unknown"
#endif

namespace lterm {

namespace {
std::vector<TerminalWindow*>& openWindows();
}

std::string settingsPath() {
    return Glib::build_filename(Glib::get_user_config_dir(), "lunduke-terminal", "settings.ini");
}

bool saveSettings(const ViewOptions& o, const std::string& path, std::string* error, std::string* warning) {
    Glib::KeyFile kf;
    if (warning) warning->clear();
    // Keep every other key, unless the file cannot be read as a key file (M2: Save then failed
    // for good). M3: warn, keep the unreadable text as <path>.corrupt and write a fresh file.
    if (Glib::file_test(path, Glib::FILE_TEST_EXISTS)) {
        try {
            kf.load_from_file(path, Glib::KEY_FILE_KEEP_COMMENTS);
        } catch (const Glib::Error& e) {
            std::string msg = path + " was not valid (" + e.what() + "); it was replaced";
            try {
                Glib::file_set_contents(path + ".corrupt", Glib::file_get_contents(path));
                msg += ", the old text is in " + path + ".corrupt";
            } catch (const Glib::Error&) {
            }
            if (warning) *warning = msg;
            std::fprintf(stderr, "lunduke-terminal: %s\n", msg.c_str());
            kf = Glib::KeyFile();
        }
    }
    try {
        const char* g = "terminal";
        auto drop = [&](const char* k) {
            if (kf.has_group(g) && kf.has_key(g, k)) kf.remove_key(g, k);
        };
        kf.set_string(g, "profile", o.profile);
        if (o.fontFamily.empty()) drop("font");
        else kf.set_string(g, "font", o.fontFamily);
        if (o.fontPx <= 0) drop("font-px");
        else kf.set_integer(g, "font-px", o.fontPx);
        kf.set_string(g, "effects-quality", effectsQualityName(o.effectsQuality));
        kf.set_int64(g, "scrollback-lines", static_cast<gint64>(o.scrollbackLines));
        if (o.tube.frame < 0) drop("frame");
        else kf.set_boolean(g, "frame", o.tube.frame > 0);
        if (o.scrollbar < 0) drop("scrollbar");
        else kf.set_string(g, "scrollbar", o.scrollbar > 0 ? "on" : "off");
        kf.set_boolean(g, "confirm-paste", o.confirmPaste);
        kf.set_integer(g, "effects-intensity", o.effectsIntensity);
        kf.set_boolean(g, "crt-animation", o.crtAnimation);
        kf.set_boolean(g, "retro-audio", o.retroAudio);
        kf.set_integer(g, "retro-volume", std::clamp(o.retroVolume, 0, 100));
        kf.set_string(g, "key-click", o.keyClick);
        kf.set_string(g, "bell-sound", o.bellSound);
        kf.set_boolean(g, "crt-sounds", o.crtSounds);
        kf.set_boolean(g, "channel-static", o.channelStatic);
        kf.set_boolean(g, "cursor-trail", o.cursorTrail);
        kf.set_integer(g, "screensaver-min", o.screensaverMin);
        const std::string dir = Glib::path_get_dirname(path);
        if (g_mkdir_with_parents(dir.c_str(), 0700) != 0) {
            if (error) *error = "cannot create " + dir;
            return false;
        }
        // Atomic: g_file_set_contents() writes a temporary file in the same directory, then
        // renames it over the old one, so a crash never leaves a half-written settings.ini.
        Glib::file_set_contents(path, kf.to_data());
        return true;
    } catch (const Glib::Error& e) {
        if (error) *error = e.what();
        return false;
    }
}

bool resetDeletedDefaultProfile(const std::string& path, const std::string& deletedId, std::string* error) {
    if (!Glib::file_test(path, Glib::FILE_TEST_IS_REGULAR)) return false;
    try {
        Glib::KeyFile kf;
        kf.load_from_file(path, Glib::KEY_FILE_KEEP_COMMENTS);
        if (!kf.has_group("terminal") || !kf.has_key("terminal", "profile") ||
            kf.get_string("terminal", "profile") != deletedId)
            return false;
        kf.set_string("terminal", "profile", kDefaultProfile);
        Glib::file_set_contents(path, kf.to_data());  // atomic, like saveSettings
        return true;
    } catch (const Glib::Error& e) {
        // An unreadable settings.ini is left alone; at start-up an unknown profile falls back to
        // the default anyway.
        if (error) *error = e.what();
        return false;
    }
}

namespace {
void monitorWorkArea(int& w, int& h) {
    w = h = 0;
    const auto display = Gdk::Display::get_default();
    if (!display) return;
    auto mon = display->get_primary_monitor();
    if (!mon && display->get_n_monitors() > 0) mon = display->get_monitor(0);
    if (!mon) return;
    Gdk::Rectangle r;
    mon->get_workarea(r);
    w = std::max(0, r.get_width());
    h = std::max(0, r.get_height());
}

// The work area in application pixels changes when a test flips the GDK scale, and a refit
// would then change the cell size and the grid. Remember the first real measurement. A
// launch at HiDPI already sees application pixels, which is the unit set_default_size uses.
void stableWorkArea(int& w, int& h) {
    static int cachedW = -1, cachedH = -1;
    if (cachedW < 0) {
        int mw = 0, mh = 0;
        monitorWorkArea(mw, mh);
        if (mw > 0 && mh > 0) {
            cachedW = mw;
            cachedH = mh;
        }
        w = mw;
        h = mh;
        return;
    }
    w = cachedW;
    h = cachedH;
}
}  // namespace

namespace {
// 1.1.0-7: pixel fonts (bitmap strikes, or outline "pixel" fonts drawn on a fixed grid) are only
// crisp at whole multiples of that grid, so the screen clamp shrinks them in whole divisions.
bool pixelFontFamily(const std::string& family) {
    std::string f = family;
    if (f.size() >= 2 && f.front() == '"' && f.back() == '"') f = f.substr(1, f.size() - 2);
    std::string lower;
    for (unsigned char c : f) lower += static_cast<char>(std::tolower(c));
    static const char* const kPixel[] = {"c-64", "atari800", "atari", "amiga", "terminus", "proggytiny",
                                         "proggytinytt", "proggyclean", "proggysquare"};
    for (const char* p : kPixel)
        if (lower == p) return true;
    if (lower.rfind("px ", 0) == 0 || lower.rfind("pxplus ", 0) == 0 || lower.rfind("px437 ", 0) == 0) return true;
    // Bitmap strikes (fonts-terminus-otb and friends) are pixel fonts whatever they are called.
    FcPattern* pat = FcPatternCreate();
    if (!pat) return false;
    FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(f.c_str()));
    FcConfigSubstitute(nullptr, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res = FcResultNoMatch;
    FcPattern* m = FcFontMatch(nullptr, pat, &res);
    bool bitmap = false;
    if (m) {
        FcBool outline = FcTrue;
        FcChar8* got = nullptr;
        // Only trust the answer when fontconfig really found this family.
        if (FcPatternGetString(m, FC_FAMILY, 0, &got) == FcResultMatch && got) {
            std::string g = reinterpret_cast<const char*>(got), gl;
            for (unsigned char c : g) gl += static_cast<char>(std::tolower(c));
            if (gl == lower && FcPatternGetBool(m, FC_OUTLINE, 0, &outline) == FcResultMatch) bitmap = !outline;
        }
        FcPatternDestroy(m);
    }
    FcPatternDestroy(pat);
    return bitmap;
}
}  // namespace

LaunchChrome launchChrome(int menubarPx) {
    LaunchChrome c;
    c.menubarPx = menubarPx < 0 ? kMenubarAllowancePx : menubarPx;
    return c;
}

LaunchGrid launchGrid(const Profile& profile, const std::string& family, int fontPx, bool effectsOn, int scale,
                      const LaunchChrome& chrome) {
    const int s = std::max(1, scale);
    int px = fontPx;
    if (px < 1) px = profile.fontPx > 0 ? profile.fontPx : 16;
    const std::string face = family.empty() ? std::string("Monospace") : family;
    GridPainter painter(face, px, s);
    int workW = 0, workH = 0;
    stableWorkArea(workW, workH);
    // 1.1.0-7: the limit is for the terminal area, so take the chrome around it off the work
    // area first: the menubar above it, the WM titlebar and borders around the window, and a
    // so a new window never fills the screen edge to edge.
    int maxW = 0, maxH = 0;
    if (workW > 0 && workH > 0) {
        const int menu = std::max(0, chrome.menubarPx);
        const int byChromeW = workW - chrome.frameWPx - chrome.marginPx;
        const int byChromeH = workH - menu - chrome.frameHPx - chrome.marginPx;
        const int comfortW = workW * chrome.comfortPercent / 100 - chrome.frameWPx;
        const int comfortH = workH * chrome.comfortPercent / 100 - chrome.frameHPx - menu;
        maxW = std::max(1, std::min(byChromeW, comfortW));
        maxH = std::max(1, std::min(byChromeH, comfortH));
    }
    const bool pixelFont = pixelFontFamily(face);
    LaunchGrid out;
    out.cols = profile.termCols > 0 ? profile.termCols : kDefaultCols;
    out.rows = profile.termRows > 0 ? profile.termRows : kDefaultRows;
    out.scale = s;
    // layoutGrid takes the inset from frameGeometry on the finished window, which caps it at a
    // quarter of the shorter side. Start from the profile's frame size and repeat until the
    // inset the window will actually use is the one it was sized for. The cell box is stretched
    // (retro profiles) so this window is 4:3 and still holds exactly out.cols x out.rows, then
    // shrunk so the window fits the work area.
    int inset = 0;
    if (effectsOn && profile.fx.frame && profile.fx.frameSize > 0)
        inset = static_cast<int>(std::ceil(profile.fx.frameSize));
    for (int n = 0; n < 4; ++n) {
        const CellBox box = fitCellBox(painter.cellWidth(), painter.cellHeight(), s, out.cols, out.rows,
                                       profile.marginMinPx, profile.marginFrac, inset, profile.crtAspect, maxW, maxH,
                                       pixelFont);
        out.cellW = box.cellW;
        out.cellH = box.cellH;
        out.window = windowSizeForGrid(out.cols, out.rows, box.cellW, box.cellH, s, profile.marginMinPx,
                                       profile.marginFrac, inset);
        int next = 0;
        if (effectsOn && profile.fx.frame && profile.fx.frameSize > 0) {
            EffectParams fx = profile.fx;
            fx.pixelScale = 1.0f;
            next = static_cast<int>(std::ceil(frameGeometry(fx, out.window.width, out.window.height).inset));
        }
        if (next == inset) break;
        inset = next;
    }
    if (out.window.width < 1) out.window.width = 640;
    if (out.window.height < 1) out.window.height = 480;
    if (maxW > 0 && out.window.width > maxW) out.window.width = maxW;
    if (maxH > 0 && out.window.height > maxH) out.window.height = maxH;
    return out;
}

WindowSize defaultWindowSize(const ViewOptions& opts) {
    const Profile* found = findProfile(opts.profile);
    if (!found) found = findProfile(kDefaultProfile);
    Profile profile = found ? *found : Profile{};
    applyTubeOverrides(profile, opts.tube);
    const bool effectsOn = opts.effects < 0 ? profile.effects : opts.effects != 0;
    const FontPick pick = resolveViewFont(profile, opts.fontFamily);
    int px = opts.fontPx > 0 ? opts.fontPx : pick.px;
    if (opts.fontScale > 0 && opts.fontScale != 1.0) px = std::max(4, static_cast<int>(std::lround(px * opts.fontScale)));
    // Scale 1: set_default_size is in logical pixels. The view asks for the same grid at its
    // own GDK scale, so the rows and columns do not change on a HiDPI monitor.
    return launchGrid(profile, pick.family, px, effectsOn, 1, launchChrome(opts.menubar ? -1 : 0)).window;
}

WindowSize defaultClientSize(const ViewOptions& opts, int menubarPx) {
    WindowSize s = defaultWindowSize(opts);
    s.height += std::max(0, menubarPx);
    return s;
}

// ---------------------------------------------------------------------------------------------

TerminalWindow::TerminalWindow(const ViewOptions& opts, const std::string& title)
    : opts_(opts), baseTitle_(title) {
    settingsFile = settingsPath();
    openWindows().push_back(this);
    set_title(baseTitle_);
    add_events(Gdk::VISIBILITY_NOTIFY_MASK | Gdk::STRUCTURE_MASK);
    // F10 opens a menubar in GTK by default; terminal programs (mc, htop) need it.
    if (auto s = Gtk::Settings::get_default()) s->property_gtk_menu_bar_accel() = "";

    // Search bar (Ctrl+Shift+F): Enter = older match, Shift+Enter = newer, Escape closes.
    entry_.set_placeholder_text("Search scrollback");
    entry_.set_width_chars(28);
    prev_.set_image_from_icon_name("go-up-symbolic");
    prev_.set_tooltip_text("Older match (Enter)");
    next_.set_image_from_icon_name("go-down-symbolic");
    next_.set_tooltip_text("Newer match (Shift+Enter)");
    closeSearch_.set_image_from_icon_name("window-close-symbolic");
    closeSearch_.set_relief(Gtk::RELIEF_NONE);
    closeSearch_.set_tooltip_text("Close (Escape)");
    for (Gtk::Widget* w : std::initializer_list<Gtk::Widget*>{&case_, &word_, &regex_, &prev_, &next_, &closeSearch_})
        w->set_can_focus(false);
    count_.set_width_chars(14);
    searchBox_.set_border_width(3);
    searchBox_.pack_start(entry_, false, false);
    searchBox_.pack_start(prev_, false, false);
    searchBox_.pack_start(next_, false, false);
    searchBox_.pack_start(case_, false, false);
    searchBox_.pack_start(word_, false, false);
    searchBox_.pack_start(regex_, false, false);
    searchBox_.pack_start(count_, false, false);
    searchBox_.pack_end(closeSearch_, false, false);
    searchBox_.set_no_show_all(true);
    for (Gtk::Widget* w : std::initializer_list<Gtk::Widget*>{&entry_, &prev_, &next_, &case_, &word_, &regex_, &count_,
                                                             &closeSearch_})
        w->show();

    entry_.signal_search_changed().connect(sigc::mem_fun(*this, &TerminalWindow::runSearch));
    case_.signal_toggled().connect(sigc::mem_fun(*this, &TerminalWindow::runSearch));
    word_.signal_toggled().connect(sigc::mem_fun(*this, &TerminalWindow::runSearch));
    regex_.signal_toggled().connect(sigc::mem_fun(*this, &TerminalWindow::runSearch));
    entry_.signal_activate().connect([this] {
        if (auto* v = currentView()) v->searchStep(true);
    });
    entry_.signal_key_press_event().connect(
        [this](GdkEventKey* ev) {
            if ((ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) && (ev->state & GDK_SHIFT_MASK)) {
                if (auto* v = currentView()) v->searchStep(false);
                return true;
            }
            return false;
        },
        false);
    entry_.signal_stop_search().connect(sigc::mem_fun(*this, &TerminalWindow::hideSearch));
    prev_.signal_clicked().connect([this] {
        if (auto* v = currentView()) v->searchStep(true);
    });
    next_.signal_clicked().connect([this] {
        if (auto* v = currentView()) v->searchStep(false);
    });
    closeSearch_.signal_clicked().connect(sigc::mem_fun(*this, &TerminalWindow::hideSearch));

    buildMenubar();
    menubar_.set_no_show_all(true);
    if (opts_.menubar) menubar_.show();
    else menubar_.hide();
    // The CRT animation layer: drawn over the glass only while an animation runs, and never
    // takes input.
    animArea_.set_no_show_all(true);
    animArea_.set_can_focus(false);
    animArea_.set_hexpand(true);
    animArea_.set_vexpand(true);
    animArea_.signal_draw().connect(sigc::mem_fun(*this, &TerminalWindow::onAnimDraw));
    overlay_.add_overlay(animArea_);
    overlay_.set_overlay_pass_through(animArea_, true);
    funArea_.set_can_focus(false);
    funArea_.set_hexpand(true);
    funArea_.set_vexpand(true);
    funArea_.signal_draw().connect(sigc::mem_fun(*this, &TerminalWindow::onFunDraw));
    overlay_.add_overlay(funArea_);
    overlay_.set_overlay_pass_through(funArea_, true);
    overlay_.set_hexpand(true);
    overlay_.set_vexpand(true);
    vbox_.pack_start(menubar_, false, false);
    vbox_.pack_start(overlay_, true, true);
    vbox_.pack_start(searchBox_, false, false);
    add(vbox_);

    signal_key_press_event().connect(sigc::mem_fun(*this, &TerminalWindow::handleKey), false);

    // Pause the effects animation when the window is inactive, iconified or fully covered.
    property_is_active().signal_changed().connect([this] {
        updateVisibility();
        if (is_active()) set_urgency_hint(false);
    });
    signal_window_state_event().connect([this](GdkEventWindowState* e) {
        iconified_ = (e->new_window_state & (GDK_WINDOW_STATE_ICONIFIED | GDK_WINDOW_STATE_WITHDRAWN)) != 0;
        fullscreen_ = (e->new_window_state & GDK_WINDOW_STATE_FULLSCREEN) != 0;
        const int managed = GDK_WINDOW_STATE_MAXIMIZED | GDK_WINDOW_STATE_FULLSCREEN;
        if (e->changed_mask & managed) {
            const bool nowManaged = (e->new_window_state & managed) != 0;
            if (nowManaged && !managedState_) {
                // Some window managers resize before reporting that the window is maximized
                // or fullscreen. That earlier resize was not chosen by the user.
                if (resizeCandidateAtUs_ > 0 &&
                    g_get_monotonic_time() - resizeCandidateAtUs_ <= 1500 * 1000 &&
                    isExpandedSize(fullscreen_)) {
                    userSized_ = resizeCandidatePreviousUserSized_;
                    normalW_ = resizeCandidatePreviousW_;
                    normalH_ = resizeCandidatePreviousH_;
                }
            }
            if (nowManaged) {
                restorePending_ = false;
            } else if (managedState_) {
                // The restored configure event may also arrive before or after this state event.
                restorePending_ = normalW_ > 0 && (lastW_ != normalW_ || lastH_ != normalH_);
            }
            managedState_ = nowManaged;
            resizeCandidateAtUs_ = 0;
        }
        updateVisibility();
        syncMenus();
        return false;
    });
    signal_visibility_notify_event().connect([this](GdkEventVisibility* e) {
        obscured_ = e->state == GDK_VISIBILITY_FULLY_OBSCURED;
        updateVisibility();
        return false;
    });
    signal_map_event().connect([this](GdkEventAny*) {
        mapped_ = true;
        updateVisibility();
        if (!warmedUp_) {
            warmedUp_ = true;
            if (animationWanted()) {
                startAnimation(Anim::WarmUp);
                RetroAudio::instance().playCrtThunk();
            }
        }
        return false;
    });
    signal_unmap_event().connect([this](GdkEventAny*) {
        mapped_ = false;
        updateVisibility();
        return false;
    });
    vbox_.show();
    overlay_.show();
}

TerminalWindow::~TerminalWindow() {
    closing_ = true;
    reloadTimer_.disconnect();
    if (dirMonitor_) dirMonitor_->cancel();
    if (profilesMonitor_) profilesMonitor_->cancel();
    auto& ow = openWindows();
    ow.erase(std::remove(ow.begin(), ow.end(), this), ow.end());
    animTimer_.disconnect();
    funTimer_.disconnect();
    resizeHudTimer_.disconnect();
    hudUnsuppress_.disconnect();
    dropSettingsIdle_.disconnect();
    dropGalleryIdle_.disconnect();
    settings_.reset();
    gallery_.reset();
    if (view_) {
        overlay_.remove();
        view_.reset();  // hangs up the shell
    }
}

TerminalView* TerminalWindow::start() {
    if (view_ || closing_) return nullptr;
    view_ = std::make_unique<TerminalView>(opts_);
    TerminalView* v = view_.get();
    v->signalTitle.connect(sigc::mem_fun(*this, &TerminalWindow::onTerminalTitle));
    // The child exited (and is not held): close the window. Deferred, because this is emitted
    // from inside the view (its child watch or key handler).
    v->signalChildExited.connect(sigc::mem_fun(*this, &TerminalWindow::closeLater));
    v->signalExitStatus.connect([this](int status) {
        char t[64];
        if (WIFSIGNALED(status)) std::snprintf(t, sizeof t, "[killed: signal %d] ", WTERMSIG(status));
        else std::snprintf(t, sizeof t, "[exited: %d] ", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        termTitle_ = t + (termTitle_.empty() ? baseTitle_ : termTitle_);
        updateTitle();
    });
    v->signalBell.connect([this] {
        if (!is_active()) set_urgency_hint(true);
    });
    // PR #9 review: only a changed line is printed, so the font zoom (which rebuilds the painter
    // and re-runs chooseMode()) does not repeat the renderer line on every step.
    v->signalBackend.connect([last = v->backendName()](const std::string& b) mutable {
        if (b == last) return;
        last = b;
        std::fprintf(stderr, "lunduke-terminal: %s\n", b.c_str());
    });
    v->signalSearchChanged.connect(sigc::mem_fun(*this, &TerminalWindow::updateSearchStatus));
    v->signalSettingsRequested.connect(sigc::mem_fun(*this, &TerminalWindow::showSettings));
    v->signalNewWindowRequested.connect(sigc::mem_fun(*this, &TerminalWindow::openNewWindow));
    v->signalFindRequested.connect(sigc::mem_fun(*this, &TerminalWindow::showSearch));
    v->signalFullscreenRequested.connect(sigc::mem_fun(*this, &TerminalWindow::toggleFullscreen));
    v->signalMenubarRequested.connect([this](bool shown) { setMenubarShown(shown); });
    v->signalStateChanged.connect(sigc::mem_fun(*this, &TerminalWindow::syncMenus));
    v->signalFunChanged.connect(sigc::mem_fun(*this, &TerminalWindow::syncFunOverlay));
    v->signalGridResized.connect(sigc::mem_fun(*this, &TerminalWindow::onGridResized));
    v->signalProfileSwitched.connect(sigc::mem_fun(*this, &TerminalWindow::onProfileSwitched));
    v->isMenubarShown = [this] { return menubarShown(); };
    v->isFullscreen = [this] { return fullscreen_; };
    startSettingsMonitor();
    v->signalPasteConfirmOff.connect([this] {
        opts_.confirmPaste = false;
        std::string err, warn;
        saveSettings(opts_, settingsFile, &err, &warn);
    });
    overlay_.add(*v);
    v->show();
    funArea_.show();
    if (!v->start()) {
        std::fprintf(stderr, "lunduke-terminal: could not start the shell\n");
        overlay_.remove();
        view_.reset();
        hide();
        return nullptr;
    }
    updateVisibility();
    syncMenus();
    fillSubmenus();
    v->grabTerminalFocus();
    return v;
}

std::string TerminalWindow::runningJobs() const { return view_ ? view_->foregroundJob() : std::string(); }

std::vector<std::string> TerminalWindow::newWindowArgv() const {
    std::string self = "lunduke-terminal";
    if (gchar* exe = g_file_read_link("/proc/self/exe", nullptr)) {
        self = exe;
        g_free(exe);
    }
    std::vector<std::string> argv{self};
    if (view_) {
        argv.push_back("--profile");
        argv.push_back(view_->profile().id);
        // ... in the directory of the shell, like a new tab in other terminals.
        const pid_t pid = view_->childPid();
        if (pid > 0) {
            if (gchar* cwd = g_file_read_link(("/proc/" + std::to_string(pid) + "/cwd").c_str(), nullptr)) {
                argv.push_back("--working-directory");
                argv.push_back(cwd);
                g_free(cwd);
            }
        }
    } else {
        argv.push_back("--profile");
        argv.push_back(opts_.profile);
    }
    return argv;
}

void TerminalWindow::openNewWindow() {
    const std::vector<std::string> argv = newWindowArgv();
    if (spawnHook) {
        spawnHook(argv);
        return;
    }
    std::vector<gchar*> cargv;
    for (const auto& a : argv) cargv.push_back(const_cast<gchar*>(a.c_str()));
    cargv.push_back(nullptr);
    GError* err = nullptr;
    // The new window is its own process: it must not inherit this one's PTY or descriptors.
    if (!g_spawn_async(nullptr, cargv.data(), nullptr, G_SPAWN_DEFAULT, nullptr, nullptr, nullptr, &err) && err) {
        std::fprintf(stderr, "lunduke-terminal: new window: %s\n", err->message);
        g_error_free(err);
    }
}

void TerminalWindow::confirm(const std::string& question, const std::string& action, std::function<void()> yes) {
    if (confirmHook) {
        if (confirmHook(question)) yes();
        return;
    }
    // PR #6 review N4: a second close request while a question is open keeps the first one
    // (it is raised again).
    if (confirmDialog_ && confirmDialog_->get_visible()) {
        confirmDialog_->present();
        return;
    }
    confirmDialog_ = std::make_unique<Gtk::MessageDialog>(*this, question, false, Gtk::MESSAGE_QUESTION,
                                                          Gtk::BUTTONS_NONE, true);
    confirmDialog_->set_secondary_text("Closing ends it.");
    confirmDialog_->add_button("_Cancel", Gtk::RESPONSE_CANCEL);
    confirmDialog_->add_button(action, Gtk::RESPONSE_ACCEPT);
    confirmDialog_->set_default_response(Gtk::RESPONSE_CANCEL);
    confirmDialog_->signal_response().connect([this, yes](int r) {
        confirmDialog_->hide();
        Glib::signal_idle().connect_once(sigc::mem_fun(*this, &TerminalWindow::dropConfirmDialog));
        if (r == Gtk::RESPONSE_ACCEPT) yes();
    });
    confirmDialog_->show();
}

void TerminalWindow::dropConfirmDialog() {
    if (confirmDialog_ && !confirmDialog_->get_visible()) confirmDialog_.reset();
}

void TerminalWindow::requestClose() {
    if (!view_ || poweringOff()) return;
    const std::string job = runningJobs();
    if (job.empty()) {
        closeTerminal();
        return;
    }
    confirm("Close this window? \"" + job + "\" is still running.", "Close _Window", [this] { closeTerminal(); });
}

bool TerminalWindow::on_delete_event(GdkEventAny* ev) {
    if (poweringOff()) return true;  // already closing
    if (closeConfirmed_ || runningJobs().empty()) {
        if (ev && animationWanted() && mapped_) {
            closeTerminal();  // the power-off first; the window goes when it is done
            return true;
        }
        return ev ? Gtk::Window::on_delete_event(ev) : false;
    }
    confirm("Close this window? Still running: " + runningJobs() + ".", "Close _Window", [this] {
        closeConfirmed_ = true;
        if (confirmHook) return;  // tests: the delete event's caller sees "go ahead"
        closeTerminal();
    });
    if (confirmHook && closeConfirmed_) return false;
    return true;  // keep the window (the dialog decides)
}

void TerminalWindow::closeLater() {
    // mem_fun on the window (a sigc::trackable): the idle callback is dropped if the window
    // goes first.
    Glib::signal_idle().connect_once(sigc::mem_fun(*this, &TerminalWindow::closeTerminal));
}

void TerminalWindow::closeTerminal() {
    if (closing_ || poweringOff()) return;
    if (view_ && mapped_ && get_visible() && animationWanted()) {
        startAnimation(Anim::PowerOff);
        return;
    }
    finishClose();
}

void TerminalWindow::finishClose() {
    if (closing_) return;
    closing_ = true;
    animTimer_.disconnect();
    anim_ = Anim::None;
    animArea_.hide();
    if (view_) {
        overlay_.remove();
        view_.reset();  // the view's destructor hangs up its shell (without waiting)
    }
    hide();  // ends Gtk::Application::run
}

void TerminalWindow::onTerminalTitle(const std::string& t) {
    termTitle_ = t;
    updateTitle();
}

void TerminalWindow::updateVisibility() {
    if (!view_) return;
    const bool shown = mapped_ && !iconified_ && !obscured_;
    view_->setWindowVisible(shown);
    view_->setWindowActive(is_active());
}

void TerminalWindow::updateTitle() {
    if (termTitle_.empty()) set_title(baseTitle_);
    else set_title(termTitle_ + " - Lunduke Terminal");
}

// ---- menus ----

namespace {
// Menubar items have no mnemonics: Alt+letter belongs to the program in the terminal.
Gtk::MenuItem* item(Gtk::Menu& m, const char* label, guint key = 0, Gdk::ModifierType mods = Gdk::ModifierType(0)) {
    auto* i = Gtk::manage(new Gtk::MenuItem(label));
    if (key)
        if (auto* l = dynamic_cast<Gtk::AccelLabel*>(i->get_child())) l->set_accel(key, mods);
    m.append(*i);
    return i;
}
Gtk::CheckMenuItem* check(Gtk::Menu& m, const char* label, guint key = 0, Gdk::ModifierType mods = Gdk::ModifierType(0)) {
    auto* i = Gtk::manage(new Gtk::CheckMenuItem(label));
    if (key)
        if (auto* l = dynamic_cast<Gtk::AccelLabel*>(i->get_child())) l->set_accel(key, mods);
    m.append(*i);
    return i;
}
void separator(Gtk::Menu& m) { m.append(*Gtk::manage(new Gtk::SeparatorMenuItem)); }
Gtk::Menu& topMenu(Gtk::MenuBar& bar, const char* label) {
    auto* top = Gtk::manage(new Gtk::MenuItem(label));
    auto* menu = Gtk::manage(new Gtk::Menu);
    top->set_submenu(*menu);
    bar.append(*top);
    return *menu;
}
const Gdk::ModifierType kCtrlShift = Gdk::CONTROL_MASK | Gdk::SHIFT_MASK;
}  // namespace

void TerminalWindow::buildMenubar() {
    Gtk::Menu& file = topMenu(menubar_, "File");
    item(file, "New Window", GDK_KEY_N, kCtrlShift)->signal_activate().connect(sigc::mem_fun(*this, &TerminalWindow::openNewWindow));
    item(file, "Save Scrollback...", GDK_KEY_S, Gdk::CONTROL_MASK | Gdk::SHIFT_MASK | Gdk::MOD1_MASK)
        ->signal_activate()
        .connect(sigc::mem_fun(*this, &TerminalWindow::saveScrollback));
    separator(file);
    item(file, "Close Window", GDK_KEY_W, kCtrlShift)->signal_activate().connect(sigc::mem_fun(*this, &TerminalWindow::requestClose));

    Gtk::Menu& edit = topMenu(menubar_, "Edit");
    miCopy_ = item(edit, "Copy", GDK_KEY_C, kCtrlShift);
    miCopy_->signal_activate().connect([this] {
        if (view_) view_->copyClipboard();
    });
    item(edit, "Paste", GDK_KEY_V, kCtrlShift)->signal_activate().connect([this] {
        if (view_) view_->pasteClipboard(false);
    });
    item(edit, "Select All in Window", GDK_KEY_A, kCtrlShift)->signal_activate().connect([this] {
        if (view_) view_->selectAllInWindow();
    });
    item(edit, "Select All in Buffer", GDK_KEY_A, Gdk::CONTROL_MASK | Gdk::SHIFT_MASK | Gdk::MOD1_MASK)
        ->signal_activate()
        .connect([this] {
            if (view_) view_->selectAllInBuffer();
        });
    separator(edit);
    item(edit, "Find...", GDK_KEY_F, kCtrlShift)->signal_activate().connect(sigc::mem_fun(*this, &TerminalWindow::showSearch));
    separator(edit);
    item(edit, "Preferences...", GDK_KEY_S, kCtrlShift)->signal_activate().connect(sigc::mem_fun(*this, &TerminalWindow::showSettings));
    edit.signal_show().connect(sigc::mem_fun(*this, &TerminalWindow::syncMenus));

    Gtk::Menu& viewMenu = topMenu(menubar_, "View");
    miMenubar_ = check(viewMenu, "Show Menubar");
    miMenubar_->signal_toggled().connect([this] {
        if (!syncing_) setMenubarShown(miMenubar_->get_active());
    });
    miFullscreen_ = check(viewMenu, "Fullscreen", GDK_KEY_F11);
    miFullscreen_->signal_toggled().connect([this] {
        if (!syncing_ && miFullscreen_->get_active() != fullscreen_) toggleFullscreen();
    });
    separator(viewMenu);
    item(viewMenu, "Zoom In", GDK_KEY_plus, Gdk::CONTROL_MASK)->signal_activate().connect([this] {
        if (view_) view_->zoomFont(1);
    });
    item(viewMenu, "Zoom Out", GDK_KEY_minus, Gdk::CONTROL_MASK)->signal_activate().connect([this] {
        if (view_) view_->zoomFont(-1);
    });
    item(viewMenu, "Normal Size", GDK_KEY_0, Gdk::CONTROL_MASK)->signal_activate().connect([this] {
        if (view_) view_->resetFontZoom();
    });
    separator(viewMenu);
    miDegauss_ = item(viewMenu, "Degauss", GDK_KEY_D, kCtrlShift);
    miDegauss_->signal_activate().connect(sigc::mem_fun(*this, &TerminalWindow::degauss));
    item(viewMenu, "Profile Gallery...")->signal_activate().connect(sigc::mem_fun(*this, &TerminalWindow::showProfileGallery));
    separator(viewMenu);
    miEffects_ = check(viewMenu, "CRT Effects", GDK_KEY_E, kCtrlShift);
    miEffects_->signal_toggled().connect([this] {
        if (!syncing_ && view_ && miEffects_->get_active() != view_->effectsOn()) view_->setEffects(miEffects_->get_active());
    });
    auto* intensity = Gtk::manage(new Gtk::MenuItem("Effects Intensity"));
    intensity->set_submenu(intensityMenu_);
    viewMenu.append(*intensity);
    viewMenu.signal_show().connect(sigc::mem_fun(*this, &TerminalWindow::syncMenus));
    viewMenu.signal_show().connect(sigc::mem_fun(*this, &TerminalWindow::fillSubmenus));

    Gtk::Menu& term = topMenu(menubar_, "Terminal");
    auto* prof = Gtk::manage(new Gtk::MenuItem("Profile"));
    prof->set_submenu(profileMenu_);
    term.append(*prof);
    item(term, "Next Profile", GDK_KEY_P, kCtrlShift)->signal_activate().connect([this] {
        if (view_) view_->setProfile(nextProfileId(view_->profile().id));
    });
    term.signal_show().connect(sigc::mem_fun(*this, &TerminalWindow::syncMenus));
    term.signal_show().connect(sigc::mem_fun(*this, &TerminalWindow::fillSubmenus));

    Gtk::Menu& help = topMenu(menubar_, "Help");
    item(help, "About Lunduke Terminal")->signal_activate().connect(sigc::mem_fun(*this, &TerminalWindow::showAbout));
    menubar_.show_all();
    if (!opts_.menubar) menubar_.hide();
    syncMenus();
}

void TerminalWindow::syncMenus() {
    if (syncing_) return;
    syncing_ = true;
    if (miMenubar_) miMenubar_->set_active(menubar_.get_visible());
    if (miFullscreen_) miFullscreen_->set_active(fullscreen_);
    if (view_) {
        if (miEffects_) miEffects_->set_active(view_->effectsOn());
        if (miCopy_) miCopy_->set_sensitive(view_->hasSelection());
    }
    syncing_ = false;
}

void TerminalWindow::fillSubmenus() {
    // Rebuilt only when their parent menu opens: never from inside one of their own handlers.
    if (!view_) return;
    fillProfileMenu(profileMenu_, view_->profile().id, [this](const std::string& id) {
        if (view_) view_->setProfile(id);
    });
    fillIntensityMenu(intensityMenu_, view_->effectsIntensity(), [this](int pct) {
        if (view_) view_->setEffectsIntensity(pct);
    });
}

void TerminalWindow::setMenubarShown(bool shown, bool save) {
    if (shown == menubar_.get_visible()) {
        syncMenus();
        return;
    }
    suppressResizeHudBriefly();
    if (shown) menubar_.show();
    else menubar_.hide();
    opts_.menubar = shown;
    syncMenus();
    if (!save) return;
    // Remembered for new windows (only this key changes).
    try {
        Glib::KeyFile kf;
        if (Glib::file_test(settingsFile, Glib::FILE_TEST_EXISTS)) kf.load_from_file(settingsFile, Glib::KEY_FILE_KEEP_COMMENTS);
        kf.set_boolean("terminal", "menubar", shown);
        const std::string dir = Glib::path_get_dirname(settingsFile);
        g_mkdir_with_parents(dir.c_str(), 0700);
        Glib::file_set_contents(settingsFile, kf.to_data());
    } catch (const Glib::Error& e) {
        std::fprintf(stderr, "lunduke-terminal: %s: %s\n", settingsFile.c_str(), e.what().c_str());
    }
}

int TerminalWindow::menubarHeight() {
    if (!opts_.menubar) return 0;
    int minH = 0, natH = 0;
    menubar_.get_preferred_height(minH, natH);
    return natH;
}

void TerminalWindow::showAbout() {
    Gtk::AboutDialog d;
    d.set_transient_for(*this);
    d.set_program_name("Lunduke Terminal");
    d.set_version(LTERM_VERSION);
    d.set_logo_icon_name("org.lunduke.LundukeTerminal");
    d.set_comments("A terminal with CRT effects, for LCOS.");
    d.set_license_type(Gtk::LICENSE_GPL_3_0);
    d.set_website("https://github.com/BryanLunduke/Lunduke-Term");
    d.run();
}

// ---- CRT warm-up and power-off ----

bool TerminalWindow::animationWanted() const {
    if (!opts_.crtAnimation || !view_ || !view_->effectsOn()) return false;
    // Reduce motion: the desktop's "enable animations" switch turns it off too.
    if (auto s = Gtk::Settings::get_default())
        if (!s->property_gtk_enable_animations().get_value()) return false;
    return true;
}

void TerminalWindow::startAnimation(Anim a) {
    anim_ = a;
    animT_ = 0;
    animStartUs_ = g_get_monotonic_time();
    animArea_.show();
    animArea_.queue_draw();
    animTimer_.disconnect();
    animTimer_ = Glib::signal_timeout().connect(sigc::mem_fun(*this, &TerminalWindow::onAnimTick), 16);
}

bool TerminalWindow::onAnimTick() {
    const double ms = crtAnimationMs(anim_ == Anim::WarmUp ? CrtAnimation::WarmUp : CrtAnimation::PowerOff);
    animT_ = std::min(1.0, (g_get_monotonic_time() - animStartUs_) / 1000.0 / ms);
    animArea_.queue_draw();
    if (animT_ < 1.0) return true;
    const Anim done = anim_;
    anim_ = Anim::None;
    animArea_.hide();
    if (done == Anim::PowerOff) Glib::signal_idle().connect_once(sigc::mem_fun(*this, &TerminalWindow::finishClose));
    return false;
}

bool TerminalWindow::onAnimDraw(const Cairo::RefPtr<Cairo::Context>& cr) {
    if (anim_ == Anim::None || !view_) return false;
    int gx = 0, gy = 0, gw = 0, gh = 0;
    view_->glassRect(gx, gy, gw, gh);
    int dx = 0, dy = 0;
    if (view_->drawWidget().translate_coordinates(animArea_, 0, 0, dx, dy)) {
        gx += dx;
        gy += dy;
    }
    Rgb c = view_->phosphorColor();
    drawCrtAnimation(cr->cobj(), anim_ == Anim::WarmUp ? CrtAnimation::WarmUp : CrtAnimation::PowerOff, animT_, gx, gy, gw,
                     gh, c);
    return true;
}

// ---- search ----

void TerminalWindow::showSearch() {
    if (!searchBox_.get_visible()) suppressResizeHudBriefly();
    searchBox_.show();
    entry_.grab_focus();
    entry_.select_region(0, -1);
    runSearch();
}

void TerminalWindow::hideSearch() {
    if (searchBox_.get_visible()) suppressResizeHudBriefly();
    searchBox_.hide();
    if (view_) {
        view_->clearSearch();
        view_->grabTerminalFocus();
    }
}

SearchOptions TerminalWindow::searchOptions() const {
    SearchOptions opt;
    opt.caseSensitive = case_.get_active();
    opt.wholeWord = word_.get_active();
    opt.regex = regex_.get_active();
    if (view_) opt.wordChars = view_->options().wordChars;
    return opt;
}

void TerminalWindow::runSearch() {
    if (!searchShown()) return;
    if (auto* v = currentView()) {
        const SearchOptions opt = searchOptions();
        v->prepareSearch(opt);  // start the cache even before the first letter
        v->setSearch(entry_.get_text(), opt);
    }
    updateSearchStatus();
}

void TerminalWindow::updateSearchStatus() {
    TerminalView* v = currentView();
    if (!v || entry_.get_text().empty()) {
        count_.set_text("");
        return;
    }
    if (v->searchPending()) {
        count_.set_text("Searching\u2026");
        return;
    }
    if (!v->searchPatternOk()) {
        count_.set_text("Invalid regex");
        entry_.get_style_context()->add_class("error");
        return;
    }
    entry_.get_style_context()->remove_class("error");
    if (v->searchCount() == 0) {
        count_.set_text("No matches");
        return;
    }
    char t[64];
    std::snprintf(t, sizeof t, "%d of %d%s", v->searchIndex() + 1, v->searchCount(), v->searchCount() >= 10000 ? "+" : "");
    count_.set_text(t);
}

bool TerminalWindow::saveScrollbackTo(const std::string& path, bool html) {
    if (!view_) return false;
    const std::string text = view_->exportScrollback(html);
    try {
        Glib::file_set_contents(path, text);
        return true;
    } catch (const Glib::Error& e) {
        std::fprintf(stderr, "lunduke-terminal: save scrollback: %s\n", e.what().c_str());
        return false;
    }
}

void TerminalWindow::saveScrollback() {
    Gtk::FileChooserDialog dlg(*this, "Save Scrollback", Gtk::FILE_CHOOSER_ACTION_SAVE);
    dlg.add_button("_Cancel", Gtk::RESPONSE_CANCEL);
    dlg.add_button("_Save", Gtk::RESPONSE_ACCEPT);
    dlg.set_do_overwrite_confirmation(true);
    dlg.set_current_name("scrollback.txt");
    auto txt = Gtk::FileFilter::create();
    txt->set_name("Plain text");
    txt->add_pattern("*.txt");
    auto html = Gtk::FileFilter::create();
    html->set_name("HTML with colors");
    html->add_pattern("*.html");
    dlg.add_filter(txt);
    dlg.add_filter(html);
    if (dlg.run() != Gtk::RESPONSE_ACCEPT) return;
    std::string path = dlg.get_filename();
    const bool asHtml = dlg.get_filter() && dlg.get_filter()->get_name() == "HTML with colors";
    if (asHtml && path.size() >= 4 && path.compare(path.size() - 4, 4, ".txt") == 0) path.replace(path.size() - 4, 4, ".html");
    if (!asHtml && path.find('.') == std::string::npos) path += ".txt";
    if (asHtml && path.find('.') == std::string::npos) path += ".html";
    saveScrollbackTo(path, asHtml || (path.size() >= 5 && path.compare(path.size() - 5, 5, ".html") == 0));
}

// ---- keys ----

void TerminalWindow::toggleFullscreen() {
    // The window manager confirms with a window-state event (fullscreen_); ask for the opposite
    // of what it last reported.
    if (fullscreen_) unfullscreen();
    else fullscreen();
}

bool TerminalWindow::handleKey(GdkEventKey* ev) {
    const guint mods = ev->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK);
    const guint k = gdk_keyval_to_lower(ev->keyval);
    // Perf step 1: F11 toggles fullscreen (as in GNOME Terminal); it is no longer sent to the
    // program. Shift/Ctrl/Alt/Super+F11 still are (PR #9 review: Super, Hyper and Meta are in
    // this mask; X11 reports Super as MOD4 and GDK adds the virtual SUPER bit).
    const guint fsMods = ev->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK | GDK_MOD4_MASK |
                                      GDK_SUPER_MASK | GDK_HYPER_MASK | GDK_META_MASK);
    if (fsMods == 0 && ev->keyval == GDK_KEY_F11) {
        toggleFullscreen();
        return true;
    }
    if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK)) {
        if (k == GDK_KEY_s) {
            saveScrollback();
            return true;
        }
        if (k == GDK_KEY_a) {
            if (view_) view_->selectAllInBuffer();
            return true;
        }
    }
    if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
        switch (k) {
        case GDK_KEY_n: openNewWindow(); return true;
        case GDK_KEY_w: case GDK_KEY_q: requestClose(); return true;
        case GDK_KEY_f: showSearch(); return true;
        case GDK_KEY_s: showSettings(); return true;
        case GDK_KEY_m: setMenubarShown(!menubarShown()); return true;
        case GDK_KEY_d: degauss(); return true;
        case GDK_KEY_a:
            if (view_) view_->selectAllInWindow();
            return true;
        default: break;
        }
    }
    if (searchShown() && ev->keyval == GDK_KEY_Escape && entry_.has_focus()) {
        hideSearch();
        return true;
    }
    return false;
}

// ---- settings ----

void TerminalWindow::scheduleDropGallery() {
    dropGalleryIdle_.disconnect();
    dropGalleryIdle_ = Glib::signal_idle().connect([this] {
        if (!closing_ && gallery_ && !gallery_->get_visible()) {
            gallery_.reset();
            malloc_trim(0);
        }
        return false;
    });
}

void TerminalWindow::showProfileGallery() {
    dropGalleryIdle_.disconnect();
    const std::string id = view_ ? view_->profile().id : opts_.profile;
    if (!gallery_) {
        gallery_ = std::make_unique<ProfileGallery>(*this, id);
        gallery_->signal_hide().connect([this] {
            scheduleDropGallery();
            if (!closing_ && get_visible() && view_ && (!settings_ || !settings_->get_visible()))
                view_->grabTerminalFocus();
        });
    } else {
        gallery_->setCurrent(id);
    }
    gallery_->onPick = [this](const std::string& pick) {
        if (view_) view_->setProfile(pick);
        opts_.profile = pick;
        if (settings_) settings_->load(view_ ? view_->options() : opts_);
        syncMenus();
    };
    gallery_->show();
    gallery_->present();
}

void TerminalWindow::degauss() {
    if (view_) view_->startDegauss();
    syncFunOverlay();
}

void TerminalWindow::syncFunOverlay() {
    if (!view_) return;
    funArea_.queue_draw();
    if (view_->funAnimating()) {
        if (!funTimer_.connected())
            funTimer_ = Glib::signal_timeout().connect(sigc::mem_fun(*this, &TerminalWindow::onFunTick), 16);
    } else {
        funTimer_.disconnect();
    }
}

bool TerminalWindow::onFunTick() {
    if (!view_) return false;
    view_->fun().tick(view_->funNowMs());
    funArea_.queue_draw();
    if (!view_->funAnimating()) {
        funTimer_.disconnect();
        return false;
    }
    return true;
}

std::string TerminalWindow::resizeHudText() const {
    if (!resizeHudVisible_ || resizeHudCols_ <= 0 || resizeHudRows_ <= 0) return {};
    return std::to_string(resizeHudCols_) + " \xc3\x97 " + std::to_string(resizeHudRows_);
}

void TerminalWindow::onGridResized(int cols, int rows) {
    if (closing_ || cols <= 0 || rows <= 0) return;
    resizeHudCols_ = cols;
    resizeHudRows_ = rows;
    resizeHudVisible_ = true;
    resizeHudTimer_.disconnect();
    hudUnsuppress_.disconnect();
    resizeHudTimer_ = Glib::signal_timeout().connect(
        [this] {
            resizeHudVisible_ = false;
            funArea_.queue_draw();
            return false;
        },
        900);
    funArea_.queue_draw();
}

bool TerminalWindow::onFunDraw(const Cairo::RefPtr<Cairo::Context>& cr) {
    if (!view_) return false;
    const bool drawFun = view_->funAnimating() || !view_->fun().trails().empty();
    if (!drawFun && !resizeHudVisible_) return false;
    int gx = 0, gy = 0, gw = 0, gh = 0;
    view_->glassRect(gx, gy, gw, gh);
    int dx = 0, dy = 0;
    if (view_->drawWidget().translate_coordinates(funArea_, 0, 0, dx, dy)) {
        gx += dx;
        gy += dy;
    }
    if (drawFun) {
        int ox = 0, oy = 0, cw = 8, ch = 16;
        view_->cellPixelOrigin(ox, oy, cw, ch);
        ox += dx;
        oy += dy;
        view_->fun().draw(cr->cobj(), view_->funNowMs(), gx, gy, gw, gh, view_->phosphorColor(), cw, ch, ox, oy);
    }
    if (resizeHudVisible_ && gw > 0 && gh > 0) {
        const std::string text = resizeHudText();
        if (!text.empty()) {
            cairo_t* c = cr->cobj();
            cairo_save(c);
            cairo_select_font_face(c, "monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(c, 18.0);
            cairo_text_extents_t ext{};
            cairo_text_extents(c, text.c_str(), &ext);
            const double padX = 16.0, padY = 10.0, radius = 8.0;
            const double bw = ext.width + 2.0 * padX;
            const double bh = ext.height + 2.0 * padY;
            const double bx = gx + (gw - bw) * 0.5;
            const double by = gy + (gh - bh) * 0.5;
            const double pi = 3.14159265358979323846;
            cairo_new_sub_path(c);
            cairo_arc(c, bx + bw - radius, by + radius, radius, -pi / 2.0, 0.0);
            cairo_arc(c, bx + bw - radius, by + bh - radius, radius, 0.0, pi / 2.0);
            cairo_arc(c, bx + radius, by + bh - radius, radius, pi / 2.0, pi);
            cairo_arc(c, bx + radius, by + radius, radius, pi, 3.0 * pi / 2.0);
            cairo_close_path(c);
            cairo_set_source_rgba(c, 0.08, 0.08, 0.10, 0.86);
            cairo_fill_preserve(c);
            cairo_set_source_rgba(c, 1.0, 1.0, 1.0, 0.25);
            cairo_set_line_width(c, 1.0);
            cairo_stroke(c);
            cairo_set_source_rgba(c, 0.96, 0.96, 0.96, 0.96);
            cairo_move_to(c, bx + padX - ext.x_bearing, by + padY - ext.y_bearing);
            cairo_show_text(c, text.c_str());
            cairo_restore(c);
        }
    }
    return false;
}

void TerminalWindow::scheduleDropSettings() {
    dropSettingsIdle_.disconnect();
    dropSettingsIdle_ = Glib::signal_idle().connect([this] {
        if (!closing_ && settings_ && !settings_->get_visible()) {
            settings_.reset();
            malloc_trim(0);
        }
        return false;
    });
}

void TerminalWindow::showSettings() {
    dropSettingsIdle_.disconnect();
    TerminalView* v = currentView();
    ViewOptions cur = opts_;
    if (v) {
        cur = v->options();
        cur.profile = v->profile().id;  // Ctrl+Shift+P may have changed it
    }
    if (!settings_) {
        settings_ = std::make_unique<SettingsDialog>(*this, cur);
        settings_->signal_hide().connect([this] {
            scheduleDropSettings();
            if (!closing_ && get_visible() && view_ && (!gallery_ || !gallery_->get_visible()))
                view_->grabTerminalFocus();
        });
    } else {
        settings_->load(cur);
    }
    settings_->show();
    settings_->present();
}

void TerminalWindow::commitScrollbackLimits() {
    if (view_) view_->commitScrollbackLimit();
}

void TerminalWindow::profilesChanged(const std::string& oldId, const std::string& newId) {
    if (view_ && view_->profile().id == oldId) view_->setProfile(newId);
    if (opts_.profile == oldId) opts_.profile = newId;
}

void TerminalWindow::applySettings(const ViewOptions& o) {
    if (view_) {
        TerminalView& v = *view_;
        const ViewOptions& cur = v.options();
        if (cur.tube.frame != o.tube.frame) v.setFrame(o.tube.frame);
        if (v.profile().id != o.profile) v.setProfile(o.profile);
        if (cur.fontFamily != o.fontFamily || cur.fontPx != o.fontPx) v.setFont(o.fontFamily, o.fontPx);
        if (cur.effectsQuality != o.effectsQuality) v.setEffectsQuality(o.effectsQuality);
        if (cur.effectsIntensity != o.effectsIntensity) v.setEffectsIntensity(o.effectsIntensity);
        if (cur.scrollbackLines != o.scrollbackLines) v.setScrollbackLines(o.scrollbackLines);
        if (cur.scrollbar != o.scrollbar) v.setScrollbar(o.scrollbar);
        if (cur.confirmPaste != o.confirmPaste) v.setConfirmPaste(o.confirmPaste);
        v.setCrtAnimation(o.crtAnimation);
        v.applyFunOptions(o);
    }
    const auto command = opts_.command;
    opts_.profile = o.profile;
    opts_.fontFamily = o.fontFamily;
    opts_.fontPx = o.fontPx;
    opts_.effectsQuality = o.effectsQuality;
    opts_.effectsIntensity = o.effectsIntensity;
    opts_.scrollbackLines = o.scrollbackLines;
    opts_.tube.frame = o.tube.frame;
    opts_.scrollbar = o.scrollbar;
    opts_.confirmPaste = o.confirmPaste;
    opts_.crtAnimation = o.crtAnimation;
    opts_.retroAudio = o.retroAudio;
    opts_.retroVolume = o.retroVolume;
    opts_.keyClick = o.keyClick;
    opts_.bellSound = o.bellSound;
    opts_.crtSounds = o.crtSounds;
    opts_.channelStatic = o.channelStatic;
    opts_.cursorTrail = o.cursorTrail;
    opts_.screensaverMin = o.screensaverMin;
    opts_.command = command;
    syncMenus();
}

SettingsDialog::SettingsDialog(TerminalWindow& win, const ViewOptions& current)
    : Gtk::Dialog("Lunduke Terminal settings", win, false), win_(win) {
    set_default_size(640, 760);
    add_button("_Close", Gtk::RESPONSE_CLOSE);
    signal_response().connect([this](int) { hide(); });
    // PR #6 review N2: a lower scrollback limit is applied when the dialog closes (Close, Esc,
    // the window's close button), never on a live spin-button change.
    signal_hide().connect([this] { win_.commitScrollbackLimits(); });

    fillProfiles("");
    // Monospaced families that are installed, plus the profile's own choice.
    font.append("", "Profile font");
    {
        std::set<std::string> fams;
        auto ctx = create_pango_context();
        for (const auto& f : ctx->list_families())
            if (f->is_monospace()) fams.insert(f->get_name());
        for (const auto& f : fams) font.append(f, f);
    }
    fontPx.set_range(0, 96);
    fontPx.set_increments(1, 4);
    fontPx.set_tooltip_text("Font size in pixels. Shows the profile's size until you change it; choosing a "
                           "profile switches to that profile's size (0 = the profile's size)");
    for (EffectsQuality q : {EffectsQuality::Auto, EffectsQuality::Full, EffectsQuality::Reduced, EffectsQuality::Static})
        quality.append(effectsQualityName(q), effectsQualityName(q));
    quality.set_tooltip_text("auto: reduced on software rendering; static: no animation (0% idle CPU)");
    scrollback.set_range(0, static_cast<double>(kMaxScrollbackLines));
    scrollback.set_increments(1000, 10000);
    scrollback.set_tooltip_text("Lines of history kept per window (at most 100,000). Lowering it drops the oldest "
                                "lines when new output arrives.");
    frame.append("-1", "Profile default");
    frame.append("1", "On");
    frame.append("0", "Off");
    frame.set_tooltip_text("Monitor bezel (amber, green, green-scanlines, vintage, paper-white)");
    scrollbar.append("-1", "Automatic");
    scrollbar.append("1", "On");
    scrollbar.append("0", "Off");
    scrollbar.set_tooltip_text(
        "Automatic shows the bar for plain and modern, and hides it on CRT profiles so the tube is unchanged");

    intensity.set_range(0, 100);
    intensity.set_increments(5, 25);
    intensity.set_digits(0);
    intensity.set_value_pos(Gtk::POS_RIGHT);
    for (int m : {25, 50, 75}) intensity.add_mark(m, Gtk::POS_BOTTOM, "");
    intensity.signal_format_value().connect([](double v) { return Glib::ustring::format(static_cast<int>(v + 0.5)) + " %"; });
    intensity.set_tooltip_text("Scales every CRT effect at once: glow, scanlines, curvature, burn-in, flicker, noise and "
                               "colour fringes. 100 % is the profile as designed");

    retroVolume.set_range(0, 100);
    retroVolume.set_increments(5, 10);
    retroVolume.set_digits(0);
    retroVolume.set_value_pos(Gtk::POS_RIGHT);
    retroVolume.set_tooltip_text("Retro audio volume. Audio stays off until Retro audio is switched on.");
    keyClick.append("off", "Off");
    keyClick.append("thock", "Soft thock");
    keyClick.append("model-m", "Model M");
    bellSound.append("off", "Off");
    bellSound.append("urgent", "Urgent");
    bellSound.append("vt100", "VT100 warm tone");
    bellSound.append("apple-ii", "Apple II chirp");
    bellSound.append("synth", "Warm synth ping");
    screensaver.append("0", "Off");
    screensaver.append("5", "5 minutes");
    screensaver.append("10", "10 minutes");
    screensaver.append("15", "15 minutes");

    buildUi();

    load(current);
    for (Gtk::ComboBoxText* c : {&profile, &font, &quality, &frame, &scrollbar, &keyClick, &bellSound, &screensaver})
        c->signal_changed().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    fontPx.signal_value_changed().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    scrollback.signal_value_changed().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    confirmPaste.signal_toggled().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    intensity.signal_value_changed().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    crtAnimation.signal_toggled().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    retroAudio.signal_toggled().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    retroVolume.signal_value_changed().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    keyClick.signal_changed().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    bellSound.signal_changed().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    crtSounds.signal_toggled().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    channelStatic.signal_toggled().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    cursorTrail.signal_toggled().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    screensaver.signal_changed().connect(sigc::mem_fun(*this, &SettingsDialog::changed));
    galleryBtn.signal_clicked().connect([this] { win_.showProfileGallery(); });
    save.signal_clicked().connect([this] {
        autoSaveTimer_.disconnect();
        userEdited_ = false;
        std::string err, warn;
        // An automatic save may already have replaced a corrupt file: report that warning once.
        const std::string earlier = std::exchange(autoSaveWarning_, std::string());
        if (!saveSettings(options(), win_.settingsFile, &err, &warn)) status.set_text("Not saved: " + err);
        else if (!warn.empty() || !earlier.empty()) status.set_text("Warning: " + (warn.empty() ? earlier : warn) + ". Saved.");
        else status.set_text("Saved to " + win_.settingsFile);
        win_.noteSettingsWritten();
    });
}

void SettingsDialog::load(const ViewOptions& o) {
    loading_ = true;
    base_ = o;
    fillProfiles(o.profile);
    if (!font.set_active_id(o.fontFamily)) {
        font.append(o.fontFamily, o.fontFamily + " (not monospaced or not installed)");
        font.set_active_id(o.fontFamily);
    }
    lastProfile_ = o.profile;
    syncFontPx(std::max(0, o.fontPx));
    quality.set_active_id(effectsQualityName(o.effectsQuality));
    scrollback.set_value(static_cast<double>(clampScrollbackLines(o.scrollbackLines)));
    updateScrollbackNote();
    frame.set_active_id(std::to_string(o.tube.frame < 0 ? -1 : (o.tube.frame > 0 ? 1 : 0)));
    scrollbar.set_active_id(std::to_string(o.scrollbar < 0 ? -1 : (o.scrollbar > 0 ? 1 : 0)));
    confirmPaste.set_active(o.confirmPaste);
    intensity.set_value(std::clamp(o.effectsIntensity, 0, 100));
    crtAnimation.set_active(o.crtAnimation);
    retroAudio.set_active(o.retroAudio);
    retroVolume.set_value(std::clamp(o.retroVolume, 0, 100));
    keyClick.set_active_id(o.keyClick.empty() ? "off" : o.keyClick);
    bellSound.set_active_id(o.bellSound.empty() ? "off" : o.bellSound);
    crtSounds.set_active(o.crtSounds);
    channelStatic.set_active(o.channelStatic);
    cursorTrail.set_active(o.cursorTrail);
    screensaver.set_active_id(std::to_string(o.screensaverMin));
    status.set_text("");
    updateFrameSensitivity();
    syncChoices();
    loading_ = false;
}

ViewOptions SettingsDialog::options() const {
    ViewOptions o = base_;
    o.profile = profile.get_active_id();
    o.fontFamily = font.get_active_id();
    // The profile's own size is no override, so a later profile change keeps following it.
    o.fontPx = fontPx.get_value_as_int() == autoPx_ ? 0 : fontPx.get_value_as_int();
    parseEffectsQuality(quality.get_active_id(), o.effectsQuality);
    o.scrollbackLines = static_cast<long long>(scrollback.get_value());
    o.tube.frame = std::stoi(frame.get_active_id().empty() ? std::string("-1") : std::string(frame.get_active_id()));
    o.scrollbar = std::stoi(scrollbar.get_active_id().empty() ? std::string("-1") : std::string(scrollbar.get_active_id()));
    o.confirmPaste = confirmPaste.get_active();
    o.effectsIntensity = static_cast<int>(intensity.get_value() + 0.5);
    o.crtAnimation = crtAnimation.get_active();
    o.retroAudio = retroAudio.get_active();
    o.retroVolume = static_cast<int>(retroVolume.get_value() + 0.5);
    o.keyClick = keyClick.get_active_id().empty() ? "off" : std::string(keyClick.get_active_id());
    o.bellSound = bellSound.get_active_id().empty() ? "off" : std::string(bellSound.get_active_id());
    o.crtSounds = crtSounds.get_active();
    o.channelStatic = channelStatic.get_active();
    o.cursorTrail = cursorTrail.get_active();
    o.screensaverMin = std::stoi(screensaver.get_active_id().empty() ? std::string("0") : std::string(screensaver.get_active_id()));
    return o;
}

void SettingsDialog::fillProfiles(const std::string& activeId) {
    const bool was = loading_;
    loading_ = true;
    profile.remove_all();
    for (const auto& p : builtinProfiles()) profile.append(p.id, p.label);
    for (const auto& p : customProfiles()) profile.append(p.id, p.label);
    if (!activeId.empty()) profile.set_active_id(activeId);
    loading_ = was;
    updateProfileButtons();
}

void SettingsDialog::updateProfileButtons() {
    const bool custom = isCustomProfileId(profile.get_active_id());
    for (Gtk::Button* b : {&editProfile, &renameProfile, &deleteProfile}) b->set_sensitive(custom);
    copyProfile.set_sensitive(findProfile(profile.get_active_id()) != nullptr);
    profileNote.set_text(custom ? "\u201c" + customProfileName(profile.get_active_id()) +
                                      "\u201d is a custom profile. Edit, Rename and Delete change it."
                                : "Built-in looks are read-only. Use \u201cCopy current look\u2026\u201d to make your own.");
}

std::string SettingsDialog::askName(const std::string& title, const std::string& suggested, const std::string& renaming) {
    if (askNameHook) return askNameHook(title, suggested);
    Gtk::Dialog d(title, *this, true);
    d.add_button("_Cancel", Gtk::RESPONSE_CANCEL);
    Gtk::Button* ok = d.add_button("_OK", Gtk::RESPONSE_OK);
    d.set_default_response(Gtk::RESPONSE_OK);
    Gtk::Entry entry;
    entry.set_text(suggested);
    entry.set_activates_default(true);
    Gtk::Label why;
    why.set_xalign(0);
    auto check = [&] {
        std::string err;
        const bool good = validateProfileName(entry.get_text(), &err, renaming, customProfilesDir());
        ok->set_sensitive(good);
        why.set_text(good ? "" : err);
    };
    entry.signal_changed().connect(check);
    check();
    auto* box = d.get_content_area();
    box->set_spacing(6);
    box->set_border_width(12);
    box->pack_start(*Gtk::manage(new Gtk::Label("Profile name")), false, false);
    box->pack_start(entry, false, false);
    box->pack_start(why, false, false);
    box->show_all();
    return d.run() == Gtk::RESPONSE_OK ? std::string(entry.get_text()) : std::string();
}

void SettingsDialog::createProfile(bool copyCurrent) {
    const Profile* src = findProfile(copyCurrent ? std::string(profile.get_active_id()) : std::string("plain"));
    if (!src) return;
    const std::string base = copyCurrent ? src->label + " (copy)" : std::string("My profile");
    std::string suggested = base;
    for (int i = 2; !validateProfileName(suggested, nullptr, "", customProfilesDir()) && i < 1000; ++i) suggested = base + " " + std::to_string(i);
    const std::string name = askName(copyCurrent ? "Copy to custom profile" : "New profile", suggested, "");
    if (name.empty()) return;
    Profile p = *src;
    p.id = customProfileId(name);
    p.label = name;
    std::string err;
    if (!saveCustomProfile(customProfilesDir(), p, &err)) {
        status.set_text("Profile not saved: " + err);
        return;
    }
    fillProfiles(p.id);
    changed();  // the new profile is now the active one
    editCurrentProfile();
}

void SettingsDialog::editCurrentProfile() {
    const std::string id = profile.get_active_id();
    const Profile* p = findProfile(id);
    if (!p || !isCustomProfileId(id)) return;  // built-ins are read-only
    editor = std::make_unique<ProfileEditor>(*this, *p);
    editor->onSave = [this, id](const Profile& r) {
        Profile q = r;
        q.id = id;
        std::string err;
        if (!saveCustomProfile(customProfilesDir(), q, &err)) {
            status.set_text("Profile not saved: " + err);
            return;
        }
        status.set_text("Profile saved");
        win_.profilesChanged(id, id);
        syncFontPx(fontPx.get_value_as_int() == autoPx_ ? 0 : fontPx.get_value_as_int());
        updateFrameSensitivity();
    };
    editor->show();
}

void SettingsDialog::renameCurrentProfile() {
    const std::string id = profile.get_active_id();
    if (!isCustomProfileId(id)) return;
    const std::string name = askName("Rename profile", customProfileName(id), id);
    if (name.empty() || name == customProfileName(id)) return;
    std::string err;
    if (!renameCustomProfile(customProfilesDir(), id, name, &err)) {
        status.set_text("Not renamed: " + err);
        return;
    }
    const std::string newId = customProfileId(name);
    win_.profilesChanged(id, newId);
    lastProfile_ = newId;  // the same profile: keep the font size
    fillProfiles(newId);
}

void SettingsDialog::deleteCurrentProfile() {
    const std::string id = profile.get_active_id();
    if (!isCustomProfileId(id)) return;
    flushAutoSave();  // an earlier change is saved before the delete decides about the default
    const std::string q = "Delete the profile \"" + customProfileName(id) + "\"? Its file is removed.";
    bool yes;
    if (confirmDeleteHook) yes = confirmDeleteHook(q);
    else {
        Gtk::MessageDialog m(*this, q, false, Gtk::MESSAGE_QUESTION, Gtk::BUTTONS_NONE, true);
        m.add_button("_Cancel", Gtk::RESPONSE_CANCEL);
        m.add_button("_Delete", Gtk::RESPONSE_OK);
        yes = m.run() == Gtk::RESPONSE_OK;
    }
    if (!yes) return;
    std::string err;
    if (!deleteCustomProfile(customProfilesDir(), id, &err)) {
        status.set_text("Not deleted: " + err);
        return;
    }
    win_.profilesChanged(id, kDefaultProfile);
    fillProfiles(kDefaultProfile);
    changed();
    // Deleting only changes settings.ini when the deleted profile was the saved default (below);
    // the fallback shown in the window is not saved as the new default.
    autoSaveTimer_.disconnect();
    userEdited_ = false;
    // PR #7 review: the deleted profile was the saved default: settings.ini goes back to amber.
    std::string resetErr;
    if (resetDeletedDefaultProfile(win_.settingsFile, id, &resetErr))
        status.set_text("Deleted. The saved default profile is " + std::string(kDefaultProfile) + " again.");
    else if (!resetErr.empty())
        status.set_text("Deleted, but " + win_.settingsFile + " could not be updated: " + resetErr);
}

void SettingsDialog::updateFrameSensitivity() {
    const Profile* p = findProfile(profile.get_active_id());
    frame.set_sensitive(p && p->bezelOption);
}

void SettingsDialog::updateScrollbackNote() {
    TerminalView* v = win_.currentView();
    const int cols = v ? std::max(v->session().cols(), 1) : 80;
    const size_t lines = clampScrollbackLines(static_cast<long long>(scrollback.get_value()));
    const double mb = VtermSession::scrollbackBytesFull(lines, cols) / (1024.0 * 1024.0);
    char t[200];
    if (mb >= 100)
        std::snprintf(t, sizeof t, "Warning: up to %.0f MB per window when full (%d columns). Every window keeps its own.", mb, cols);
    else
        std::snprintf(t, sizeof t, "Up to %.*f MB per window when full (%d columns).", mb < 10 ? 1 : 0, mb, cols);
    scrollbackNote.set_text(t);
}

void SettingsDialog::changed() {
    updateScrollbackNote();
    if (loading_) return;
    updateFrameSensitivity();
    updateProfileButtons();
    status.set_text("");
    ViewOptions o = options();
    if (o.profile != lastProfile_) {
        o.fontPx = 0;  // the new profile's size (pixel fonts look right only at their own sizes)
        lastProfile_ = o.profile;
    }
    win_.applySettings(o);
    syncFontPx(o.fontPx);
    syncChoices();
    userEdited_ = true;
    autoSave();
}

void SettingsDialog::syncFontPx(int overridePx) {
    TerminalView* v = win_.currentView();
    const Profile* p = findProfile(profile.get_active_id());
    autoPx_ = v && p && v->profile().id == p->id && v->autoFontPx() > 0 ? v->autoFontPx() : (p ? profileFont(*p).px : 0);
    const bool was = loading_;
    loading_ = true;
    fontPx.set_value(overridePx > 0 ? overridePx : autoPx_);
    loading_ = was;
}


// ---- restyled settings dialog (Option 3) ----

namespace {

void addClass(Gtk::Widget& w, const char* c) { w.get_style_context()->add_class(c); }

Gtk::Label* caption(const Glib::ustring& text, const char* cls) {
    auto* l = Gtk::manage(new Gtk::Label(text));
    l->set_xalign(0);
    l->set_halign(Gtk::ALIGN_START);
    addClass(*l, cls);
    return l;
}

// A titled, rounded card (Command Center's "group").
Gtk::Box* group(const Glib::ustring& title, Gtk::Grid*& grid) {
    auto* box = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 4));
    addClass(*box, "lt-group");
    box->pack_start(*caption(title, "lt-group-title"), Gtk::PACK_SHRINK);
    grid = Gtk::manage(new Gtk::Grid);
    grid->set_column_spacing(18);
    grid->set_row_spacing(7);
    grid->set_margin_top(4);
    box->pack_start(*grid, Gtk::PACK_SHRINK);
    return box;
}

// One row: bold caption + short faint help on the left, the control on the right, with a
// hairline above every row but the first (Command Center's Terminal page).
void addSettingRow(Gtk::Grid& grid, int& row, const Glib::ustring& title, const Glib::ustring& help,
                   Gtk::Widget& control, Gtk::Label* note = nullptr) {
    if (row > 0) {
        auto* rule = Gtk::manage(new Gtk::Separator(Gtk::ORIENTATION_HORIZONTAL));
        addClass(*rule, "lt-rule");
        grid.attach(*rule, 0, row++, 2, 1);
    }
    auto* left = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 2));
    left->set_valign(Gtk::ALIGN_CENTER);
    left->set_size_request(190, -1);
    auto* t = caption(title, "lt-strong");
    t->set_line_wrap(true);
    t->set_max_width_chars(24);
    t->set_mnemonic_widget(control);
    left->pack_start(*t, Gtk::PACK_SHRINK);
    if (!help.empty()) {
        auto* h = caption(help, "lt-faint");
        h->set_line_wrap(true);
        h->set_max_width_chars(26);
        left->pack_start(*h, Gtk::PACK_SHRINK);
    }
    auto* right = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 3));
    right->set_hexpand(true);
    right->set_valign(Gtk::ALIGN_CENTER);
    right->pack_start(control, Gtk::PACK_SHRINK);
    if (note) {
        note->set_xalign(0);
        note->set_halign(Gtk::ALIGN_START);
        note->set_line_wrap(true);
        note->set_max_width_chars(48);
        addClass(*note, "lt-faint");
        right->pack_start(*note, Gtk::PACK_SHRINK);
    }
    grid.attach(*left, 0, row, 1, 1);
    grid.attach(*right, 1, row, 1, 1);
    ++row;
}

}  // namespace

void SettingsDialog::buildUi() {
    installSettingsStyle();
    get_style_context()->add_class("lt-settings");
    set_title("Lunduke Terminal settings");

    auto* page = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 12));
    page->set_border_width(16);

    auto* head = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 2));
    head->pack_start(*caption("Lunduke Terminal settings", "lt-title"), Gtk::PACK_SHRINK);
    savedNote.set_text("Changes apply right away and are saved automatically.");
    addClass(savedNote, "lt-subtitle");
    savedNote.set_xalign(0);
    savedNote.set_line_wrap(true);
    head->pack_start(savedNote, Gtk::PACK_SHRINK);
    page->pack_start(*head, Gtk::PACK_SHRINK);

    // The combo boxes and check buttons stay the model (the tests use them); they are hidden
    // and mirrored by segmented buttons and switches.
    for (Gtk::Widget* w : std::initializer_list<Gtk::Widget*>{&quality, &frame, &scrollbar, &confirmPaste,
                                                              &crtAnimation, &retroAudio, &crtSounds, &channelStatic,
                                                              &cursorTrail, &save}) {
        w->set_no_show_all(true);
        w->hide();
    }

    auto segmented = [&](Gtk::ComboBoxText& combo, const std::vector<std::pair<std::string, Glib::ustring>>& items) {
        auto* box = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 0));
        addClass(*box, "lt-linked");
        box->set_halign(Gtk::ALIGN_START);
        Gtk::RadioButton::Group g;
        std::vector<std::pair<std::string, Gtk::RadioButton*>> buttons;
        for (const auto& it : items) {
            auto* b = Gtk::manage(new Gtk::RadioButton(g, it.second));
            b->set_mode(false);  // drawn as a toggle button
            b->set_focus_on_click(false);
            const std::string id = it.first;
            b->signal_toggled().connect([this, &combo, b, id] {
                if (syncingUi_ || !b->get_active()) return;
                if (combo.get_active_id() != id) combo.set_active_id(id);
            });
            box->pack_start(*b, Gtk::PACK_SHRINK);
            buttons.push_back({id, b});
        }
        choices_.push_back({&combo, buttons});
        return box;
    };
    auto switchFor = [&](Gtk::CheckButton& check) {
        auto* sw = Gtk::manage(new Gtk::Switch);
        sw->set_halign(Gtk::ALIGN_START);
        sw->set_valign(Gtk::ALIGN_CENTER);
        sw->property_active().signal_changed().connect([this, &check, sw] {
            if (syncingUi_) return;
            if (check.get_active() != sw->get_active()) check.set_active(sw->get_active());
        });
        switches_.push_back({&check, sw});
        auto* line = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 0));
        line->pack_start(*sw, Gtk::PACK_SHRINK);
        return line;
    };

    // Look
    {
        Gtk::Grid* grid = nullptr;
        auto* card = group("Look", grid);
        int row = 0;
        profile.set_hexpand(true);
        addSettingRow(*grid, row, "Monitor look", "The colours and screen style of the terminal.", profile);
        galleryBtn.set_halign(Gtk::ALIGN_START);
        addClass(galleryBtn, "lt-action");
        addSettingRow(*grid, row, "Profile gallery", "Preview every look and apply one with a click.", galleryBtn);
        intensity.set_hexpand(true);
        intensity.set_size_request(260, -1);
        addSettingRow(*grid, row, "Effects strength", "How strong the CRT effects are. 100 % is the look as designed.",
                      intensity);
        page->pack_start(*card, Gtk::PACK_SHRINK);
    }
    // Screen
    {
        Gtk::Grid* grid = nullptr;
        auto* card = group("Screen", grid);
        int row = 0;
        addSettingRow(*grid, row, "Animation quality", "How much the screen moves. Automatic uses Reduced without a graphics card.",
                      *segmented(quality, {{"auto", "Automatic"}, {"full", "Full"}, {"reduced", "Reduced"}, {"static", "Still"}}));
        addSettingRow(*grid, row, "Monitor case", "The plastic frame around the screen.",
                      *segmented(frame, {{"-1", "Look's default"}, {"1", "On"}, {"0", "Off"}}), nullptr);
        addSettingRow(*grid, row, "Power-on animation", "A warm-up glow when a window opens and a power-off when it closes.",
                      *switchFor(crtAnimation));
        page->pack_start(*card, Gtk::PACK_SHRINK);
    }
    // Fun Factor: optional, tasteful, and off unless chosen. Audio never starts by itself.
    {
        Gtk::Grid* grid = nullptr;
        auto* card = group("Fun effects", grid);
        int row = 0;
        addSettingRow(*grid, row, "Retro audio", "Warm synthesized clicks, bells and CRT sounds. Off by default.",
                      *switchFor(retroAudio));
        retroVolume.set_hexpand(true);
        retroVolume.set_size_request(220, -1);
        addSettingRow(*grid, row, "Audio volume", "How loud the retro sounds are.", retroVolume);
        addSettingRow(*grid, row, "Key clicks", "A quiet thock or Model M click as you type.", keyClick);
        addSettingRow(*grid, row, "Bell sound", "A warm bell. Urgent is a double mid tone, never a shriek.", bellSound);
        addSettingRow(*grid, row, "CRT sounds", "A deep thunk on warm-up and a 60 Hz degauss hum.", *switchFor(crtSounds));
        addSettingRow(*grid, row, "Channel static", "A brief static burst when the look changes.", *switchFor(channelStatic));
        addSettingRow(*grid, row, "Cursor trail", "A short phosphor afterglow as the cursor moves.", *switchFor(cursorTrail));
        addSettingRow(*grid, row, "Idle screensaver", "Dims the tube after idle time. Any key or click wakes it.", screensaver);
        page->pack_start(*card, Gtk::PACK_SHRINK);
    }
    // Text
    {
        Gtk::Grid* grid = nullptr;
        auto* card = group("Text", grid);
        int row = 0;
        font.set_hexpand(true);
        addSettingRow(*grid, row, "Font", "The monitor look sets its own font.", font);
        auto* sizeLine = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 8));
        fontPx.set_halign(Gtk::ALIGN_START);
        sizeLine->pack_start(fontPx, Gtk::PACK_SHRINK);
        auto* px = caption("pixels", "lt-faint");
        px->set_valign(Gtk::ALIGN_CENTER);
        sizeLine->pack_start(*px, Gtk::PACK_SHRINK);
        addSettingRow(*grid, row, "Text size", "In pixels. Choosing a look switches to that look's size.", *sizeLine);
        page->pack_start(*card, Gtk::PACK_SHRINK);
    }
    // Windows & behavior
    {
        Gtk::Grid* grid = nullptr;
        auto* card = group("Windows and behavior", grid);
        int row = 0;
        scrollback.set_halign(Gtk::ALIGN_START);
        addSettingRow(*grid, row, "History", "Lines you can scroll back through.", scrollback, &scrollbackNote);
        addSettingRow(*grid, row, "Scroll bar", "Automatic hides it on CRT looks so the screen is unchanged.",
                      *segmented(scrollbar, {{"-1", "Automatic"}, {"1", "On"}, {"0", "Off"}}));
        addSettingRow(*grid, row, "Ask before pasting", "Several lines, or anything that runs sudo.",
                      *switchFor(confirmPaste));
        page->pack_start(*card, Gtk::PACK_SHRINK);
    }
    // Custom profiles
    {
        Gtk::Grid* grid = nullptr;
        auto* card = group("Custom profiles", grid);
        auto* box = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6));
        newProfile.set_label("New…");
        copyProfile.set_label("Copy current look…");
        editProfile.set_label("Edit…");
        renameProfile.set_label("Rename…");
        deleteProfile.set_label("Delete");
        for (Gtk::Button* b : {&newProfile, &copyProfile, &editProfile, &renameProfile, &deleteProfile}) {
            addClass(*b, "lt-action");
            box->pack_start(*b, Gtk::PACK_SHRINK);
        }
        newProfile.set_tooltip_text("A new custom profile with the Plain profile's values");
        copyProfile.set_tooltip_text("Built-in profiles are read-only: copy one to change it");
        box->set_halign(Gtk::ALIGN_START);
        grid->attach(*box, 0, 0, 1, 1);
        profileNote.set_xalign(0);
        profileNote.set_halign(Gtk::ALIGN_START);
        profileNote.set_line_wrap(true);
        profileNote.set_max_width_chars(70);
        addClass(profileNote, "lt-faint");
        grid->attach(profileNote, 0, 1, 1, 1);
        newProfile.signal_clicked().connect([this] { createProfile(false); });
        copyProfile.signal_clicked().connect([this] { createProfile(true); });
        editProfile.signal_clicked().connect([this] { editCurrentProfile(); });
        renameProfile.signal_clicked().connect([this] { renameCurrentProfile(); });
        deleteProfile.signal_clicked().connect([this] { deleteCurrentProfile(); });
        page->pack_start(*card, Gtk::PACK_SHRINK);
    }

    status.set_halign(Gtk::ALIGN_START);
    status.set_xalign(0);
    status.set_line_wrap(true);
    status.set_max_width_chars(70);
    addClass(status, "lt-status");
    page->pack_start(status, Gtk::PACK_SHRINK);
    // Hidden model widgets must be parented so they are destroyed with the dialog.
    for (Gtk::Widget* w : std::initializer_list<Gtk::Widget*>{&quality, &frame, &scrollbar, &confirmPaste,
                                                              &crtAnimation, &retroAudio, &crtSounds, &channelStatic,
                                                              &cursorTrail, &save})
        page->pack_start(*w, Gtk::PACK_SHRINK);

    auto* scroll = Gtk::manage(new Gtk::ScrolledWindow);
    scroll->set_policy(Gtk::POLICY_NEVER, Gtk::POLICY_AUTOMATIC);
    scroll->add(*page);
    get_content_area()->pack_start(*scroll, Gtk::PACK_EXPAND_WIDGET);

    // Footer: the Command Center link (only when installed) and Close.
    commandCenter.set_relief(Gtk::RELIEF_NONE);
    commandCenter.set_margin_start(12);
    addClass(commandCenter, "lt-link");
    commandCenter.set_no_show_all(true);
    commandCenter.signal_clicked().connect([this] {
        std::string err;
        if (!openCommandCenterTerminalPage(&err)) status.set_text("Could not open Command Center: " + err);
    });
    if (auto* bar = dynamic_cast<Gtk::ButtonBox*>(get_action_area())) {
        bar->set_layout(Gtk::BUTTONBOX_END);
        bar->pack_start(commandCenter, Gtk::PACK_SHRINK);
        bar->set_child_secondary(commandCenter, true);
    }
    if (commandCenterInstalled()) commandCenter.show();
    get_content_area()->show_all();
    if (commandCenterInstalled()) commandCenter.show();
}

bool SettingsDialog::commandCenterShown() const { return commandCenter.get_visible() && commandCenter.get_child_visible(); }

void SettingsDialog::syncChoices() {
    syncingUi_ = true;
    for (auto& c : choices_) {
        const std::string id = c.first->get_active_id();
        for (auto& b : c.second)
            if (b.second->get_active() != (b.first == id)) b.second->set_active(b.first == id);
        // The monitor case only applies to looks that have one.
    }
    for (auto& s : switches_)
        if (s.second->get_active() != s.first->get_active()) s.second->set_active(s.first->get_active());
    for (auto& c : choices_)
        if (c.first == &frame)
            for (auto& b : c.second) b.second->set_sensitive(frame.get_sensitive());
    syncingUi_ = false;
}

void SettingsDialog::autoSave() {
    if (loading_ || !userEdited_) return;
    autoSaveTimer_.disconnect();
    autoSaveTimer_ = Glib::signal_timeout().connect(
        [this] {
            flushAutoSave();
            return false;
        },
        250);
}

void SettingsDialog::flushAutoSave() {
    autoSaveTimer_.disconnect();
    if (!userEdited_) return;
    userEdited_ = false;
    // Tests point settingsFile at /dev/null so nothing is written.
    if (!Glib::file_test(win_.settingsFile, Glib::FILE_TEST_EXISTS) ||
        Glib::file_test(win_.settingsFile, Glib::FILE_TEST_IS_REGULAR)) {
    } else {
        return;
    }
    std::string err, warn;
    if (!saveSettings(options(), win_.settingsFile, &err, &warn)) {
        savedNote.set_text("Not saved: " + err);
    } else if (!warn.empty()) {
        autoSaveWarning_ = warn;
        savedNote.set_text("Warning: " + warn + ". Saved.");
    } else {
        savedNote.set_text("Changes apply right away and are saved automatically.");
    }
    win_.noteSettingsWritten();
}


// ---- live reload of settings.ini and profiles/ ----

namespace {
// Every open window of this process (one per process in normal use; the tests open several).
std::vector<TerminalWindow*>& openWindows() {
    static std::vector<TerminalWindow*> w;
    return w;
}

std::string readOrEmpty(const std::string& path) {
    try {
        return Glib::file_get_contents(path);
    } catch (const Glib::Error&) {
        return std::string("\x01missing");
    }
}
}  // namespace

std::string TerminalWindow::diskFingerprint() const {
    std::string fp = readOrEmpty(settingsFile);
    const std::string dir = Glib::path_get_dirname(settingsFile) + "/profiles";
    std::vector<std::string> names;
    if (GDir* d = g_dir_open(dir.c_str(), 0, nullptr)) {
        while (const char* n = g_dir_read_name(d)) names.push_back(n);
        g_dir_close(d);
    }
    std::sort(names.begin(), names.end());
    for (const auto& n : names) fp += "\x02" + n + "\x03" + readOrEmpty(dir + "/" + n);
    return fp;
}

void TerminalWindow::startSettingsMonitor() {
    const std::string dir = Glib::path_get_dirname(settingsFile);
    g_mkdir_with_parents(dir.c_str(), 0700);
    seenFingerprint_ = diskFingerprint();
    auto watch = [this](const std::string& path, Glib::RefPtr<Gio::FileMonitor>& mon) {
        if (mon) return;
        try {
            // Directory monitors see the rename() of an atomic write (a file monitor loses the
            // file after it is replaced).
            mon = Gio::File::create_for_path(path)->monitor_directory(Gio::FILE_MONITOR_WATCH_MOVES);
            mon->signal_changed().connect(sigc::mem_fun(*this, &TerminalWindow::onConfigDirChanged));
        } catch (const Glib::Error& e) {
            mon.reset();
        }
    };
    watch(dir, dirMonitor_);
    watch(dir + "/profiles", profilesMonitor_);
}

void TerminalWindow::onConfigDirChanged(const Glib::RefPtr<Gio::File>& file, const Glib::RefPtr<Gio::File>& other,
                                        Gio::FileMonitorEvent) {
    const std::string base = Glib::path_get_basename(settingsFile);
    auto interesting = [&](const Glib::RefPtr<Gio::File>& f) {
        if (!f) return false;
        const std::string n = f->get_basename();
        const std::string parent = f->get_parent() ? f->get_parent()->get_basename() : std::string();
        return n == base || n == "profiles" || parent == "profiles";
    };
    if (!interesting(file) && !interesting(other)) return;
    // Debounce: an atomic write reports several events.
    reloadTimer_.disconnect();
    reloadTimer_ = Glib::signal_timeout().connect(sigc::mem_fun(*this, &TerminalWindow::onReloadDue), 130);
}

bool TerminalWindow::onReloadDue() {
    if (!profilesMonitor_) startSettingsMonitor();  // profiles/ may have been created meanwhile
    // A change made in a settings dialog but not yet auto-saved is newer than this event:
    // save it first (it becomes the file content, so nothing is reloaded for our own write).
    for (TerminalWindow* w : openWindows())
        if (w->settings_ && Glib::path_get_dirname(w->settingsFile) == Glib::path_get_dirname(settingsFile))
            w->settings_->flushAutoSave();
    const std::string fp = diskFingerprint();
    if (fp == seenFingerprint_) return false;  // our own write, or nothing that matters changed
    seenFingerprint_ = fp;
    for (TerminalWindow* w : openWindows()) {
        if (Glib::path_get_dirname(w->settingsFile) == Glib::path_get_dirname(settingsFile)) w->reloadFromDisk();
    }
    return false;
}

void TerminalWindow::noteSettingsWritten() {
    // Called after this process writes settings.ini: remember it so the monitor ignores it.
    for (TerminalWindow* w : openWindows())
        if (Glib::path_get_dirname(w->settingsFile) == Glib::path_get_dirname(settingsFile))
            w->seenFingerprint_ = w->diskFingerprint();
}

void TerminalWindow::reloadFromDisk() {
    std::vector<std::string> warnings;
    reloadCustomProfiles(&warnings);

    ViewOptions fresh;  // defaults, then the file
    std::string text;
    try {
        text = Glib::file_get_contents(settingsFile);
    } catch (const Glib::Error&) {
    }
    const SettingsValues s = parseSettingsIni(text);
    if (s.hasProfile) fresh.profile = s.profile;
    if (!findProfile(fresh.profile)) fresh.profile = kDefaultProfile;
    if (s.hasFont) fresh.fontFamily = s.fontFamily;
    if (s.hasFontPx) fresh.fontPx = s.fontPx;
    if (s.hasEffectsQuality) fresh.effectsQuality = s.effectsQuality;
    if (s.hasEffectsIntensity) fresh.effectsIntensity = s.effectsIntensity;
    if (s.hasScrollback) fresh.scrollbackLines = s.scrollbackLines;
    if (s.hasFrame) fresh.tube.frame = s.frame;
    if (s.hasScrollbar) fresh.scrollbar = s.scrollbar;
    if (s.hasConfirmPaste) fresh.confirmPaste = s.confirmPaste;
    if (s.hasCrtAnimation) fresh.crtAnimation = s.crtAnimation;
    if (s.hasRetroAudio) fresh.retroAudio = s.retroAudio;
    if (s.hasRetroVolume) fresh.retroVolume = s.retroVolume;
    if (s.hasKeyClick) fresh.keyClick = s.keyClick;
    if (s.hasBellSound) fresh.bellSound = s.bellSound;
    if (s.hasCrtSounds) fresh.crtSounds = s.crtSounds;
    if (s.hasChannelStatic) fresh.channelStatic = s.channelStatic;
    if (s.hasCursorTrail) fresh.cursorTrail = s.cursorTrail;
    if (s.hasScreensaver) fresh.screensaverMin = s.screensaverMin;

    if (settings_ && settings_->autoSaveTimer_.connected()) settings_->flushAutoSave();

    TerminalView* v = view_.get();
    const std::string currentProfile = v ? v->profile().id : opts_.profile;
    const bool customChanged = isCustomProfileId(currentProfile);
    applySettings(fresh);
    if (v) {
        // A custom profile edited on disk: show its new values.
        if (customChanged && v->profile().id == fresh.profile) v->setProfile(fresh.profile);
        v->applyLiveExtras(s.hasCursorShape ? s.cursorShape : v->options().cursorShape,
                           s.hasCursorBlink ? s.cursorBlink : v->options().cursorBlink,
                           s.hasEffects ? (s.effects ? 1 : 0) : v->options().effects,
                           s.hasWordChars ? s.wordChars : v->options().wordChars);
        if (s.hasMenubar) setMenubarShown(s.menubar, false);
        v->commitScrollbackLimit();
    }
    opts_.profile = fresh.profile;
    ++externalReloads_;

    if (settings_) {
        ViewOptions cur = opts_;
        if (v) {
            cur = v->options();
            cur.profile = v->profile().id;
        }
        settings_->fillProfiles(cur.profile);
        settings_->load(cur);
    }
    syncMenus();
}



// ---------------------------------------------------------------------------------------------
// 1.1.0-7: preset switches resize the window to the new preset's default size.

void TerminalWindow::noteProgrammaticSize(int w, int h) {
    progW_ = w;
    progH_ = h;
    progAtUs_ = g_get_monotonic_time();
}

void TerminalWindow::suppressResizeHudBriefly() {
    if (!view_ || closing_ || !get_mapped()) return;
    view_->setResizeHudSuppressed(true);
    hudUnsuppress_.disconnect();
    hudUnsuppress_ = Glib::signal_timeout().connect(
        [this] {
            if (view_) view_->setResizeHudSuppressed(false);
            return false;
        },
        400);
}

bool TerminalWindow::isExpandedSize(bool full) {
    auto gw = get_window();
    if (!gw) return false;
    auto mon = Gdk::Display::get_default()->get_monitor_at_window(gw);
    if (!mon) return false;
    Gdk::Rectangle r;
    if (full) mon->get_geometry(r);
    else mon->get_workarea(r);
    // Allow for the window manager's titlebar and borders (or client-side shadows).
    return std::abs(lastW_ - r.get_width()) <= 100 && std::abs(lastH_ - r.get_height()) <= 140;
}

bool TerminalWindow::on_configure_event(GdkEventConfigure* ev) {
    const bool first = !sizeSeen_;
    const bool changed = !first && (ev->width != lastW_ || ev->height != lastH_);
    sizeSeen_ = true;
    lastW_ = ev->width;
    lastH_ = ev->height;
    bool ours = false;
    if (changed && progW_ > 0) {
        if (ev->width == progW_ && ev->height == progH_) {
            progW_ = progH_ = 0;  // our resize arrived
            ours = true;
        } else if (g_get_monotonic_time() - progAtUs_ > 1500 * 1000) {
            progW_ = progH_ = 0;  // our resize never arrived as asked; judge this one normally
        } else {
            return Gtk::Window::on_configure_event(ev);  // intermediate step of our resize
        }
    }
    const bool special = is_maximized() || fullscreen_;
    bool restored = false;
    if (changed && !special && restorePending_) {
        // The window manager put the window back to its normal size.
        restored = ev->width == normalW_ && ev->height == normalH_;
        restorePending_ = false;
    }
    if (changed) {
        resizeCandidateAtUs_ = 0;
        if (!ours && progW_ == 0 && get_mapped()) {
            // Not a size we asked for. Maximize / fullscreen / tile states are tracked separately.
            if (!special && !restored) {
                resizeCandidateAtUs_ = g_get_monotonic_time();
                resizeCandidatePreviousUserSized_ = userSized_;
                resizeCandidatePreviousW_ = normalW_;
                resizeCandidatePreviousH_ = normalH_;
                userSized_ = true;
            }
        }
    }
    if (!special && progW_ == 0) {
        normalW_ = ev->width;
        normalH_ = ev->height;
    }
    return Gtk::Window::on_configure_event(ev);
}

void TerminalWindow::onProfileSwitched() {
    if (!view_) return;
    auto unsuppressLater = [this] {
        hudUnsuppress_.disconnect();
        hudUnsuppress_ = Glib::signal_timeout().connect(
            [this] {
                if (view_) view_->setResizeHudSuppressed(false);
                return false;
            },
            400);
    };
    const bool maximized = is_maximized();
    if (closing_ || !get_mapped() || userSized_ || maximized || fullscreen_) {
        unsuppressLater();
        return;
    }
    ViewOptions o = view_->options();
    o.profile = view_->profile().id;
    const int menu = menubarHeight();
    const WindowSize want = defaultClientSize(o, menu);
    int cw = 0, ch = 0;
    get_size(cw, ch);
    if (want.width > 0 && want.height > 0 && (want.width != cw || want.height != ch)) {
        noteProgrammaticSize(want.width, want.height);
        resize(want.width, want.height);
    }
    unsuppressLater();
}

}  // namespace lterm
