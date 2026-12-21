// SPDX-License-Identifier: GPL-3.0-or-later
// Wave 2: inline cell storage, incremental scrollback reads, shader cache key/fallback,
// GPU glyph atlas packing and CPU painter parity.
#include "gl_effects.hpp"
#include "gpu_grid.hpp"
#include "grid.hpp"
#include "grid_painter.hpp"
#include "shader_cache.hpp"
#include "vterm_session.hpp"

#include <epoxy/gl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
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

int main() {
    {
        CellText a("A");
        CHECK(a.inlined());
        CHECK(a == "A");
        CHECK(a.size() == 1);
        CellText ascii;
        ascii.assign("Z", 1);
        CHECK(ascii.inlined() && ascii == "Z");
        CellText uni("漢字");
        CHECK(uni.inlined());  // 6 UTF-8 bytes
        std::string longg(40, 'x');
        CellText heap(longg);
        CHECK(!heap.inlined());
        CHECK(heap == longg);
        Cell moved = Cell{};
        moved.text = "hi";
        CHECK(moved.text == "hi");
        std::string cat = "x";
        cat += moved.text;
        CHECK(cat == "xhi");
        std::printf("celltext: inline ASCII/UTF-8, heap spill OK\n");
    }

    {
        VtermSession s(8, 20);
        s.setScrollbackLimit(200);
        for (int i = 0; i < 40; ++i) s.feed("hist-line-" + std::to_string(i) + "\r\n");
        Grid g;
        s.fillGrid(g, 0);
        CHECK(s.lastFillRowsRead() == 8);
        s.fillGrid(g, 1);
        const int first = s.lastFillRowsRead();
        CHECK(first == 1);  // 1-line scroll reuses the live cache and reads the new row
        s.fillGrid(g, 2);
        CHECK(s.lastFillRowsRead() == 1);  // one new row after a 1-line scroll
        s.fillGrid(g, 3);
        CHECK(s.lastFillRowsRead() == 1);
        s.fillGrid(g, 3);
        CHECK(s.lastFillRowsRead() == 0);  // unchanged history viewport
        CHECK(g.at(0, 0).text.size() > 0);
        std::printf("scrollback: first %d then incremental 1-row reads, idle 0\n", first);
    }

    {
        const std::string k1 = shaderCacheKey("vs", "fs", "rend", "ver");
        const std::string k2 = shaderCacheKey("vs", "fs", "rend", "ver");
        const std::string k3 = shaderCacheKey("vs", "fs2", "rend", "ver");
        CHECK(k1 == k2);
        CHECK(k1 != k3);
        CHECK(k1.size() == 16);
        char tmpl[] = "/tmp/lterm-shader-test-XXXXXX";
        char* dir = mkdtemp(tmpl);
        CHECK(dir);
        shaderCacheSetDirForTest(dir ? dir : "/tmp/lterm-shader-missing");
        unsigned fmt = 0;
        std::vector<uint8_t> bin;
        CHECK(!shaderCacheLoad(k1, fmt, bin));  // miss / fallback
        const uint8_t payload[] = {1, 2, 3, 4, 5};
        CHECK(shaderCacheSave(k1, 42, payload, sizeof payload));
        CHECK(shaderCacheLoad(k1, fmt, bin));
        CHECK(fmt == 42 && bin.size() == 5 && bin[0] == 1 && bin[4] == 5);
        shaderCacheInvalidate(k1);
        CHECK(!shaderCacheLoad(k1, fmt, bin));
        shaderCacheSetDirForTest("");
        std::printf("shader cache: key stable, save/load/invalidate/fallback OK\n");
    }

    {
        GlEffects gl{EffectParams{}};
        if (!gl.ok()) {
            std::printf("SKIP gpu atlas (no GL): %s\n", gl.error().c_str());
        } else {
            GpuGridRenderer gpu;
            CHECK(gpu.init());
            AtlasEntry a, b, c;
            CHECK(gpu.packForTest(10, 12, a));
            CHECK(gpu.packForTest(10, 12, b));
            CHECK(b.x >= a.x + a.w);
            CHECK(gpu.packForTest(2000, 12, c) || gpu.atlasWidth() >= 1024);
            GridPainter painter("DejaVu Sans Mono", 14, 1);
            gpu.setPainter(&painter);
            gpu.resize(320, 160);
            VtermSession s(6, 24);
            s.feed("\x1b[1mBold\x1b[0m \x1b[3mItalic\x1b[0m \x1b[4mUnder\x1b[0m\r\n");
            s.feed("\x1b[31mRED\x1b[0m \x1b[38;2;10;200;30mTRUE\x1b[0m\r\n");
            s.feed("┌─┐ box │\r\n");
            s.feed("漢字 emoji \r\n");
            Grid grid;
            s.fillGrid(grid);
            grid.cursorVisible = true;
            const int W = 320, H = 160;
            gpu.paint(grid, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0});
            std::vector<uint8_t> gpuPx(static_cast<size_t>(W) * H * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, gpu.sceneFbo());
            glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, gpuPx.data());
            // Scene texture row 0 is the top of the grid, matching the Cairo painter.
            std::vector<uint8_t> gpuTop = gpuPx;
            cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
            cairo_t* cr = cairo_create(surf);
            painter.paintRows(cr, grid, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, nullptr, W);
            cairo_destroy(cr);
            std::vector<uint8_t> cpuPx;
            surfaceToRgba(surf, cpuPx);
            cairo_surface_destroy(surf);
            int mx = 0;
            const double db = psnr(cpuPx, gpuTop, &mx);
            std::printf("gpu atlas parity: PSNR %.2f dB maxdelta %d glyphs %zu atlas %dx%d\n", db, mx, gpu.atlasGlyphs(),
                        gpu.atlasWidth(), gpu.atlasHeight());
            CHECK(gpu.atlasGlyphs() >= 4);
            CHECK(db >= 28.0);  // GPU raster vs Cairo; CRT pipeline is not in this compare
            Grid blinkGrid = grid;
            blinkGrid.cursorVisible = false;
            blinkGrid.at(0, 0).text = "B";
            blinkGrid.at(0, 0).setBlink(true);
            gpu.paint(blinkGrid, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, false);
            std::vector<uint8_t> visPx(static_cast<size_t>(W) * H * 4), hidPx(static_cast<size_t>(W) * H * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, gpu.sceneFbo());
            glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, visPx.data());
            gpu.paint(blinkGrid, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, true);
            glBindFramebuffer(GL_FRAMEBUFFER, gpu.sceneFbo());
            glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, hidPx.data());
            int blinkDelta = 0;
            for (size_t i = 0; i < visPx.size(); ++i)
                blinkDelta = std::max(blinkDelta, std::abs(int(visPx[i]) - int(hidPx[i])));
            std::printf("gpu SGR 5 blink hide: maxdelta %d\n", blinkDelta);
            CHECK(blinkDelta >= 20);
            std::vector<char> oneRow(static_cast<size_t>(blinkGrid.rows), 0);
            oneRow[0] = 1;
            gpu.paint(blinkGrid, 4, 4, Color8{220, 220, 220}, Color8{0, 0, 0}, false, &oneRow);
            CHECK(gpu.rowsPainted() == 1);
            gpu.release();
            CHECK(GlPipeline::programsCompiled() >= 0);
        }
    }

    if (failures) std::fprintf(stderr, "wave2_test: %d failure(s)\n", failures);
    else std::printf("wave2_test: OK\n");
    return failures ? 1 : 0;
}
