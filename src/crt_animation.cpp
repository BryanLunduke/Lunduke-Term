// SPDX-License-Identifier: GPL-3.0-or-later
#include "crt_animation.hpp"

#include <algorithm>
#include <cmath>

namespace lterm {

double crtAnimationMs(CrtAnimation a) { return a == CrtAnimation::WarmUp ? 1100.0 : 600.0; }

namespace {

double clamp01(double v) { return std::min(1.0, std::max(0.0, v)); }
double easeOut(double v) { return 1.0 - (1.0 - v) * (1.0 - v); }
double easeIn(double v) { return v * v; }
double phase(double t, double a, double b) { return clamp01((t - a) / (b - a)); }

// The beam colour: the phosphor pushed toward white (a fresh line is over-driven).
Rgb hot(Rgb c, double toWhite) {
    return Rgb{static_cast<float>(c.r + (1.0 - c.r) * toWhite), static_cast<float>(c.g + (1.0 - c.g) * toWhite),
               static_cast<float>(c.b + (1.0 - c.b) * toWhite)};
}

// Everything on the glass outside the open band [y0, y1) is black.
void blackOutside(cairo_t* cr, double gx, double gy, double gw, double gh, double y0, double y1) {
    cairo_set_source_rgb(cr, 0, 0, 0);
    if (y0 > gy) cairo_rectangle(cr, gx, gy, gw, y0 - gy);
    if (y1 < gy + gh) cairo_rectangle(cr, gx, y1, gw, gy + gh - y1);
    cairo_fill(cr);
}

// A horizontal beam line with a soft glow, centred on (cx, cy).
void beam(cairo_t* cr, double cx, double cy, double len, double alpha, Rgb c) {
    if (alpha <= 0 || len <= 0) return;
    const Rgb h = hot(c, 0.55);
    for (int i = 4; i >= 0; --i) {
        const double half = 1.0 + i * 2.5;
        const double a = alpha * (i == 0 ? 1.0 : 0.22 / i);
        cairo_set_source_rgba(cr, h.r, h.g, h.b, a);
        cairo_rectangle(cr, cx - len / 2 - i * 2, cy - half, len + i * 4, half * 2);
        cairo_fill(cr);
    }
}

void dot(cairo_t* cr, double cx, double cy, double r, double alpha, Rgb c) {
    if (alpha <= 0) return;
    const Rgb h = hot(c, 0.7);
    cairo_pattern_t* p = cairo_pattern_create_radial(cx, cy, 0, cx, cy, r * 4);
    cairo_pattern_add_color_stop_rgba(p, 0.0, 1, 1, 1, alpha);
    cairo_pattern_add_color_stop_rgba(p, 0.25, h.r, h.g, h.b, alpha);
    cairo_pattern_add_color_stop_rgba(p, 1.0, h.r, h.g, h.b, 0);
    cairo_set_source(cr, p);
    cairo_arc(cr, cx, cy, r * 4, 0, 2 * M_PI);
    cairo_fill(cr);
    cairo_pattern_destroy(p);
}

}  // namespace

void drawCrtAnimation(cairo_t* cr, CrtAnimation a, double t, double gx, double gy, double gw, double gh, Rgb c) {
    if (gw <= 0 || gh <= 0) return;
    t = clamp01(t);
    cairo_save(cr);
    cairo_rectangle(cr, gx, gy, gw, gh);
    cairo_clip(cr);
    const double cx = gx + gw / 2, cy = gy + gh / 2;
    if (a == CrtAnimation::WarmUp) {
        if (t < 0.12) {  // black tube, a dot
            cairo_set_source_rgb(cr, 0, 0, 0);
            cairo_paint(cr);
            dot(cr, cx, cy, 2.0, easeOut(phase(t, 0.0, 0.12)), c);
        } else if (t < 0.32) {  // the dot stretches into a line
            cairo_set_source_rgb(cr, 0, 0, 0);
            cairo_paint(cr);
            beam(cr, cx, cy, gw * easeOut(phase(t, 0.12, 0.32)), 1.0, c);
        } else if (t < 0.62) {  // the line opens to the full picture, flashing white
            const double v = easeOut(phase(t, 0.32, 0.62));
            const double h = 2.0 + (gh - 2.0) * v;
            const double y0 = cy - h / 2, y1 = cy + h / 2;
            const Rgb w = hot(c, 0.8);
            cairo_set_source_rgba(cr, w.r, w.g, w.b, 0.75 * (1.0 - v));
            cairo_rectangle(cr, gx, y0, gw, h);
            cairo_fill(cr);
            blackOutside(cr, gx, gy, gw, gh, y0, y1);
            beam(cr, cx, y0, gw, 0.6 * (1.0 - v), c);
            beam(cr, cx, y1, gw, 0.6 * (1.0 - v), c);
        } else {  // the phosphor glow comes up from dim
            const double v = phase(t, 0.62, 1.0);
            cairo_set_source_rgba(cr, 0, 0, 0, 0.6 * (1.0 - easeOut(v)));
            cairo_paint(cr);
        }
    } else {
        if (t < 0.45) {  // brighten and collapse to a line
            const double v = easeIn(phase(t, 0.0, 0.45));
            const double h = gh * (1.0 - v) + 2.0 * v;
            const double y0 = cy - h / 2, y1 = cy + h / 2;
            const Rgb w = hot(c, 0.8);
            cairo_set_source_rgba(cr, w.r, w.g, w.b, 0.85 * v);
            cairo_rectangle(cr, gx, y0, gw, h);
            cairo_fill(cr);
            blackOutside(cr, gx, gy, gw, gh, y0, y1);
            if (v > 0.6) beam(cr, cx, cy, gw, (v - 0.6) / 0.4, c);
        } else if (t < 0.78) {  // the line shrinks to a dot
            cairo_set_source_rgb(cr, 0, 0, 0);
            cairo_paint(cr);
            const double v = easeIn(phase(t, 0.45, 0.78));
            beam(cr, cx, cy, gw * (1.0 - v) + 4.0 * v, 1.0, c);
        } else {  // the dot fades
            cairo_set_source_rgb(cr, 0, 0, 0);
            cairo_paint(cr);
            dot(cr, cx, cy, 2.5, 1.0 - phase(t, 0.78, 1.0), c);
        }
    }
    cairo_restore(cr);
}

}  // namespace lterm
