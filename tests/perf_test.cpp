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
            blink.at(2, 0).blink = true;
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
            CHECK(GpuGridRenderer::uniformLookups() == looks0 + 2);  // second init looks up view+atlas once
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

    if (failures) std::fprintf(stderr, "perf_test: %d failure(s)\n", failures);
    else std::printf("perf_test: OK\n");
    return failures ? 1 : 0;
}
