// SPDX-License-Identifier: GPL-3.0-or-later
// The GLSL effects pipeline on whatever OpenGL 3.3 core context is current: the GtkGLArea
// context in the terminal window, or the headless EGL context used by tests and benchmarks.
#pragma once

#include <cstddef>
#include <unordered_map>

#include "effects.hpp"

#include <string>
#include <vector>

namespace lterm {

// Perf step 1: the uniforms each program sets per frame / per content update. Their locations are
// looked up once, right after the programs are linked (they never change for a linked program);
// M0-M6 called glGetUniformLocation for every one of them each time: 29 per effects tick (dyn)
// and up to 32 per content update (down, blur, burn, static, bezel composite).
#define LTERM_GL_UNIFORMS_DOWN(X) X(src) X(srcSize)
#define LTERM_GL_UNIFORMS_BLUR(X) X(weights) X(radius) X(size) X(src) X(dir)
#define LTERM_GL_UNIFORMS_BURN(X) X(src) X(prev) X(decay0)
#define LTERM_GL_UNIFORMS_STAT(X) X(src) X(bloomSrc) X(size) X(curvature) X(fontColor) X(backgroundColor) X(chroma) X(bloomStrength) X(screenBrightness) X(useBloom) X(inset) X(rgbShift)
#define LTERM_GL_UNIFORMS_DYN(X) X(staticTex) X(burnTex) X(noiseTex) X(size) X(curvature) X(fontColor) X(chroma) X(time) X(hsync) X(hsyncScale) X(hsyncFreq) X(jitter) X(jitterDisp) X(staticNoise) X(noiseAmount) X(noiseScale) X(noiseOffset) X(glowingLine) X(burnIn) X(burnInDecay) X(rasterization) X(vrY) X(rasterIntensity) X(flicker) X(ambient) X(flipY) X(inset) X(useFrame) X(frameTex)
#define LTERM_GL_UNIFORMS_FRAME(X) X(size) X(inset) X(insetPx) X(inner) X(radius) X(curvature) X(frameColor) X(shininess) X(pixelScale) X(mode)
#define LTERM_GL_UNIFORMS_COMP(X) X(baseTex) X(reflTex) X(bloomSrc) X(fontColor) X(chroma) X(bloomStrength) X(screenBrightness) X(useRefl)

class GlPipeline {
public:
    // Requires a current GL 3.3 core context; all other calls need the same context current.
    explicit GlPipeline(const EffectParams& params);
    ~GlPipeline();  // does NOT touch GL: call release() with the context current first
    GlPipeline(const GlPipeline&) = delete;
    GlPipeline& operator=(const GlPipeline&) = delete;

    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }
    std::string renderer() const;

    void resize(int width, int height);  // frees the previous size's textures and FBOs
    // M5 item 1c: new effect parameters (a quality switch, e.g. a governor probe) without
    // recompiling: the shader programs and the noise texture stay; the size-dependent
    // textures/FBOs are freed and come back on the next resize() (burn-in/bezel depend on them).
    void setParams(const EffectParams& params);
    // Programs compiled by every GlPipeline in this process so far (tests: a probe must not recompile).
    static long programsCompiled();
    static long shaderCacheHits();
    static long shaderCacheMisses();
    int width() const { return w_; }
    int height() const { return h_; }
    // Uploads rows [rowBegin, rowEnd) (rowEnd < 0: all) of an 8-bit source image and runs the
    // content passes (downsample, bloom, burn-in, static).
    void updateSource(const uint8_t* px, int stride, PixelOrder order, float timeMs, int rowBegin = 0,
                      int rowEnd = -1);
    // Wave 2: the GL path paints the grid into `srcTex` (RGBA8, same size) and feeds that
    // texture straight into the CRT content passes, without a Cairo upload.
    void updateSourceFromTexture(unsigned srcTex, float timeMs, int rowBegin = 0, int rowEnd = -1);
    // Effects tick into `fbo` (0 = default framebuffer) at (0,0,width,height). flipY for window
    // framebuffers (GtkGLArea); false for the internal FBO that readPixels() reads.
    void render(float timeMs, unsigned fbo, bool flipY);
    // Last content-update dirty band in source pixels (full screen when y1 <= y0).
    void lastDirtyBand(int& y0, int& y1) const {
        y0 = dynY0_;
        y1 = dynY1_;
    }
    bool lastUpdateFull() const { return dynFull_; }
    // Same as render(), then scale-blit into `viewW` x `viewH` when the live GtkGLArea
    // allocation is larger or smaller than the pipeline (mid-resize). Fills the whole viewport.
    void renderToViewport(float timeMs, unsigned fbo, bool flipY, int viewW, int viewH);
    // Effects tick into the internal output FBO and read it back as RGBA8, row 0 = top. The output
    // texture/FBO are allocated on the first call (per size); the window never needs them.
    void renderToMemory(float timeMs, uint8_t* out);
    void release();  // deletes every GL object this pipeline owns
    // Review item 3: frees the size-dependent textures/FBOs (nearly all of the memory) and keeps
    // the compiled programs; the next resize() brings them back (burn-in starts over).
    void releaseSized();

    // Leak accounting: textures / framebuffers currently owned by this pipeline.
    int liveTextures() const { return liveTex_; }
    int liveFramebuffers() const { return liveFbo_; }
    // M4 item 4: bytes of texture storage those textures ask for (width x height x texel size).
    size_t liveTextureBytes() const { return liveTexBytes_; }
    // Perf step 1: glGetUniformLocation calls made by every GlPipeline in this process so far
    // (all in the constructor; tests check that frames add none).
    static long uniformLookups();

private:
    unsigned compile(const char* fs);
    unsigned makeTex(int w, int h, unsigned internalFmt, bool linear, bool repeat);
    unsigned makeFbo(unsigned tex);
    void freeSized();
    void drawTo(unsigned fbo, int w, int h, unsigned prog);

    EffectParams p_;
    DerivedParams d_;
    bool ok_ = false;
    std::string error_;
    unsigned vao_ = 0;
    unsigned progDown_ = 0, progBlur_ = 0, progBurn_ = 0, progStatic_ = 0, progDyn_ = 0, progFrame_ = 0,
             progFrameComp_ = 0;
    unsigned texNoise_ = 0;
    // Size-dependent objects (recreated by resize()).
    unsigned texSrc_ = 0, texDownPlain_ = 0, texDown_ = 0, texBloomB_ = 0, texBurn_[2] = {0, 0}, texStatic_ = 0,
             texOut_ = 0;
    unsigned fboSrc_ = 0;
    unsigned fboBlit_ = 0;  // persistent READ framebuffer for updateSourceFromTexture
    unsigned fboDownPlain_ = 0, fboDown_ = 0, fboBloomB_ = 0, fboBurn_[2] = {0, 0}, fboStatic_ = 0, fboOut_ = 0;
    // Bezel (p_.frame): static base + reflection lookup (rendered on resize), composite per content.
    unsigned texFrameBase_ = 0, texFrameRefl_ = 0, texFrame_ = 0;
    unsigned fboFrameBase_ = 0, fboFrameRefl_ = 0, fboFrame_ = 0;
    FrameGeometry geom_;
    int liveTex_ = 0, liveFbo_ = 0;
    size_t liveTexBytes_ = 0;
    std::unordered_map<unsigned, size_t> texBytes_;
    void deleteTex(unsigned* t);
    void ensureBurn();
    void releaseBurn();
    int paddedBand(int rowBegin, int rowEnd, int& sy0, int& sy1) const;
    int burnCur_ = 0;
    int w_ = 0, h_ = 0, hw_ = 0, hh_ = 0, bw_ = 0, bh_ = 0;
    float burnLast_ = 0, burnPrev_ = 0;
    bool haveBurn_ = false;
    bool haveSource_ = false;
    int dynY0_ = 0, dynY1_ = 0;
    bool dynFull_ = true;
    std::vector<float> weights_;
    // Uniform locations per program (-1: not active in that program, ignored by glUniform*).
    struct UniformLocations {
#define LTERM_LOC_FIELD(n) int n = -1;
        struct { LTERM_GL_UNIFORMS_DOWN(LTERM_LOC_FIELD) } down;
        struct { LTERM_GL_UNIFORMS_BLUR(LTERM_LOC_FIELD) } blur;
        struct { LTERM_GL_UNIFORMS_BURN(LTERM_LOC_FIELD) } burn;
        struct { LTERM_GL_UNIFORMS_STAT(LTERM_LOC_FIELD) } stat;
        struct { LTERM_GL_UNIFORMS_DYN(LTERM_LOC_FIELD) } dyn;
        struct { LTERM_GL_UNIFORMS_FRAME(LTERM_LOC_FIELD) } frame;
        struct { LTERM_GL_UNIFORMS_COMP(LTERM_LOC_FIELD) } comp;
#undef LTERM_LOC_FIELD
    } loc_;
    void lookUpUniforms();
};

// Number of texture names 1..maxName the current context reports as textures (glIsTexture).
// An independent leak check that does not rely on the pipeline's own accounting.
int countGlTextures(unsigned maxName = 4096);

}  // namespace lterm
