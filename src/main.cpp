// SPDX-License-Identifier: GPL-3.0-or-later
// Lunduke Terminal entry point.
//   lunduke-terminal [--profile ID] [--effects|--no-effects] [--renderer auto|gl|cpu]
//                    [--threads N] [--effects-fps N] [--max-fps N] [--no-pause-unfocused]
//                    [--effects-quality auto|full|reduced|static] [--cpu-budget PERCENT]
//                    [--font FAMILY] [--font-px N] [--size WxH] [--quit-after MS] [--stats] [--stats-every S]
//                    [--scrollback N] [--login]
//                    [--cwd|--workdir|--working-directory DIR] [--on-exit close|hold|hold-on-error]
//                    [--hold] [--bell LIST] [--cursor-shape block|underline|bar]
//                    [--cursor-blink|--no-cursor-blink]
//                    [--frame|--no-frame] [--frame-size PX] [--frame-color #RRGGBB]
//                    [--frame-shininess 0..1] [--rgb-shift 0..1]
//                    [-T|--title TITLE] [--list-profiles] [-h|--help] [--version]
//                    [-e|-x|--execute COMMAND ARGS...]
// --quit-after is in milliseconds. --help/--version print to stdout and exit 0; an unknown
// option exits 2, and so does a bad --renderer, --on-exit, --cursor-shape or --effects-quality
// value (other values are not checked).
// Settings (optional): $XDG_CONFIG_HOME/lunduke-terminal/settings.ini, group [terminal], keys
// profile, effects (true/false), renderer, threads, effects-fps, max-fps, pause-unfocused,
// effects-quality, cpu-budget (percent of one core, software rendering only, 0 = off),
// font, font-px, scrollback-lines, login-shell, cwd, on-exit, bell (comma list of visual,
// urgent, audible or none), cursor-shape, cursor-blink, word-chars, frame (true/false),
// frame-size, frame-color, frame-shininess, rgb-shift. Command-line options win.
// The settings dialog (Ctrl+Shift+S) writes profile, font, font-px, effects-quality,
// scrollback-lines and frame there ("Save as default"), keeping the other keys.
// Keys: Ctrl+Shift+T new tab, Ctrl+Shift+W close tab, Ctrl+PgUp/PgDn switch tabs,
// Ctrl+Shift+F search the scrollback, Ctrl+Shift+S settings, F11 fullscreen,
// Ctrl+=/Ctrl++/Ctrl+- font zoom (per tab, not saved), Ctrl+0 zoom reset.
#include "cli.hpp"
#include "custom_profiles.hpp"
#include "settings_load.hpp"
#include "terminal_window.hpp"

#include <gtkmm.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <malloc.h>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sys/wait.h>

#ifndef LTERM_VERSION
#define LTERM_VERSION "unknown"
#endif

namespace {

// Keep in sync with the option parser in main() and the README.
const char kUsage[] =
    "Usage: lunduke-terminal [OPTION...] [-e COMMAND [ARGS...]]\n"
    "A terminal emulator with CRT effects.\n"
    "\n"
    "Profile and effects:\n"
    "  --profile ID              color/effects profile (see --list-profiles)\n"
    "  --list-profiles           list the built-in and custom profiles and exit\n"
    "  --effects, --no-effects   force the CRT effects on or off (default: the profile decides)\n"
    "  --renderer auto|gl|cpu    effects back-end (default auto: GL, the C++ path if GL fails)\n"
    "  --effects-quality auto|full|reduced|static\n"
    "                            effects level (default auto: reduced on software rendering)\n"
    "  --effects-fps N           animated effects ticks per second (default 20)\n"
    "  --max-fps N               cap for content updates (default 60)\n"
    "  --cpu-budget PERCENT      software rendering only: slow the animation until painting it\n"
    "                            uses at most PERCENT of one core (default 15, 0 = off)\n"
    "  --threads N               C++ fallback threads (default 4)\n"
    "  --no-pause-unfocused      keep animating while the window is inactive\n"
    "  --frame, --no-frame       bezel on/off; --frame-size PX, --frame-color #RRGGBB,\n"
    "                            --frame-shininess 0..1 tune it\n"
    "  --rgb-shift 0..1          chromatic RGB shift\n"
    "  --effects-intensity 0..100\n"
    "                            scale every CRT effect (default 100 %)\n"
    "  --crt-animation, --no-crt-animation\n"
    "                            CRT warm-up when a window opens and power-off when it closes\n"
    "                            (default on; off when GTK animations are off)\n"
    "\n"
    "Text and window:\n"
    "  --font FAMILY             font family (default: the profile's)\n"
    "  --font-px N               font size in pixels (default: the profile's)\n"
    "  --size WxH                initial window size in pixels (default: the profile's\n"
    "                            grid, 80x24 or 40x25, in a 4:3 window for retro profiles;\n"
    "                            plain and modern stay a tight 80x24. Fits the screen.)\n"
    "  --geometry COLSxROWS[+X+Y]\n"
    "                            terminal grid in characters and window position\n"
    "  --maximize, --fullscreen  open maximized or fullscreen\n"
    "  --zoom Z                  font zoom: a factor (1.5) or a level -7..7 (1.2x a step)\n"
    "  --show-menubar, --hide-menubar\n"
    "                            menubar on or off (default on; Ctrl+Shift+M toggles it)\n"
    "  --class CLASS, --role ROLE\n"
    "                            X11 WM_CLASS class and window role\n"
    "  -T, --title TITLE         window title (also --title=TITLE)\n"
    "  --scrollback N            scrollback lines (default 5000)\n"
    "  --scrollbar auto|on|off   scrollback bar (default auto: on for plain and\n"
    "                            modern, off for CRT profiles so the tube is unchanged)\n"
    "                            confirm-paste in settings asks before a multi-line paste\n"
    "                            and before sudo (multi-line is skipped in bracketed paste)\n"
    "  --cursor-shape block|underline|bar, --cursor-blink, --no-cursor-blink\n"
    "  --bell LIST               comma list of visual, urgent, audible or none\n"
    "                            (default: urgent. No screen flash and no beep.)\n"
    "\n"
    "Session:\n"
    "  -e COMMAND [ARGS...]      run COMMAND instead of the shell. One quoted string is split\n"
    "                            like a shell would (-e \"htop -d 5\"); several words are the\n"
    "                            command and its arguments, passed to exec\n"
    "  -x, --execute, -- COMMAND [ARGS...]\n"
    "                            the rest of the line is the command and its arguments\n"
    "  --command=CMD             CMD as one string, split like a shell would\n"
    "  --window, --tab           start the options of another window (one terminal per\n"
    "                            window: --tab opens a window too)\n"
    "  --disable-server          start this window in its own process\n"
    "  --standalone, --new-process\n"
    "                            same as --disable-server (do not join a running instance)\n"
    "  --login                   start the shell as a login shell\n"
    "  --cwd DIR, --workdir DIR, --working-directory DIR\n"
    "                            working directory (also --cwd=DIR, --workdir=DIR,\n"
    "                            --working-directory=DIR). Thunar and other launchers use these\n"
    "  --on-exit close|hold|hold-on-error\n"
    "                            what the window does when the command exits (default hold-on-error)\n"
    "  -H, --hold                same as --on-exit hold\n"
    "\n"
    "Testing and diagnostics:\n"
    "  --quit-after MS           close the window after MS milliseconds\n"
    "  --stats                   print frame statistics on exit\n"
    "  --stats-every S           print a memory line on stdout every S seconds\n"
    "  -h, --help                show this help and exit\n"
    "  --version                 show the version and exit\n"
    "\n"
    "Keys:\n"
    "  Ctrl+Shift+N / Ctrl+Shift+W   new window / close window\n"
    "  Ctrl+Shift+M                  show or hide the menubar\n"
    "  Ctrl+Shift+A                  select all in window\n"
    "  Ctrl+Alt+Shift+A              select all in buffer\n"
    "  Ctrl+Shift+F                  search the scrollback\n"
    "  Ctrl+Shift+S                  settings\n"
    "  Ctrl+Shift+C / Ctrl+Shift+V   copy / paste (Shift+Insert pastes the primary selection)\n"
    "  Ctrl+Shift+E                  toggle the effects\n"
    "  Ctrl+Shift+P                  next profile\n"
    "  Ctrl+Shift+D                  degauss the CRT\n"
    "  Shift+PgUp/PgDn/Home/End      scroll the scrollback\n"
    "  F11                           toggle fullscreen\n"
    "  Ctrl+= or Ctrl++ / Ctrl+-     font 1 px bigger / smaller (this window only, not saved)\n"
    "  Ctrl+0                        font back to the profile's size (or the --font-px/Settings one)\n"
    "\n"
    "Settings: $XDG_CONFIG_HOME/lunduke-terminal/settings.ini (command-line options win).\n";


void parseBell(lterm::ViewOptions& o, const std::string& list) {
    o.bellVisual = o.bellUrgent = o.bellAudible = false;
    size_t i = 0;
    while (i <= list.size()) {
        size_t j = list.find(',', i);
        if (j == std::string::npos) j = list.size();
        std::string t = list.substr(i, j - i);
        t.erase(0, t.find_first_not_of(' '));
        t.erase(t.find_last_not_of(' ') + 1);
        if (t == "visual") o.bellVisual = true;
        else if (t == "urgent") o.bellUrgent = true;
        else if (t == "audible") o.bellAudible = true;
        else if (!t.empty() && t != "none") std::fprintf(stderr, "lunduke-terminal: unknown bell type '%s'\n", t.c_str());
        i = j + 1;
    }
}

void loadSettings(lterm::ViewOptions& o) {
    const std::string path = Glib::build_filename(Glib::get_user_config_dir(), "lunduke-terminal", "settings.ini");
    if (!Glib::file_test(path, Glib::FILE_TEST_EXISTS)) return;
    std::string text;
    try {
        text = Glib::file_get_contents(path);
    } catch (const Glib::Error& e) {
        std::fprintf(stderr, "lunduke-terminal: %s: %s\n", path.c_str(), e.what().c_str());
        return;
    }
    const lterm::SettingsValues s = lterm::parseSettingsIni(text);
    for (const auto& w : s.warnings)
        std::fprintf(stderr, "lunduke-terminal: %s: %s\n", path.c_str(), w.c_str());
    if (s.hasProfile) o.profile = s.profile;
    if (s.hasEffects) o.effects = s.effects ? 1 : 0;
    if (s.hasRenderer) o.renderer = s.renderer;
    if (s.hasThreads) o.threads = s.threads;
    if (s.hasEffectsFps) o.effectsFps = s.effectsFps;
    if (s.hasMaxFps) o.maxFps = s.maxFps;
    if (s.hasEffectsQuality) o.effectsQuality = s.effectsQuality;
    if (s.hasCpuBudget) o.cpuBudget = s.cpuBudget / 100.0;
    if (s.hasPause) o.pauseWhenUnfocused = s.pauseWhenUnfocused;
    if (s.hasFont) o.fontFamily = s.fontFamily;
    if (s.hasFontPx) o.fontPx = s.fontPx;
    if (s.hasScrollback) o.scrollbackLines = s.scrollbackLines;
    if (s.hasLogin) o.loginShell = s.loginShell;
    if (s.hasCwd) o.cwd = s.cwd;
    if (s.hasOnExit) o.onExit = s.onExit;
    if (s.hasBell) parseBell(o, s.bell);
    if (s.hasCursorShape) o.cursorShape = s.cursorShape;
    if (s.hasCursorBlink) o.cursorBlink = s.cursorBlink;
    if (s.hasWordChars) o.wordChars = s.wordChars;
    if (s.hasFrame) o.tube.frame = s.frame;
    if (s.hasFrameSize) o.tube.frameSize = s.frameSize;
    if (s.hasFrameColor) o.tube.frameColor = s.frameColor;
    if (s.hasFrameShininess) o.tube.frameShininess = s.frameShininess;
    if (s.hasRgbShift) o.tube.rgbShift = s.rgbShift;
    if (s.hasScrollbar) o.scrollbar = s.scrollbar;
    if (s.hasConfirmPaste) o.confirmPaste = s.confirmPaste;
    if (s.hasEffectsIntensity) o.effectsIntensity = s.effectsIntensity;
    if (s.hasCrtAnimation) o.crtAnimation = s.crtAnimation;
    if (s.hasMenubar) o.menubar = s.menubar;
    if (s.hasRetroAudio) o.retroAudio = s.retroAudio;
    if (s.hasRetroVolume) o.retroVolume = s.retroVolume;
    if (s.hasKeyClick) o.keyClick = s.keyClick;
    if (s.hasBellSound) o.bellSound = s.bellSound;
    if (s.hasCrtSounds) o.crtSounds = s.crtSounds;
    if (s.hasChannelStatic) o.channelStatic = s.channelStatic;
    if (s.hasCursorTrail) o.cursorTrail = s.cursorTrail;
    if (s.hasScreensaver) o.screensaverMin = s.screensaverMin;
}

// An option as a separate argument (`--name value`) or, for a long option, `--name=value`.
// 1 = matched and *value set, 0 = not this option, -1 = this option, argument missing
// (a message was printed).
int takeOpt(const std::string& a, const char* name, size_t& i, const std::vector<std::string>& args, std::string& value) {
    const std::string n = name;
    if (a == n) {
        if (i + 1 >= args.size()) {
            std::fprintf(stderr, "lunduke-terminal: %s requires an argument\nTry 'lunduke-terminal --help'.\n", name);
            return -1;
        }
        value = args[++i];
        return 1;
    }
    if (n.compare(0, 2, "--") != 0) return 0;
    const std::string pref = n + "=";
    if (a.compare(0, pref.size(), pref) == 0) {
        value = a.substr(pref.size());
        return 1;
    }
    return 0;
}

// First match wins, so the longer directory option is listed before --workdir.
int takeDir(const std::string& a, size_t& i, const std::vector<std::string>& args, std::string& value) {
    if (int t = takeOpt(a, "--working-directory", i, args, value)) return t;
    if (int t = takeOpt(a, "--workdir", i, args, value)) return t;
    return takeOpt(a, "--cwd", i, args, value);
}

int takeTitle(const std::string& a, size_t& i, const std::vector<std::string>& args, std::string& value) {
    if (int t = takeOpt(a, "--title", i, args, value)) return t;
    return takeOpt(a, "-T", i, args, value);
}

// `--size 80x24`, `--size=80x24` and `80X24`.
bool parseWindowSize(const std::string& s, int& w, int& h) {
    char sep = 0;
    if (std::sscanf(s.c_str(), "%d%c%d", &w, &sep, &h) != 3) return false;
    if (sep != 'x' && sep != 'X') return false;
    return w > 0 && h > 0;
}

}  // namespace

namespace {

struct Launch {
    lterm::ViewOptions opts;
    int w = 0, h = 0, quitAfter = 0, statsEvery = 0;
    bool sizeSet = false;
    std::string title = "Lunduke Terminal";  // -T/--title (x-terminal-emulator interface)
    lterm::Geometry geometry;
    bool hasGeometry = false, maximize = false, fullscreen = false;
    std::string wmClass, role;
};

// 0: go on, otherwise the exit status (an error message was printed, or --list-profiles ran).
int parseArgs(const std::vector<std::string>& args, Launch& L) {
    lterm::ViewOptions& opts = L.opts;
    std::string optArg;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--no-effects") opts.effects = 0;
        else if (a == "--effects") opts.effects = 1;
        else if (int taken = takeOpt(a, "--profile", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.profile = optArg;
        } else if (int taken = takeOpt(a, "--renderer", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.renderer = optArg;
        } else if (int taken = takeOpt(a, "--threads", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.threads = std::atoi(optArg.c_str());
        } else if (int taken = takeOpt(a, "--effects-fps", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.effectsFps = std::atoi(optArg.c_str());
        } else if (int taken = takeOpt(a, "--max-fps", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.maxFps = std::atoi(optArg.c_str());
        } else if (a == "--no-pause-unfocused") opts.pauseWhenUnfocused = false;
        else if (int taken = takeOpt(a, "--effects-quality", i, args, optArg)) {
            if (taken < 0) return 2;
            if (!parseEffectsQuality(optArg, opts.effectsQuality)) {
                std::fprintf(stderr, "lunduke-terminal: --effects-quality must be auto, full, reduced or static\n");
                return 2;
            }
        } else if (int taken = takeOpt(a, "--effects-intensity", i, args, optArg)) {
            if (taken < 0) return 2;
            char* end = nullptr;
            const long v = std::strtol(optArg.c_str(), &end, 10);
            if (optArg.empty() || *end != '\0' || v < 0 || v > 100) {
                std::fprintf(stderr, "lunduke-terminal: --effects-intensity must be 0 to 100\n");
                return 2;
            }
            opts.effectsIntensity = static_cast<int>(v);
        } else if (a == "--crt-animation") opts.crtAnimation = true;
        else if (a == "--no-crt-animation") opts.crtAnimation = false;
        else if (int taken = takeOpt(a, "--cpu-budget", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.cpuBudget = std::atof(optArg.c_str()) / 100.0;
        } else if (int taken = takeOpt(a, "--font", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.fontFamily = optArg;
        } else if (int taken = takeOpt(a, "--font-px", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.fontPx = std::atoi(optArg.c_str());
        } else if (int taken = takeOpt(a, "--zoom", i, args, optArg)) {
            if (taken < 0) return 2;
            if (!lterm::parseZoom(optArg, opts.fontScale)) {
                std::fprintf(stderr, "lunduke-terminal: --zoom must be a level from -7 to 7 or a factor such as 1.5\n");
                return 2;
            }
        } else if (int taken = takeOpt(a, "--size", i, args, optArg)) {
            if (taken < 0) return 2;
            if (!parseWindowSize(optArg, L.w, L.h)) {
                std::fprintf(stderr, "lunduke-terminal: --size must be WxH (for example 80x24)\n");
                return 2;
            }
            L.sizeSet = true;
        } else if (int taken = takeOpt(a, "--geometry", i, args, optArg)) {
            if (taken < 0) return 2;
            if (!lterm::parseGeometry(optArg, L.geometry)) {
                std::fprintf(stderr, "lunduke-terminal: --geometry must be COLSxROWS[+X+Y] (for example 100x30+0+0)\n");
                return 2;
            }
            L.hasGeometry = true;
            if (L.geometry.cols > 0) {
                opts.tube.gridCols = L.geometry.cols;
                opts.tube.gridRows = L.geometry.rows;
            }
        } else if (a == "--maximize") L.maximize = true;
        else if (a == "--fullscreen") L.fullscreen = true;
        else if (int taken = takeOpt(a, "--class", i, args, optArg)) {
            if (taken < 0) return 2;
            L.wmClass = optArg;
        } else if (int taken = takeOpt(a, "--role", i, args, optArg)) {
            if (taken < 0) return 2;
            L.role = optArg;
        } else if (a == "--disable-server" || a == "--standalone" || a == "--new-process") {
            // Handled in main(): this process does not join a running instance.
        } else if (a == "--show-menubar") opts.menubar = true;
        else if (a == "--hide-menubar") opts.menubar = false;
        else if (int taken = takeOpt(a, "--quit-after", i, args, optArg)) {
            if (taken < 0) return 2;
            L.quitAfter = std::atoi(optArg.c_str());
        } else if (a == "--stats") opts.stats = true;
        else if (int taken = takeOpt(a, "--stats-every", i, args, optArg)) {
            if (taken < 0) return 2;
            L.statsEvery = std::atoi(optArg.c_str());
        } else if (int taken = takeOpt(a, "--scrollback", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.scrollbackLines = std::strtoll(optArg.c_str(), nullptr, 10);
        } else if (a == "--login") opts.loginShell = true;
        else if (int taken = takeDir(a, i, args, optArg)) {
            if (taken < 0) return 2;
            opts.cwd = optArg;
        } else if (int taken = takeTitle(a, i, args, optArg)) {
            if (taken < 0) return 2;
            L.title = optArg;
        } else if (int taken = takeOpt(a, "--on-exit", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.onExit = optArg;
        } else if (a == "--hold" || a == "-H") opts.onExit = "hold";
        else if (int taken = takeOpt(a, "--bell", i, args, optArg)) {
            if (taken < 0) return 2;
            parseBell(opts, optArg);
        } else if (int taken = takeOpt(a, "--cursor-shape", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.cursorShape = optArg;
        } else if (a == "--cursor-blink") opts.cursorBlink = true;
        else if (a == "--no-cursor-blink") opts.cursorBlink = false;
        else if (a == "--frame") opts.tube.frame = 1;
        else if (a == "--no-frame") opts.tube.frame = 0;
        else if (int taken = takeOpt(a, "--frame-size", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.tube.frameSize = static_cast<float>(std::atof(optArg.c_str()));
        } else if (int taken = takeOpt(a, "--frame-color", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.tube.frameColor = optArg;
        } else if (int taken = takeOpt(a, "--frame-shininess", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.tube.frameShininess = static_cast<float>(std::atof(optArg.c_str()));
        } else if (int taken = takeOpt(a, "--rgb-shift", i, args, optArg)) {
            if (taken < 0) return 2;
            opts.tube.rgbShift = static_cast<float>(std::atof(optArg.c_str()));
        } else if (int taken = takeOpt(a, "--scrollbar", i, args, optArg)) {
            if (taken < 0) return 2;
            if (optArg == "auto") opts.scrollbar = -1;
            else if (optArg == "on") opts.scrollbar = 1;
            else if (optArg == "off") opts.scrollbar = 0;
            else {
                std::fprintf(stderr, "lunduke-terminal: --scrollbar must be auto, on or off\n");
                return 2;
            }
        } else if (a == "--list-profiles") {
            std::fputs(lterm::profileListText().c_str(), stdout);
            return -1;
        } else if (int taken = takeOpt(a, "--command", i, args, optArg)) {
            // xfce4-terminal / gnome-terminal: one string, parsed like a shell would.
            if (taken < 0) return 2;
            std::vector<std::string> one{optArg};
            if (optArg.find_first_of(" \t\n'\"\\") == std::string::npos) opts.command = one;
            else {
                try {
                    opts.command.clear();
                    for (const auto& w : Glib::shell_parse_argv(optArg)) opts.command.push_back(w);
                } catch (const Glib::Error& e) {
                    std::fprintf(stderr, "lunduke-terminal: --command: %s\n", e.what().c_str());
                    return 2;
                }
            }
        } else if (a == "-e") {
            std::vector<std::string> cmd;
            for (++i; i < args.size(); ++i) cmd.push_back(args[i]);
            opts.command = lterm::commandFromExecArgs(cmd);
        } else if (a == "-x" || a == "--execute" || a == "--") {
            opts.command.clear();
            for (++i; i < args.size(); ++i) opts.command.push_back(args[i]);
        } else {
            std::fprintf(stderr, "lunduke-terminal: unknown option %s\nTry 'lunduke-terminal --help'.\n", a.c_str());
            return 2;
        }
    }
    if (opts.renderer != "auto" && opts.renderer != "gl" && opts.renderer != "cpu") {
        std::fprintf(stderr, "lunduke-terminal: --renderer must be auto, gl or cpu\n");
        return 2;
    }
    if (opts.onExit != "close" && opts.onExit != "hold" && opts.onExit != "hold-on-error") {
        std::fprintf(stderr, "lunduke-terminal: --on-exit must be close, hold or hold-on-error\n");
        return 2;
    }
    if (opts.cursorShape != "block" && opts.cursorShape != "underline" && opts.cursorShape != "bar") {
        std::fprintf(stderr, "lunduke-terminal: --cursor-shape must be block, underline or bar\n");
        return 2;
    }
    if (opts.command.empty() && !args.empty() &&
        (args.back() == "-e" || args.back() == "-x" || args.back() == "--execute")) {
        std::fprintf(stderr, "lunduke-terminal: %s requires a command\n", args.back().c_str());
        return 2;
    }
    return 0;
}

void placeWindow(Gtk::Window& win, const lterm::Geometry& g, int w, int h) {
    if (!g.hasPosition) return;
    int sw = 0, sh = 0;
    if (auto display = Gdk::Display::get_default()) {
        auto mon = display->get_primary_monitor();
        if (!mon && display->get_n_monitors() > 0) mon = display->get_monitor(0);
        if (mon) {
            Gdk::Rectangle r;
            mon->get_geometry(r);
            sw = r.get_x() + r.get_width();
            sh = r.get_y() + r.get_height();
        }
    }
    // X geometry: a negative offset is from the right or bottom edge to the window's edge.
    const int x = g.xNegative ? std::max(0, sw - w - g.x) : g.x;
    const int y = g.yNegative ? std::max(0, sh - h - g.y) : g.y;
    win.move(x, y);
}

}  // namespace

namespace {

bool wantsStandalone(const std::vector<std::string>& args) {
    for (const auto& a : args) {
        if (a == "-e" || a == "-x" || a == "--execute" || a == "--") break;
        if (a == "--standalone" || a == "--new-process" || a == "--disable-server") return true;
    }
    return false;
}

void resolveCwd(Launch& L, const std::string& callerCwd) {
    if (L.opts.cwd.empty()) {
        if (!callerCwd.empty()) L.opts.cwd = callerCwd;
        return;
    }
    if (!callerCwd.empty() && !Glib::path_is_absolute(L.opts.cwd))
        L.opts.cwd = Glib::build_filename(callerCwd, L.opts.cwd);
}

struct AppRuntime {
    Glib::RefPtr<Gtk::Application> app;
    std::vector<std::unique_ptr<lterm::TerminalWindow>> windows;
    bool launchedCommand = false;
    bool sawCommandExit = false;
    int commandExit = 0;
};

int waitStatusToExit(int status) {
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

void attachWindow(AppRuntime& rt, Launch L) {
    auto win = std::unique_ptr<lterm::TerminalWindow>(new lterm::TerminalWindow(L.opts, L.title));
    if (!L.role.empty()) win->set_role(L.role);
    if (!L.sizeSet) {
        const lterm::WindowSize s = lterm::defaultWindowSize(L.opts);
        L.w = s.width;
        L.h = s.height + win->menubarHeight();
    }
    if (L.sizeSet) win->noteExplicitSize(true);  // --size: a preset switch keeps this size
    if (L.hasGeometry) win->noteGeometrySize(L.geometry.cols, L.geometry.rows);
    win->set_default_size(L.w, L.h);
    if (L.hasGeometry) placeWindow(*win, L.geometry, L.w, L.h);
    if (L.maximize) win->maximize();
    if (L.fullscreen) win->fullscreen();
    rt.app->add_window(*win);
    win->show();
    win->start();
    if (!L.opts.command.empty()) {
        rt.launchedCommand = true;
        if (lterm::TerminalView* v = win->view()) {
            v->signalExitStatus.connect([&rt](int status) {
                rt.sawCommandExit = true;
                rt.commandExit = waitStatusToExit(status);
            });
        }
    }
    const int quitAfter = L.quitAfter;
    lterm::TerminalWindow* raw = win.get();
    if (quitAfter > 0) Glib::signal_timeout().connect_once([raw] { raw->hide(); }, quitAfter);
    if (L.statsEvery > 0) {
        const gint64 t0 = g_get_monotonic_time();
        Glib::signal_timeout().connect_seconds([raw, t0] {
            const struct mallinfo2 mi = mallinfo2();
            lterm::ViewMemory sum;
            if (lterm::TerminalView* v = raw->view()) sum = v->memory();
            std::printf("stats-mem t=%.0f tabs=%d heap-arena=%zu heap-mmap=%zu heap-mmap-n=%zu heap-inuse=%zu "
                        "heap-free=%zu heap-releasable=%zu sb-lines=%zu sb-bytes=%zu glyphs=%zu glyph-bytes=%zu "
                        "textures=%d texture-bytes=%zu surface-bytes=%zu stat-samples=%zu\n",
                        (g_get_monotonic_time() - t0) / 1e6, raw->hasView() ? 1 : 0, mi.arena, mi.hblkhd, mi.hblks,
                        mi.uordblks + mi.hblkhd, mi.fordblks, mi.keepcost, sum.scrollbackLines, sum.scrollbackBytes,
                        sum.glyphs, sum.glyphBytes, sum.textures, sum.textureBytes, sum.surfaceBytes,
                        sum.statSamples);
            std::fflush(stdout);
            return raw->get_visible();
        }, static_cast<unsigned>(L.statsEvery));
    }
    win->signal_hide().connect([&rt, raw] {
        rt.windows.erase(std::remove_if(rt.windows.begin(), rt.windows.end(),
                                        [raw](const std::unique_ptr<lterm::TerminalWindow>& w) { return w.get() == raw; }),
                         rt.windows.end());
    });
    rt.windows.push_back(std::move(win));
}

int handleCommandLine(const Glib::RefPtr<Gio::ApplicationCommandLine>& cmd, AppRuntime* rt) {
    std::vector<std::string> args;
    int argc = 0;
    char** argv = cmd->get_arguments(argc);
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    g_strfreev(argv);
    const std::vector<std::vector<std::string>> windows = lterm::splitWindows(args);
    Launch base;
    loadSettings(base.opts);
    const std::string callerCwd = cmd->get_cwd();
    for (size_t n = 0; n < windows.size(); ++n) {
        Launch L;
        L.opts = base.opts;
        const int rc = parseArgs(windows[n], L);
        if (rc < 0) return 0;
        if (rc > 0) return rc;
        resolveCwd(L, callerCwd);
        if (!L.wmClass.empty()) gdk_set_program_class(L.wmClass.c_str());
        attachWindow(*rt, L);
    }
    if (windows.empty()) {
        resolveCwd(base, callerCwd);
        attachWindow(*rt, base);
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    // --help / --version before anything reads settings or profiles (their warnings would be noise).
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "-e" || a == "-x" || a == "--execute" || a == "--") break;  // the rest belongs to the command
        if (a == "-h" || a == "--help") {
            std::fputs(kUsage, stdout);
            return 0;
        }
        if (a == "--version") {
            std::printf("lunduke-terminal %s\n", LTERM_VERSION);
            return 0;
        }
    }
    {
        // M6 item 4: custom profiles (profiles/*.ini next to settings.ini) before the settings and
        // --profile pick one; a corrupt file is skipped with a message.
        std::vector<std::string> warnings;
        lterm::reloadCustomProfiles(&warnings);
        for (const auto& w : warnings) std::fprintf(stderr, "lunduke-terminal: profile %s\n", w.c_str());
    }
    const std::vector<std::string> all(argv + 1, argv + argc);
    const std::vector<std::vector<std::string>> windows = lterm::splitWindows(all);
    Launch L;
    loadSettings(L.opts);
    // Every window's options are checked before any window opens, including a
    // remote launch that will be forwarded to the running instance.
    for (size_t n = 0; n < windows.size(); ++n) {
        Launch check;
        check.opts = L.opts;
        const int rc = parseArgs(windows[n], n == 0 ? L : check);
        if (rc < 0) return 0;  // --list-profiles
        if (rc > 0) return rc;
    }
    const bool standalone = wantsStandalone(all);
    Gio::ApplicationFlags flags = Gio::APPLICATION_HANDLES_COMMAND_LINE;
    if (standalone) flags |= Gio::APPLICATION_NON_UNIQUE;
    auto app = Gtk::Application::create(argc, argv, "org.lunduke.LundukeTerminal", flags);
    Gtk::Window::set_default_icon_name("org.lunduke.LundukeTerminal");  // data/icons (meson install)
    AppRuntime rt;
    rt.app = app;
    app->signal_command_line().connect([&rt](const Glib::RefPtr<Gio::ApplicationCommandLine>& cmd) {
        return handleCommandLine(cmd, &rt);
    }, false);
    const int gtkRc = app->run(argc, argv);
    lterm::TerminalView::finishPendingReaps();
    if (rt.launchedCommand && rt.sawCommandExit) return rt.commandExit;
    return gtkRc;
}
