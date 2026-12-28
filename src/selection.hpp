// SPDX-License-Identifier: GPL-3.0-or-later
// Text selection over screen + scrollback (global line numbers), word/line expansion, text
// extraction, and the pixel -> cell mapping (including the CRT curvature warp).
#pragma once

#include "effects.hpp"

#include <cstdint>
#include <string>

namespace lterm {

// Anything that can provide cells by global line number (VtermSession, test doubles).
class LineSource {
public:
    virtual ~LineSource() = default;
    virtual int cols() const = 0;
    virtual long firstLine() const = 0;  // oldest line still available
    virtual long endLine() const = 0;    // one past the last screen line
    virtual std::string cellText(long line, int col) const = 0;  // "" = blank
    virtual int cellWidth(long line, int col) const = 0;         // 0 = right half of a wide char
    virtual bool wrapped(long line) const = 0;                   // soft-wrapped into line + 1
    // For caches (search): lines in [firstLine(), stableEnd()) do not change while they exist
    // (scrollback), until contentEpoch() changes (history cleared, lines popped back, resize).
    virtual long stableEnd() const { return firstLine(); }
    virtual unsigned long contentEpoch() const { return 0; }
    // Code points of a cell (at most max) and its width (0 = right half of a wide character).
    // The default goes through cellText()/cellWidth(); sources may do it without allocating.
    virtual int cellChars(long line, int col, uint32_t* out, int max, int* width) const;
};

// True for the empty last column of a soft-wrapped row whose wide character moved to the next
// row (copy and search skip it).
bool wideJumpGap(const LineSource& src, long line, int col, long end);

struct SelPos {
    long line = 0;
    int col = 0;
    bool operator<(const SelPos& o) const { return line < o.line || (line == o.line && col < o.col); }
    bool operator==(const SelPos& o) const { return line == o.line && col == o.col; }
};

enum class SelectMode { Char, Word, Line };

class Selection {
public:
    static const char* defaultWordChars() { return "-_./~:@%+=?&#"; }
    void setWordChars(std::string w) { wordChars_ = std::move(w); }

    // Press: remembers the anchor. A Char selection only becomes visible once the head moves to
    // another cell (a plain click clears); Word and Line are visible immediately.
    void begin(const LineSource& src, SelPos p, SelectMode mode);
    void extend(const LineSource& src, SelPos p);
    void clear() { active_ = false; }
    bool active() const { return active_; }
    SelectMode mode() const { return mode_; }

    // Normalised inclusive range.
    SelPos start() const { return start_; }
    SelPos end() const { return end_; }
    bool contains(long line, int col) const;
    std::string text(const LineSource& src) const;
    // !text(src).empty(), without building the text: stops at the first cell that would be
    // copied (PR #7 review: the right-click menu's Copy item asks this on every right-click).
    bool hasText(const LineSource& src) const;
    // The part of text() that lines [from, to] contribute (clipped to the selection); the
    // newline after a hard line end is included only between lines of the range.
    std::string text(const LineSource& src, long from, long to) const;

private:
    bool isWord(const std::string& ch) const;
    int classOf(const LineSource& src, long line, int col) const;
    void update(const LineSource& src);

    std::string wordChars_ = defaultWordChars();
    SelPos anchor_, head_, start_, end_;
    SelectMode mode_ = SelectMode::Char;
    bool active_ = false;
};

// Maps a pointer position in the widget to a grid cell. With curvature > 0 (the shader's
// screenCurvature * 0.4) the barrel warp is applied first: the shader shows, at output point p,
// the source pixel barrel(p), so the same forward function maps the mouse to the right cell.
// Returns false when the point falls outside the (warped) screen. row/col are clamped.
// With a bezel (frame.inset > 0) the warp works inside the glass and a point on the bezel,
// including the glass's rounded corners, is outside.
bool pointToCell(double x, double y, int width, int height, float curvature, int marginX, int marginY, int cellW,
                 int cellH, int rows, int cols, int& row, int& col, const FrameGeometry& frame = FrameGeometry{});

// Where the grid goes inside a widget of devW x devH device pixels (HiDPI: logical size times
// `scale`). Margins and the grid size are worked out in logical pixels and then multiplied by
// the scale, so the same logical window gets the same rows/cols at every scale. cellW/cellH are
// device pixels (GridPainter at that scale), marginMinPx is logical.
struct GridLayout {
    int marginX = 0, marginY = 0;  // device pixels
    int rows = 1, cols = 1;
};
// frameInset: logical px taken by a bezel on every side (the margins are then inside the glass).
GridLayout computeGridLayout(int devW, int devH, int scale, int cellW, int cellH, int marginMinPx, float marginFrac,
                             int frameInset = 0);

// First-launch character grid. The window is sized to this (windowSizeForGrid), not the other
// way round, so a new window is a standard terminal. A size the user already has (the window
// manager, or --size) is left alone.
constexpr int kDefaultCols = 80;
constexpr int kDefaultRows = 24;

// Logical pixel size of a window whose computeGridLayout is exactly `cols` x `rows`.
// The smallest such size: the aspect is the character grid plus the profile's margins and the
// bezel inset, with no spare row or column. cellW/cellH are device pixels at `scale`.
struct WindowSize {
    int width = 0, height = 0;  // logical pixels
};
WindowSize windowSizeForGrid(int cols, int rows, int cellW, int cellH, int scale, int marginMinPx, float marginFrac,
                             int frameInset = 0);

// Device-pixel cell box for a new window. `natCellW/H` are the font's own cell at `scale`.
// When `crtAspect` is set, one axis is stretched so windowSizeForGrid is 4:3 (the glass of a
// CRT) while the grid stays `cols` x `rows`. Glyphs are drawn into that box. A positive
// maxLogicalW/H then shrinks both axes together until the window fits the work area. 0 means
// no limit. The box is never smaller than 1 device pixel.
struct CellBox {
    int cellW = 1, cellH = 1;
};
// pixelFont (1.1.0-7): the font is a pixel font, which is only crisp at whole multiples of its
// design grid. When the limit shrinks the box, whole-number divisions of the font's own cell
// (1/2, 1/3, ...) are tried first, keeping the 4:3 stretch only when it is a whole multiple too;
// the fractional shrink is the fallback when no such division fits (or none is at least 6 px).
CellBox fitCellBox(int natCellW, int natCellH, int scale, int cols, int rows, int marginMinPx, float marginFrac,
                   int frameInset, bool crtAspect, int maxLogicalW = 0, int maxLogicalH = 0,
                   bool pixelFont = false);

}  // namespace lterm
