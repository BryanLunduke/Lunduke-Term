// SPDX-License-Identifier: GPL-3.0-or-later
// Optional retro audio: warm, low-latency PCM synthesized in memory. Playback is
// non-blocking. If no ALSA/Pulse/PipeWire device is available the calls are silent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lterm {

enum class KeyClickStyle { Off, SoftThock, ModelM };
enum class BellSound { Off, Urgent, Vt100, AppleII, SynthPing };

struct RetroAudioConfig {
    bool enabled = false;  // audio is off until the user turns it on
    int volume = 40;       // 0..100
    KeyClickStyle keyClick = KeyClickStyle::Off;
    BellSound bell = BellSound::Off;
    bool crtSounds = true;  // thunk / degauss hum, only when enabled
};

bool parseKeyClickStyle(const std::string& s, KeyClickStyle& out);
const char* keyClickStyleName(KeyClickStyle s);
bool parseBellSound(const std::string& s, BellSound& out);
const char* bellSoundName(BellSound s);

// 22050 Hz, 16-bit mono PCM. Tests inspect these buffers; playback uses the same synthesis.
std::vector<int16_t> synthesizeKeyClick(KeyClickStyle style, uint32_t seed = 1);
std::vector<int16_t> synthesizeCrtThunk(uint32_t seed = 1);
std::vector<int16_t> synthesizeDegaussHum();
std::vector<int16_t> synthesizeBell(BellSound style);

class RetroAudio {
public:
    static RetroAudio& instance();

    void configure(const RetroAudioConfig& c);
    const RetroAudioConfig& config() const { return cfg_; }

    void playKeyClick();
    void playCrtThunk();
    void playDegaussHum();
    void playBell();

    // True when a playback device opened. False is a silent, successful fallback.
    bool backendAvailable() const { return backendOk_; }
    // Tests: skip opening a device (always silent) or force a reopen attempt.
    void setSilentForTest(bool silent);
    int queuedForTest() const;
    int backendAttemptsForTest() const { return backendAttempts_; }
    bool backendLoadedForTest() const;
    // Tests: pretend snd_pcm_open failed so backoff can be checked without a sound card.
    void setForceOpenFailForTest(bool fail);
    void setRetryBackoffMsForTest(int ms);  // 0: the default exponential schedule

private:
    RetroAudio();
    ~RetroAudio();
    RetroAudio(const RetroAudio&) = delete;
    RetroAudio& operator=(const RetroAudio&) = delete;

    void ensureBackend();
    void enqueue(std::vector<int16_t> pcm);
    void shutdownBackend();

    RetroAudioConfig cfg_;
    bool silentTest_ = false;
    bool backendTried_ = false;
    bool backendOk_ = false;
    bool forceOpenFail_ = false;
    int backendAttempts_ = 0;
    int backoffMs_ = 2000;
    int backoffOverrideMs_ = 0;
    int64_t nextRetryUs_ = 0;
    void noteOpenFailure();
    void resetBackoff();
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace lterm
