// SPDX-License-Identifier: GPL-3.0-or-later
// The main window: one TerminalView, the menubar, a scrollback search bar and the settings dialog.
#pragma once

#include "profile_editor.hpp"
#include "terminal_view.hpp"

#include <gtkmm.h>

#include <functional>
#include <memory>
#include <string>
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
LaunchGrid launchGrid(const Profile& profile, const std::string& family, int fontPx, bool effectsOn, int scale);
WindowSize defaultWindowSize(const ViewOptions& opts);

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
    std::string searchStatus() const { return count_.get_text(); }

    void showSettings();
    SettingsDialog* settingsDialog() { return settings_.get(); }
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

protected:
    bool on_delete_event(GdkEventAny* ev) override;

private:
    void confirm(const std::string& question, const std::string& action, std::function<void()> yes);
    std::unique_ptr<Gtk::MessageDialog> confirmDialog_;
    void dropConfirmDialog();
    bool closeConfirmed_ = false;
    void closeLater();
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
    Gtk::DrawingArea animArea_;
    Gtk::Box searchBox_{Gtk::ORIENTATION_HORIZONTAL, 4};
    Gtk::SearchEntry entry_;
    Gtk::CheckButton case_{"Match case"};
    Gtk::Button prev_, next_, closeSearch_;
    Gtk::Label count_;
    std::unique_ptr<TerminalView> view_;
    std::unique_ptr<SettingsDialog> settings_;
    // Menubar items whose state follows the terminal (syncMenus).
    Gtk::CheckMenuItem* miMenubar_ = nullptr;
    Gtk::CheckMenuItem* miEffects_ = nullptr;
    Gtk::CheckMenuItem* miFullscreen_ = nullptr;
    Gtk::MenuItem* miCopy_ = nullptr;
    Gtk::Menu profileMenu_, intensityMenu_;
    bool syncing_ = false;
    bool iconified_ = false, obscured_ = false, mapped_ = false, fullscreen_ = false;
    bool closing_ = false;
};

class SettingsDialog : public Gtk::Dialog {
public:
    SettingsDialog(TerminalWindow& win, const ViewOptions& current);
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
    Gtk::Button save{"Save as default"};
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
