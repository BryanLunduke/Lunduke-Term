// SPDX-License-Identifier: GPL-3.0-or-later
#include <sys/stat.h>
// Restyled settings dialog: live reload of settings.ini after an external atomic write, and
// the "More settings in Command Center..." button shown only when lcos-settings is on PATH.
// Skips without $DISPLAY.
#include "sanitizer.hpp"
#include "settings_style.hpp"
#include "terminal_window.hpp"
#include "profiles.hpp"

#include <gtkmm.h>
#include <glib/gstdio.h>

#include <cstdio>
#include <cstdlib>
#include <string>

static int failures = 0;
#define CHECK(c)                                                                      \
    do {                                                                              \
        if (!(c)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            ++failures;                                                               \
        }                                                                             \
    } while (0)

static void pump(int ms) {
    const gint64 end = g_get_monotonic_time() + ms * 1000;
    while (g_get_monotonic_time() < end) {
        while (Gtk::Main::events_pending()) Gtk::Main::iteration(false);
        g_usleep(5000);
    }
}

// Atomic write like Command Center does: a temporary file renamed over settings.ini.
static void atomicWrite(const std::string& path, const std::string& text) {
    Glib::file_set_contents(path, text);
}

int main(int argc, char** argv) {
    Gtk::Main kit(argc, argv);
    if (!Gdk::Display::get_default()) {
        std::printf("settings_ui_test: no display, skipped\n");
        return 77;
    }
    const std::string root = Glib::build_filename(Glib::get_tmp_dir(), "lterm-settings-ui-" + std::to_string(getpid()));
    const std::string cfg = root + "/cfg";
    const std::string ini = cfg + "/lunduke-terminal/settings.ini";
    g_mkdir_with_parents((cfg + "/lunduke-terminal/profiles").c_str(), 0700);
    g_setenv("XDG_CONFIG_HOME", cfg.c_str(), true);
    atomicWrite(ini, "[terminal]\nprofile=amber\n");

    // ---- Command Center detection ----
    const std::string bin = root + "/bin";
    g_mkdir_with_parents(bin.c_str(), 0700);
    g_setenv("PATH", bin.c_str(), true);
    CHECK(!lterm::commandCenterInstalled());
    {
        lterm::ViewOptions o;
        o.profile = "amber";
        o.crtAnimation = false;
        o.command = {"/bin/sh", "-c", "exec sleep 30"};
        lterm::TerminalWindow w(o);
        w.settingsFile = ini;
        w.show();
        w.start();
        pump(200);
        w.showSettings();
        pump(200);
        lterm::SettingsDialog* d = w.settingsDialog();
        CHECK(d != nullptr);
        if (d) {
            CHECK(!d->commandCenter.get_visible());
            CHECK(!d->commandCenterShown());
            CHECK(!d->save.get_visible());  // auto-save replaced "Save as default"
        }

        // ---- live reload: external atomic write ----
        const int before = w.externalReloads();
        atomicWrite(ini, "[terminal]\nprofile=green\neffects-intensity=40\nfont-px=20\n");
        pump(900);
        CHECK(w.externalReloads() > before);
        CHECK(w.view()->profile().id == "green");
        CHECK(w.view()->effectsIntensity() == 40);
        CHECK(w.view()->options().fontPx == 20);
        if (d) {
            CHECK(d->profile.get_active_id() == "green");
            CHECK(static_cast<int>(d->intensity.get_value() + 0.5) == 40);
        }
        // Several quick writes: debounced, ends on the last content, no crash.
        atomicWrite(ini, "[terminal]\nprofile=amber\n");
        atomicWrite(ini, "[terminal]\nprofile=plain\n");
        atomicWrite(ini, "[terminal]\nprofile=green\n");
        pump(900);
        CHECK(w.view()->profile().id == "green");

        // A change in the dialog is auto-saved, and its own write is not reloaded back.
        if (d) {
            const int r0 = w.externalReloads();
            d->profile.set_active_id("amber");
            pump(900);
            std::string text = Glib::file_get_contents(ini);
            CHECK(text.find("profile=amber") != std::string::npos);
            CHECK(w.externalReloads() == r0);
            CHECK(w.view()->profile().id == "amber");
            d->response(Gtk::RESPONSE_CLOSE);
        }

        // A custom profile edited on disk is picked up.
        const std::string prof = cfg + "/lunduke-terminal/profiles/Mine.ini";
        atomicWrite(prof, "[profile]\nforeground=#ff0000\nbackground=#000000\n");
        pump(900);
        CHECK(lterm::findProfile("custom:Mine") != nullptr);
        w.closeTerminal();
        pump(200);
    }

    // ---- with lcos-settings on PATH ----
    const std::string marker = root + "/cc-args.txt";
    Glib::file_set_contents(bin + "/lcos-settings", "#!/bin/sh\necho \"$@\" > " + marker + "\n");
    chmod((bin + "/lcos-settings").c_str(), 0755);
    CHECK(lterm::commandCenterInstalled());
    {
        lterm::ViewOptions o;
        o.profile = "amber";
        o.crtAnimation = false;
        o.command = {"/bin/sh", "-c", "exec sleep 30"};
        lterm::TerminalWindow w(o);
        w.settingsFile = ini;
        w.show();
        w.start();
        pump(200);
        w.showSettings();
        pump(200);
        lterm::SettingsDialog* d = w.settingsDialog();
        CHECK(d && d->commandCenter.get_visible());
        if (d) {
            d->commandCenter.clicked();
            pump(800);
            std::string args;
            try { args = Glib::file_get_contents(marker); } catch (...) {}
            CHECK(args == "--page terminal\n");
        }
        w.closeTerminal();
        pump(200);
    }
    std::printf("settings_ui_test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
