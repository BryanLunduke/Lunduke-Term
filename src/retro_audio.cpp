// SPDX-License-Identifier: GPL-3.0-or-later
#include "retro_audio.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <dlfcn.h>
#include <glib.h>
#include <mutex>
#include <thread>
#include <vector>

namespace lterm {
namespace {

constexpr int kRate = 22050;
constexpr double kPi = 3.14159265358979323846;

uint32_t mixSeed(uint32_t s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s ? s : 1u;
}

float frand(uint32_t& s) {
    s = mixSeed(s);
    return (s & 0xffff) / 65535.0f;
}

int16_t sat16(float x) {
    if (x > 1.0f) x = 1.0f;
    if (x < -1.0f) x = -1.0f;
    return static_cast<int16_t>(std::lround(x * 28000.0f));
}

void addTone(std::vector<float>& buf, float freq, float amp, float decay, float delaySec = 0.0f) {
    const int start = std::max(0, static_cast<int>(delaySec * kRate));
    for (int i = start; i < static_cast<int>(buf.size()); ++i) {
        const float t = static_cast<float>(i - start) / kRate;
        buf[static_cast<size_t>(i)] += amp * std::sin(2.0f * static_cast<float>(kPi) * freq * t) * std::exp(-decay * t);
    }
}

void addNoise(std::vector<float>& buf, uint32_t& seed, float amp, float decay, float lp = 0.18f) {
    float z = 0;
    for (size_t i = 0; i < buf.size(); ++i) {
        const float t = static_cast<float>(i) / kRate;
        const float n = frand(seed) * 2.0f - 1.0f;
        z += lp * (n - z);  // one-pole low-pass: warm, never hissy
        buf[i] += amp * z * std::exp(-decay * t);
    }
}

std::vector<int16_t> finish(const std::vector<float>& f, float gain) {
    std::vector<int16_t> out(f.size());
    // Soft clip so stacked tones stay round.
    for (size_t i = 0; i < f.size(); ++i) {
        const float x = f[i] * gain;
        out[i] = sat16(std::tanh(x));
    }
    // 3 ms fade-out to avoid a click at the end of the buffer.
    const int fade = std::min(static_cast<int>(out.size()), kRate * 3 / 1000);
    for (int i = 0; i < fade; ++i) {
        const float g = static_cast<float>(i) / fade;
        out[out.size() - 1 - static_cast<size_t>(i)] =
            static_cast<int16_t>(out[out.size() - 1 - static_cast<size_t>(i)] * g);
    }
    return out;
}

std::vector<float> silenceMs(int ms) { return std::vector<float>(static_cast<size_t>(kRate * ms / 1000), 0.0f); }

}  // namespace

bool parseKeyClickStyle(const std::string& s, KeyClickStyle& out) {
    if (s == "off" || s == "none") {
        out = KeyClickStyle::Off;
        return true;
    }
    if (s == "thock" || s == "soft" || s == "soft-thock") {
        out = KeyClickStyle::SoftThock;
        return true;
    }
    if (s == "model-m" || s == "modelm" || s == "mechanical") {
        out = KeyClickStyle::ModelM;
        return true;
    }
    return false;
}

const char* keyClickStyleName(KeyClickStyle s) {
    switch (s) {
    case KeyClickStyle::SoftThock: return "thock";
    case KeyClickStyle::ModelM: return "model-m";
    case KeyClickStyle::Off:
    default: return "off";
    }
}

bool parseBellSound(const std::string& s, BellSound& out) {
    if (s == "off" || s == "none") {
        out = BellSound::Off;
        return true;
    }
    if (s == "urgent") {
        out = BellSound::Urgent;
        return true;
    }
    if (s == "vt100" || s == "classic") {
        out = BellSound::Vt100;
        return true;
    }
    if (s == "apple-ii" || s == "appleii" || s == "chirp") {
        out = BellSound::AppleII;
        return true;
    }
    if (s == "synth" || s == "ping" || s == "synth-ping") {
        out = BellSound::SynthPing;
        return true;
    }
    return false;
}

const char* bellSoundName(BellSound s) {
    switch (s) {
    case BellSound::Urgent: return "urgent";
    case BellSound::Vt100: return "vt100";
    case BellSound::AppleII: return "apple-ii";
    case BellSound::SynthPing: return "synth";
    case BellSound::Off:
    default: return "off";
    }
}

std::vector<int16_t> synthesizeKeyClick(KeyClickStyle style, uint32_t seed) {
    if (style == KeyClickStyle::Off) return {};
    seed = mixSeed(seed);
    const float pitch = 0.96f + 0.08f * frand(seed);     // slight natural pitch
    const float vel = 0.82f + 0.18f * frand(seed);       // slight velocity
    if (style == KeyClickStyle::SoftThock) {
        auto buf = silenceMs(48);
        addTone(buf, 168.0f * pitch, 0.42f * vel, 38.0f);
        addTone(buf, 92.0f * pitch, 0.28f * vel, 28.0f);
        addNoise(buf, seed, 0.16f * vel, 70.0f, 0.12f);
        return finish(buf, 0.72f);
    }
    auto buf = silenceMs(58);
    addTone(buf, 214.0f * pitch, 0.38f * vel, 32.0f);
    addTone(buf, 338.0f * pitch, 0.16f * vel, 55.0f);  // mid click, not a shriek
    addTone(buf, 118.0f * pitch, 0.30f * vel, 26.0f);
    addNoise(buf, seed, 0.18f * vel, 80.0f, 0.14f);
    return finish(buf, 0.70f);
}

std::vector<int16_t> synthesizeCrtThunk(uint32_t seed) {
    seed = mixSeed(seed);
    auto buf = silenceMs(150);
    addTone(buf, 72.0f, 0.55f, 14.0f);
    addTone(buf, 108.0f, 0.28f, 18.0f);
    addNoise(buf, seed, 0.12f, 40.0f, 0.08f);
    return finish(buf, 0.78f);
}

std::vector<int16_t> synthesizeDegaussHum() {
    auto buf = silenceMs(860);
    for (size_t i = 0; i < buf.size(); ++i) {
        const float t = static_cast<float>(i) / kRate;
        const float env = (t < 0.04f ? t / 0.04f : std::exp(-2.4f * (t - 0.04f)));
        const float wobble = 1.0f + 0.08f * std::sin(2.0f * static_cast<float>(kPi) * 2.2f * t);
        const float fund = std::sin(2.0f * static_cast<float>(kPi) * 60.0f * t);
        const float h2 = 0.28f * std::sin(2.0f * static_cast<float>(kPi) * 120.0f * t);
        const float h3 = 0.10f * std::sin(2.0f * static_cast<float>(kPi) * 180.0f * t);
        buf[i] = env * wobble * (fund + h2 + h3);
    }
    return finish(buf, 0.62f);
}

std::vector<int16_t> synthesizeBell(BellSound style) {
    if (style == BellSound::Off) return {};
    if (style == BellSound::Urgent) {
        auto buf = silenceMs(220);
        addTone(buf, 392.0f, 0.34f, 10.0f);
        addTone(buf, 196.0f, 0.22f, 8.0f);
        addTone(buf, 392.0f, 0.28f, 10.0f, 0.09f);
        addTone(buf, 196.0f, 0.16f, 8.0f, 0.09f);
        return finish(buf, 0.70f);
    }
    if (style == BellSound::Vt100) {
        auto buf = silenceMs(200);
        addTone(buf, 523.0f, 0.30f, 9.0f);   // warm mid, not a piercing 1 kHz beep
        addTone(buf, 261.0f, 0.22f, 7.0f);
        addTone(buf, 784.0f, 0.06f, 14.0f);  // a little air, kept quiet
        return finish(buf, 0.68f);
    }
    if (style == BellSound::AppleII) {
        auto buf = silenceMs(180);
        addTone(buf, 466.0f, 0.28f, 12.0f);
        addTone(buf, 349.0f, 0.26f, 11.0f, 0.07f);
        addTone(buf, 233.0f, 0.12f, 9.0f);
        return finish(buf, 0.66f);
    }
    auto buf = silenceMs(240);
    addTone(buf, 349.0f, 0.32f, 7.0f);
    addTone(buf, 174.0f, 0.20f, 5.5f);
    addTone(buf, 523.0f, 0.08f, 10.0f);
    return finish(buf, 0.68f);
}

// ---- optional ALSA backend (dlopen; Pulse/PipeWire provide the default PCM) ----

using snd_pcm_t = void;
enum { kPcmPlayback = 0, kPcmNonblock = 1, kFmtS16 = 2, kAccessRw = 3 };

struct AlsaApi {
    void* lib = nullptr;
    int (*open)(snd_pcm_t**, const char*, int, int) = nullptr;
    int (*set_params)(snd_pcm_t*, int, int, unsigned, unsigned, int, unsigned) = nullptr;
    long (*writei)(snd_pcm_t*, const void*, unsigned long) = nullptr;
    int (*recover)(snd_pcm_t*, int, int) = nullptr;
    int (*drain)(snd_pcm_t*) = nullptr;
    int (*close)(snd_pcm_t*) = nullptr;
    int (*drop)(snd_pcm_t*) = nullptr;
};

void unloadAlsa(AlsaApi& a) {
    if (a.lib) dlclose(a.lib);
    a = AlsaApi{};
}

bool loadAlsa(AlsaApi& a) {
    unloadAlsa(a);
    a.lib = dlopen("libasound.so.2", RTLD_LAZY);
    if (!a.lib) return false;
    a.open = reinterpret_cast<decltype(a.open)>(dlsym(a.lib, "snd_pcm_open"));
    a.set_params = reinterpret_cast<decltype(a.set_params)>(dlsym(a.lib, "snd_pcm_set_params"));
    a.writei = reinterpret_cast<decltype(a.writei)>(dlsym(a.lib, "snd_pcm_writei"));
    a.recover = reinterpret_cast<decltype(a.recover)>(dlsym(a.lib, "snd_pcm_recover"));
    a.drain = reinterpret_cast<decltype(a.drain)>(dlsym(a.lib, "snd_pcm_drain"));
    a.close = reinterpret_cast<decltype(a.close)>(dlsym(a.lib, "snd_pcm_close"));
    a.drop = reinterpret_cast<decltype(a.drop)>(dlsym(a.lib, "snd_pcm_drop"));
    if (a.open && a.set_params && a.writei && a.close) return true;
    unloadAlsa(a);
    return false;
}

struct RetroAudio::Impl {
    AlsaApi alsa;
    snd_pcm_t* pcm = nullptr;
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::vector<int16_t>> queue;
    std::thread worker;
    std::atomic<bool> run{false};
};

RetroAudio& RetroAudio::instance() {
    static RetroAudio a;
    return a;
}

RetroAudio::RetroAudio() : impl_(new Impl) {}

RetroAudio::~RetroAudio() {
    shutdownBackend();
    delete impl_;
    impl_ = nullptr;
}

void RetroAudio::resetBackoff() {
    backoffMs_ = backoffOverrideMs_ > 0 ? backoffOverrideMs_ : 2000;
    nextRetryUs_ = 0;
}

void RetroAudio::noteOpenFailure() {
    const int wait = backoffOverrideMs_ > 0 ? backoffOverrideMs_ : backoffMs_;
    nextRetryUs_ = g_get_monotonic_time() + static_cast<int64_t>(wait) * 1000;
    if (backoffOverrideMs_ <= 0) backoffMs_ = std::min(backoffMs_ * 2, 30000);
}

void RetroAudio::configure(const RetroAudioConfig& c) {
    const bool wasEnabled = cfg_.enabled;
    cfg_ = c;
    cfg_.volume = std::clamp(cfg_.volume, 0, 100);
    if (!cfg_.enabled) {
        shutdownBackend();
        resetBackoff();
        return;
    }
    if (!wasEnabled) resetBackoff();  // off -> on retries immediately
    if (!silentTest_) ensureBackend();
}

void RetroAudio::setSilentForTest(bool silent) {
    silentTest_ = silent;
    if (silent) shutdownBackend();
    backendTried_ = silent;
    backendOk_ = false;
}

void RetroAudio::setForceOpenFailForTest(bool fail) { forceOpenFail_ = fail; }

void RetroAudio::setRetryBackoffMsForTest(int ms) {
    backoffOverrideMs_ = std::max(0, ms);
    resetBackoff();
}

int RetroAudio::queuedForTest() const {
    if (!impl_) return 0;
    std::lock_guard<std::mutex> lock(impl_->mu);
    return static_cast<int>(impl_->queue.size());
}

bool RetroAudio::backendLoadedForTest() const { return impl_ && impl_->alsa.lib; }

void RetroAudio::ensureBackend() {
    if (backendOk_ || silentTest_ || !impl_) return;
    if (g_get_monotonic_time() < nextRetryUs_) return;
    ++backendAttempts_;
    backendOk_ = false;
    if (!loadAlsa(impl_->alsa)) {
        noteOpenFailure();
        return;
    }
    snd_pcm_t* pcm = nullptr;
    if (forceOpenFail_ || impl_->alsa.open(&pcm, "default", kPcmPlayback, kPcmNonblock) < 0 || !pcm) {
        unloadAlsa(impl_->alsa);
        noteOpenFailure();
        return;
    }
    if (impl_->alsa.set_params(pcm, kFmtS16, kAccessRw, 1, kRate, 1, 40000) < 0) {
        impl_->alsa.close(pcm);
        unloadAlsa(impl_->alsa);
        noteOpenFailure();
        return;
    }
    impl_->pcm = pcm;
    impl_->run = true;
    impl_->worker = std::thread([this] {
        std::vector<int16_t> chunk;
        while (impl_->run) {
            {
                std::unique_lock<std::mutex> lock(impl_->mu);
                impl_->cv.wait_for(lock, std::chrono::milliseconds(40),
                                   [this] { return !impl_->run || !impl_->queue.empty(); });
                if (!impl_->run) break;
                if (impl_->queue.empty()) continue;
                chunk = std::move(impl_->queue.front());
                impl_->queue.erase(impl_->queue.begin());
            }
            if (!impl_->pcm || chunk.empty()) continue;
            size_t off = 0;
            while (off < chunk.size() && impl_->run) {
                const long n = impl_->alsa.writei(impl_->pcm, chunk.data() + off,
                                                  static_cast<unsigned long>(chunk.size() - off));
                if (n > 0) {
                    off += static_cast<size_t>(n);
                    continue;
                }
                if (impl_->alsa.recover) impl_->alsa.recover(impl_->pcm, static_cast<int>(n), 1);
                else break;
            }
        }
    });
    backendOk_ = true;
    resetBackoff();
}

void RetroAudio::shutdownBackend() {
    if (!impl_) return;
    if (!impl_->worker.joinable() && !impl_->pcm && !impl_->alsa.lib && !backendOk_) {
        backendTried_ = false;
        return;
    }
    impl_->run = false;
    impl_->cv.notify_all();
    if (impl_->worker.joinable()) impl_->worker.join();
    if (impl_->pcm && impl_->alsa.drop) impl_->alsa.drop(impl_->pcm);
    if (impl_->pcm && impl_->alsa.close) impl_->alsa.close(impl_->pcm);
    impl_->pcm = nullptr;
    unloadAlsa(impl_->alsa);
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->queue.clear();
    }
    backendOk_ = false;
    backendTried_ = false;
    resetBackoff();
}

void RetroAudio::enqueue(std::vector<int16_t> pcm) {
    if (!cfg_.enabled || cfg_.volume <= 0 || pcm.empty() || silentTest_) return;
    ensureBackend();
    if (!backendOk_ || !impl_) return;
    const float g = cfg_.volume / 100.0f;
    for (int16_t& s : pcm) s = static_cast<int16_t>(std::lround(s * g));
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->queue.size() > 8) impl_->queue.erase(impl_->queue.begin());  // never pile up
        impl_->queue.push_back(std::move(pcm));
    }
    impl_->cv.notify_one();
}

void RetroAudio::playKeyClick() {
    if (!cfg_.enabled || cfg_.keyClick == KeyClickStyle::Off) return;
    static uint32_t seed = 0xC0FFEEu;
    seed = mixSeed(seed + 17u);
    enqueue(synthesizeKeyClick(cfg_.keyClick, seed));
}

void RetroAudio::playCrtThunk() {
    if (!cfg_.enabled || !cfg_.crtSounds) return;
    enqueue(synthesizeCrtThunk(3));
}

void RetroAudio::playDegaussHum() {
    if (!cfg_.enabled || !cfg_.crtSounds) return;
    enqueue(synthesizeDegaussHum());
}

void RetroAudio::playBell() {
    if (!cfg_.enabled || cfg_.bell == BellSound::Off) return;
    enqueue(synthesizeBell(cfg_.bell));
}

}  // namespace lterm
