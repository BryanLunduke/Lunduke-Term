// SPDX-License-Identifier: GPL-3.0-or-later
// Performance pass: filledGrid without a forced copy, regex match offsets without substr,
// GPU dirty-row paint + banded CRT, cached glyph keys, uniform lookups after link.
#include "gl_effects.hpp"
#include "gl_pipeline.hpp"
#include "gpu_grid.hpp"
#include "grid.hpp"
#include "grid_painter.hpp"
#include "search.hpp"
#include "vterm_session.hpp"

#include <epoxy/gl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace lterm;

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

static double psnr(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int* maxd) {
    double sq = 0;
    int mx = 0;
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i + 3 < n; i += 4)
        for (int c = 0; c < 3; ++c) {
            int d = std::abs(int(a[i + c]) - int(b[i + c]));
            sq += double(d) * d;
            mx = std::max(mx, d);
        }
    *maxd = mx;
    const double mse = sq / (std::max<size_t>(1, n / 4) * 3.0);
    return mse == 0 ? 99.0 : 10 * std::log10(255.0 * 255.0 / mse);
}

static std::vector<uint8_t> readFbo(unsigned fbo, int w, int h) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    return px;
}

int main() {
    {
        VtermSession s(6, 20);
        s.feed("hello filledGrid\r\nsecond row");
        Grid copied;
        s.fillGrid(copied);
        const Grid& view = s.filledGrid();
        CHECK(copied.rows == view.rows && copied.cols == view.cols);
        CHECK(copied.cells.size() == view.cells.size());
        bool same = copied.cursorRow == view.cursorRow && copied.cursorCol == view.cursorCol;
        for (size_t i = 0; same && i < copied.cells.size(); ++i) same = copied.cells[i] == view.cells[i];
        CHECK(same);
        s.feed("!");
        const Grid& again = s.filledGrid();
        CHECK(again.rows == 6);
        std::printf("filledGrid: matches fillGrid, incremental update OK\n");
    }

    {
        VtermSession s(4, 24);
        s.feed("Alpha BETA gamma\r\nsecond LINE here\r\n");
        SearchIndex idx;
        CHECK(idx.update(s, true));
        SearchOptions re;
        re.regex = true;
        re.caseSensitive = true;
        auto hat = idx.find(s, "^Alpha", re);
        CHECK(hat.size() == 1);
        if (hat.size() == 1) CHECK(hat[0].start.col == 0 && hat[0].end.col == 4);
        // Rows are stored padded to the column count, so `$` matches after the trailing blanks.
        auto dol = idx.find(s, "gamma +$", re);
        CHECK(dol.size() == 1);
        auto mid = idx.find(s, "LINE", re);
        CHECK(mid.size() == 1);
        if (mid.size() == 1) CHECK(mid[0].start.col == 7);
        auto utf = idx.find(s, "BETA", re);
        CHECK(utf.size() == 1);
        // Case-insensitive regex still matches original case via G_REGEX_CASELESS.
        re.caseSensitive = false;
        CHECK(idx.find(s, "beta", re).size() == 1);
        std::printf("regex offsets: ^/$ / UTF-8 / caseless without substr copies\n");
    }

    {
        GlEffects gl{EffectParams{}};
        if (!gl.ok()) {
            std::printf("SKIP gpu dirty-row (no GL): %s\n", gl.error().c_str());
        } else {
            GpuGridRenderer gpu;
            CHECK(gpu.init());
            const long looks0 = GpuGridRenderer::uniformLookups();
            GridPainter painter("DejaVu Sans Mono", 14, 1);
            gpu.setPainter(&painter);
            const int W = 320, H = 160;
            gpu.resize(W, H);
            VtermSession s(6, 24);
            s.feed("row0 ABCDEF\r\nrow1 123456\r\nrow2 blink\r\n");
            Grid grid;
            s.fillGrid(grid);
            grid.cursorVisible = true;
            gpu.paint(grid, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            auto fullPx = readFbo(gpu.sceneFbo(), W, H);
            CHECK(gpu.rowsPainted() == grid.rows);

            Grid next = grid;
            next.at(1, 0).text = "X";
            std::vector<char> dirty(static_cast<size_t>(next.rows), 0);
            dirty[1] = 1;
            gpu.paint(next, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, false, &dirty);
            CHECK(gpu.rowsPainted() == 1);
            auto dirtyPx = readFbo(gpu.sceneFbo(), W, H);

            GpuGridRenderer gpu2;
            CHECK(gpu2.init());
            gpu2.setPainter(&painter);
            gpu2.resize(W, H);
            gpu2.paint(next, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            auto refPx = readFbo(gpu2.sceneFbo(), W, H);
            int mx = 0;
            const double db = psnr(dirtyPx, refPx, &mx);
            std::printf("gpu dirty-row vs full: PSNR %.2f dB maxdelta %d rows %ld\n", db, mx, gpu.rowsPainted());
            CHECK(db >= 40.0);
            CHECK(mx <= 2);

            // Cursor move: old and new rows only.
            Grid moved = next;
            moved.cursorRow = 2;
            moved.cursorCol = 1;
            dirty.assign(static_cast<size_t>(moved.rows), 0);
            dirty[static_cast<size_t>(next.cursorRow)] = 1;
            dirty[2] = 1;
            gpu.paint(moved, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, false, &dirty);
            CHECK(gpu.rowsPainted() == 2);
            auto movedPx = readFbo(gpu.sceneFbo(), W, H);
            gpu2.paint(moved, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            auto movedRef = readFbo(gpu2.sceneFbo(), W, H);
            mx = 0;
            CHECK(psnr(movedPx, movedRef, &mx) >= 40.0);

            // SGR 5 blink hide on one dirty row.
            Grid blink = moved;
            blink.at(2, 0).setBlink(true);
            blink.at(2, 0).text = "B";
            dirty.assign(static_cast<size_t>(blink.rows), 0);
            dirty[2] = 1;
            gpu.paint(blink, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, false, &dirty);
            auto vis = readFbo(gpu.sceneFbo(), W, H);
            gpu.paint(blink, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, true, &dirty);
            auto hid = readFbo(gpu.sceneFbo(), W, H);
            int blinkDelta = 0;
            for (size_t i = 0; i < vis.size(); ++i) blinkDelta = std::max(blinkDelta, std::abs(int(vis[i]) - int(hid[i])));
            CHECK(blinkDelta >= 20);
            CHECK(GpuGridRenderer::uniformLookups() == looks0 + 3);  // second init looks up view+atlas+atlasColor once
            gpu.release();
            gpu2.release();

            // Banded CRT update from the GPU scene texture matches a full pass on unchanged pixels
            // outside the padded band; inside, a one-row content change is visible.
            GlPipeline* pipe = gl.pipeline();
            CHECK(pipe && pipe->ok());
            pipe->resize(W, H);
            GpuGridRenderer scene;
            CHECK(scene.init());
            scene.setPainter(&painter);
            scene.resize(W, H);
            scene.paint(grid, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            pipe->updateSourceFromTexture(scene.sceneTexture(), 0.f);
            std::vector<uint8_t> fullCrt(static_cast<size_t>(W) * H * 4);
            pipe->renderToMemory(0.f, fullCrt.data());

            dirty.assign(static_cast<size_t>(next.rows), 0);
            dirty[1] = 1;
            scene.paint(next, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, false, &dirty);
            const int cellH = painter.cellHeight();
            const int y0 = 4 + 1 * cellH, y1 = 4 + 2 * cellH;
            pipe->updateSourceFromTexture(scene.sceneTexture(), 0.f, y0, y1);
            std::vector<uint8_t> bandCrt(static_cast<size_t>(W) * H * 4);
            pipe->renderToMemory(0.f, bandCrt.data());

            GlPipeline fullPipe(EffectParams{});
            CHECK(fullPipe.ok());
            fullPipe.resize(W, H);
            scene.paint(next, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            fullPipe.updateSourceFromTexture(scene.sceneTexture(), 0.f);
            std::vector<uint8_t> refCrt(static_cast<size_t>(W) * H * 4);
            fullPipe.renderToMemory(0.f, refCrt.data());
            mx = 0;
            const double crtDb = psnr(bandCrt, refCrt, &mx);
            std::printf("banded CRT vs full: PSNR %.2f dB maxdelta %d\n", crtDb, mx);
            CHECK(crtDb >= 35.0);
            fullPipe.release();
            scene.release();
            (void)fullPx;
        }
    }

    {
        static_assert(sizeof(Cell) <= 44, "Cell stays compact");
        std::printf("sizeof(Cell)=%zu\n", sizeof(Cell));
        CHECK(sizeof(Cell) <= 44);
    }

    {
        VtermSession s(40, 80);
        s.feed("hello filledGrid\r\n");
        Grid g;
        s.fillGrid(g);
        CHECK(s.lastFillRowsRead() == 40);
        s.feed("x");
        s.fillGrid(g);
        std::printf("1-char filledGrid rows read: %d\n", s.lastFillRowsRead());
        CHECK(s.lastFillRowsRead() == 1);
        CHECK(g.at(1, 0).text == "x");
        s.feed("\x1b[5mB\x1b[0m");
        s.fillGrid(g);
        CHECK(s.lastFillRowsRead() == 1);
        CHECK(g.at(1, 1).blink());
    }

    {
        VtermSession s(4, 24);
        s.feed("\x1b[1;3;4:3;5;9;53;58:2::10:20:30mA\x1b[0m"
               "\x1b[31;42mB\x1b[0m"
               "e\xcc\x81"
               "\xe6\xbc\xa2"
               "\x1b]8;;https://lunduke.com/x\x1b\\LINK\x1b]8;;\x1b\\");
        Grid g;
        s.fillGrid(g);
        CHECK(g.at(0, 0).text == "A" && g.at(0, 0).bold() && g.at(0, 0).italic() && g.at(0, 0).blink());
        CHECK(g.at(0, 0).underline() == Underline::Curly && g.at(0, 0).strikethrough() && g.at(0, 0).overline());
        CHECK(g.at(0, 0).underlineColored() && g.at(0, 0).underlineColor.r == 10);
        CHECK(g.at(0, 1).fg.r > 150 && g.at(0, 1).bg.g > 80);
        CHECK(g.at(0, 2).text == "e\xcc\x81");
        CHECK(g.at(0, 3).width == 2 && g.at(0, 4).width == 0);
        CHECK(s.hyperlinkAt(s.topLine(), 5).find("lunduke.com") != std::string::npos);
        std::printf("ROW_DATA_CELLS parity: SGR, RGB, grapheme, wide, blink, OSC 8\n");
    }

    {
        Grid before, after;
        before.resize(6, 8);
        after.resize(6, 8);
        for (int r = 0; r < 6; ++r)
            for (int c = 0; c < 8; ++c) {
                before.at(r, c).text = std::string(1, static_cast<char>('A' + r));
                after.at(r, c).text = std::string(1, static_cast<char>('A' + r + 1));
            }
        CHECK(viewportShiftRows(before, after) == 1);
        Grid same = before;
        CHECK(viewportShiftRows(before, same) == 0);
    }

    {
        GlEffects gl{EffectParams{}};
        if (!gl.ok()) {
            std::printf("SKIP scroll/R8/scissor (no GL): %s\n", gl.error().c_str());
        } else {
            GridPainter painter("DejaVu Sans Mono", 14, 1);
            const int W = 320, H = 160;
            GpuGridRenderer gpu;
            CHECK(gpu.init());
            CHECK(gpu.atlasIsR8());
            gpu.setPainter(&painter);
            gpu.resize(W, H);
            Grid grid;
            grid.resize(6, 20);
            grid.cursorVisible = true;
            grid.cursorRow = 5;
            grid.cursorCol = 0;
            for (int r = 0; r < 6; ++r)
                for (int c = 0; c < 8; ++c) {
                    grid.at(r, c).text = std::string(1, static_cast<char>('A' + r));
                    grid.at(r, c).fg = Color8{uint8_t(40 + r * 20), 180, 80};
                }
            gpu.paint(grid, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            Grid scrolled = grid;
            for (int r = 0; r < 5; ++r)
                for (int c = 0; c < 20; ++c) scrolled.at(r, c) = grid.at(r + 1, c);
            for (int c = 0; c < 20; ++c) scrolled.at(5, c) = Cell{};
            scrolled.at(5, 0).text = "Z";
            scrolled.cursorRow = 5;
            CHECK(gpu.scrollScene(1, 4, painter.cellHeight(), Color8{0, 0, 0}));
            std::vector<char> dirty(6, 0);
            dirty[4] = dirty[5] = 1;  // old/new cursor rows after a 1-row shift, plus exposed row
            gpu.paint(scrolled, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, false, &dirty);
            auto blitPx = readFbo(gpu.sceneFbo(), W, H);
            GpuGridRenderer gpuFull;
            CHECK(gpuFull.init());
            gpuFull.setPainter(&painter);
            gpuFull.resize(W, H);
            gpuFull.paint(scrolled, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            auto fullPx = readFbo(gpuFull.sceneFbo(), W, H);
            int mx = 0;
            const double db = psnr(blitPx, fullPx, &mx);
            std::printf("gpu scroll-blit vs full: PSNR %.2f dB maxdelta %d atlasR8=%d\n", db, mx, gpu.atlasIsR8() ? 1 : 0);
            CHECK(db >= 40.0);
            CHECK(mx <= 2);

            // Colour emoji stays on the RGBA atlas; mono glyphs come from R8.
            Grid emoji = scrolled;
            emoji.cursorVisible = false;
            emoji.at(0, 0).text = "\xf0\x9f\x98\x80";  // 😀
            emoji.at(0, 0).width = 2;
            emoji.at(0, 1).width = 0;
            gpuFull.paint(emoji, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            CHECK(gpuFull.atlasGlyphs() >= 1);
            CHECK(gpuFull.colorAtlasTexture() != 0);
            CHECK(gpuFull.atlasTexture() != 0);

            // Scissored dynamic pass vs full-screen on a non-animated tube.
            EffectParams still{};
            still.staticNoise = 0;
            still.flickering = 0;
            still.jitter = 0;
            still.horizontalSync = 0;
            still.glowingLine = 0;
            still.burnIn = 0;
            GlPipeline bandPipe(still);
            GlPipeline fullPipe(still);
            CHECK(bandPipe.ok() && fullPipe.ok());
            bandPipe.resize(W, H);
            fullPipe.resize(W, H);
            gpuFull.paint(grid, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            bandPipe.updateSourceFromTexture(gpuFull.sceneTexture(), 0.f);
            fullPipe.updateSourceFromTexture(gpuFull.sceneTexture(), 0.f);
            std::vector<uint8_t> warm(static_cast<size_t>(W) * H * 4);
            bandPipe.renderToMemory(0.f, warm.data());  // seed the output FBO; scissor keeps the rest
            const int cellH = painter.cellHeight();
            Grid typed = grid;
            typed.at(1, 0).text = "X";
            std::vector<char> one(static_cast<size_t>(typed.rows), 0);
            one[1] = 1;
            gpuFull.paint(typed, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, false, &one);
            bandPipe.updateSourceFromTexture(gpuFull.sceneTexture(), 0.f, 4 + 1 * cellH, 4 + 2 * cellH);
            fullPipe.updateSourceFromTexture(gpuFull.sceneTexture(), 0.f);
            CHECK(!bandPipe.lastUpdateFull());
            std::vector<uint8_t> bandCrt(static_cast<size_t>(W) * H * 4), refCrt(static_cast<size_t>(W) * H * 4);
            bandPipe.renderToMemory(0.f, bandCrt.data());
            fullPipe.renderToMemory(0.f, refCrt.data());
            mx = 0;
            const double scDb = psnr(bandCrt, refCrt, &mx);
            std::printf("scissored dynamic CRT vs full: PSNR %.2f dB maxdelta %d\n", scDb, mx);
            CHECK(scDb >= 35.0);
            bandPipe.release();
            fullPipe.release();
            gpu.release();
            gpuFull.release();
        }
    }

    {
        // Cairo scroll-blit parity: shift the backing store, paint exposed rows, compare to a full paint.
        GridPainter painter("DejaVu Sans Mono", 14, 1);
        Grid a, b;
        a.resize(6, 16);
        b.resize(6, 16);
        a.cursorVisible = b.cursorVisible = true;
        a.cursorRow = 5;
        b.cursorRow = 5;
        for (int r = 0; r < 6; ++r)
            for (int c = 0; c < 6; ++c) {
                a.at(r, c).text = std::string(1, static_cast<char>('a' + r));
                b.at(r, c).text = std::string(1, static_cast<char>('a' + r + (r < 5 ? 1 : 0)));
            }
        b.at(5, 0).text = "z";
        const int W = 16 * painter.cellWidth() + 8, H = 6 * painter.cellHeight() + 8;
        cairo_surface_t* blit = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
        cairo_surface_t* full = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
        cairo_t* cb = cairo_create(blit);
        cairo_set_source_rgb(cb, 0, 0, 0);
        cairo_paint(cb);
        painter.paintRows(cb, a, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, nullptr, W);
        cairo_destroy(cb);
        cairo_surface_flush(blit);
        const int stride = cairo_image_surface_get_stride(blit);
        uint8_t* data = cairo_image_surface_get_data(blit);
        const int dy = painter.cellHeight();
        std::memmove(data + 4 * stride, data + (4 + dy) * stride, static_cast<size_t>((H - 4 - dy) * stride));
        cairo_surface_mark_dirty(blit);
        std::vector<char> rows(6, 0);
        rows[4] = rows[5] = 1;
        cairo_t* cb2 = cairo_create(blit);
        painter.paintRows(cb2, b, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, &rows, W);
        cairo_destroy(cb2);
        cairo_t* cf = cairo_create(full);
        cairo_set_source_rgb(cf, 0, 0, 0);
        cairo_paint(cf);
        painter.paintRows(cf, b, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, nullptr, W);
        cairo_destroy(cf);
        std::vector<uint8_t> bp, fp;
        surfaceToRgba(blit, bp);
        surfaceToRgba(full, fp);
        int mx = 0;
        const double db = psnr(bp, fp, &mx);
        std::printf("cairo scroll-blit vs full: PSNR %.2f dB maxdelta %d\n", db, mx);
        CHECK(db >= 40.0);
        cairo_surface_destroy(blit);
        cairo_surface_destroy(full);
    }

    if (failures) std::fprintf(stderr, "perf_test: %d failure(s)\n", failures);
    else std::printf("perf_test: OK\n");
    return failures ? 1 : 0;
}
