// SPDX-License-Identifier: GPL-3.0-or-later
// I2: the CRT warm-up (a window opens) and power-off (it closes), drawn over the glass with
// Cairo, so the GL path, the C++ path and the bezel need no change.
//   warm-up   a dot stretches into a bright line, the line opens to the full picture with a
//             white flash, and the phosphor glow comes up from dim
//   power-off the picture brightens and collapses to a line, the line to a dot, the dot fades
#pragma once

#include "effects.hpp"

#include <cairo.h>

namespace lterm {

enum class CrtAnimation { WarmUp, PowerOff };

double crtAnimationMs(CrtAnimation a);
// t is 0..1. gx/gy/gw/gh: the glass in the context's units. phosphor: the tube's text colour.
void drawCrtAnimation(cairo_t* cr, CrtAnimation a, double t, double gx, double gy, double gw, double gh, Rgb phosphor);

}  // namespace lterm
