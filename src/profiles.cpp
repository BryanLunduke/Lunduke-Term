// SPDX-License-Identifier: GPL-3.0-or-later
#include "profiles.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace lterm {

float greyOf(Color8 c) { return rgb2grey(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f); }

Color8 liftToGrey(Color8 c, float minGrey) {
    if (minGrey <= 0.0f) return c;
    if (std::max({c.r, c.g, c.b}) < 16) return c;  // intentional black
    const float g = greyOf(c);
    if (g >= minGrey) return c;
    const float white = rgb2grey(1.0f, 1.0f, 1.0f);  // 0.97: the weights do not sum to 1
    const float t = std::min(1.0f, (minGrey - g) / (white - g));
    auto mixc = [t](uint8_t v) {
        return static_cast<uint8_t>(std::lround(v + (255.0f - v) * t));
    };
    return Color8{mixc(c.r), mixc(c.g), mixc(c.b)};
}

namespace {

// Tango (GNOME Terminal's default): readable on black, well known.
constexpr std::array<Color8, 16> kTango{{
    {0x2e, 0x34, 0x36}, {0xcc, 0x00, 0x00}, {0x4e, 0x9a, 0x06}, {0xc4, 0xa0, 0x00},
    {0x34, 0x65, 0xa4}, {0x75, 0x50, 0x7b}, {0x06, 0x98, 0x9a}, {0xd3, 0xd7, 0xcf},
    {0x55, 0x57, 0x53}, {0xef, 0x29, 0x29}, {0x8a, 0xe2, 0x34}, {0xfc, 0xe9, 0x4f},
    {0x72, 0x9f, 0xcf}, {0xad, 0x7f, 0xa8}, {0x34, 0xe2, 0xe2}, {0xee, 0xee, 0xec},
}};

// IBM CGA/VGA text-mode colours (for the full-colour "IBM Dos" look).
constexpr std::array<Color8, 16> kCga{{
    {0x00, 0x00, 0x00}, {0xaa, 0x00, 0x00}, {0x00, 0xaa, 0x00}, {0xaa, 0x55, 0x00},
    {0x00, 0x00, 0xaa}, {0xaa, 0x00, 0xaa}, {0x00, 0xaa, 0xaa}, {0xaa, 0xaa, 0xaa},
    {0x55, 0x55, 0x55}, {0xff, 0x55, 0x55}, {0x55, 0xff, 0x55}, {0xff, 0xff, 0x55},
    {0x55, 0x55, 0xff}, {0xff, 0x55, 0xff}, {0x55, 0xff, 0xff}, {0xff, 0xff, 0xff},
}};

// The 8-bit home computer's 16 colours (the widely used "Pepto" measurements) in ANSI order:
// black, red, green, orange for yellow, blue, purple, cyan, light grey; dark grey, light red,
// light green, yellow, light blue, a light purple, a light cyan, white.
constexpr std::array<Color8, 16> kC64{{
    {0x00, 0x00, 0x00}, {0x88, 0x39, 0x32}, {0x55, 0xa0, 0x49}, {0x8b, 0x54, 0x29},
    {0x40, 0x31, 0x8d}, {0x8b, 0x3f, 0x96}, {0x67, 0xb6, 0xbd}, {0xb8, 0xb8, 0xb8},
    {0x50, 0x50, 0x50}, {0xb8, 0x69, 0x62}, {0x94, 0xe0, 0x89}, {0xbf, 0xce, 0x72},
    {0x78, 0x69, 0xc4}, {0xa8, 0x6f, 0xb3}, {0x9f, 0xdc, 0xe0}, {0xff, 0xff, 0xff},
}};

// Palettes of the M2 CRT-style profiles (each profile has its own; values are ours).
// "Vintage": warm, slightly washed-out phosphor-era colours (only brightness survives the tint).
constexpr std::array<Color8, 16> kVintage{{
    {0x00, 0x00, 0x00}, {0xb0, 0x3a, 0x2e}, {0x5f, 0x9e, 0x3c}, {0xc8, 0x9b, 0x3c},
    {0x3d, 0x6a, 0x9e}, {0x8e, 0x5a, 0x8e}, {0x4a, 0x9a, 0x8f}, {0xc9, 0xc2, 0xb0},
    {0x6e, 0x68, 0x5e}, {0xe0, 0x6c, 0x5a}, {0x9c, 0xd0, 0x6e}, {0xf0, 0xd0, 0x78},
    {0x7a, 0xa6, 0xd8}, {0xc4, 0x90, 0xc4}, {0x86, 0xd0, 0xc4}, {0xf4, 0xef, 0xe0},
}};
// "Futuristic": cool, saturated colours around the Tango sky blue #729fcf (chroma 1 keeps hues).
constexpr std::array<Color8, 16> kFuturistic{{
    {0x00, 0x00, 0x00}, {0xe0, 0x44, 0x6a}, {0x3c, 0xd6, 0x9c}, {0xe8, 0xc8, 0x5a},
    {0x4a, 0x7c, 0xd8}, {0xa8, 0x6c, 0xe0}, {0x2e, 0xc4, 0xd8}, {0xb8, 0xcc, 0xe4},
    {0x5a, 0x6a, 0x80}, {0xff, 0x6e, 0x90}, {0x6c, 0xf2, 0xbe}, {0xff, 0xe4, 0x88},
    {0x7c, 0xa8, 0xff}, {0xcc, 0x98, 0xff}, {0x6c, 0xe8, 0xf8}, {0xf0, 0xf6, 0xff},
}};
// "Paper white" (P4 white phosphor): neutral greys with a faint cool cast.
constexpr std::array<Color8, 16> kPaperWhite{{
    {0x00, 0x00, 0x00}, {0xb4, 0x4c, 0x4c}, {0x5c, 0xa0, 0x5c}, {0xb4, 0xa0, 0x50},
    {0x50, 0x70, 0xb0}, {0x96, 0x64, 0xa0}, {0x50, 0xa0, 0xa8}, {0xd0, 0xd4, 0xdc},
    {0x70, 0x74, 0x7c}, {0xe4, 0x78, 0x78}, {0x8c, 0xd4, 0x8c}, {0xe8, 0xd8, 0x88},
    {0x88, 0xa8, 0xe8}, {0xc8, 0x98, 0xd4}, {0x88, 0xd8, 0xe0}, {0xf8, 0xfa, 0xff},
}};
// DEC VT100 P4: cooler, slightly greener white than paper-white.
constexpr std::array<Color8, 16> kVt100White{{
    {0x00, 0x00, 0x00}, {0xb0, 0x50, 0x48}, {0x58, 0xa4, 0x62}, {0xb0, 0xa4, 0x54},
    {0x4c, 0x74, 0xb4}, {0x94, 0x68, 0xa4}, {0x4c, 0xa4, 0xac}, {0xd4, 0xdc, 0xd8},
    {0x6c, 0x78, 0x74}, {0xe0, 0x7c, 0x74}, {0x88, 0xd8, 0x90}, {0xe4, 0xdc, 0x8c},
    {0x84, 0xac, 0xec}, {0xc4, 0x9c, 0xd8}, {0x84, 0xdc, 0xe4}, {0xf4, 0xfc, 0xf8},
}};
// TRS-80 silver-white: cooler, slightly dimmer than P4.
constexpr std::array<Color8, 16> kTrs80{{
    {0x00, 0x00, 0x00}, {0xa8, 0x54, 0x50}, {0x54, 0x9c, 0x68}, {0xa8, 0x9c, 0x58},
    {0x50, 0x6c, 0xa8}, {0x90, 0x64, 0x9c}, {0x50, 0x9c, 0xa4}, {0xc8, 0xcc, 0xd0},
    {0x68, 0x6c, 0x70}, {0xd8, 0x80, 0x7c}, {0x84, 0xcc, 0x94}, {0xdc, 0xd0, 0x90},
    {0x80, 0xa0, 0xdc}, {0xbc, 0x94, 0xcc}, {0x80, 0xcc, 0xd4}, {0xec, 0xf0, 0xf4},
}};
// Teletype: dark ink on cream; ANSI colours stay readable as ink, not phosphor.
constexpr std::array<Color8, 16> kTeletype{{
    {0x2a, 0x24, 0x18}, {0x8a, 0x2a, 0x22}, {0x2e, 0x5a, 0x28}, {0x7a, 0x5a, 0x18},
    {0x24, 0x3e, 0x72}, {0x5a, 0x32, 0x62}, {0x1e, 0x56, 0x58}, {0x3a, 0x34, 0x28},
    {0x5a, 0x52, 0x44}, {0xb0, 0x3c, 0x30}, {0x3e, 0x78, 0x34}, {0x9a, 0x74, 0x22},
    {0x32, 0x54, 0x92}, {0x74, 0x44, 0x7c}, {0x2a, 0x70, 0x72}, {0x1c, 0x18, 0x10},
}};

// Monochrome phosphor palette: brightness is all that survives the tint, so give every colour
// a readable grey level and keep bright colours brighter than normal ones. Colour 0 (black)
// stays black, colour 8 ("bright black", used for dim text) is lifted less.
std::array<Color8, 16> phosphorPalette(const std::array<Color8, 16>& base) {
    std::array<Color8, 16> p = base;
    p[0] = Color8{0, 0, 0};
    for (int i = 1; i < 16; ++i) {
        const float minGrey = i == 8 ? 0.38f : (i < 8 ? 0.50f : 0.68f);
        p[i] = liftToGrey(base[i], minGrey);
    }
    return p;
}

// Colour (chroma) palette: hues survive, so only lift the darkest ones (CGA blue #0000aa is
// almost invisible on black, especially through bloom and the tube's ambient light).
std::array<Color8, 16> legibleColourPalette(const std::array<Color8, 16>& base) {
    std::array<Color8, 16> p = base;
    for (int i = 1; i < 16; ++i) p[i] = liftToGrey(base[i], i < 8 || i == 8 ? 0.30f : 0.45f);
    return p;
}

Rgb hex(uint32_t v) {
    return Rgb{((v >> 16) & 0xff) / 255.0f, ((v >> 8) & 0xff) / 255.0f, (v & 0xff) / 255.0f};
}

// fonts-terminus (TTF, scalable) first, then fonts-terminus-otb (bitmap strikes), then
// fonts-dejavu-core, then whatever fontconfig calls monospace.
const std::vector<FontChoice> kTerminus = {
    {"Terminus (TTF)", 0}, {"Terminus", 0}, {"DejaVu Sans Mono", 0}, {"Monospace", 0}};

void setFonts(Profile& p, std::vector<FontChoice> head, const std::vector<FontChoice>& tail) {
    head.insert(head.end(), tail.begin(), tail.end());
    p.fonts = head;
    p.fontFamily.clear();
    for (const auto& f : p.fonts) p.fontFamily += (p.fontFamily.empty() ? "" : ", ") + f.family;
}

std::vector<Profile> makeProfiles() {
    std::vector<Profile> v;
    {
        Profile p;
        p.id = "plain";
        p.label = "Plain (no effects)";
        p.effects = false;
        p.palette = kTango;
        p.fg = Color8{0xd3, 0xd7, 0xcf};
        p.cursor = p.fg;
        setFonts(p, {{"DejaVu Sans Mono", 0}}, {{"Monospace", 0}});
        p.fontPx = 16;
        p.crtAspect = false;  // a normal terminal window, not a 4:3 tube
        p.marginFrac = 0.0f;
        p.marginMinPx = 4;
        // Effects stay off unless asked for; toggling them on (Ctrl+Shift+E / --effects) uses the
        // amber tube values on plain's own colours.
        p.fx = EffectParams{};
        p.fx.rasterization = 0;
        p.hasEffectsPalette = true;
        p.effectsPalette = phosphorPalette(kTango);
        p.effectsMinFgGrey = 0.45f;
        v.push_back(p);
    }
    // cool-retro-term 1.2.0 "Default Amber".
    Profile amber;
    amber.id = "amber";
    amber.label = "Amber";
    amber.effects = true;
    amber.fx = EffectParams{};
    amber.fx.rasterization = 0;
    amber.palette = phosphorPalette(kTango);
    amber.fg = Color8{0xee, 0xee, 0xec};
    amber.cursor = amber.fg;
    amber.minFgGrey = 0.45f;
    setFonts(amber, {}, kTerminus);
    // 16 px is the desktop size: xfce4-terminal's default "Monospace 12" is 12 pt, which at 96 dpi
    // is 16 px, and DejaVu Sans Mono at 16 px absolute (what GridPainter asks Pango for) is the
    // same 10x19 cell. LCOS 1.0 has no Terminus, so this is the font the default profile actually
    // paints. A new window is a 4:3 CRT around an 80x24 grid of these cells: the raster is
    // stretched to fill the glass, the way a real tube shows 80x24.
    amber.fontPx = 16;
    amber.marginFrac = 0.04f;
    amber.marginMinPx = 12;
    // The bezel is an option on the monochrome tubes: dark warm plastic, a satin finish.
    amber.bezelOption = true;
    amber.fx.frameSize = 28.0f;
    amber.fx.frameColor = hex(0x2a2622);
    amber.fx.frameShininess = 0.5f;
    v.push_back(amber);
    v[0].fx = amber.fx;  // plain + effects toggled on = amber effects with the plain palette
    {
        Profile p = amber;  // "Monochrome Green": same values, green phosphor, no chroma
        p.id = "green";
        p.fx.frameColor = hex(0x22262a);  // cooler grey next to the green phosphor
        p.label = "Green";
        p.fx.fontColor = hex(0x0ccc68);
        p.fx.chromaColor = 0.0f;
        v.push_back(p);
    }
    {
        Profile p = amber;  // "Green Scanlines"-style: green with scanlines on
        p.id = "green-scanlines";
        p.fx.frameColor = hex(0x22262a);
        p.label = "Green scanlines";
        p.fx.fontColor = hex(0x0ccc68);
        p.fx.chromaColor = 0.0f;
        p.fx.rasterization = 1;
        v.push_back(p);
    }
    {
        Profile p = amber;  // "IBM Dos": full color (chroma 1), lighter effects
        p.id = "ibm-dos";
        p.label = "IBM DOS (color)";
        p.fx.fontColor = hex(0xffffff);
        p.fx.chromaColor = 1.0f;
        p.fx.ambientLight = 0.151f;
        // CRT 1.2.0 "IBM Dos" bloom is 0.2969 with radius 20, and its RGB shift is 0.3524.
        // On a laptop that reads as a blur over the text. The tube stays (curvature, chroma,
        // a little noise and burn-in, scanlines off) but the halo, the sweep and the
        // misconvergence are pulled down so the glyphs stay readable.
        p.fx.bloom = 0.08f;
        p.fx.bloomRadiusHalfRes = 6;
        p.fx.burnIn = 0.0469f;
        p.fx.flickering = 0.05f;
        p.fx.glowingLine = 0.04f;
        p.fx.horizontalSync = 0.0f;
        p.fx.jitter = 0.06f;
        p.fx.screenCurvature = 0.4f;
        p.fx.staticNoise = 0.025f;
        p.fx.rgbShift = 0.12f;
        p.bezelOption = false;
        p.palette = legibleColourPalette(kCga);
        p.fg = Color8{0xaa, 0xaa, 0xaa};
        p.cursor = p.fg;
        p.minFgGrey = 0.30f;
        // fonts-pc names it "Px IBM VGA8"; the int10h originals ("Px437"/"PxPlus") work if the
        // user installed them. 16 px is 1x the 8x16 VGA glyphs (the sharp size). 32 px made
        // the 80x24 grid larger than a laptop screen, so the rest of the text was off it.
        setFonts(p, {{"Px IBM VGA8", 16}, {"Px437 IBM VGA8", 16}, {"PxPlus IBM VGA8", 16}}, kTerminus);
        v.push_back(p);
    }
    {
        Profile p = amber;  // "IBM 3278": green, no animated effects at all (only burn-in)
        p.id = "ibm-3278";
        p.bezelOption = false;
        p.label = "IBM 3278 (static)";
        p.fx.fontColor = hex(0x0ccc68);
        p.fx.chromaColor = 0.0f;
        p.fx.ambientLight = 0.1f;
        p.fx.bloom = 0.2969f;
        p.fx.burnIn = 0.6f;
        p.fx.flickering = 0.0f;
        p.fx.glowingLine = 0.0f;
        p.fx.horizontalSync = 0.0f;
        p.fx.jitter = 0.0f;
        p.fx.screenCurvature = 0.2f;
        p.fx.staticNoise = 0.0f;
        setFonts(p, {{"IBM 3270", 0}, {"3270", 0}}, kTerminus);  // fonts-3270
        v.push_back(p);
    }
    {
        // cool-retro-term 1.2.0 "Vintage" tube values. CRT uses the PetMe (Commodore PET) font
        // there, which is not free (see docs/FONTS.md); Terminus instead. Not supported: contrast
        // 0.7473 (no contrast control) and margin 0.5.
        Profile p = amber;
        p.id = "vintage";
        p.label = "Vintage";
        p.fx.ambientLight = 0.5f;
        p.fx.bloom = 0.4983f;
        p.fx.brightness = 0.5014f;
        p.fx.burnIn = 0.4983f;
        p.fx.chromaColor = 0.0f;
        p.fx.flickering = 0.9f;
        p.fx.fontColor = hex(0x00ff3e);
        p.fx.glowingLine = 0.3f;
        p.fx.horizontalSync = 0.42f;
        p.fx.jitter = 0.4f;
        p.fx.rasterization = 1;
        p.fx.rgbShift = 0.2969f;
        p.fx.screenCurvature = 0.5f;
        p.fx.staticNoise = 0.2969f;
        p.fx.frameColor = hex(0x3b3328);  // old beige-brown plastic
        p.palette = phosphorPalette(kVintage);
        p.fg = Color8{0xf4, 0xef, 0xe0};
        p.cursor = p.fg;
        setFonts(p, {}, kTerminus);
        v.push_back(p);
    }
    {
        // cool-retro-term 1.2.0 "Futuristic": colour, flat glass, no scanlines. Not supported:
        // saturationColor 0.4983, contrast 0.85, windowOpacity 0.7 (no translucent windows).
        Profile p = amber;
        p.id = "futuristic";
        p.label = "Futuristic (color)";
        p.bezelOption = false;  // flat glass, frameMargin 0
        p.fx.ambientLight = 0.0f;
        p.fx.bloom = 0.5017f;
        p.fx.brightness = 0.5014f;
        p.fx.burnIn = 0.0955f;
        p.fx.chromaColor = 1.0f;
        p.fx.flickering = 0.2f;
        p.fx.fontColor = hex(0x729fcf);
        p.fx.glowingLine = 0.1476f;
        p.fx.horizontalSync = 0.0f;
        p.fx.jitter = 0.099f;
        p.fx.rasterization = 0;
        p.fx.rgbShift = 0.0f;
        p.fx.screenCurvature = 0.0f;
        p.fx.staticNoise = 0.0955f;
        p.palette = legibleColourPalette(kFuturistic);
        p.fg = Color8{0xb8, 0xcc, 0xe4};
        p.cursor = Color8{0x6c, 0xe8, 0xf8};
        p.minFgGrey = 0.30f;
        p.marginFrac = 0.01f;  // CRT margin 0.1
        setFonts(p, {}, kTerminus);
        v.push_back(p);
    }
    {
        // A white (P4) monochrome tube, a variation of CRT's monochrome profiles: amber's tube
        // with a cool white phosphor, fine scanlines, less burn-in and noise.
        Profile p = amber;
        p.id = "paper-white";
        p.label = "Paper white";
        p.fx.fontColor = hex(0xdce6ff);
        p.fx.chromaColor = 0.0f;
        p.fx.bloom = 0.35f;
        p.fx.burnIn = 0.15f;
        p.fx.flickering = 0.05f;
        p.fx.horizontalSync = 0.0f;
        p.fx.jitter = 0.1f;
        p.fx.staticNoise = 0.06f;
        p.fx.screenCurvature = 0.2f;
        p.fx.rasterization = 1;
        p.fx.rasterizationIntensity = 0.5f;
        p.fx.frameColor = hex(0xc8c4bc);  // light grey terminal case
        p.fx.frameShininess = 0.3f;
        p.palette = phosphorPalette(kPaperWhite);
        p.fg = Color8{0xf8, 0xfa, 0xff};
        p.cursor = p.fg;
        setFonts(p, {}, kTerminus);
        v.push_back(p);
    }
    // M5 item 2: retro pixel-font profiles, only fonts whose Debian copyright file is licence-clean
    // (docs/FONTS.md has the evidence). Neutral names: no Atari/Amiga/Commodore marks in the ids
    // or labels; the families are the Debian packages' own names. Mono tubes with amber's phosphor
    // palette. Each falls back to the Terminus chain at its own size when the font is missing.
    {
        Profile p = amber;  // fonts-atarismall: 8-bit home computer text mode
        p.id = "pixel-8bit";
        p.label = "Pixel 8-bit (blue)";
        p.fx.fontColor = hex(0x8cc0ff);
        p.fx.chromaColor = 0.0f;
        p.fx.rasterization = 1;
        p.fx.frameColor = hex(0x3a3530);
        // The family name really is "Atari800" *with* the quotes (an upstream wart); also try it
        // without them in case a later package fixes that. 16 px = 2x the 8 px design size
        // (32 px = 4x opened a window about 1390 px wide).
        setFonts(p, {{"\"Atari800\"", 16}, {"Atari800", 16}}, kTerminus);
        v.push_back(p);
    }
    {
        Profile p = amber;  // fonts-atarist: 16-bit high-resolution monochrome monitor
        p.id = "pixel-hires-mono";
        p.label = "Pixel hi-res mono";
        p.fx.fontColor = hex(0xe6ecf4);
        p.fx.chromaColor = 0.0f;
        p.fx.rasterization = 0;  // a 640x400 70 Hz monitor: no visible scanlines
        p.fx.screenCurvature = 0.15f;
        p.fx.flickering = 0.03f;
        p.fx.horizontalSync = 0.0f;
        p.fx.frameColor = hex(0xb8b4ac);
        setFonts(p, {{"Atari", 16}}, kTerminus);  // 8x16 glyphs at 1x (32 px = 2x opened a ~1390 px window)
        v.push_back(p);
    }
    {
        Profile p = amber;  // fonts-amiga: 16-bit home computer desktop text
        p.id = "pixel-16bit";
        p.label = "Pixel 16-bit";
        p.fx.fontColor = hex(0xb4d8ff);
        p.fx.chromaColor = 0.0f;
        p.fx.rasterization = 1;
        p.fx.screenCurvature = 0.25f;
        p.fx.frameColor = hex(0xd0c8b8);
        setFonts(p, {{"Amiga", 16}}, kTerminus);  // design grid 8 px wide, 16 px = 1x the 16 px em (32 px opened a ~1390 px window)
        v.push_back(p);
    }
    {
        // fonts-sixtyfour (OFL-1.1, an original redrawing by the Homecomputer Fonts Project, not
        // the Style64/Kreative fonts): 8-bit home computer 40-column text mode. Added on the
        // editor's decision (M5 PR #6); the Debian family name is the only place the mark appears.
        Profile p = amber;
        p.id = "pixel-40col";
        p.label = "Pixel 40-column";
        p.fx.fontColor = hex(0xa0a0ff);  // light blue text
        p.fx.chromaColor = 0.0f;
        p.fx.rasterization = 1;
        p.fx.screenCurvature = 0.25f;
        p.fx.frameColor = hex(0xc8bca0);  // beige case
        setFonts(p, {{"C-64", 16}}, kTerminus);  // 8x8 design grid on a 1 em advance: 16 px = 2x (32 px = 4x opened a ~1390 px window)
        p.termCols = 40;
        p.termRows = 25;  // a 40-column home-computer text mode
        v.push_back(p);
    }
    // I4: monitor presets that mimic real hardware: the phosphor, persistence (burn-in), scan
    // line visibility, convergence, grid and case colour of each. Every one has its bezel on.
    {
        // IBM 5151 (1981, the IBM PC's MDA monitor): P39 green phosphor with a very long
        // persistence, 720x350 so no visible scan lines, a sharp 9x14 font, 80x25.
        Profile p = amber;
        p.id = "ibm-5151";
        p.label = "IBM 5151 (green MDA)";
        p.fx.fontColor = hex(0x4cff6a);
        p.fx.chromaColor = 0.0f;
        p.fx.ambientLight = 0.12f;
        p.fx.bloom = 0.42f;
        p.fx.burnIn = 0.68f;
        p.fx.flickering = 0.04f;
        p.fx.glowingLine = 0.05f;
        p.fx.horizontalSync = 0.0f;
        p.fx.jitter = 0.03f;
        p.fx.rasterization = 0;
        p.fx.rgbShift = 0.0f;
        p.fx.screenCurvature = 0.25f;
        p.fx.staticNoise = 0.03f;
        p.fx.frame = true;
        p.fx.frameColor = hex(0xc9c2b0);  // IBM pearl-white case
        p.fx.frameShininess = 0.3f;
        p.termRows = 25;
        setFonts(p, {{"Px IBM MDA", 0}}, kTerminus);
        v.push_back(p);
    }
    {
        // IBM 5153 (1983, the CGA colour monitor): the 16 CGA colours as the card sent them,
        // 200-line text with visible scan lines, short-persistence P22 phosphors, 80x25.
        Profile p = amber;
        p.id = "ibm-5153";
        p.label = "IBM 5153 (CGA color)";
        p.fx.fontColor = hex(0xffffff);
        p.fx.chromaColor = 1.0f;
        p.fx.ambientLight = 0.12f;
        p.fx.bloom = 0.22f;
        p.fx.bloomRadiusHalfRes = 8;
        p.fx.burnIn = 0.04f;
        p.fx.flickering = 0.03f;
        p.fx.glowingLine = 0.03f;
        p.fx.horizontalSync = 0.0f;
        p.fx.jitter = 0.03f;
        p.fx.rasterization = 1;
        p.fx.scanlinePeriod = 4.0f;
        p.fx.rasterizationIntensity = 0.6f;
        p.fx.rgbShift = 0.1f;
        p.fx.screenCurvature = 0.3f;
        p.fx.staticNoise = 0.03f;
        p.fx.frame = true;
        p.fx.frameColor = hex(0xc9c2b0);
        p.fx.frameShininess = 0.3f;
        // The CGA colours, with the darkest (blue #0000aa) lifted just enough to read through
        // the glow; the same palette as ibm-dos.
        p.palette = legibleColourPalette(kCga);
        p.fg = Color8{0xaa, 0xaa, 0xaa};
        p.cursor = p.fg;
        p.minFgGrey = 0.0f;
        p.termRows = 25;
        setFonts(p, {{"Px IBM CGA-2y", 16}, {"Px IBM CGA", 16}}, kTerminus);
        v.push_back(p);
    }
    {
        // DEC VT220 (1983) with the amber tube: 240 visible scan lines, a soft glow, a medium
        // persistence, a light grey case, 80x24.
        Profile p = amber;
        p.id = "dec-vt220";
        p.label = "DEC VT220 (amber)";
        p.fx.fontColor = hex(0xffb000);
        p.fx.chromaColor = 0.0f;
        p.fx.ambientLight = 0.15f;
        p.fx.bloom = 0.5f;
        p.fx.burnIn = 0.22f;
        p.fx.flickering = 0.05f;
        p.fx.glowingLine = 0.08f;
        p.fx.horizontalSync = 0.03f;
        p.fx.jitter = 0.04f;
        p.fx.rasterization = 1;
        p.fx.rasterizationIntensity = 0.7f;
        p.fx.rgbShift = 0.0f;
        p.fx.screenCurvature = 0.25f;
        p.fx.staticNoise = 0.04f;
        p.fx.frame = true;
        p.fx.frameColor = hex(0xbdb8aa);
        p.fx.frameShininess = 0.35f;
        setFonts(p, {}, kTerminus);
        v.push_back(p);
    }
    {
        // Commodore 1702 (1982, the 8-bit home computer's colour monitor): light blue text on
        // blue, composite colour fringes, visible scan lines, 40x25.
        Profile p = amber;
        p.id = "commodore-1702";
        p.label = "Commodore 1702 (color, 40-col)";
        p.fx.fontColor = hex(0xffffff);
        p.fx.chromaColor = 1.0f;
        // A sharp TV-class tube: a little glow and colour fringing, no smear, so light blue on
        // blue stays readable.
        p.fx.ambientLight = 0.04f;
        p.fx.bloom = 0.12f;
        p.fx.bloomRadiusHalfRes = 6;
        p.fx.burnIn = 0.0f;
        p.fx.flickering = 0.03f;
        p.fx.glowingLine = 0.03f;
        p.fx.horizontalSync = 0.01f;
        p.fx.jitter = 0.0f;
        p.fx.rasterization = 1;
        p.fx.scanlinePeriod = 4.0f;
        p.fx.rasterizationIntensity = 0.5f;
        p.fx.rgbShift = 0.1f;
        p.fx.screenCurvature = 0.3f;
        p.fx.staticNoise = 0.03f;
        p.fx.frame = true;
        p.fx.frameColor = hex(0xa89b86);
        p.fx.frameShininess = 0.3f;
        p.palette = legibleColourPalette(kC64);
        p.fg = Color8{0x78, 0x69, 0xc4};
        p.bg = Color8{0x40, 0x31, 0x8d};
        p.cursor = p.fg;
        p.minFgGrey = 0.0f;
        p.termCols = 40;
        p.termRows = 25;
        setFonts(p, {{"C-64", 16}}, kTerminus);  // 16 px = 2x, like pixel-40col and apple-ii
        v.push_back(p);
    }
    {
        // Apple ][ on a green monitor (P31): chunky 40x24 text, very visible scan lines, a
        // short glow and a beige case.
        Profile p = amber;
        p.id = "apple-ii";
        p.label = "Apple ][ (green, 40-col)";
        p.fx.fontColor = hex(0x33ff33);
        p.fx.chromaColor = 0.0f;
        p.fx.ambientLight = 0.15f;
        p.fx.bloom = 0.5f;
        p.fx.burnIn = 0.3f;
        p.fx.flickering = 0.06f;
        p.fx.glowingLine = 0.1f;
        p.fx.horizontalSync = 0.03f;
        p.fx.jitter = 0.04f;
        p.fx.rasterization = 1;
        p.fx.scanlinePeriod = 4.0f;
        p.fx.rgbShift = 0.0f;
        p.fx.screenCurvature = 0.3f;
        p.fx.staticNoise = 0.05f;
        p.fx.frame = true;
        p.fx.frameColor = hex(0xd8cfb8);
        p.fx.frameShininess = 0.3f;
        p.termCols = 40;
        p.termRows = 24;
        setFonts(p, {{"Px IBM CGA", 16}}, kTerminus);
        v.push_back(p);
    }
    {
        // Classic DEC VT100: crisp P4 white phosphor, modest curvature, readable scanlines.
        Profile p = amber;
        p.id = "vt100-white";
        p.label = "DEC VT100 (white)";
        p.fx.fontColor = hex(0xe8f0ea);
        p.fx.chromaColor = 0.0f;
        p.fx.ambientLight = 0.10f;
        p.fx.bloom = 0.28f;
        p.fx.burnIn = 0.18f;
        p.fx.flickering = 0.03f;
        p.fx.glowingLine = 0.04f;
        p.fx.horizontalSync = 0.0f;
        p.fx.jitter = 0.04f;
        p.fx.rasterization = 1;
        p.fx.rasterizationIntensity = 0.45f;
        p.fx.rgbShift = 0.0f;
        p.fx.screenCurvature = 0.18f;
        p.fx.staticNoise = 0.03f;
        p.fx.frameColor = hex(0xc4c0b4);
        p.palette = phosphorPalette(kVt100White);
        p.fg = Color8{0xf4, 0xfc, 0xf8};
        p.cursor = p.fg;
        setFonts(p, {{"Px IBM VGA8", 16}}, kTerminus);
        v.push_back(p);
    }
    {
        // Radio Shack TRS-80 Model I/III: cool silver-white phosphor, short persistence.
        Profile p = amber;
        p.id = "trs-80";
        p.label = "TRS-80 silver";
        p.fx.fontColor = hex(0xd4dce4);
        p.fx.chromaColor = 0.0f;
        p.fx.ambientLight = 0.08f;
        p.fx.bloom = 0.22f;
        p.fx.burnIn = 0.10f;
        p.fx.flickering = 0.04f;
        p.fx.glowingLine = 0.03f;
        p.fx.horizontalSync = 0.02f;
        p.fx.jitter = 0.05f;
        p.fx.rasterization = 1;
        p.fx.rasterizationIntensity = 0.55f;
        p.fx.rgbShift = 0.0f;
        p.fx.screenCurvature = 0.22f;
        p.fx.staticNoise = 0.04f;
        p.fx.frameColor = hex(0xb8b4ac);
        p.palette = phosphorPalette(kTrs80);
        p.fg = Color8{0xec, 0xf0, 0xf4};
        p.cursor = p.fg;
        setFonts(p, {{"Px IBM CGA", 8}}, kTerminus);  // 8x8 design grid at 1x (16 px = 2x opened a ~1390 px window)
        v.push_back(p);
    }
    {
        // Warm tractor-feed paper: cream / green-bar, dark ink, no CRT tube.
        Profile p;
        p.id = "teletype";
        p.label = "Teletype paper";
        p.effects = false;
        p.fx = EffectParams{};
        p.fx.rasterization = 0;
        p.fx.screenCurvature = 0.0f;
        p.palette = kTeletype;
        p.fg = Color8{0x2a, 0x24, 0x18};
        p.bg = Color8{0xf3, 0xe6, 0xc4};
        p.cursor = Color8{0x2a, 0x24, 0x18};
        setFonts(p, {{"Liberation Mono", 0}, {"DejaVu Sans Mono", 0}}, {{"Monospace", 0}});
        p.fontPx = 16;
        p.crtAspect = false;
        p.marginFrac = 0.0f;
        p.marginMinPx = 8;
        v.push_back(p);
    }
    {
        Profile p = amber;  // fonts-hermit / fonts-proggy (cool-retro-term's "modern" fonts)
        p.id = "modern";
        p.label = "Modern (mint)";
        // Daily driver: Cairo, no CRT tick. Ctrl+Shift+E can still turn the amber tube on.
        p.effects = false;
        p.fg = Color8{0x7c, 0xff, 0xb4};
        p.cursor = p.fg;
        p.bg = Color8{0x0d, 0x11, 0x0f};
        p.fx.fontColor = hex(0x7cffb4);
        p.fx.chromaColor = 0.0f;
        p.fx.rasterization = 0;
        p.fx.screenCurvature = 0.1f;
        p.fx.horizontalSync = 0.0f;
        p.fx.jitter = 0.05f;
        // Hermit is an outline font (any size); ProggyTiny is a 16 px pixel font.
        setFonts(p, {{"Hermit", 20}, {"ProggyTinyTT", 32}}, kTerminus);
        p.crtAspect = false;  // a daily-driver window: tight 80x24, not a 4:3 tube
        v.push_back(p);
    }
    return v;
}

}  // namespace

bool parseHexColor(const std::string& s, Rgb& out) {
    std::string h = s;
    if (!h.empty() && h[0] == '#') h.erase(0, 1);
    if (h.size() != 6) return false;
    for (char c : h)
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    out = hex(static_cast<uint32_t>(std::stoul(h, nullptr, 16)));
    return true;
}

std::string applyTubeOverrides(Profile& p, const TubeOverrides& o) {
    std::string msg;
    if (o.frame >= 0) {
        if (p.bezelOption) p.fx.frame = o.frame > 0;
        else if (o.frame > 0) msg += "profile '" + p.id + "' has no bezel option; --frame ignored. ";
    }
    if (o.frameSize >= 0) p.fx.frameSize = std::min(200.0f, o.frameSize);
    if (!o.frameColor.empty() && !parseHexColor(o.frameColor, p.fx.frameColor))
        msg += "frame color must be #rrggbb. ";
    if (o.frameShininess >= 0) p.fx.frameShininess = std::min(1.0f, o.frameShininess);
    if (o.rgbShift >= 0) p.fx.rgbShift = std::min(1.0f, o.rgbShift);
    if (o.gridCols > 0) p.termCols = std::min(o.gridCols, 1000);
    if (o.gridRows > 0) p.termRows = std::min(o.gridRows, 500);
    return msg;
}

const std::vector<Profile>& builtinProfiles() {
    static const std::vector<Profile> v = makeProfiles();
    return v;
}

FontPick profileFont(const Profile& p) {
    FontPick f = pickFont(p.fonts);
    if (f.px <= 0) f.px = p.fontPx;
    return f;
}

FontPick resolveViewFont(const Profile& profile, const std::string& familyOverride) {
    if (familyOverride.empty()) return profileFont(profile);
    std::vector<FontChoice> v;
    for (auto& f : splitFamilies(familyOverride)) v.push_back(FontChoice{f, 0});
    v.insert(v.end(), profile.fonts.begin(), profile.fonts.end());
    FontPick pick = pickFont(v);
    if (pick.px <= 0) pick.px = profile.fontPx;
    return pick;
}

namespace {
std::vector<Profile>& customRegistry() {
    static std::vector<Profile> v;
    return v;
}
}  // namespace

const std::vector<Profile>& customProfiles() { return customRegistry(); }

void setCustomProfiles(std::vector<Profile> v) { customRegistry() = std::move(v); }

std::string nextProfileId(const std::string& id) {
    std::vector<const Profile*> all;
    for (const auto& p : builtinProfiles()) all.push_back(&p);
    for (const auto& p : customRegistry()) all.push_back(&p);
    if (all.empty()) return id;
    size_t i = 0;
    while (i < all.size() && all[i]->id != id) ++i;
    return all[i < all.size() ? (i + 1) % all.size() : 0]->id;
}

const Profile* findProfile(const std::string& id) {
    for (const auto& p : builtinProfiles())
        if (p.id == id) return &p;
    for (const auto& p : customRegistry())
        if (p.id == id) return &p;
    return nullptr;
}

}  // namespace lterm
