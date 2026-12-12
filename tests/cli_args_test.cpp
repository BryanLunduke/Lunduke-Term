// SPDX-License-Identifier: GPL-3.0-or-later
// G5 / G6 command-line pieces (src/cli.cpp). No display needed.
#include "cli.hpp"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++failures;                                                  \
        }                                                                \
    } while (0)

using V = std::vector<std::string>;

int main() {
    using namespace lterm;
    // -e "cmd args" is one command line; several words stay as they are.
    CHECK((commandFromExecArgs({"htop -d 5"}) == V{"htop", "-d", "5"}));
    CHECK((commandFromExecArgs({"sh -c 'echo a b'"}) == V{"sh", "-c", "echo a b"}));
    CHECK((commandFromExecArgs({"htop", "-d", "5"}) == V{"htop", "-d", "5"}));
    CHECK((commandFromExecArgs({"frotz"}) == V{"frotz"}));
    CHECK((commandFromExecArgs({"echo 'unbalanced"}) == V{"echo 'unbalanced"}));
    CHECK((commandFromExecArgs({"/tmp/does not exist-lterm"}) == V{"/tmp/does", "not", "exist-lterm"}));

    // --geometry
    Geometry g;
    CHECK(parseGeometry("100x30", g) && g.cols == 100 && g.rows == 30 && !g.hasPosition);
    CHECK(parseGeometry("80x24+10+20", g) && g.cols == 80 && g.rows == 24 && g.hasPosition && g.x == 10 && g.y == 20 &&
          !g.xNegative && !g.yNegative);
    CHECK(parseGeometry("=80X25-0-5", g) && g.cols == 80 && g.rows == 25 && g.xNegative && g.yNegative && g.y == 5);
    CHECK(parseGeometry("+0+0", g) && g.cols == 0 && g.hasPosition);
    CHECK(!parseGeometry("80x", g));
    CHECK(!parseGeometry("x24", g));
    CHECK(!parseGeometry("80x24+1", g));
    CHECK(!parseGeometry("hello", g));
    CHECK(!parseGeometry("", g));

    // --zoom: a factor with a point, or an xfce4-terminal level.
    double f = 0;
    CHECK(parseZoom("1.5", f) && std::fabs(f - 1.5) < 1e-9);
    CHECK(parseZoom("0", f) && std::fabs(f - 1.0) < 1e-9);
    CHECK(parseZoom("2", f) && std::fabs(f - 1.44) < 1e-9);
    CHECK(parseZoom("-1", f) && f < 1.0);
    CHECK(!parseZoom("9", f));
    CHECK(!parseZoom("big", f));
    CHECK(!parseZoom("10.0", f));

    // --tab / --window: one window per separator, the options before them go to each.
    CHECK((splitWindows({"--profile", "green"}) == std::vector<V>{{"--profile", "green"}}));
    CHECK((splitWindows({"--tab"}) == std::vector<V>{{}}));
    CHECK((splitWindows({"--hold", "--tab", "-e", "top", "--window", "--command=htop"}) ==
           std::vector<V>{{"--hold", "-e", "top"}, {"--hold", "--command=htop"}}));
    // A command before the first --tab is the first window's own; the other options are shared.
    CHECK((splitWindows({"--hold", "-e", "top", "--tab", "-e", "htop"}) ==
           std::vector<V>{{"--hold", "-e", "top"}, {"--hold", "-e", "htop"}}));
    CHECK((splitWindows({"--command", "top -d 5", "-T", "t", "--window", "--command=htop"}) ==
           std::vector<V>{{"--command", "top -d 5", "-T", "t"}, {"-T", "t", "--command=htop"}}));
    CHECK((splitWindows({"--command=top", "--tab"}) == std::vector<V>{{"--command=top"}, {}}));
    // -x takes the rest of the line, --tab included.
    CHECK((splitWindows({"-x", "echo", "--tab"}) == std::vector<V>{{"-x", "echo", "--tab"}}));
    CHECK((splitWindows({"--", "ls", "--window"}) == std::vector<V>{{"--", "ls", "--window"}}));

    if (failures) std::fprintf(stderr, "cli_args_test: %d failure(s)\n", failures);
    else std::printf("cli_args_test: OK\n");
    return failures ? 1 : 0;
}
