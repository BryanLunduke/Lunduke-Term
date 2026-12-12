// SPDX-License-Identifier: GPL-3.0-or-later
// Command-line pieces that xfce4-terminal and gnome-terminal users and scripts rely on (G5, G6).
#pragma once

#include <string>
#include <vector>

namespace lterm {

// --geometry [=][COLSxROWS][{+-}X{+-}Y] (X11 geometry; the size is in character cells).
struct Geometry {
    int cols = 0, rows = 0;
    bool hasPosition = false;
    int x = 0, y = 0;
    bool xNegative = false, yNegative = false;  // offset from the right / bottom edge
};
bool parseGeometry(const std::string& spec, Geometry& g);

// --zoom: a factor with a decimal point (gnome-terminal, 1.5) or an xfce4-terminal level from
// -7 to 7 (each step 1.2x, 0 = normal).
bool parseZoom(const std::string& s, double& factor);

// G5: the words after -e. One argument with spaces or quotes is a command line and is split
// like a shell would ("htop -d 5"); an argument that is an existing file stays one word.
std::vector<std::string> commandFromExecArgs(const std::vector<std::string>& args);

// G6: --tab and --window. Options before the first one apply to every window; each one starts
// the options of a window (1.1 has no tabs: --tab opens a window). -x, --execute and -- take
// the rest of the line; -e takes the words up to the next --tab or --window. A command (-e,
// --command) before the first separator is a first window of its own. Without a separator,
// one window with all the arguments.
std::vector<std::vector<std::string>> splitWindows(const std::vector<std::string>& args);

}  // namespace lterm
