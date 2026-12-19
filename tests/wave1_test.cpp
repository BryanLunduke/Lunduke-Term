// SPDX-License-Identifier: GPL-3.0-or-later
// Wave 1: libghostty-vt 1.1.0, byte-capped scrollback, chunked/regex/whole-word search,
// scrollback export, and link hit-testing.
#include "search.hpp"
#include "vterm_session.hpp"

#include <ghostty/vt.h>

#include <glib.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <malloc.h>
#include <string>

using namespace lterm;

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

static long rssKb() {
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line))
        if (line.rfind("VmRSS:", 0) == 0) return std::atol(line.c_str() + 6);
    return -1;
}

int main() {
    CHECK(ghostty_version() && std::string(ghostty_version()).rfind("1.1.0", 0) == 0);

    {
        VtermSession s(24, 80);
        s.setScrollbackLimit(200);
        CHECK(s.scrollbackByteLimit() == VtermSession::scrollbackByteBudget(200, 80));
        CHECK(s.scrollbackByteLimit() >= (1u << 20));
        std::string chunk;
        for (int i = 0; i < 4000; ++i) chunk += "byte-cap line " + std::to_string(i) + " with some payload text\r\n";
        s.feed(chunk);
        s.compressScrollback(true);
        CHECK(s.scrollbackBytes() < s.scrollbackByteLimit() + 2u * 1024u * 1024u);
        std::printf("byte-cap: limit %zu resident %zu lines %zu\n", s.scrollbackByteLimit(), s.scrollbackBytes(),
                    s.scrollbackSize());
    }

    {
        VtermSession s(6, 40);
        s.setScrollbackLimit(200);
        s.feed("alpha beta alphabet\r\n");
        s.feed("see https://example.com/wave1 now\r\n");
        s.feed("\x1b]8;;https://lunduke.com/w\x1b\\OSC8\x1b]8;;\x1b\\ tail\r\n");
        SearchOptions word;
        word.wholeWord = true;
        CHECK(findAll(s, "alpha", word).size() == 1);
        CHECK(findAll(s, "alpha", false).size() == 2);  // alpha + alphabet
        SearchOptions re;
        re.regex = true;
        CHECK(findAll(s, "alph.", re).size() >= 2);
        CHECK(searchPatternValid("alph.", re));
        CHECK(!searchPatternValid("(", re));
        CHECK(findAll(s, "(", re).empty());
        SearchIndex idx;
        idx.update(s, false);
        CHECK(idx.find(s, "alpha", word).size() == 1);
        CHECK(idx.find(s, "(", re).empty());
        int a = -1, b = -1;
        const long urlLine = s.topLine() + 1;
        CHECK(s.linkAt(urlLine, 6, &a, &b).find("https://example.com/wave1") != std::string::npos);
        CHECK(s.linkAt(urlLine, 0).empty());
        const long osc = s.topLine() + 2;
        CHECK(s.linkAt(osc, 1) == "https://lunduke.com/w");
        {
            VtermSession wrap(6, 20);
            wrap.feed("see https://example.com/wrapped-path now\r\n");
            const long first = wrap.topLine();
            CHECK(wrap.wrapped(first));
            int a = -1, b = -1;
            const std::string u0 = wrap.linkAt(first, 6, &a, &b);
            const std::string u1 = wrap.linkAt(first + 1, 2, &a, &b);
            CHECK(u0 == "https://example.com/wrapped-path");
            CHECK(u1 == "https://example.com/wrapped-path");
            CHECK(wrap.linkAt(first + 1, 0) == "https://example.com/wrapped-path");
        }
        {
            SearchOptions re;
            re.regex = true;
            re.caseSensitive = false;
            VtermSession mix(4, 40);
            mix.feed("Hello WORLD abc\r\n");
            CHECK(findAll(mix, "[A-Z]", re).size() >= 5);
            SearchIndex idx;
            idx.update(mix, true);  // regex cache stays case-sensitive
            CHECK(idx.find(mix, "[A-Z]", re).size() >= 5);
            CHECK(idx.find(mix, "[A-Z]+", re).size() >= 2);
        }
        for (int i = 0; i < 20; ++i) s.feed("hist " + std::to_string(i) + "\r\n");
        const std::string plain = s.exportScrollback(false);
        const std::string html = s.exportScrollback(true);
        CHECK(plain.find("alpha beta alphabet") != std::string::npos);
        CHECK(plain.find("hist 0") != std::string::npos);
        CHECK(plain.find("https://example.com/wave1") != std::string::npos);
        CHECK(html.find("<html") != std::string::npos);
        CHECK(html.find("alpha") != std::string::npos);
        std::printf("export: plain %zu bytes, html %zu bytes\n", plain.size(), html.size());
    }

    {
        // Chunked search: compress after each slice so the 100k-line history is not fully resident.
        const int rows = 24, cols = 80, lines = 20000;
        VtermSession s(rows, cols);
        s.setScrollbackLimit(lines);
        std::string chunk;
        for (int i = 0; i < lines; ++i) {
            chunk += "line " + std::to_string(i) + " the quick brown fox\r\n";
            if (chunk.size() > 65536) {
                s.feed(chunk);
                chunk.clear();
            }
        }
        s.feed(chunk);
        s.compressScrollback(true);
        malloc_trim(0);
        const long base = rssKb();
        const size_t compressed = s.scrollbackBytes();
        SearchIndex index;
        long peak = base;
        size_t peakSb = compressed;
        int slices = 0;
        while (!index.update(s, false, g_get_monotonic_time() + 4000)) {
            s.compressScrollback(true);
            peak = std::max(peak, rssKb());
            peakSb = std::max(peakSb, s.scrollbackBytes());
            ++slices;
        }
        s.compressScrollback(true);
        const auto matches = index.find(s, "fox");
        peak = std::max(peak, rssKb());
        std::printf("chunked search: slices %d matches %zu base %ld peak %ld delta %ld sb %zu peak-sb %zu\n", slices,
                    matches.size(), base, peak, peak - base, compressed, peakSb);
        CHECK(matches.size() > 1000);
        CHECK(slices > 1);
        // Decompressed 20k-line history is tens of MB; chunked search must stay well below that.
        CHECK(peakSb < compressed + 40u * 1024u * 1024u);
        CHECK(peak - base < 50 * 1024);
    }

    if (failures) std::fprintf(stderr, "wave1_test: %d failure(s)\n", failures);
    else std::printf("wave1_test: OK\n");
    return failures ? 1 : 0;
}
