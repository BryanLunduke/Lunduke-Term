// SPDX-License-Identifier: GPL-3.0-or-later
// GPU glyph atlas + instanced cell renderer for the GtkGLArea path. Rasterises each unique
// glyph once with Pango/Cairo, packs it into a shelf atlas, and draws backgrounds, glyphs,
// decorations, selection/search colours (already composed into the Grid) and the cursor into
// an RGBA8 scene texture that feeds the existing CRT pipeline.
#pragma once

#include "grid.hpp"
#include "grid_painter.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace lterm {

struct AtlasEntry {
    int x = 0, y = 0, w = 0, h = 0;
    bool colour = false;
};

class GpuGridRenderer {
public:
    GpuGridRenderer();
    ~GpuGridRenderer();
    GpuGridRenderer(const GpuGridRenderer&) = delete;
    GpuGridRenderer& operator=(const GpuGridRenderer&) = delete;

    bool init();
    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }
    void release();
    void resize(int width, int height);
    void setPainter(GridPainter* painter) { painter_ = painter; }
    void invalidateAtlas();

    // Draws `g` into the scene texture. origin is the grid origin in device pixels.
    // `rows` == nullptr paints every row (full clear). Otherwise only rows[r] != 0 are
    // cleared and re-emitted, matching GridPainter::paintRows.
    void paint(const Grid& g, int originX, int originY, Color8 cursorColor, Color8 clear, bool hideBlink = false,
               const std::vector<char>* rows = nullptr);

    unsigned sceneTexture() const { return texScene_; }
    unsigned sceneFbo() const { return fboScene_; }
    int width() const { return w_; }
    int height() const { return h_; }
    size_t atlasGlyphs() const { return atlas_.size(); }
    int atlasWidth() const { return atlasW_; }
    int atlasHeight() const { return atlasH_; }
    unsigned atlasTexture() const { return texAtlas_; }
    unsigned colorAtlasTexture() const { return texAtlasColor_; }
    bool atlasIsR8() const { return true; }
    // Shift the scene by `rows` cell rows (positive: content moves up). Uses a scratch
    // texture so overlapping blits stay defined. `gridH` is the grid band height in
    // device pixels (rows * cellH); only that band is shifted so HiDPI margins stay put.
    // Returns false if the scene is missing.
    bool scrollScene(int rows, int originY, int cellH, Color8 clear, int gridH);
    // Pack a glyph of size w x h; returns false if the atlas cannot grow further. Tests.
    bool packForTest(int w, int h, AtlasEntry& out);
    static long programsCompiled();
    // glGetUniformLocation calls made after the program is linked (tests: frames add none).
    static long uniformLookups();
    long rowsPainted() const { return rowsPainted_; }

private:
    // Compact atlas key: CellText stays inline for ordinary cells, so a lookup of a
    // cached glyph does not allocate a std::string.
    struct Key {
        CellText text;
        uint8_t flags = 0;
        uint8_t width = 1;
        bool operator==(const Key& o) const { return flags == o.flags && width == o.width && text == o.text; }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const {
            size_t h = static_cast<size_t>(k.flags) << 20 ^ static_cast<size_t>(k.width) << 24;
            const char* p = k.text.data();
            const size_t n = k.text.size();
            for (size_t i = 0; i < n; ++i) h = h * 16777619u ^ static_cast<unsigned char>(p[i]);
            return h ^ n;
        }
    };
    struct Instance {
        float x, y, w, h;
        float u0, v0, u1, v1;
        float r, g, b, a;
        float mode;  // 0 solid, 1 mask glyph, 2 colour glyph
    };

    unsigned compile(const char* vs, const char* fs);
    bool ensureAtlas(int needW, int needH);
    void rescaleQueuedGlyphUVs(int oldW, int oldH);
    AtlasEntry* glyphEntry(const Cell& cell);
    void uploadAtlasRect(int x, int y, int w, int h, bool colour, const uint8_t* px, int stride);
    void allocAtlasTextures(int w, int h);
    void flush(const std::vector<Instance>& inst);
    void pushSolid(std::vector<Instance>& out, float x, float y, float w, float h, Color8 c, float a = 1.f);
    void drawDecorations(std::vector<Instance>& out, const Cell& cell, int x, int y, int gw, int gh, Color8 tint);
    void emitRow(const Grid& g, int r, int originX, int originY, int cellW, int cellH, int blitX, Color8 cursorColor,
                 Color8 clear, bool hideBlink);
    void lookUpUniforms();
    void ensureInstanceCapacity(size_t count);

    bool ok_ = false;
    std::string error_;
    GridPainter* painter_ = nullptr;
    unsigned prog_ = 0, vao_ = 0, vboQuad_ = 0, vboInst_ = 0;
    unsigned texAtlas_ = 0, texAtlasColor_ = 0, texScene_ = 0, fboScene_ = 0;
    unsigned texScroll_ = 0, fboScroll_ = 0;
    int locView_ = -1, locAtlas_ = -1, locAtlasColor_ = -1;
    int w_ = 0, h_ = 0;
    int atlasW_ = 0, atlasH_ = 0;
    int shelfX_ = 0, shelfY_ = 0, shelfH_ = 0;
    bool atlasResetDuringPaint_ = false;
    size_t instCap_ = 0;
    long rowsPainted_ = 0;
    std::unordered_map<Key, AtlasEntry, KeyHash> atlas_;
    std::vector<uint8_t> scratch_;
    std::vector<Instance> solids_, glyphs_;
};

}  // namespace lterm
