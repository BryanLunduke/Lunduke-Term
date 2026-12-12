// SPDX-License-Identifier: GPL-3.0-or-later
#include "cli.hpp"

#include <glibmm.h>

#include <cctype>
#include <cmath>
#include <cstdlib>

namespace {
bool isWindowSeparator(const std::string& a) { return a == "--tab" || a == "--window"; }
}  // namespace

namespace lterm {

bool parseGeometry(const std::string& spec, Geometry& g) {
    g = Geometry{};
    size_t i = 0;
    const std::string s = spec;
    if (i < s.size() && s[i] == '=') ++i;
    auto number = [&](int& out) {
        size_t j = i;
        while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) ++j;
        if (j == i || j - i > 6) return false;
        out = std::atoi(s.substr(i, j - i).c_str());
        i = j;
        return true;
    };
    if (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        if (!number(g.cols)) return false;
        if (i >= s.size() || (s[i] != 'x' && s[i] != 'X')) return false;
        ++i;
        if (!number(g.rows)) return false;
        if (g.cols <= 0 || g.rows <= 0) return false;
    }
    if (i < s.size()) {
        if (s[i] != '+' && s[i] != '-') return false;
        g.xNegative = s[i++] == '-';
        if (!number(g.x)) return false;
        if (i >= s.size() || (s[i] != '+' && s[i] != '-')) return false;
        g.yNegative = s[i++] == '-';
        if (!number(g.y)) return false;
        g.hasPosition = true;
    }
    return i == s.size() && (g.cols > 0 || g.hasPosition);
}

bool parseZoom(const std::string& s, double& factor) {
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (s.empty() || !end || *end != '\0' || !std::isfinite(v)) return false;
    if (s.find('.') != std::string::npos) {  // gnome-terminal: a factor
        if (v < 0.25 || v > 4.0) return false;
        factor = v;
        return true;
    }
    // xfce4-terminal: a level from -7 to 7 (0 = normal); each step is 1.2x.
    if (v < -7 || v > 7) return false;
    factor = std::pow(1.2, v);
    return true;
}

// G5: x-terminal-emulator -e "htop -d 5" (one string, as scripts and .desktop files pass it)
// is a command line. A single argument that is an existing file stays one word, so a program
// whose path has a space still runs.
std::vector<std::string> commandFromExecArgs(const std::vector<std::string>& args) {
    if (args.size() != 1) return args;
    const std::string& one = args[0];
    if (one.find_first_of(" \t\n'\"\\") == std::string::npos) return args;
    if (Glib::file_test(one, Glib::FILE_TEST_EXISTS)) return args;
    std::vector<std::string> out;
    try {
        for (const auto& w : Glib::shell_parse_argv(one)) out.push_back(w);
    } catch (const Glib::Error&) {
        return args;  // unbalanced quotes: run it as typed
    }
    return out.empty() ? args : out;
}

std::vector<std::vector<std::string>> splitWindows(const std::vector<std::string>& args) {
    // Options before the first --tab / --window apply to every window; each --tab or --window
    // starts the options of one more window (G6). -x/--execute and -- take the rest of the line;
    // -e takes the words up to the next --tab or --window. A command (-e or --command) before
    // the first separator belongs to a first window of its own, as in xfce4-terminal
    // ("-e top --tab -e htop" is two windows); the other options there still go to every window.
    std::vector<std::string> general, shared;
    std::vector<std::vector<std::string>> windows;
    std::vector<std::string>* cur = &general;
    bool rest = false, execWords = false, firstHasCommand = false, commandValue = false;
    for (const auto& a : args) {
        if (rest) {
            cur->push_back(a);
            continue;
        }
        if (isWindowSeparator(a)) {
            windows.emplace_back();
            cur = &windows.back();
            execWords = false;
            continue;
        }
        cur->push_back(a);
        const bool inGeneral = windows.empty();
        if (execWords) continue;
        if (commandValue) {  // the value of "--command VALUE"
            commandValue = false;
            continue;
        }
        if (a == "-x" || a == "--execute" || a == "--") rest = true;
        else if (a == "-e") {
            execWords = true;
            if (inGeneral) firstHasCommand = true;
        } else if (a == "--command" || a.compare(0, 10, "--command=") == 0) {
            commandValue = a == "--command";
            if (inGeneral) firstHasCommand = true;
        } else if (inGeneral) shared.push_back(a);
    }
    if (windows.empty()) return {general};
    std::vector<std::vector<std::string>> out;
    if (firstHasCommand) out.push_back(general);
    for (auto& w : windows) {
        w.insert(w.begin(), (firstHasCommand ? shared : general).begin(), (firstHasCommand ? shared : general).end());
        out.push_back(std::move(w));
    }
    return out;
}

}  // namespace lterm
