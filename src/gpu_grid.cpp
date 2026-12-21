// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu_grid.hpp"
#include "shader_cache.hpp"

#include <epoxy/gl.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace lterm {
namespace {
long gGpuPrograms = 0;

const char* kVs = R"(#version 330 core
layout(location = 0) in vec2 corner;
layout(location = 1) in vec4 dst;    // x, y, w, h in pixels
layout(location = 2) in vec4 uv;
layout(location = 3) in vec4 tint;
layout(location = 4) in float mode;
uniform vec2 view;
out vec2 vUv;
out vec4 vTint;
out float vMode;
void main() {
    vec2 p = dst.xy + corner * dst.zw;
    // Pixel y=0 is the top of the Cairo/CPU image. Store that row at texture y=0 so the
    // CRT pipeline sees the same orientation as the old Cairo upload (GL texture row 0).
    vec2 ndc = vec2(p.x / view.x * 2.0 - 1.0, p.y / view.y * 2.0 - 1.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
    vUv = mix(uv.xy, uv.zw, corner);
    vTint = tint;
    vMode = mode;
}
)";

const char* kFs = R"(#version 330 core
in vec2 vUv;
in vec4 vTint;
in float vMode;
uniform sampler2D atlas;
uniform sampler2D atlasColor;
out vec4 fragColor;
void main() {
    if (vMode < 0.5) {
        fragColor = vTint;
        return;
    }
    if (vMode < 1.5) {
        float cov = texture(atlas, vUv).r;
        fragColor = vec4(vTint.rgb, vTint.a * cov);
        return;
    }
    fragColor = texture(atlasColor, vUv);
}
)";

Color8 dimmed(Color8 c) {
    return Color8{static_cast<uint8_t>(c.r * 3 / 5), static_cast<uint8_t>(c.g * 3 / 5), static_cast<uint8_t>(c.b * 3 / 5)};
}

void surfaceToAtlas(cairo_surface_t* s, bool colour, std::vector<uint8_t>& out, int& w, int& h, int& stride) {
    cairo_surface_flush(s);
    w = cairo_image_surface_get_width(s);
    h = cairo_image_surface_get_height(s);
    stride = w * 4;
    out.assign(static_cast<size_t>(stride) * h, 0);
    const int ss = cairo_image_surface_get_stride(s);
    const uint8_t* d = cairo_image_surface_get_data(s);
    if (!colour) {
        stride = w;
        out.assign(static_cast<size_t>(stride) * h, 0);
        for (int y = 0; y < h; ++y) {
            const uint8_t* row = d + static_cast<size_t>(y) * ss;
            uint8_t* o = out.data() + static_cast<size_t>(y) * stride;
            for (int x = 0; x < w; ++x) o[x] = row[x];
        }
        return;
    }
    stride = w * 4;
    out.assign(static_cast<size_t>(stride) * h, 0);
    for (int y = 0; y < h; ++y) {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(d + static_cast<size_t>(y) * ss);
        uint8_t* o = out.data() + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; ++x) {
            const uint32_t p = row[x];
            const uint32_t a = p >> 24;
            uint32_t r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
            if (a > 0 && a < 255) {  // un-premultiply for GL blending
                r = std::min(255u, r * 255u / a);
                g = std::min(255u, g * 255u / a);
                b = std::min(255u, b * 255u / a);
            }
            o[x * 4 + 0] = static_cast<uint8_t>(r);
            o[x * 4 + 1] = static_cast<uint8_t>(g);
            o[x * 4 + 2] = static_cast<uint8_t>(b);
            o[x * 4 + 3] = static_cast<uint8_t>(a);
        }
    }
}
}  // namespace

long GpuGridRenderer::programsCompiled() { return gGpuPrograms; }

namespace {
long gGpuUniformLookups = 0;
}

GpuGridRenderer::GpuGridRenderer() = default;

GpuGridRenderer::~GpuGridRenderer() = default;

unsigned GpuGridRenderer::compile(const char* vs, const char* fs) {
    auto shader = [&](GLenum type, const char* src) -> GLuint {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048];
            glGetShaderInfoLog(s, sizeof log, nullptr, log);
            error_ += std::string("gpu grid shader: ") + log;
            glDeleteShader(s);
            return 0;
        }
        return s;
    };
    const auto* rend = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const auto* ver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const std::string key = shaderCacheKey(vs, fs, rend ? rend : "?", ver ? ver : "?");
    GLuint p = glCreateProgram();
    ++gGpuPrograms;
    unsigned fmt = 0;
    std::vector<uint8_t> bin;
    bool loaded = false;
    if (shaderCacheLoad(key, fmt, bin) && epoxy_has_gl_extension("GL_ARB_get_program_binary")) {
        glProgramBinary(p, fmt, bin.data(), static_cast<GLsizei>(bin.size()));
        GLint okl = 0;
        glGetProgramiv(p, GL_LINK_STATUS, &okl);
        loaded = okl == GL_TRUE;
        if (!loaded) shaderCacheInvalidate(key);
    }
    if (!loaded) {
        GLuint v = shader(GL_VERTEX_SHADER, vs);
        GLuint f = shader(GL_FRAGMENT_SHADER, fs);
        if (!v || !f) {
            if (v) glDeleteShader(v);
            if (f) glDeleteShader(f);
            glDeleteProgram(p);
            return 0;
        }
        glAttachShader(p, v);
        glAttachShader(p, f);
        glLinkProgram(p);
        glDeleteShader(v);
        glDeleteShader(f);
        GLint okl = 0;
        glGetProgramiv(p, GL_LINK_STATUS, &okl);
        if (!okl) {
            char log[2048];
            glGetProgramInfoLog(p, sizeof log, nullptr, log);
            error_ += std::string("gpu grid link: ") + log;
            glDeleteProgram(p);
            return 0;
        }
        if (epoxy_has_gl_extension("GL_ARB_get_program_binary")) {
            GLint n = 0;
            glGetProgramiv(p, GL_PROGRAM_BINARY_LENGTH, &n);
            if (n > 0) {
                std::vector<uint8_t> out(static_cast<size_t>(n));
                GLenum bfmt = 0;
                GLsizei wrote = 0;
                glGetProgramBinary(p, n, &wrote, &bfmt, out.data());
                if (wrote > 0) shaderCacheSave(key, bfmt, out.data(), static_cast<size_t>(wrote));
            }
        }
    }
    return p;
}

bool GpuGridRenderer::init() {
    if (ok_) return true;
    prog_ = compile(kVs, kFs);
    if (!prog_) return false;
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vboQuad_);
    glGenBuffers(1, &vboInst_);
    const float quad[] = {0, 0, 1, 0, 0, 1, 1, 1};
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vboQuad_);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glBindBuffer(GL_ARRAY_BUFFER, vboInst_);
    const GLsizei stride = sizeof(Instance);
    auto attr = [&](GLuint loc, int n, size_t off) {
        glEnableVertexAttribArray(loc);
        glVertexAttribPointer(loc, n, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(off));
        glVertexAttribDivisor(loc, 1);
    };
    attr(1, 4, offsetof(Instance, x));
    attr(2, 4, offsetof(Instance, u0));
    attr(3, 4, offsetof(Instance, r));
    attr(4, 1, offsetof(Instance, mode));
    glBindVertexArray(0);
    lookUpUniforms();
    atlasW_ = atlasH_ = 1024;
    allocAtlasTextures(atlasW_, atlasH_);
    ok_ = true;
    return true;
}

void GpuGridRenderer::allocAtlasTextures(int w, int h) {
    auto setup = [](unsigned tex, GLenum internal, GLenum format, GLenum type, int tw, int th) {
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, internal, tw, th, 0, format, type, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    if (!texAtlas_) glGenTextures(1, &texAtlas_);
    if (!texAtlasColor_) glGenTextures(1, &texAtlasColor_);
    setup(texAtlas_, GL_R8, GL_RED, GL_UNSIGNED_BYTE, w, h);
    setup(texAtlasColor_, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h);
}

void GpuGridRenderer::release() {
    if (fboScene_) glDeleteFramebuffers(1, &fboScene_);
    if (texScene_) glDeleteTextures(1, &texScene_);
    if (texAtlas_) glDeleteTextures(1, &texAtlas_);
    if (texAtlasColor_) glDeleteTextures(1, &texAtlasColor_);
    if (fboScroll_) glDeleteFramebuffers(1, &fboScroll_);
    if (texScroll_) glDeleteTextures(1, &texScroll_);
    if (vboInst_) glDeleteBuffers(1, &vboInst_);
    if (vboQuad_) glDeleteBuffers(1, &vboQuad_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (prog_) glDeleteProgram(prog_);
    fboScene_ = texScene_ = texAtlas_ = texAtlasColor_ = fboScroll_ = texScroll_ = vboInst_ = vboQuad_ = vao_ = prog_ = 0;
    atlas_.clear();
    solids_.clear();
    glyphs_.clear();
    instCap_ = 0;
    locView_ = locAtlas_ = locAtlasColor_ = -1;
    ok_ = false;
    w_ = h_ = 0;
}

void GpuGridRenderer::lookUpUniforms() {
    ++gGpuUniformLookups;
    locView_ = glGetUniformLocation(prog_, "view");
    ++gGpuUniformLookups;
    locAtlas_ = glGetUniformLocation(prog_, "atlas");
    ++gGpuUniformLookups;
    locAtlasColor_ = glGetUniformLocation(prog_, "atlasColor");
}

long GpuGridRenderer::uniformLookups() { return gGpuUniformLookups; }

void GpuGridRenderer::ensureInstanceCapacity(size_t count) {
    if (count <= instCap_ && instCap_ > 0) return;
    instCap_ = std::max(count, instCap_ ? instCap_ * 2 : size_t{256});
    glBindBuffer(GL_ARRAY_BUFFER, vboInst_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(instCap_ * sizeof(Instance)), nullptr, GL_STREAM_DRAW);
}

void GpuGridRenderer::resize(int width, int height) {
    width = std::max(1, width);
    height = std::max(1, height);
    if (width == w_ && height == h_ && texScene_) return;
    if (fboScene_) glDeleteFramebuffers(1, &fboScene_);
    if (texScene_) glDeleteTextures(1, &texScene_);
    if (fboScroll_) glDeleteFramebuffers(1, &fboScroll_);
    if (texScroll_) glDeleteTextures(1, &texScroll_);
    fboScroll_ = texScroll_ = 0;
    w_ = width;
    h_ = height;
    glGenTextures(1, &texScene_);
    glBindTexture(GL_TEXTURE_2D, texScene_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w_, h_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &fboScene_);
    glBindFramebuffer(GL_FRAMEBUFFER, fboScene_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texScene_, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void GpuGridRenderer::invalidateAtlas() {
    atlas_.clear();
    shelfX_ = shelfY_ = shelfH_ = 0;
}

bool GpuGridRenderer::ensureAtlas(int needW, int needH) {
    if (shelfX_ + needW + 1 <= atlasW_ && shelfY_ + std::max(shelfH_, needH) + 1 <= atlasH_) return true;
    if (shelfY_ + shelfH_ + needH + 1 <= atlasH_ && needW + 1 <= atlasW_) {
        shelfY_ += shelfH_ + 1;
        shelfX_ = 0;
        shelfH_ = 0;
        return true;
    }
    if (atlasW_ < 4096) {
        const int oldW = atlasW_, oldH = atlasH_;
        const int nw = atlasW_ * 2, nh = atlasH_ * 2;
        GLuint neuR = 0, neuC = 0;
        glGenTextures(1, &neuR);
        glGenTextures(1, &neuC);
        auto setup = [](unsigned tex, GLenum internal, GLenum format, int tw, int th) {
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexImage2D(GL_TEXTURE_2D, 0, internal, tw, th, 0, format, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        };
        setup(neuR, GL_R8, GL_RED, nw, nh);
        setup(neuC, GL_RGBA8, GL_RGBA, nw, nh);
        std::vector<uint8_t> mono(static_cast<size_t>(atlasW_) * atlasH_);
        std::vector<uint8_t> colour(static_cast<size_t>(atlasW_) * atlasH_ * 4);
        glBindTexture(GL_TEXTURE_2D, texAtlas_);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_UNSIGNED_BYTE, mono.data());
        glBindTexture(GL_TEXTURE_2D, texAtlasColor_);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, colour.data());
        glBindTexture(GL_TEXTURE_2D, neuR);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, atlasW_, atlasH_, GL_RED, GL_UNSIGNED_BYTE, mono.data());
        glBindTexture(GL_TEXTURE_2D, neuC);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, atlasW_, atlasH_, GL_RGBA, GL_UNSIGNED_BYTE, colour.data());
        glDeleteTextures(1, &texAtlas_);
        glDeleteTextures(1, &texAtlasColor_);
        texAtlas_ = neuR;
        texAtlasColor_ = neuC;
        atlasW_ = nw;
        atlasH_ = nh;
        // Glyphs already queued this paint still carry UVs against the old size.
        rescaleQueuedGlyphUVs(oldW, oldH);
        return ensureAtlas(needW, needH);
    }
    invalidateAtlas();
    atlasResetDuringPaint_ = true;
    return needW + 1 <= atlasW_ && needH + 1 <= atlasH_;
}

void GpuGridRenderer::rescaleQueuedGlyphUVs(int oldW, int oldH) {
    if (glyphs_.empty() || oldW <= 0 || oldH <= 0 || atlasW_ <= 0 || atlasH_ <= 0) return;
    if (oldW == atlasW_ && oldH == atlasH_) return;
    const float sx = static_cast<float>(oldW) / static_cast<float>(atlasW_);
    const float sy = static_cast<float>(oldH) / static_cast<float>(atlasH_);
    for (Instance& i : glyphs_) {
        i.u0 *= sx;
        i.v0 *= sy;
        i.u1 *= sx;
        i.v1 *= sy;
    }
}

bool GpuGridRenderer::packForTest(int w, int h, AtlasEntry& out) {
    if (!ensureAtlas(w, h)) return false;
    out.x = shelfX_;
    out.y = shelfY_;
    out.w = w;
    out.h = h;
    shelfX_ += w + 1;
    shelfH_ = std::max(shelfH_, h);
    return true;
}

void GpuGridRenderer::uploadAtlasRect(int x, int y, int w, int h, bool colour, const uint8_t* px, int stride) {
    if (colour) {
        glBindTexture(GL_TEXTURE_2D, texAtlasColor_);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    } else {
        glBindTexture(GL_TEXTURE_2D, texAtlas_);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
        glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RED, GL_UNSIGNED_BYTE, px);
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
}

AtlasEntry* GpuGridRenderer::glyphEntry(const Cell& cell) {
    if (!painter_) return nullptr;
    Key key;
    key.text = cell.text;
    key.flags = static_cast<uint8_t>((cell.bold() ? 1 : 0) | (cell.italic() ? 2 : 0));
    key.width = static_cast<uint8_t>(cell.width == 2 ? 2 : 1);
    auto it = atlas_.find(key);
    if (it != atlas_.end()) return &it->second;
    cairo_surface_t* m = painter_->cachedGlyph(cell);
    if (!m) return nullptr;
    const bool colour = cairo_image_surface_get_format(m) == CAIRO_FORMAT_ARGB32;
    int gw = 0, gh = 0, stride = 0;
    surfaceToAtlas(m, colour, scratch_, gw, gh, stride);
    if (!ensureAtlas(gw, gh)) return nullptr;
    AtlasEntry e;
    e.x = shelfX_;
    e.y = shelfY_;
    e.w = gw;
    e.h = gh;
    e.colour = colour;
    uploadAtlasRect(e.x, e.y, e.w, e.h, colour, scratch_.data(), stride);
    shelfX_ += gw + 1;
    shelfH_ = std::max(shelfH_, gh);
    auto ins = atlas_.emplace(std::move(key), e);
    return &ins.first->second;
}

void GpuGridRenderer::pushSolid(std::vector<Instance>& out, float x, float y, float w, float h, Color8 c, float a) {
    Instance i{};
    i.x = x;
    i.y = y;
    i.w = w;
    i.h = h;
    i.r = c.r / 255.f;
    i.g = c.g / 255.f;
    i.b = c.b / 255.f;
    i.a = a;
    i.mode = 0;
    out.push_back(i);
}

void GpuGridRenderer::drawDecorations(std::vector<Instance>& out, const Cell& cell, int x, int y, int w, int h,
                                      Color8 textColor) {
    const bool ul = cell.underline() != Underline::None;
    if (!ul && !cell.strikethrough() && !cell.overline()) return;
    const int scale = painter_ ? painter_->scale() : 1;
    const int t = std::max(scale, std::max(1, h / 14));
    auto bar = [&](int yy, int hh, Color8 c) { pushSolid(out, float(x), float(yy), float(w), float(std::max(1, hh)), c); };
    if (cell.overline()) bar(y, t, textColor);
    if (cell.strikethrough()) bar(y + h / 2 - t / 2, t, textColor);
    if (!ul) return;
    const Color8 c = cell.underlineColored() ? cell.underlineColor : textColor;
    const int base = y + h - 2 * t;
    if (cell.underline() == Underline::Double) {
        bar(base - t - std::max(1, t / 2), t, c);
        bar(base, t, c);
        return;
    }
    if (cell.underline() == Underline::Curly) {
        const int amp = std::max(1, t);
        const int period = std::max(4 * scale, 4);
        for (int i = 0; i < w; ++i) {
            const double phase = (i % period) / static_cast<double>(period);
            const double yy = base + amp * (phase < 0.5 ? 1.0 - 4 * phase : 4 * phase - 3.0);
            pushSolid(out, float(x + i), float(yy), 1.f, float(std::max(1, t)), c);
        }
        return;
    }
    if (cell.underline() == Underline::Dotted || cell.underline() == Underline::Dashed) {
        const int on = cell.underline() == Underline::Dotted ? t : 3 * t;
        const int off = 2 * t;
        for (int i = 0; i < w; i += on + off) {
            const int ww = std::min(on, w - i);
            pushSolid(out, float(x + i), float(base), float(ww), float(t), c);
        }
        return;
    }
    bar(base, t, c);
}

void GpuGridRenderer::flush(const std::vector<Instance>& inst) {
    if (inst.empty()) return;
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vboInst_);
    ensureInstanceCapacity(inst.size());
    glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(inst.size() * sizeof(Instance)), inst.data());
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(inst.size()));
    glBindVertexArray(0);
}

void GpuGridRenderer::emitRow(const Grid& g, int r, int originX, int originY, int cellW, int cellH, int blitX,
                              Color8 cursorColor, Color8 clear, bool hideBlink) {
    const int y = originY + r * cellH;
    int c = 0;
    while (c < g.cols) {
        int e = c + 1;
        while (e < g.cols && g.at(r, e).bg == g.at(r, c).bg) ++e;
        if (g.at(r, c).bg != clear)
            pushSolid(solids_, float(originX + c * cellW), float(y), float((e - c) * cellW), float(cellH), g.at(r, c).bg);
        c = e;
    }
    for (c = 0; c < g.cols; ++c) {
        const Cell& cell = g.at(r, c);
        const bool isCursor = g.cursorVisible && r == g.cursorRow && c == g.cursorCol;
        const bool solid = isCursor && g.cursorShape == Grid::CursorShape::Block && !g.cursorHollow;
        const int gw = cellW * (cell.width == 2 ? 2 : 1);
        const int x = originX + c * cellW;
        if (solid) pushSolid(solids_, float(x), float(y), float(gw), float(cellH), cursorColor);
        const Color8 tint = cell.faint() ? dimmed(solid ? cell.bg : cell.fg) : (solid ? cell.bg : cell.fg);
        if (!(cell.conceal() || (hideBlink && cell.blink()) || cell.width == 0 || cell.text.empty() || cell.text == " ")) {
            if (AtlasEntry* ge = glyphEntry(cell)) {
                Instance i{};
                i.x = float(x + blitX);
                i.y = float(y);
                i.w = float(ge->w);
                i.h = float(ge->h);
                i.u0 = float(ge->x) / float(atlasW_);
                i.v0 = float(ge->y) / float(atlasH_);
                i.u1 = float(ge->x + ge->w) / float(atlasW_);
                i.v1 = float(ge->y + ge->h) / float(atlasH_);
                i.r = tint.r / 255.f;
                i.g = tint.g / 255.f;
                i.b = tint.b / 255.f;
                i.a = 1.f;
                i.mode = ge->colour ? 2.f : 1.f;
                glyphs_.push_back(i);
            }
        }
        if (cell.width != 0 && !(hideBlink && cell.blink())) drawDecorations(solids_, cell, x, y, gw, cellH, tint);
        if (isCursor && !solid) {
            if (g.cursorHollow) {
                const int lw = std::max(1, painter_->scale());
                pushSolid(solids_, float(x), float(y), float(gw), float(lw), cursorColor);
                pushSolid(solids_, float(x), float(y + cellH - lw), float(gw), float(lw), cursorColor);
                pushSolid(solids_, float(x), float(y), float(lw), float(cellH), cursorColor);
                pushSolid(solids_, float(x + gw - lw), float(y), float(lw), float(cellH), cursorColor);
            } else if (g.cursorShape == Grid::CursorShape::Underline) {
                const int t = std::max(2 * painter_->scale(), cellH / 8);
                pushSolid(solids_, float(x), float(y + cellH - t), float(gw), float(t), cursorColor);
            } else {
                pushSolid(solids_, float(x), float(y), float(std::max(2 * painter_->scale(), cellW / 8)), float(cellH),
                          cursorColor);
            }
        }
    }
}

void GpuGridRenderer::paint(const Grid& g, int originX, int originY, Color8 cursorColor, Color8 clear, bool hideBlink,
                            const std::vector<char>* rows) {
    if (!ok_ || !painter_ || !texScene_) return;
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fboScene_);
    glViewport(0, 0, w_, h_);
    glDisable(GL_DEPTH_TEST);
    glClearColor(clear.r / 255.f, clear.g / 255.f, clear.b / 255.f, 1.f);

    const int cellW = painter_->cellWidth();
    const int cellH = painter_->cellHeight();
    const int blitX = painter_->blitOriginX();
    const size_t cap = static_cast<size_t>(std::max(1, g.rows) * std::max(1, g.cols));
    if (solids_.capacity() < cap) solids_.reserve(cap);
    if (glyphs_.capacity() < cap) glyphs_.reserve(cap);
    solids_.clear();
    glyphs_.clear();
    rowsPainted_ = 0;
    atlasResetDuringPaint_ = false;

    bool full = rows == nullptr;
    if (!full) {
        int dirty = 0;
        for (int r = 0; r < g.rows; ++r)
            if (r < static_cast<int>(rows->size()) && (*rows)[static_cast<size_t>(r)]) ++dirty;
        if (dirty == 0) {
            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
            return;
        }
        full = dirty >= g.rows;
    }

    auto emitPass = [&](bool paintFull) {
        solids_.clear();
        glyphs_.clear();
        rowsPainted_ = 0;
        if (paintFull) {
            glDisable(GL_SCISSOR_TEST);
            glClear(GL_COLOR_BUFFER_BIT);
            for (int r = 0; r < g.rows; ++r) {
                emitRow(g, r, originX, originY, cellW, cellH, blitX, cursorColor, clear, hideBlink);
                ++rowsPainted_;
            }
        } else {
            glEnable(GL_SCISSOR_TEST);
            int r = 0;
            while (r < g.rows) {
                if (r >= static_cast<int>(rows->size()) || !(*rows)[static_cast<size_t>(r)]) {
                    ++r;
                    continue;
                }
                int r1 = r + 1;
                while (r1 < g.rows && r1 < static_cast<int>(rows->size()) && (*rows)[static_cast<size_t>(r1)]) ++r1;
                const int y0 = std::max(0, originY + r * cellH);
                const int y1 = std::min(h_, originY + r1 * cellH);
                if (y1 > y0) {
                    // Pixel y=0 is stored at framebuffer y=0 (same convention as the vertex shader).
                    glScissor(0, y0, w_, y1 - y0);
                    glClear(GL_COLOR_BUFFER_BIT);
                }
                for (int rr = r; rr < r1; ++rr) {
                    emitRow(g, rr, originX, originY, cellW, cellH, blitX, cursorColor, clear, hideBlink);
                    ++rowsPainted_;
                }
                r = r1;
            }
            glDisable(GL_SCISSOR_TEST);
        }
    };

    emitPass(full);
    if (atlasResetDuringPaint_) {
        // The 4096 atlas filled mid-pass and was wiped. Re-pack and re-emit so
        // queued UVs match the rebuilt atlas; growth itself only needs UV rescale.
        atlasResetDuringPaint_ = false;
        emitPass(full);
        atlasResetDuringPaint_ = false;
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(prog_);
    glUniform2f(locView_, static_cast<float>(w_), static_cast<float>(h_));
    glUniform1i(locAtlas_, 0);
    glUniform1i(locAtlasColor_, 1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texAtlas_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, texAtlasColor_);
    flush(solids_);
    flush(glyphs_);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
}

bool GpuGridRenderer::scrollScene(int rows, int originY, int cellH, Color8 clear, int gridH) {
    if (!ok_ || !texScene_ || !fboScene_ || rows == 0 || cellH <= 0) return false;
    const int dy = rows * cellH;
    if (std::abs(dy) >= h_) return false;
    if (!texScroll_) {
        glGenTextures(1, &texScroll_);
        glBindTexture(GL_TEXTURE_2D, texScroll_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w_, h_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &fboScroll_);
        glBindFramebuffer(GL_FRAMEBUFFER, fboScroll_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texScroll_, 0);
    }
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glDisable(GL_SCISSOR_TEST);
    // Copy the whole scene, then blit the overlapping grid band back shifted.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fboScene_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fboScroll_);
    glBlitFramebuffer(0, 0, w_, h_, 0, 0, w_, h_, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, fboScene_);
    glViewport(0, 0, w_, h_);
    glClearColor(clear.r / 255.f, clear.g / 255.f, clear.b / 255.f, 1.f);
    // Match Cairo shiftCairoSurface: only the grid band moves. Using h_ as the
    // bottom mixed the leftover margin into the blit and smeared HiDPI rows.
    const int gridTop = std::max(0, originY);
    const int bandH = gridH > 0 ? gridH : std::max(0, h_ - gridTop);
    const int gridBot = std::min(h_, gridTop + bandH);
    if (gridBot <= gridTop || std::abs(dy) >= (gridBot - gridTop)) {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
        return false;
    }
    if (dy > 0) {
        const int srcY0 = gridTop + dy;
        const int srcY1 = gridBot;
        if (srcY1 > srcY0) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fboScroll_);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fboScene_);
            glBlitFramebuffer(0, srcY0, w_, srcY1, 0, gridTop, w_, gridTop + (srcY1 - srcY0), GL_COLOR_BUFFER_BIT,
                              GL_NEAREST);
        }
    } else {
        const int up = -dy;
        const int srcY0 = gridTop;
        const int srcY1 = gridBot - up;
        if (srcY1 > srcY0) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fboScroll_);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fboScene_);
            glBlitFramebuffer(0, srcY0, w_, srcY1, 0, gridTop + up, w_, gridTop + up + (srcY1 - srcY0),
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    return true;
}

}  // namespace lterm
