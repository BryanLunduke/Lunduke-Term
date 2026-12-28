// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cpu_effects.hpp"
#include "gl_pipeline.hpp"
#include "gpu_grid.hpp"
#include "grid_painter.hpp"
#include "profiles.hpp"
#include "effects_governor.hpp"
#include "search.hpp"
#include "fun_effects.hpp"
#include "retro_audio.hpp"
#include "vterm_session.hpp"

#include <gtkmm.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace lterm {

struct ViewOptions {
    std::string profile = kDefaultProfile;
    int effects = -1;               // -1: the profile decides, 0: off, 1: on
    std::string renderer = "auto";  // auto (GL, C++ if GL fails) | gl | cpu
    int threads = 4;                // C++ fallback threads
    int effectsFps = 20;            // animated effects tick (cool-retro-term 1.2.0 also uses 20)
    int maxFps = 60;                // cap for content updates
    // M2: auto (reduced on software rendering) | full | reduced | static, see effects.hpp
    EffectsQuality effectsQuality = EffectsQuality::Auto;
    // Software rendering only: tick slower until the animation uses at most this fraction of
    // one core. M3: measured as the process CPU time spent painting the effects frame (so
    // llvmpipe's or the C++ fallback's threads count, terminal output does not). 0: no governor.
    // Perf step 1 (review): 0.15 (was 0.25 from M2 to M6).
    double cpuBudget = 0.15;
    bool pauseWhenUnfocused = true; // stop the animation (not content updates) when inactive
    std::string fontFamily;         // empty: the profile's
    int fontPx = 0;                 // 0: the profile's
    std::vector<std::string> command;
    bool stats = false;             // print frame statistics on exit
    // Checkpoint B
    long long scrollbackLines = static_cast<long long>(kDefaultScrollbackLines);  // clamped to 0..kMaxScrollbackLines
    bool loginShell = false;
    std::string cwd;
    std::string onExit = "hold-on-error";  // close | hold | hold-on-error
    // Screen flash and beep are off unless settings or --bell ask for them. urgent is the
    // window-manager hint only (no flash while the window is focused).
    bool bellVisual = false, bellUrgent = true, bellAudible = false;
    std::string cursorShape = "block";  // block | underline | bar (DECSCUSR overrides)
    bool cursorBlink = false;           // DECSCUSR / ?12 override
    // Review item 5: blinking stops (cursor solid) this long after the last key, output or
    // focus-in, like GTK entries; -1: the desktop's gtk-cursor-blink-timeout (default 10 s).
    int cursorBlinkTimeoutMs = -1;
    // Review item 3: a tab hidden this long frees its effects buffers (GL textures or the C++
    // path's float buffers); showing it rebuilds them. -1: never.
    int effectsFreeHiddenMs = 3000;
    std::string wordChars = Selection::defaultWordChars();
    // Ask before a multi-line paste, and before any paste that runs sudo.
    // Multi-line is not asked while bracketed paste is on. sudo still is.
    bool confirmPaste = true;
    // -1: on unless the profile is a 4:3 CRT (a bar beside the tube changes the
    // screen). 0 off, 1 on.
    int scrollbar = -1;
    // M2 item 5: bezel / RGB shift overrides of the profile (see profiles.hpp). --geometry sets
    // tube.gridCols/gridRows.
    TubeOverrides tube;
    // I10: every CRT effect scaled by this (0-100 %, applyEffectsIntensity).
    int effectsIntensity = 100;
    // I2: warm-up when the window opens, power-off when it closes (effects on only).
    bool crtAnimation = true;
    bool menubar = true;      // the window's menubar (View > Show Menubar)
    double fontScale = 1.0;   // --zoom: multiplies the font size (and the window)
    // Wave 3 Fun Factor. Audio stays off until the user turns it on.
    bool retroAudio = false;
    int retroVolume = 40;
    std::string keyClick = "off";     // off | thock | model-m
    std::string bellSound = "off";    // off | urgent | vt100 | apple-ii | synth
    bool crtSounds = true;
    bool channelStatic = true;
    bool cursorTrail = false;
    int screensaverMin = 0;           // 0 off, 5, 10, 15
};

// The Profile submenu (built-ins, then custom profiles; the current one checked) and the
// Effects Intensity submenu (25/50/75/100 %), shared by the menubar and the right-click menu.
void fillProfileMenu(Gtk::Menu& menu, const std::string& currentId, const std::function<void(const std::string&)>& pick);
void fillIntensityMenu(Gtk::Menu& menu, int currentPct, const std::function<void(int)>& pick);
// G14: what a drop pastes. Files (text/uri-list) become shell-quoted paths separated by spaces,
// with a trailing space; other URIs are pasted as they are.
std::string droppedUrisText(const std::vector<std::string>& uris);

// Frame statistics (ms), kept for --stats and the benchmarks in docs/.
struct ViewStats {
    long contentFrames = 0, ticks = 0, rowsPainted = 0, fullRepaints = 0;
    long ptySlicesCut = 0;      // PTY reads stopped at the time budget (output flood)
    long selLinesCompared = 0;  // selected lines re-read to see whether output overwrote them
    long framesHidden = 0;      // frame requests skipped because the tab/window was hidden
    long blinkToggles = 0;      // cursor blink phases shown
    long effectsFreed = 0;      // times a hidden tab freed its effects buffers
    std::vector<double> paintMs, effectsSourceMs, tickMs;
    double finalTickIntervalMs = 0;  // governor state on exit
    long probesDeferred = 0;         // M5: due probe polls skipped while hidden/unfocused
    long interactiveFrames = 0;      // Wave 2: content frames flushed for keystroke echo
};

// M4 item 4: what one view holds in memory (for --stats-every), all in bytes unless counts.
struct ViewMemory {
    size_t scrollbackLines = 0, scrollbackBytes = 0;
    size_t glyphs = 0, glyphBytes = 0;
    int textures = 0;
    size_t textureBytes = 0;  // our GlPipeline's textures (llvmpipe keeps them in process memory)
    size_t surfaceBytes = 0;  // the Cairo source / C++ output images
    size_t statSamples = 0;   // ViewStats vectors (doubles)
};

// The terminal widget. Pipeline: libghostty-vt -> Grid -> glyph-cached Pango/Cairo source image
// (changed rows only) -> either a plain blit (DrawingArea), the GLSL effects on a GtkGLArea
// (main path), or the multithreaded C++ effects (fallback, same output).
class TerminalView : public Gtk::Box {
public:
    explicit TerminalView(const ViewOptions& opts);
    ~TerminalView() override;
    bool start();
    VtermSession& session() { return *session_; }
    sigc::signal<void> signalChildExited;  // close the window (child gone and not held)
    sigc::signal<void, int> signalExitStatus;  // raw wait status, emitted once
    sigc::signal<void> signalBell;             // for the urgency hint (main decides)
    sigc::signal<void, std::string> signalTitle;
    sigc::signal<void, std::string> signalBackend;  // backend description changed

    void setWindowActive(bool active);
    void setWindowVisible(bool visible);
    void setEffects(bool on);
    bool effectsOn() const { return effectsOn_; }
    void setEffectsIntensity(int percent);  // 0..100
    int effectsIntensity() const { return opts_.effectsIntensity; }
    void setCrtAnimation(bool on) { opts_.crtAnimation = on; }
    const EffectParams& effectParams() const { return fx_; }  // in use (quality, intensity, scale)
    // The glass in logical px relative to drawWidget() (inside the bezel when there is one).
    void glassRect(int& x, int& y, int& w, int& h) const;
    Gtk::Widget& drawWidget();
    Rgb phosphorColor() const;  // the tube's text colour (the profile's fg without effects)
    sigc::signal<void> signalStateChanged;  // effects, profile or intensity changed (menus follow)
    sigc::signal<void> signalProfileSwitched;  // setProfile changed to a different profile
    void setProfile(const std::string& id);
    // 1.1.0-7: while set, a grid change does not raise signalGridResized (the resize HUD). Set
    // around a preset switch, whose window resize is the program's, not the user's.
    void setResizeHudSuppressed(bool on) { resizeHudSuppressed_ = on; }
    const Profile& profile() const { return profile_; }
    std::string backendName() const;
    EffectsQuality effectsQuality() const { return quality_; }  // resolved (never Auto)
    bool softwareRendering() const { return software_; }
    double tickIntervalMs() const { return tickIntervalMs_; }
    int scaleFactor() const { return scale_; }
    // Font size (logical px) the profile and font family give without a --font-px override;
    // the Settings dialog shows it while there is no override (M6 item 3).
    int autoFontPx() const { return autoFontPx_; }
    // Perf step 1: font zoom (Ctrl+= / Ctrl++ bigger, Ctrl+- smaller, Ctrl+0 back). A per-tab
    // runtime offset in logical px on top of the configured size (the --font-px / Settings /
    // settings.ini override, else the profile's); never saved, and options().fontPx is untouched.
    // A profile or font change from Settings (or Ctrl+Shift+P) starts again at zoom 0.
    void zoomFont(int steps);  // +-1 px per step, kept in kMinZoomPx..kMaxZoomPx (see zoomedFontPx)
    void resetFontZoom();
    int fontZoomPx() const { return zoomPx_; }
    int fontPxInUse() const { return fontPxInUse_; }  // the size the painter uses (logical px)
    static constexpr int kMinZoomPx = 6, kMaxZoomPx = 96;  // 96: the Settings field's maximum
    // The size in use for a base size and a zoom offset. PR #9 review: a base outside 6..96 px
    // (--font-px 120, a profile or settings.ini value) is kept at zoom 0 and moves 1 px per step
    // toward the range, instead of jumping to the nearest limit; zoom never goes further out.
    static int zoomedFontPx(int base, int zoom) {
        if (zoom == 0) return base;
        const int lo = base < kMinZoomPx ? base : kMinZoomPx, hi = base > kMaxZoomPx ? base : kMaxZoomPx;
        const int px = base + zoom;
        return px < lo ? lo : (px > hi ? hi : px);
    }
    int deviceWidth() const { return w_; }
    int deviceHeight() const { return h_; }
    // Test hook: the cell under a pointer position in logical (event) coordinates.
    bool cellAtLogical(double x, double y, int& row, int& col) const { return cellAt(x, y, row, col); }
    // Test hooks: pointer events at logical coordinates, as GTK would deliver them.
    void testButton(bool press, int button, double x, double y, guint state = 0);
    void testMotion(double x, double y, guint state);
    bool testKey(GdkEventKey* ev) { return onKey(ev); }  // a key press as GTK would deliver it
    // Tests: content update without presenting, and the GPU dirty mask still waiting for paint.
    bool updateContentForTest() {
        contentDirty_ = true;
        return updateContent();
    }
    const std::vector<char>& paintRowsForTest() const { return paintRows_; }
    bool gpuPaintFullForTest() const { return gpuPaintFull_; }
    bool gpuDirtyForTest() const { return gpuDirty_; }
    void queueGlRenderForTest() {
        if (gl_) {
            gl_->queue_render();
            gl_->queue_draw();
        }
    }
    long imCommits() const { return imCommits_; }
    bool bezelActive() const { return frameActive(); }
    int marginX() const { return marginX_; }
    int marginY() const { return marginY_; }
    const ViewStats& stats() const { return stats_; }
    ViewMemory memory() const;
    int scrollOffset() const { return scrollOffset_; }
    const Selection& selection() const { return sel_; }
    std::string selectionText() const { return sel_.text(*session_); }
    void copyClipboard();
    void pasteClipboard(bool primary);
    void selectAll();
    void selectAllInWindow();
    void selectAllInBuffer();
    void clearSelection();
    bool hasSelection() const;
    // Text from the clipboard or a drop: snaps to the bottom, asks first like a paste when
    // confirm is set, then sends it (bracketed when the program asked).
    void pasteText(const std::string& text, bool confirm);
    void dropForTest(const std::vector<std::string>& uris, const std::string& text) { onDrop(uris, text); }
    bool scrollbarVisible() const { return scrollbar_.get_visible(); }
    void setScrollbar(int mode);

    // M2 stage 3: scrollback search. setSearch() finds every match (history + screen), highlights
    // them and goes to the newest one; searchStep() moves to the next/previous one (wrapping) and
    // scrolls it into view. Output that arrives while a search is open re-runs it (debounced).
    int setSearch(const std::string& query, bool caseSensitive);
    int setSearch(const std::string& query, const SearchOptions& opt);
    bool searchPatternOk() const { return searchPatternOk_; }
    bool searchStep(bool backward);
    void clearSearch();
    int searchCount() const { return static_cast<int>(matches_.size()); }
    int searchIndex() const { return matchIndex_; }  // -1: none
    const std::vector<SearchMatch>& searchMatches() const { return matches_; }
    sigc::signal<void> signalSearchChanged;  // matches or the current match changed
    // M6 item 1: right-click menu. Shift+right-click opens it while an application reports the
    // mouse. The window answers the requests (settings dialog, new window, search bar,
    // fullscreen, menubar).
    sigc::signal<void> signalSettingsRequested;
    sigc::signal<void> signalNewWindowRequested;
    sigc::signal<void> signalFindRequested;
    sigc::signal<void> signalFullscreenRequested;
    sigc::signal<void, bool> signalMenubarRequested;
    sigc::signal<void, int, int> signalGridResized;
    std::function<bool()> isMenubarShown, isFullscreen;  // set by the window (menu check marks)
    void popupContextMenuForTest() { prepareContextMenu(); }
    void setContextCell(int row, int col);
    std::string contextLink() const { return contextUri_; }
    // The user checked "don't ask again" on the paste dialog.
    sigc::signal<void> signalPasteConfirmOff;
    void setConfirmPaste(bool ask) { opts_.confirmPaste = ask; }
    Gtk::Menu& contextMenu() { return menu_; }  // tests
    Gtk::MenuItem& contextCopy() { return menuCopy_; }
    Gtk::MenuItem& contextPaste() { return menuPaste_; }
    Gtk::MenuItem& contextOpenLink() { return menuOpenLink_; }
    Gtk::MenuItem& contextCopyLink() { return menuCopyLink_; }
    bool glAreaLive() const { return static_cast<bool>(gl_); }
    std::string exportScrollback(bool html) const { return session_ ? session_->exportScrollback(html) : std::string(); }
    Gtk::MenuItem& contextSettings() { return menuSettings_; }
    Gtk::MenuItem& contextSelectAll() { return menuSelectAll_; }
    Gtk::MenuItem& contextSelectAllBuffer() { return menuSelectAllBuffer_; }
    Gtk::MenuItem& contextNewWindow() { return menuNewWindow_; }
    Gtk::CheckMenuItem& contextEffects() { return menuEffects_; }
    Gtk::CheckMenuItem& contextMenubar() { return menuMenubar_; }
    Gtk::Menu& contextProfiles() { return menuProfiles_; }
    Gtk::Menu& contextIntensity() { return menuIntensity_; }
    // M3: the search runs on a cache (SearchIndex) that is built in <= 4 ms idle slices; a query
    // typed before the cache is complete is pending (searchPending(), count 0) and finishes from
    // the idle worker. prepareSearch() starts building it ahead (the search bar opened).
    void prepareSearch(bool caseSensitive);
    void prepareSearch(const SearchOptions& opt);
    bool searchPending() const { return searchPending_; }
    double searchMaxMainMs() const { return searchMaxMainMs_; }  // longest main-thread search step
    void resetSearchStats() { searchMaxMainMs_ = 0; }
    // Settings dialog: live changes (all keep the session and its scrollback).
    const ViewOptions& options() const { return opts_; }
    void setFont(const std::string& family, int px);  // "" / 0: the profile's
    void setEffectsQuality(EffectsQuality q);
    void setScrollbackLines(long long lines);
    void commitScrollbackLimit();  // applies a pending lower limit (Settings closed)
    long long pendingScrollbackLimit() const { return pendingSbLimit_; }  // -1: none
    // Live reload: cursor shape/blink, effects on/off (-1: the profile decides), word chars.
    void applyLiveExtras(const std::string& cursorShape, bool cursorBlink, int effects, const std::string& wordChars);
    void setFrame(int frame);  // -1 profile default, 0 off, 1 on (only profiles with a bezel option)
    pid_t childPid() const { return session_->childPid(); }
    // Review item 9: the PTY's foreground process group is not the child's own (a shell runs a
    // job: ssh, an editor, a build). Returns the job's name ("" if none).
    std::string foregroundJob() const;
    void grabTerminalFocus();
    // Test hooks: the last composed grid (what is painted), the pause state.
    const Grid& shownGrid() const { return cur_; }
    bool windowVisible() const { return visible_; }
    bool animating() const { return animTickOn_; }
    bool frameClockActive() const { return frameTickId_ != 0; }
    long interactiveFrames() const { return stats_.interactiveFrames; }
    long surfaceAllocs() const { return surfaceAllocs_; }
    bool gpuAtlasLive() const { return gpu_ && gpu_->ok(); }
    // Wave 3: degauss, channel static, trails, screensaver.
    void applyFunOptions(const ViewOptions& o);
    void startDegauss();
    void startChannelStatic();
    void noteUserActivity();
    bool funAnimating() const { return fun_.animating(); }
    bool degaussActive() const { return fun_.degaussActive(); }
    bool channelStaticActive() const { return fun_.staticActive(); }
    bool screensaverActive() const { return fun_.screensaverActive(); }
    double degaussProgress() const { return fun_.degaussProgress(); }
    double funNowMs() const { return nowMs(); }
    FunEffects& fun() { return fun_; }
    const FunEffects& fun() const { return fun_; }
    void cellPixelOrigin(int& x, int& y, int& cellW, int& cellH) const;
    sigc::signal<void> signalFunChanged;  // overlay should redraw / start ticking
    bool terminalHasFocus() const;
    // M3 governor (see effects_governor.hpp). Test hooks: the governor (probe delays), extra
    // cost added to every measured effects frame (simulates a slow renderer).
    EffectsGovernor& governor() { return gov_; }
    bool qualityDemoted() const { return qualityDemoted_; }
    void setRenderCostForTest(double ms) { testRenderCostMs_ = ms; }
    // M3 item 1c: closing a view never waits for its child. It is sent SIGHUP (process group),
    // SIGKILL after kHangupGraceMs if still running, and reaped by a GLib child watch.
    static constexpr unsigned kHangupGraceMs = 2000;
    static void reapInBackground(pid_t pid, unsigned killAfterMs);
    static int pendingReaps();  // hung-up children not reaped yet (tests)
    // Last window / process exit: SIGKILL any child that ignored SIGHUP and reap it
    // before the terminal process returns, so it is not left under PID 1.
    static void finishPendingReaps(unsigned timeoutMs = 500);
    bool textBlinkOff() const { return textBlinkOff_; }
    bool visibleBlinkCells() const { return visibleBlink_; }

protected:
    void on_size_allocate(Gtk::Allocation& a) override;

private:
    std::string fontWarned_;  // the --font value already warned about
    int autoFontPx_ = 0;
    int zoomPx_ = 0;       // perf step 1: font zoom offset (px), see zoomFont()
    int fontPxInUse_ = 0;
    enum class Mode { Plain, Cpu, Gl };
    bool onKey(GdkEventKey* ev);
    bool onKeyRelease(GdkEventKey* ev);
    // Press, repeat and (when the app asked) release. Shortcuts are handled by onKey first.
    bool deliverKey(GdkEventKey* ev, bool release);
    // Review item 2: input methods (dead keys, Compose, ibus/fcitx for CJK). The IM shows its
    // own preedit (use_preedit off); committed text goes to the PTY.
    // gtkmm 3 has no IMContext wrapper: the GTK C API (a GtkIMMulticontext).
    GtkIMContext* im_ = nullptr;
    void onImCommit(const char* text);
    void noteImPreedit(bool active);
    void updateImCursor();
    // The key the input method is handling. A direct commit (Shift+a) must be
    // encoded from this event so kitty mode sees Shift; a real composition
    // (dead key, CJK) sets imComposing_ and is sent as text.
    GdkEventKey imKey_{};
    bool imKeyValid_ = false;
    bool imComposing_ = false;
    bool onButtonPress(GdkEventButton* ev);
    bool onButtonRelease(GdkEventButton* ev);
    bool onMotion(GdkEventMotion* ev);
    bool onScroll(GdkEventScroll* ev);
    bool cellAt(double x, double y, int& row, int& col) const;
    bool frameActive() const;      // effects on with a bezel
    bool mouseReporting(guint state) const;
    void scrollBy(int lines);  // + = back into history
    void applyScrollbar();
    void updateScrollbar();
    void openLink(const std::string& uri);
    void onScrollbar();
    void snapToBottom();
    void selectionChanged();
    void onChildExit(int status);
    void onBell();
    void onSyncHold(bool held);  // DEC 2026: hold presentation, with a 1 s timeout
    void updateBlink();
    void updateTextBlink();
    bool animationsEnabled() const;
    void sendKeyInput();       // common handling for anything typed
    void ensureWriteWatch();
    bool onPtyIo(Glib::IOCondition cond);
    void connectPtyWatch();
    bool readSlice(bool* more);
    void scheduleCompress();  // idle scrollback compression, then malloc_trim after a large flood
    sigc::connection compressIdle_;
    // Review item 14: the per-frame timing samples (ViewStats vectors) are kept only with --stats;
    // without it they grew by one double per frame for the whole session.
    void recordStat(std::vector<double>& v, double ms) {
        if (opts_.stats) v.push_back(ms);
    }  // one time-boxed PTY read + the view updates; false on EOF/HUP
    static constexpr int64_t kPtySliceUs = 10000;  // review item 1: at most ~10 ms per slice
    static constexpr int kFloodFps = 10;  // PR #6 review N1: effects frames per s while flooding
    double lastSliceCutMs_ = -1e9;
    double lastFloodPaintMs_ = -1e9;
    bool onDraw(const Cairo::RefPtr<Cairo::Context>& cr);
    bool onGlRender(const Glib::RefPtr<Gdk::GLContext>& ctx);
    void onGlRealize();
    void onGlUnrealize();
    void applyProfile();
    void applyColors();
    void chooseMode();
    void fallbackToCpu(const std::string& why);
    void layoutGrid();
    void relayout(int logicalW, int logicalH);
    void onScaleChanged();     // notify::scale-factor
    void applyScale();
    void allocateSurfaces();
    void ensureSrcSurface();  // Cairo source: plain/CPU always, GL only for Cairo-to-GL fallback
    void syncCpuOutput();     // out_ exists only while the C++ renderer is selected
    bool shiftCairoSurface(int rows);
    int pendingGpuScroll_ = 0;
    bool updateContent();      // grid -> source image, changed rows only; true if anything changed
    void requestFrame(bool interactive = false);  // capped content frame; interactive bypasses the CRT 30 fps cap
    void onFrameTimer();
    void updateAnimation();    // start/stop the effects tick
    bool onTick();
    bool onFrameClock(const Glib::RefPtr<Gdk::FrameClock>& clock);
    void ensureFrameClock();
    void stopFrameClock();
    void applyPendingResize();
    double nowMs() const;
    bool animationWanted() const;
    bool funTickWanted() const;
    bool probeWanted() const;
    void updateQuality();          // resolve effects-quality for the current renderer
    double baseTickIntervalMs() const;
    bool governTick();             // software rendering: keep the idle animation within cpuBudget

    ViewOptions opts_;
    Profile profile_;
    std::unique_ptr<GridPainter> painter_;
    std::unique_ptr<VtermSession> session_;
    Gtk::DrawingArea area_;
    std::unique_ptr<Gtk::GLArea> gl_;
    Gtk::Menu menu_;
    Gtk::MenuItem menuOpenLink_{"_Open Link", true}, menuCopyLink_{"Copy _Link", true};
    Gtk::SeparatorMenuItem menuLinkSep_;
    Gtk::MenuItem menuCopy_{"_Copy", true}, menuPaste_{"_Paste", true}, menuSettings_{"_Preferences...", true};
    Gtk::MenuItem menuSelectAll_{"Select _All in Window", true}, menuSelectAllBuffer_{"Select All in _Buffer", true};
    Gtk::MenuItem menuNewWindow_{"_New Window", true}, menuFind_{"_Find...", true};
    Gtk::MenuItem menuProfile_{"P_rofile", true}, menuIntensityItem_{"Effects _Intensity", true};
    Gtk::MenuItem menuZoomIn_{"Zoom _In", true}, menuZoomOut_{"Zoom _Out", true}, menuZoomReset_{"_Normal Size", true};
    Gtk::CheckMenuItem menuEffects_{"CRT _Effects", true}, menuFullscreen_{"F_ullscreen", true}, menuMenubar_{"Show _Menubar", true};
    Gtk::Menu menuProfiles_, menuIntensity_;
    bool menuSyncing_ = false;
    void buildContextMenu();
    void prepareContextMenu();
    void showContextMenu(GdkEventButton* ev);
    void ensureGlArea();
    void releaseGlArea();
    void wireDrawWidget(Gtk::Widget& w);
    bool wantsGlArea() const;
    bool keepsGlArea() const;  // hide, don't destroy, across Ctrl+Shift+E on a GL profile
    void onDrop(const std::vector<std::string>& uris, const std::string& text);
    Mode mode_ = Mode::Plain;
    bool effectsOn_ = false;
    bool glFailed_ = false;
    std::string glRenderer_, glError_;
    std::unique_ptr<CpuEffects> cpu_;
    std::unique_ptr<GlPipeline> glPipe_;
    std::unique_ptr<GpuGridRenderer> gpu_;
    bool gpuDirty_ = true;
    bool glParamsStale_ = false;
    // M2 effects quality: the profile's parameters after applyEffectsQuality().
    EffectParams fx_;
    EffectsQuality quality_ = EffectsQuality::Full;
    bool software_ = false;
    bool qualityDemoted_ = false;  // auto fell back to static: the budget was out of reach
    double tickIntervalMs_ = 50;
    EffectsGovernor gov_;
    sigc::connection probeTimer_;
    double testRenderCostMs_ = 0;
    bool governed() const;           // the governor is active for the current renderer/quality
    bool onPaintBegin(const Cairo::RefPtr<Cairo::Context>&);
    void onBeforePaint();
    void onAfterPaint();
    void disconnectAfterPaint();
    GdkFrameClock* afterPaintClock_ = nullptr;
    gulong beforePaintId_ = 0, afterPaintId_ = 0;
    bool painted_ = false;
    double frameCpu0_ = -1, uploadCpuMs_ = 0;
    bool onProbeTimer();
    bool cpuOutValid_ = false;     // out_ holds the effects output of the current source

    Grid cur_, next_, raw_;  // raw_: last uncomposed viewport (filledGrid); cur_: composed paint grid
    std::vector<char> paintRows_;
    bool gpuPaintFull_ = true;
    bool blinkPhaseDirty_ = false;
    bool paintedBlinkOff_ = false;
    int paintedHoverRow_ = -1, paintedHoverCol0_ = -1, paintedHoverCol1_ = -1;
    bool paintedSelActive_ = false;
    SelPos paintedSelStart_{}, paintedSelEnd_{};
    size_t paintedMatchCount_ = 0;
    int paintedMatchIndex_ = -1;
    bool paintedBell_ = false;
    bool paintedInverse_ = false;
    void copyGridRow(Grid& dst, const Grid& src, int r);
    void markPaintRow(int r);
    void applyRowOverlays(int r, const Grid& src, long top, bool inverse);
    int w_ = 0, h_ = 0;        // device pixels (logical size * scale_)
    int lw_ = 0, lh_ = 0;      // logical allocation
    int scale_ = 1;            // GTK scale factor (HiDPI)
    int marginX_ = 0, marginY_ = 0;
    cairo_surface_t* src_ = nullptr;   // RGB24 source image (what the plain view shows, GL upload)
    cairo_surface_t* out_ = nullptr;   // RGB24 C++ effects output; null on the GL and plain paths
    bool contentDirty_ = true;
    bool fullRepaint_ = true;
    int srcDirtyY0_ = 0, srcDirtyY1_ = 0;  // source rows not yet handed to the effects
    bool effectsSourceStale_ = true;
    double lastContentMs_ = -1e9;
    double lastFrameMs_ = -1e9;
    bool active_ = true, visible_ = true;
    sigc::connection io_, ptyIdle_;
    guint frameTickId_ = 0;
    bool animTickOn_ = false;
    bool interactiveEcho_ = false;
    double interactiveUntilMs_ = -1e9;
    double lastAnimTickMs_ = -1e9;
    bool hadGridLayout_ = false;
    bool resizeHudSuppressed_ = false;
    bool resizePending_ = false;
    int pendingLw_ = 0, pendingLh_ = 0;
    sigc::connection resizeTimer_;
    long surfaceAllocs_ = 0;
    gint64 t0_ = 0;
    // Checkpoint B state
    int scrollOffset_ = 0;
    Selection sel_;
    bool selecting_ = false;
    std::string selSnapshot_;  // the selected text (primary selection)
    // Review item 8: the selected text per line, taken once when the selection is made. Output
    // compares only the selected lines that are on the screen (history lines do not change), so
    // a big selection is not rebuilt on every PTY read.
    std::vector<std::string> selLines_;
    long selLinesBase_ = 0;
    bool selectionOverwritten();
    int pressedButtons_ = 0;  // bitmask of buttons reported to the application
    double wheelAccum_ = 0;
    bool exited_ = false, holding_ = false;
    guint childWatch_ = 0;
    Gtk::VScrollbar scrollbar_;
    bool scrollbarAdjusting_ = false;
    int hoverRow_ = -1, hoverCol0_ = -1, hoverCol1_ = -1;
    std::string hoverUri_;
    int hoverScanRow_ = -2, hoverScanCol_ = -2;
    long hoverScanLine_ = -1;
    unsigned long hoverScanEpoch_ = 0;
    int hoverScanScroll_ = -1;
    void invalidateHoverScan();
    void selectLineRange(long first, long last);
    std::string contextUri_;
    int contextRow_ = -1, contextCol_ = -1;
    sigc::connection writeWatch_, bellTimer_, blink_, textBlink_, syncTimer_;
    bool syncHold_ = false;  // synchronized output (DEC 2026) is open
    double lastBellMs_ = -1e9;
    bool bellFlash_ = false;
    bool inverseShown_ = false;  // margins currently painted for reverse video
    bool blinkOff_ = false;
    bool textBlinkOff_ = false;
    bool visibleBlink_ = false;
    long imCommits_ = 0;
    std::unordered_set<guint> heldKeys_;  // hardware keycodes currently down (repeat / release)
    sigc::connection freeHidden_;  // review item 3
    bool effectsFreed_ = false;
    void freeHiddenEffects();
    long long pendingSbLimit_ = -1;  // review item 10
    void applyScrollbackLimit(size_t lines);
    bool blinkExpired_ = false;  // blinked for the timeout without activity: solid until then
    double blinkSinceMs_ = 0;    // last key, output or focus-in
    int blinkTimeoutMs() const;
    void noteBlinkActivity();    // restarts the blink timeout
    bool lastAlt_ = false;
    ViewStats stats_;
    // Search state
    void refreshSearch();         // re-run the query, keep the current match where it was
    void revealMatch(int index);  // scroll so the match is visible
    std::string searchQuery_;
    bool searchCase_ = false;
    SearchOptions searchOpt_;
    bool searchPatternOk_ = true;
    std::vector<SearchMatch> matches_;
    int matchIndex_ = -1;
    sigc::connection searchRefresh_;
    SearchIndex searchIndex_;
    bool searchPending_ = false, pendingKeep_ = false;
    sigc::connection searchWork_;
    double searchMaxMainMs_ = 0;
    bool searchIndexStep(long long deadlineUs);  // true: cache complete
    bool searchCacheSensitive() const;           // regex keeps original case for [A-Z]
    void startSearchWork();
    bool onSearchWork();
    void finishSearch(bool keepCurrent);
    void noteSearchTime(gint64 t0);
    // Async callbacks (clipboard requests) hold a weak_ptr to this; it expires in the
    // destructor, so a reply that arrives after the window closed is ignored.
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
    FunEffects fun_;
    sigc::connection saverIdle_;
    bool onSaverIdle();
    void syncFunAudio();
    void armScreensaverWatch();
};

}  // namespace lterm
