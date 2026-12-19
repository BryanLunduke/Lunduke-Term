// SPDX-License-Identifier: GPL-3.0-or-later
// Optional Fun Factor visuals: degauss wobble, channel-change static, phosphor
// cursor trails, and an idle CRT screensaver. Drawing is Cairo over the glass so
// the GL and CPU CRT paths share one overlay. Idle ticks stop when nothing moves.
#pragma once

#include "effects.hpp"

#include <cairo.h>

#include <vector>

namespace lterm {

inline constexpr double kDegaussMs = 900.0;
inline constexpr double kChannelStaticMs = 180.0;
inline constexpr double kTrailDecayMs = 220.0;

struct TrailSpot {
    int row = 0, col = 0;
    double bornMs = 0;
};

class FunEffects {
public:
    void setReducedMotion(bool on) { reducedMotion_ = on; }
    bool reducedMotion() const { return reducedMotion_; }

    void setCursorTrail(bool on);
    bool cursorTrail() const { return trailOn_; }
    void setChannelStatic(bool on) { staticEnabled_ = on; }
    bool channelStaticEnabled() const { return staticEnabled_; }
    void setScreensaverMinutes(int minutes);
    int screensaverMinutes() const { return saverMin_; }

    void startDegauss(double nowMs);
    void startChannelStatic(double nowMs);
    void noteCursor(int row, int col, double nowMs);
    void noteActivity(double nowMs);
    void wakeScreensaver();

    // Advance timers. Returns true while a visual still needs frames.
    bool tick(double nowMs);
    bool animating() const;
    bool degaussActive() const { return degaussOn_; }
    bool staticActive() const { return staticOn_; }
    bool screensaverActive() const { return saverOn_; }
    double degaussProgress() const { return degaussT_; }
    double staticProgress() const { return staticT_; }
    const std::vector<TrailSpot>& trails() const { return trails_; }
    bool idleDue(double nowMs) const;

    // gx/gy/gw/gh: glass in cairo units. cell maps a trail cell to a rectangle.
    void draw(cairo_t* cr, double nowMs, double gx, double gy, double gw, double gh, Rgb phosphor,
              int cellW, int cellH, int originX, int originY) const;

private:
    bool reducedMotion_ = false;
    bool trailOn_ = false;
    bool staticEnabled_ = true;
    int saverMin_ = 0;
    bool degaussOn_ = false, staticOn_ = false, saverOn_ = false;
    double degaussStart_ = 0, staticStart_ = 0, saverStart_ = 0;
    double degaussT_ = 0, staticT_ = 0;
    double lastActivityMs_ = 0;
    int lastRow_ = -1, lastCol_ = -1;
    std::vector<TrailSpot> trails_;
};

void drawDegaussOverlay(cairo_t* cr, double t, double gx, double gy, double gw, double gh, Rgb phosphor);
void drawChannelStaticOverlay(cairo_t* cr, double t, double gx, double gy, double gw, double gh);
void drawScreensaverOverlay(cairo_t* cr, double t, double gx, double gy, double gw, double gh, Rgb phosphor);

}  // namespace lterm
