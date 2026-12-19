// SPDX-License-Identifier: GPL-3.0-or-later
#include "fun_effects.hpp"

#include <algorithm>
#include <cmath>

namespace lterm {
namespace {

double clamp01(double v) { return std::min(1.0, std::max(0.0, v)); }

}  // namespace

void FunEffects::setCursorTrail(bool on) {
    trailOn_ = on;
    if (!on) trails_.clear();
}

void FunEffects::setScreensaverMinutes(int minutes) {
    if (minutes != 5 && minutes != 10 && minutes != 15) minutes = 0;
    saverMin_ = minutes;
    if (saverMin_ == 0) saverOn_ = false;
}

void FunEffects::startDegauss(double nowMs) {
    if (reducedMotion_) return;
    degaussOn_ = true;
    degaussStart_ = nowMs;
    degaussT_ = 0;
}

void FunEffects::startChannelStatic(double nowMs) {
    if (reducedMotion_ || !staticEnabled_) return;
    staticOn_ = true;
    staticStart_ = nowMs;
    staticT_ = 0;
}

void FunEffects::noteCursor(int row, int col, double nowMs) {
    if (!trailOn_ || reducedMotion_) {
        lastRow_ = row;
        lastCol_ = col;
        return;
    }
    if (lastRow_ >= 0 && (row != lastRow_ || col != lastCol_)) {
        trails_.push_back(TrailSpot{lastRow_, lastCol_, nowMs});
        if (trails_.size() > 24) trails_.erase(trails_.begin());
    }
    lastRow_ = row;
    lastCol_ = col;
}

void FunEffects::noteActivity(double nowMs) {
    lastActivityMs_ = nowMs;
    if (saverOn_) wakeScreensaver();
}

void FunEffects::wakeScreensaver() { saverOn_ = false; }

bool FunEffects::idleDue(double nowMs) const {
    if (saverMin_ <= 0 || reducedMotion_ || saverOn_) return false;
    return nowMs - lastActivityMs_ >= saverMin_ * 60.0 * 1000.0;
}

bool FunEffects::tick(double nowMs) {
    if (degaussOn_) {
        degaussT_ = clamp01((nowMs - degaussStart_) / kDegaussMs);
        if (degaussT_ >= 1.0) degaussOn_ = false;
    }
    if (staticOn_) {
        staticT_ = clamp01((nowMs - staticStart_) / kChannelStaticMs);
        if (staticT_ >= 1.0) staticOn_ = false;
    }
    trails_.erase(std::remove_if(trails_.begin(), trails_.end(),
                                 [&](const TrailSpot& s) { return nowMs - s.bornMs >= kTrailDecayMs; }),
                  trails_.end());
    if (!saverOn_ && idleDue(nowMs)) {
        saverOn_ = true;
        saverStart_ = nowMs;
    }
    return animating();
}

bool FunEffects::animating() const {
    return degaussOn_ || staticOn_ || saverOn_ || !trails_.empty();
}

void drawDegaussOverlay(cairo_t* cr, double t, double gx, double gy, double gw, double gh, Rgb phosphor) {
    if (gw <= 0 || gh <= 0) return;
    t = clamp01(t);
    const double decay = 1.0 - t;
    const double wobble = std::sin(t * 18.0 * 3.14159265358979323846) * decay * gw * 0.018;
    cairo_save(cr);
    cairo_rectangle(cr, gx, gy, gw, gh);
    cairo_clip(cr);

    // Temporary RGB color-fringe: red left, blue right, fading with the coil.
    cairo_set_source_rgba(cr, 0.90, 0.10, 0.08, 0.28 * decay);
    cairo_rectangle(cr, gx + wobble - 5.0, gy, gw, gh);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 0.10, 0.20, 0.95, 0.28 * decay);
    cairo_rectangle(cr, gx + wobble + 5.0, gy, gw, gh);
    cairo_fill(cr);

    // Horizontal roll bands, like a tube settling after the degauss coil fires.
    const int bands = 7;
    for (int i = 0; i < bands; ++i) {
        const double y = gy + gh * (0.08 + 0.12 * i) + std::sin(t * 22.0 + i) * 6.0 * decay;
        const double h = 2.0 + 3.0 * decay;
        cairo_set_source_rgba(cr, phosphor.r, phosphor.g, phosphor.b, 0.10 * decay);
        cairo_rectangle(cr, gx + wobble * (i % 2 ? 1.4 : -1.0), y, gw, h);
        cairo_fill(cr);
    }
    // Soft phosphor bloom pulse at the start.
    cairo_set_source_rgba(cr, phosphor.r, phosphor.g, phosphor.b, 0.12 * decay * decay);
    cairo_paint(cr);
    cairo_restore(cr);
}

void drawChannelStaticOverlay(cairo_t* cr, double t, double gx, double gy, double gw, double gh) {
    if (gw <= 0 || gh <= 0) return;
    t = clamp01(t);
    const double a = (1.0 - t) * 0.28;
    cairo_save(cr);
    cairo_rectangle(cr, gx, gy, gw, gh);
    cairo_clip(cr);
    // Deterministic hash noise so tests and screenshots stay stable.
    const int rows = std::max(8, static_cast<int>(gh / 3.0));
    for (int i = 0; i < rows; ++i) {
        const unsigned h = static_cast<unsigned>(i * 1103515245u + static_cast<unsigned>(t * 1000) * 12345u);
        const double y = gy + (gh * i) / rows;
        const double shade = ((h >> 16) & 255) / 255.0;
        cairo_set_source_rgba(cr, shade, shade, shade, a * (0.35 + 0.65 * shade));
        cairo_rectangle(cr, gx, y, gw, gh / rows + 1.0);
        cairo_fill(cr);
    }
    const double roll = gy + gh * t;
    cairo_set_source_rgba(cr, 1, 1, 1, 0.18 * (1.0 - t));
    cairo_rectangle(cr, gx, roll, gw, 6.0);
    cairo_fill(cr);
    cairo_restore(cr);
}

void drawScreensaverOverlay(cairo_t* cr, double t, double gx, double gy, double gw, double gh, Rgb phosphor) {
    if (gw <= 0 || gh <= 0) return;
    cairo_save(cr);
    cairo_rectangle(cr, gx, gy, gw, gh);
    cairo_clip(cr);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.62);
    cairo_paint(cr);
    // Slow phosphor wander: burn-in protection, never a busy animation.
    const double cx = gx + gw * (0.50 + 0.28 * std::sin(t * 0.35));
    const double cy = gy + gh * (0.50 + 0.22 * std::cos(t * 0.27));
    cairo_pattern_t* p = cairo_pattern_create_radial(cx, cy, 4, cx, cy, std::min(gw, gh) * 0.22);
    cairo_pattern_add_color_stop_rgba(p, 0.0, phosphor.r, phosphor.g, phosphor.b, 0.55);
    cairo_pattern_add_color_stop_rgba(p, 1.0, phosphor.r, phosphor.g, phosphor.b, 0.0);
    cairo_set_source(cr, p);
    cairo_paint(cr);
    cairo_pattern_destroy(p);
    cairo_set_source_rgba(cr, phosphor.r, phosphor.g, phosphor.b, 0.18);
    cairo_select_font_face(cr, "DejaVu Sans Mono", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 14);
    cairo_move_to(cr, gx + 16, gy + gh - 18);
    cairo_show_text(cr, "idle  ·  press a key");
    cairo_restore(cr);
}

void FunEffects::draw(cairo_t* cr, double nowMs, double gx, double gy, double gw, double gh, Rgb phosphor, int cellW,
                      int cellH, int originX, int originY) const {
    if (trailOn_ && !trails_.empty() && cellW > 0 && cellH > 0) {
        cairo_save(cr);
        cairo_rectangle(cr, gx, gy, gw, gh);
        cairo_clip(cr);
        for (const auto& s : trails_) {
            const double age = clamp01((nowMs - s.bornMs) / kTrailDecayMs);
            const double a = (1.0 - age) * 0.28;  // subtle: never hides the glyph
            cairo_set_source_rgba(cr, phosphor.r, phosphor.g, phosphor.b, a);
            cairo_rectangle(cr, originX + s.col * cellW, originY + s.row * cellH, cellW, cellH);
            cairo_fill(cr);
        }
        cairo_restore(cr);
    }
    if (degaussOn_) drawDegaussOverlay(cr, degaussT_, gx, gy, gw, gh, phosphor);
    if (staticOn_) drawChannelStaticOverlay(cr, staticT_, gx, gy, gw, gh);
    if (saverOn_) drawScreensaverOverlay(cr, (nowMs - saverStart_) / 1000.0, gx, gy, gw, gh, phosphor);
}

}  // namespace lterm
