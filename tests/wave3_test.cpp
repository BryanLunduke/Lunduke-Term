// SPDX-License-Identifier: GPL-3.0-or-later
// Wave 3: retro audio PCM, silent no-device fallback, degauss/static/trail/screensaver lifecycle,
// and the three new classic presets.
#include "fun_effects.hpp"
#include "profiles.hpp"
#include "retro_audio.hpp"
#include "settings_load.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <glib.h>

using namespace lterm;

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

static int peakAbs(const std::vector<int16_t>& pcm) {
    int p = 0;
    for (int16_t s : pcm) p = std::max(p, std::abs(static_cast<int>(s)));
    return p;
}

static double rms(const std::vector<int16_t>& pcm) {
    if (pcm.empty()) return 0;
    double sq = 0;
    for (int16_t s : pcm) sq += double(s) * s;
    return std::sqrt(sq / pcm.size());
}

int main() {
    {
        CHECK(synthesizeKeyClick(KeyClickStyle::Off).empty());
        const auto thock = synthesizeKeyClick(KeyClickStyle::SoftThock, 11);
        const auto model = synthesizeKeyClick(KeyClickStyle::ModelM, 11);
        CHECK(thock.size() > 400 && model.size() > 400);
        CHECK(peakAbs(thock) > 800 && peakAbs(thock) < 28000);
        CHECK(peakAbs(model) > 800 && peakAbs(model) < 28000);
        CHECK(rms(thock) > 200);
        const auto thock2 = synthesizeKeyClick(KeyClickStyle::SoftThock, 99);
        CHECK(thock != thock2);  // pitch/velocity variation
        const auto thunk = synthesizeCrtThunk();
        const auto hum = synthesizeDegaussHum();
        CHECK(thunk.size() > 1000 && hum.size() > 10000);
        CHECK(peakAbs(hum) < 28000 && rms(hum) > 400);
        for (BellSound b : {BellSound::Urgent, BellSound::Vt100, BellSound::AppleII, BellSound::SynthPing}) {
            const auto bell = synthesizeBell(b);
            CHECK(!bell.empty());
            CHECK(peakAbs(bell) > 600 && peakAbs(bell) < 28000);
        }
        CHECK(synthesizeBell(BellSound::Off).empty());
        std::printf("audio synth: thock %zu model-m %zu hum %zu peak-hum %d\n", thock.size(), model.size(), hum.size(),
                    peakAbs(hum));
    }

    {
        RetroAudio& a = RetroAudio::instance();
        a.setSilentForTest(true);
        RetroAudioConfig c;
        c.enabled = true;
        c.volume = 50;
        c.keyClick = KeyClickStyle::SoftThock;
        c.bell = BellSound::Vt100;
        a.configure(c);
        a.playKeyClick();
        a.playBell();
        a.playCrtThunk();
        a.playDegaussHum();
        CHECK(!a.backendAvailable());
        CHECK(a.queuedForTest() == 0);  // silent fallback never queues
        a.setSilentForTest(false);
        std::printf("audio fallback: silent, no crash, backend %d\n", a.backendAvailable() ? 1 : 0);
    }

    {
        RetroAudio& a = RetroAudio::instance();
        a.setSilentForTest(false);
        RetroAudioConfig c;
        c.enabled = true;
        c.volume = 40;
        a.configure(c);
        const int attempts1 = a.backendAttemptsForTest();
        CHECK(attempts1 >= 1);
        const bool loaded = a.backendLoadedForTest();
        c.enabled = false;
        a.configure(c);
        CHECK(!a.backendAvailable());
        CHECK(!a.backendLoadedForTest());
        CHECK(a.queuedForTest() == 0);
        c.enabled = true;
        a.configure(c);
        CHECK(a.backendAttemptsForTest() > attempts1);  // disable must not latch retry off
        if (loaded) CHECK(a.backendAvailable());
        c.enabled = false;
        a.configure(c);
        CHECK(!a.backendAvailable());
        CHECK(!a.backendLoadedForTest());
        std::printf("audio lifecycle: disable/re-enable attempts %d -> %d\n", attempts1, a.backendAttemptsForTest());
    }

    {
        RetroAudio& a = RetroAudio::instance();
        a.setSilentForTest(false);
        a.setForceOpenFailForTest(true);
        a.setRetryBackoffMsForTest(250);
        RetroAudioConfig c;
        c.enabled = true;
        c.volume = 40;
        c.keyClick = KeyClickStyle::SoftThock;
        c.bell = BellSound::Vt100;
        a.configure(c);
        const int attempts1 = a.backendAttemptsForTest();
        CHECK(attempts1 >= 1);
        CHECK(!a.backendAvailable());
        CHECK(!a.backendLoadedForTest());  // failed open still dlcloses
        a.playBell();
        a.playKeyClick();
        a.playCrtThunk();
        CHECK(a.backendAttemptsForTest() == attempts1);  // backoff: repeated events do not reopen
        c.enabled = false;
        a.configure(c);
        c.enabled = true;
        a.configure(c);
        CHECK(a.backendAttemptsForTest() > attempts1);  // disable/re-enable retries immediately
        const int attempts2 = a.backendAttemptsForTest();
        a.playBell();
        CHECK(a.backendAttemptsForTest() == attempts2);
        g_usleep(300 * 1000);
        a.playBell();
        CHECK(a.backendAttemptsForTest() > attempts2);  // after the backoff window, retry once
        a.setForceOpenFailForTest(false);
        a.setRetryBackoffMsForTest(0);
        c.enabled = false;
        a.configure(c);
        std::printf("audio backoff: attempts %d -> %d -> %d\n", attempts1, attempts2, a.backendAttemptsForTest());
    }

    {
        FunEffects fx;
        CHECK(!fx.animating());
        fx.startDegauss(0);
        CHECK(fx.degaussActive() && fx.animating());
        CHECK(fx.tick(450));
        CHECK(fx.degaussProgress() > 0.4 && fx.degaussProgress() < 0.6);
        CHECK(!fx.tick(901));
        CHECK(!fx.degaussActive() && !fx.animating());

        fx.setChannelStatic(true);
        fx.startChannelStatic(0);
        CHECK(fx.staticActive());
        CHECK(fx.tick(90));
        CHECK(!fx.tick(181));
        CHECK(!fx.staticActive());

        fx.setChannelStatic(false);
        fx.startChannelStatic(0);
        CHECK(!fx.staticActive());

        fx.setCursorTrail(true);
        fx.noteCursor(0, 0, 0);
        fx.noteCursor(0, 3, 10);
        CHECK(fx.trails().size() == 1);
        CHECK(fx.animating());
        CHECK(!fx.tick(10 + kTrailDecayMs + 1));
        CHECK(fx.trails().empty());
        fx.setCursorTrail(false);
        fx.noteCursor(1, 1, 500);
        fx.noteCursor(1, 4, 510);
        CHECK(fx.trails().empty());

        fx.setScreensaverMinutes(5);
        fx.noteActivity(0);
        CHECK(!fx.idleDue(4 * 60 * 1000));
        CHECK(fx.idleDue(5 * 60 * 1000));
        CHECK(fx.tick(5 * 60 * 1000));
        CHECK(fx.screensaverActive());
        fx.noteActivity(5 * 60 * 1000 + 10);
        CHECK(!fx.screensaverActive());
        fx.setScreensaverMinutes(0);
        CHECK(!fx.animating());
        std::printf("fun lifecycle: degauss/static/trail/screensaver idle-stop OK\n");
    }

    {
        FunEffects fx;
        fx.setReducedMotion(true);
        fx.startDegauss(0);
        fx.startChannelStatic(0);
        CHECK(!fx.degaussActive() && !fx.staticActive());
    }

    {
        CHECK(findProfile("vt100-white") && findProfile("trs-80") && findProfile("teletype"));
        CHECK(builtinProfiles().size() == 22);
        const SettingsValues s = parseSettingsIni("[terminal]\n"
                                                  "retro-audio = true\n"
                                                  "retro-volume = 35\n"
                                                  "key-click = thock\n"
                                                  "bell-sound = vt100\n"
                                                  "crt-sounds = true\n"
                                                  "channel-static = false\n"
                                                  "cursor-trail = true\n"
                                                  "screensaver-min = 10\n");
        CHECK(s.hasRetroAudio && s.retroAudio);
        CHECK(s.hasRetroVolume && s.retroVolume == 35);
        CHECK(s.hasKeyClick && s.keyClick == "thock");
        CHECK(s.hasBellSound && s.bellSound == "vt100");
        CHECK(s.hasChannelStatic && !s.channelStatic);
        CHECK(s.hasCursorTrail && s.cursorTrail);
        CHECK(s.hasScreensaver && s.screensaverMin == 10);
        CHECK(s.warnings.empty());
        std::printf("settings + presets OK\n");
    }

    if (failures) std::fprintf(stderr, "wave3_test: %d failure(s)\n", failures);
    else std::printf("wave3_test: OK\n");
    return failures ? 1 : 0;
}
