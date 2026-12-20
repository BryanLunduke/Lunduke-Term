// SPDX-License-Identifier: GPL-3.0-or-later
// A renderer-neutral character grid: filled from the VT engine (or a synthetic test frame) and
// painted with Pango/Cairo by GridPainter.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace lterm {

struct Color8 {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const Color8& o) const { return r == o.r && g == o.g && b == o.b; }
    bool operator!=(const Color8& o) const { return !(*this == o); }
};

// UTF-8 cell payload. Most cells are one ASCII byte or a short grapheme, so the bytes live
// inline (no heap). Longer clusters (ZWJ emoji, long combining sequences) spill to the heap.
class CellText {
public:
    static constexpr uint8_t kInline = 15;

    CellText() { inl_[0] = 0; }
    CellText(const char* s) { assign(s, s ? std::strlen(s) : 0); }
    CellText(const std::string& s) { assign(s.data(), s.size()); }
    CellText(const CellText& o) { copyFrom(o); }
    CellText(CellText&& o) noexcept { moveFrom(o); }
    ~CellText() { release(); }

    CellText& operator=(const CellText& o) {
        if (this != &o) {
            release();
            copyFrom(o);
        }
        return *this;
    }
    CellText& operator=(CellText&& o) noexcept {
        if (this != &o) {
            release();
            moveFrom(o);
        }
        return *this;
    }
    CellText& operator=(const char* s) {
        assign(s, s ? std::strlen(s) : 0);
        return *this;
    }
    CellText& operator=(const std::string& s) {
        assign(s.data(), s.size());
        return *this;
    }

    const char* data() const { return heap_ ? ptr_ : inl_; }
    const char* c_str() const { return data(); }
    size_t size() const { return len_; }
    bool empty() const { return len_ == 0; }
    char operator[](size_t i) const { return data()[i]; }
    const char* begin() const { return data(); }
    const char* end() const { return data() + len_; }
    std::string str() const { return std::string(data(), len_); }
    operator std::string() const { return str(); }
    bool inlined() const { return !heap_; }

    void clear() {
        release();
        heap_ = false;
        len_ = 0;
        inl_[0] = 0;
    }
    void assign(const char* s, size_t n) {
        if (n <= kInline) {
            release();
            heap_ = false;
            len_ = static_cast<uint8_t>(n);
            if (n) std::memcpy(inl_, s, n);
            inl_[n] = 0;
            return;
        }
        if (!heap_ || cap_ < n + 1) {
            release();
            cap_ = n + 1;
            ptr_ = new char[cap_];
            heap_ = true;
        }
        std::memcpy(ptr_, s, n);
        ptr_[n] = 0;
        len_ = static_cast<uint16_t>(n > 65535 ? 65535 : n);
    }
    void pushByte(char c) {
        const size_t n = len_;
        if (!heap_ && n < kInline) {
            inl_[n] = c;
            inl_[n + 1] = 0;
            len_ = static_cast<uint8_t>(n + 1);
            return;
        }
        std::string tmp(data(), n);
        tmp.push_back(c);
        assign(tmp.data(), tmp.size());
    }

    bool operator==(const CellText& o) const { return len_ == o.len_ && std::memcmp(data(), o.data(), len_) == 0; }
    bool operator!=(const CellText& o) const { return !(*this == o); }
    bool operator==(const char* s) const {
        const size_t n = s ? std::strlen(s) : 0;
        return len_ == n && (n == 0 || std::memcmp(data(), s, n) == 0);
    }
    bool operator!=(const char* s) const { return !(*this == s); }
    bool operator==(const std::string& s) const { return len_ == s.size() && std::memcmp(data(), s.data(), len_) == 0; }
    bool operator!=(const std::string& s) const { return !(*this == s); }

private:
    void release() {
        if (heap_) {
            delete[] ptr_;
            ptr_ = nullptr;
            heap_ = false;
            cap_ = 0;
        }
    }
    void copyFrom(const CellText& o) {
        heap_ = false;
        cap_ = 0;
        ptr_ = nullptr;
        assign(o.data(), o.len_);
    }
    void moveFrom(CellText& o) {
        heap_ = o.heap_;
        len_ = o.len_;
        cap_ = o.cap_;
        if (o.heap_) {
            ptr_ = o.ptr_;
            o.ptr_ = nullptr;
            o.heap_ = false;
            o.cap_ = 0;
        } else {
            std::memcpy(inl_, o.inl_, static_cast<size_t>(o.len_) + 1);
        }
        o.len_ = 0;
        o.inl_[0] = 0;
    }

    bool heap_ = false;
    uint16_t len_ = 0;
    uint16_t cap_ = 0;
    union {
        char inl_[kInline + 1];
        char* ptr_;
    };
};

inline bool operator==(const char* a, const CellText& b) { return b == a; }
inline bool operator==(const std::string& a, const CellText& b) { return b == a; }
inline std::string& operator+=(std::string& s, const CellText& t) {
    s.append(t.data(), t.size());
    return s;
}

// SGR underline. Drawn by the painter; None is the only style that is not a line.
enum class Underline : uint8_t { None = 0, Single, Double, Curly, Dotted, Dashed };

struct Cell {
    CellText text;  // UTF-8, empty = blank
    Color8 fg{208, 208, 208};
    Color8 bg{0, 0, 0};
    bool bold = false;
    bool italic = false;
    bool faint = false;           // SGR 2
    Underline underline = Underline::None;
    bool underlineColored = false;
    Color8 underlineColor{};      // SGR 58, when underlineColored
    bool strikethrough = false;   // SGR 9
    bool overline = false;        // SGR 53
    bool blink = false;           // SGR 5; painted blinking while any visible cell has it
    bool conceal = false;        // SGR 8; text is kept for copy, not drawn
    int width = 1;     // 2 for wide characters; the following cell has width 0
    bool selected = false;  // painted with fg/bg swapped
    bool operator==(const Cell& o) const {
        return width == o.width && selected == o.selected && bold == o.bold && italic == o.italic && faint == o.faint &&
               underline == o.underline && underlineColored == o.underlineColored && underlineColor == o.underlineColor &&
               strikethrough == o.strikethrough && overline == o.overline && blink == o.blink && conceal == o.conceal &&
               fg == o.fg && bg == o.bg &&
               text == o.text;
    }
    bool operator!=(const Cell& o) const { return !(*this == o); }
};

struct Grid {
    int rows = 0, cols = 0;
    std::vector<Cell> cells;
    int cursorRow = 0, cursorCol = 0;
    bool cursorVisible = true;
    enum class CursorShape : uint8_t { Block, Underline, Bar };
    CursorShape cursorShape = CursorShape::Block;
    bool cursorHollow = false;  // unfocused window: outline block
    void resize(int r, int c) {
        rows = r;
        cols = c;
        cells.assign(static_cast<size_t>(r) * c, Cell{});
    }
    Cell& at(int r, int c) { return cells[static_cast<size_t>(r) * cols + c]; }
    const Cell& at(int r, int c) const { return cells[static_cast<size_t>(r) * cols + c]; }
};

// Rows that must be repainted to turn `before` into `after` (cell changes and cursor moves).
// Everything is dirty when the sizes differ.
inline std::vector<char> changedRows(const Grid& before, const Grid& after) {
    std::vector<char> dirty(static_cast<size_t>(after.rows), 0);
    if (before.rows != after.rows || before.cols != after.cols) {
        std::fill(dirty.begin(), dirty.end(), 1);
        return dirty;
    }
    for (int r = 0; r < after.rows; ++r) {
        for (int c = 0; c < after.cols; ++c) {
            if (before.at(r, c) != after.at(r, c)) {
                dirty[r] = 1;
                break;
            }
        }
    }
    const bool cursorChanged = before.cursorVisible != after.cursorVisible || before.cursorRow != after.cursorRow ||
                               before.cursorCol != after.cursorCol || before.cursorShape != after.cursorShape ||
                               before.cursorHollow != after.cursorHollow;
    if (cursorChanged) {
        if (before.cursorRow >= 0 && before.cursorRow < after.rows) dirty[before.cursorRow] = 1;
        if (after.cursorRow >= 0 && after.cursorRow < after.rows) dirty[after.cursorRow] = 1;
    }
    return dirty;
}

}  // namespace lterm
