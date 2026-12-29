// SPDX-License-Identifier: GPL-3.0-or-later
// The main window: one TerminalView, the menubar, a scrollback search bar and the settings dialog.
#pragma once

#include "profile_editor.hpp"
#include "profile_gallery.hpp"
#include "terminal_view.hpp"

#include <gtkmm.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace lterm {

std::string settingsPath();  // $XDG_CONFIG_HOME/lunduke-terminal/settings.ini
// Writes the settings dialog's keys into settings.ini, keeping every other key; atomic (temp file
// + rename). A file that is not a valid key file is replaced (its text kept in <path>.corrupt)
// and *warning says so. False on error.
bool saveSettings(const ViewOptions& o, const std::string& path, std::string* error = nullptr,
                  std::string* warning = nullptr);

// PR #7 review: when settings.ini's [terminal] profile is `deletedId` (a custom profile that was
// just deleted), sets it to the default (amber), keeping every other key. True if it changed.
bool resetDeletedDefaultProfile(const std::string& path, const std::string& deletedId, std::string* error = nullptr);

// A new window: the profile's grid (80x24, or 40x25 for pixel-40col) in a 4:3 CRT for retro
// profiles, or a tight window for plain and modern. Shrunk so it fits the monitor work area.
// cellW/H are the device pixels the painter must use so that grid really fits. scale 1 is the
// logical size passed to set_default_size.
struct LaunchGrid {
    int cols = kDefaultCols, rows = kDefaultRows;
    int cellW = 1, cellH = 1;
    int scale = 1;
    WindowSize window;
};
// 1.1.0-7: chrome around the terminal area that the screen clamp keeps on screen. Logical px.
// The menubar is measured by the window (menubarHeight(), 0 when hidden); -1 assumes the
// default menubar height. The frame allowance covers a typical titlebar plus borders.
constexpr int kMenubarAllowancePx = 27;
struct LaunchChrome {
    int menubarPx = kMenubarAllowancePx;
    int frameWPx = 10;         // WM borders, left + right
    int frameHPx = 34;         // WM titlebar + borders, top + bottom
    int marginPx = 8;          // small comfort margin
    int comfortPercent = 90;   // the decorated window stays within this share of the work area
};
LaunchChrome launchChrome(int menubarPx);
LaunchGrid launchGrid(const Profile& profile, const std::string& family, int fontPx, bool effectsOn, int scale,
                      const LaunchChrome& chrome = LaunchChrome{});
WindowSize defaultWindowSize(const ViewOptions& opts);
// The client size of a new window with this profile: defaultWindowSize plus the menubar
// (menubarPx, 0 when hidden). The same size a preset switch resizes to.
WindowSize defaultClientSize(const ViewOptions& opts, int menubarPx);

class SettingsDialog;

// 1.1: one terminal per window. There are no tabs: File > New Window (Ctrl+Shift+N) and --tab
// start another lunduke-terminal process. The window has a menubar (View > Show Menubar hides
// it), the scrollback search bar and the settings dialog. A CRT warm-up plays when the window
// opens and a power-off collapse when it closes (CrtAnimation, effects profiles only).
class TerminalWindow : public Gtk::Window {
public:
    explicit TerminalWindow(const ViewOptions& opts, const std::string& title = "Lunduke Terminal");
    ~TerminalWindow() override;

    // Creates the terminal and runs opts.command (the shell when empty). Once per window: a
    // second call returns nullptr.
    TerminalView* start();
    TerminalView* view() { return view_.get(); }
    TerminalView* currentView() { return view_.get(); }
    bool hasView() const { return view_ != nullptr; }
    // Review item 9: closing asks first when the terminal runs a foreground job. confirmHook
    // (tests) answers instead of the dialog.
    void requestClose();
    // Closes without asking: the power-off animation (when on), then the terminal and the window go.
    void closeTerminal();
    std::function<bool(const std::string& question)> confirmHook;
    bool deleteEventForTest() { return on_delete_event(nullptr); }
    std::string runningJobs() const;  // the foreground job's name, "" if none

    // New Window: another process with this window's profile, in the shell's directory.
    // spawnHook (tests) gets the argv instead of the spawn.
    std::vector<std::string> newWindowArgv() const;
    void openNewWindow();
    std::function<void(const std::vector<std::string>&)> spawnHook;

    void showSearch();
    void hideSearch();
    bool searchShown() const { return searchBox_.get_visible(); }
    Gtk::SearchEntry& searchEntry() { return entry_; }
    Gtk::CheckButton& searchCase() { return case_; }
    Gtk::CheckButton& searchWord() { return word_; }
    Gtk::CheckButton& searchRegex() { return regex_; }
    std::string searchStatus() const { return count_.get_text(); }
    SearchOptions searchOptions() const;
    bool saveScrollbackTo(const std::string& path, bool html);
    void saveScrollback();

    void showSettings();
    SettingsDialog* settingsDialog() { return settings_.get(); }
    void showProfileGallery();
    ProfileGallery* profileGallery() { return gallery_.get(); }
    void degauss();
    Gtk::MessageDialog* confirmDialog() { return confirmDialog_.get(); }  // tests
    void showAbout();
    // Applies the dialog's options to the terminal.
    void applySettings(const ViewOptions& o);
    void commitScrollbackLimits();  // Settings closed: apply pending lower limits
    // M6 item 4: a custom profile was saved (oldId == newId), renamed or deleted (newId = the
    // default): a terminal that uses oldId gets newId again, so it shows the stored values.
    void profilesChanged(const std::string& oldId, const std::string& newId);
    const ViewOptions& options() const { return opts_; }
    std::string settingsFile;  // where "Save as default" and the menubar toggle write (tests point it elsewhere)

    bool handleKey(GdkEventKey* ev);  // window shortcuts; public for the tests
    // Perf step 1: F11. fullscreenState() is what the window manager last reported.
    void toggleFullscreen();
    bool fullscreenState() const { return fullscreen_; }

    // The menubar (File, Edit, View, Terminal, Help). Hidden with View > Show Menubar or
    // settings.ini menubar=false; the right-click menu can show it again.
    Gtk::MenuBar& menuBar() { return menubar_; }
    bool menubarShown() const { return menubar_.get_visible(); }
    void setMenubarShown(bool shown, bool save = true);
    int menubarHeight();  // natural height in logical px, 0 when hidden (first window size)

    // CRT warm-up (window opens) and power-off (window closes), see crt_animation.hpp.
    bool animationWanted() const;
    bool warmingUp() const { return anim_ == Anim::WarmUp; }
    bool poweringOff() const { return anim_ == Anim::PowerOff; }
    double animationProgress() const { return animT_; }  // 0..1 of the running animation
    bool funOverlayHasWindow() const { return funArea_.get_has_window(); }
    bool animOverlayHasWindow() const { return animArea_.get_has_window(); }
    bool resizeHudVisible() const { return resizeHudVisible_; }
    std::string resizeHudText() const;
    // Tests: the window counts as sized by the user (--size).
    void noteExplicitSize(bool on) { userSized_ = on; }
    // --geometry COLSxROWS chooses a size; a position-only --geometry +X+Y does not.
    void noteGeometrySize(int cols, int rows) {
        if (cols > 0 && rows > 0) noteExplicitSize(true);
    }
    bool userSized() const { return userSized_; }

protected:
    bool on_delete_event(GdkEventAny* ev) override;
    bool on_configure_event(GdkEventConfigure* ev) override;

private:
    void confirm(const std::string& question, const std::string& action, std::function<void()> yes);
    std::unique_ptr<Gtk::MessageDialog> confirmDialog_;
    void dropConfirmDialog();
    bool closeConfirmed_ = false;
    void closeLater();
    // Live reload of settings.ini and profiles/ (another program or window changed them).
    void startSettingsMonitor();
    void onConfigDirChanged(const Glib::RefPtr<Gio::File>& file, const Glib::RefPtr<Gio::File>& other,
                            Gio::FileMonitorEvent type);
    bool onReloadDue();
    void reloadFromDisk();

    std::string diskFingerprint() const;
    Glib::RefPtr<Gio::FileMonitor> dirMonitor_, profilesMonitor_;
    sigc::connection reloadTimer_;
    std::string seenFingerprint_;
public:
    // Tests: how many external reloads were applied to this window.
    int externalReloads() const { return externalReloads_; }
    void reloadFromDiskForTest() { reloadFromDisk(); }
    void noteSettingsWritten();
private:
    int externalReloads_ = 0;
    void finishClose();
    void buildMenubar();
    void syncMenus();
    void fillSubmenus();
    void onTerminalTitle(const std::string& t);
    void updateVisibility();
    void updateTitle();
    void updateSearchStatus();
    void runSearch();
    // Animation
    enum class Anim { None, WarmUp, PowerOff };
    void startAnimation(Anim a);
    bool onAnimTick();
    bool onAnimDraw(const Cairo::RefPtr<Cairo::Context>& cr);
    Anim anim_ = Anim::None;
    double animT_ = 0;
    gint64 animStartUs_ = 0;
    sigc::connection animTimer_;
    bool warmedUp_ = false;

    ViewOptions opts_;
    std::string baseTitle_, termTitle_;
    Gtk::Box vbox_{Gtk::ORIENTATION_VERTICAL};
    Gtk::MenuBar menubar_;
    Gtk::Overlay overlay_;
    // Windowless overlay canvases: no native GdkWindow of their own, so Gtk::Overlay's
    // pass-through lets every mouse click, drag, and wheel event reach the terminal below.
    Gtk::Box animArea_;
    Gtk::Box funArea_;
    bool onFunTick();
    bool onFunDraw(const Cairo::RefPtr<Cairo::Context>& cr);
    void syncFunOverlay();
    void onGridResized(int cols, int rows);
    sigc::connection funTimer_;
    // 1.1.0-7: a preset switch resizes the window to the new preset's default size, unless the
    // user sized the window (drag, --size), maximized or fullscreened it.
    void onProfileSwitched();
    void noteProgrammaticSize(int w, int h);
    void suppressResizeHudBriefly();
    bool isExpandedSize(bool full);
    bool managedState_ = false;
    gint64 resizeCandidateAtUs_ = 0;  // a resize that may turn out to be a WM maximize/fullscreen
    bool resizeCandidatePreviousUserSized_ = false;
    int resizeCandidatePreviousW_ = 0, resizeCandidatePreviousH_ = 0;
    int normalW_ = 0, normalH_ = 0;  // last normal (neither maximized nor fullscreen) client size
    bool restorePending_ = false;   // left maximized/fullscreen; waiting for the restored size
    bool userSized_ = false;       // the user chose the size: --size, or a resize we did not make
    bool sizeSeen_ = false;
    int lastW_ = 0, lastH_ = 0;     // last configured client size
    int progW_ = 0, progH_ = 0;     // size of our last programmatic resize (0: none pending)
    gint64 progAtUs_ = 0;
    sigc::connection hudUnsuppress_;
    bool resizeHudVisible_ = false;
    int resizeHudCols_ = 0, resizeHudRows_ = 0;
    sigc::connection resizeHudTimer_;
    Gtk::Box searchBox_{Gtk::ORIENTATION_HORIZONTAL, 4};
    Gtk::SearchEntry entry_;
    Gtk::CheckButton case_{"Match case"};
    Gtk::CheckButton word_{"Whole word"};
    Gtk::CheckButton regex_{"Regex"};
    Gtk::Button prev_, next_, closeSearch_;
    Gtk::Label count_;
    std::unique_ptr<TerminalView> view_;
    std::unique_ptr<SettingsDialog> settings_;
    std::unique_ptr<ProfileGallery> gallery_;
    sigc::connection dropSettingsIdle_, dropGalleryIdle_;
    void scheduleDropSettings();
    void scheduleDropGallery();
    // Menubar items whose state follows the terminal (syncMenus).
    Gtk::CheckMenuItem* miMenubar_ = nullptr;
    Gtk::CheckMenuItem* miEffects_ = nullptr;
    Gtk::CheckMenuItem* miFullscreen_ = nullptr;
    Gtk::MenuItem* miCopy_ = nullptr;
    Gtk::MenuItem* miDegauss_ = nullptr;
    Gtk::Menu profileMenu_, intensityMenu_;
    bool syncing_ = false;
    bool iconified_ = false, obscured_ = false, mapped_ = false, fullscreen_ = false;
    bool closing_ = false;
};

class SettingsDialog : public Gtk::Dialog {
public:
    SettingsDialog(TerminalWindow& win, const ViewOptions& current);
    ~SettingsDialog() override { autoSaveTimer_.disconnect(); }
    ViewOptions options() const;  // what the controls say
    void load(const ViewOptions& o);
    // Controls (public for the tests).
    Gtk::ComboBoxText profile, font, quality;
    Gtk::SpinButton fontPx, scrollback;
    Gtk::ComboBoxText frame;  // profile default / on / off
    Gtk::ComboBoxText scrollbar;  // auto / on / off
    Gtk::CheckButton confirmPaste{"Confirm multi-line and sudo pastes"};
    // I10: one slider for every CRT effect (0-100 %), and the I2 warm-up / power-off animation.
    Gtk::Scale intensity{Gtk::ORIENTATION_HORIZONTAL};
    Gtk::CheckButton crtAnimation{"CRT warm-up and power-off animation"};
    Gtk::CheckButton retroAudio{"Retro audio"};
    Gtk::Scale retroVolume{Gtk::ORIENTATION_HORIZONTAL};
    Gtk::ComboBoxText keyClick, bellSound, screensaver;
    Gtk::CheckButton crtSounds{"CRT power-on and degauss sounds"};
    Gtk::CheckButton channelStatic{"Channel-change static"};
    Gtk::CheckButton cursorTrail{"Phosphor cursor trail"};
    Gtk::Button galleryBtn{"Profile Gallery..."};
    // Hidden: settings are saved as they change now (auto-save). Kept so the tests' clicks and
    // the explicit save still work.
    Gtk::Button save{"Save as default"};
    Gtk::Label savedNote;  // "Changes are saved automatically." / a save error
    // "More settings in Command Center...": shown only when lcos-settings is installed.
    Gtk::Button commandCenter{"More settings in Command Center…"};
    bool commandCenterShown() const;
    Gtk::Label status;
    Gtk::Label scrollbackNote;  // review item 4: memory per tab when the scrollback is full
    void updateScrollbackNote();
    // M6 item 4: custom profiles. Built-ins are read-only: Edit, Rename and Delete work on
    // custom profiles only; "Copy to custom profile" starts one from any profile.
    Gtk::Button newProfile{"New..."}, copyProfile{"Copy to custom profile..."}, editProfile{"Edit..."},
        renameProfile{"Rename..."}, deleteProfile{"Delete"};
    Gtk::Label profileNote;
    std::unique_ptr<ProfileEditor> editor;  // the open editor (tests)
    // Tests answer instead of the dialogs: the name ("" = cancel), and the delete question.
    std::function<std::string(const std::string& title, const std::string& suggested)> askNameHook;
    std::function<bool(const std::string& question)> confirmDeleteHook;
    void fillProfiles(const std::string& activeId);
    void createProfile(bool copyCurrent);  // New / Copy to custom profile
    void editCurrentProfile();
    void renameCurrentProfile();
    void deleteCurrentProfile();

private:
    void changed();
    void buildUi();
    void syncChoices();
    void autoSave();
    void flushAutoSave();  // writes a pending automatic save now
    sigc::connection autoSaveTimer_;
    bool userEdited_ = false;
    std::string autoSaveWarning_;  // a corrupt-file warning from an automatic save, shown by the next explicit save
    // Live reload: the settings dialog shows what the window uses now.
    friend class TerminalWindow;
    std::vector<std::pair<Gtk::ComboBoxText*, std::vector<std::pair<std::string, Gtk::RadioButton*>>>> choices_;
    std::vector<std::pair<Gtk::CheckButton*, Gtk::Switch*>> switches_;
    bool syncingUi_ = false;
    void updateFrameSensitivity();
    // M6 item 3: with no size override the field shows the size the profile (and font) uses;
    // a profile change drops the override and shows the new profile's size.
    void syncFontPx(int overridePx);
    void updateProfileButtons();
    std::string askName(const std::string& title, const std::string& suggested, const std::string& renaming);
    TerminalWindow& win_;
    ViewOptions base_;
    bool loading_ = false;
    int autoPx_ = 0;           // the size shown when there is no override
    std::string lastProfile_;  // profile the controls were last applied with
};

}  // namespace lterm
