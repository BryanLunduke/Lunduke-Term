# Lunduke Terminal: performance, memory and usability review (master 21eff10)

Reviewed 2026-11-03 by Grok Bot. This was a read-only review: nothing was pushed, no PRs were opened, and nothing in LCOS was touched.
Clone: /workspace/lterm-review2 (release build). Raw data: out/raw/, out/rep/, out/feedbench/.

## 0. Build and tests
- `meson setup build --buildtype=release` then `ninja`: 88/88 targets built, exit 0.
- `xvfb-run meson test`: **18/18 OK**, with no failures. The slowest tests were view (103 s), review (39 s), ux (16 s) and gl-match (11 s).
- I found no new crashes. The libvterm REP crash at screen.c:190 is already known and was not re-tested.

## 1. Measured numbers (box: Xvfb + xfwm4 window manager, llvmpipe LLVM 19, 8 cores, empty config)
Method (out/measure.sh):
- Startup is the time until the window is mapped (`xdotool search --sync`).
- Private_Dirty (PD) comes from smaps_rollup, taken 8 s after start ("fresh") and 3 s after the workload ("after").
- Idle CPU is (utime+stime) over 30 s with the window focused.
- Throughput is the wall time measured inside the terminal for `seq 1 2000000` (15.9 MB), `cat` of an 8.3 MB source dump, and `yes | head -n 2000000`.
- All values are **measured** unless marked otherwise.

| run (1024x768 unless noted) | startup | PD fresh | PD after | idle CPU | seq 2M | cat 8 MB | yes 2M | CPU for workload |
|---|---|---|---|---|---|---|---|---|
| **cool-retro-term** (GLX, default profile) | 2,514 ms | 105,812 kB | 111,636 kB | 31.1 % (33.1 % after) | **1,671 ms** | **452 ms** | **1,365 ms** | 7.4 s |
| LT amber, GL (GLX) | 507 ms | 81,184 | 84,216 | 16.7 % (17.6) | 4,824 | 782 | 3,845 | 13.9 s |
| LT amber, `--renderer cpu` (GLX) | 510 | 56,616 | 60,388 | 19.0 % (18.9) | 5,722 | 973 | 4,555 | 16.0 s |
| LT amber, cpu, GDK_GL=disable | 508 | 56,616 | 60,384 | 21.7 % | 5,068 | 954 | 3,730 | 13.9 s |
| LT plain (`--no-effects`, GLX) | 510 | **9,448** | **13,260** | **0.0 %** | 4,340 | 671 | 3,607 | 8.6 s |
| LT plain, GDK_GL=disable | 512 | 9,452 | 14,716 | 0.0 % | 4,070 | 758 | 3,848 | 8.6 s |
| LT amber (no-GLX X server, so CPU effects) | 509 | 56,796 | 60,636 | 22.6 % (19.5) | 5,204 | 956 | 3,835 | 14.3 s |
| LT plain (no GLX) | 509 | 9,628 | 13,456 | 0.0 % | 4,064 | 680 | 3,581 | 8.3 s |
| LT amber GL, 1280x800 | 509 | 89,396 | 95,264 | 19.8 % (20.6) | 5,886 | 1,045 | 5,074 | 18.7 s |
| LT plain, 1280x800 | 509 | 10,380 | 14,580 | 0.0 % | 5,399 | 776 | 4,518 | 10.7 s |
| LT amber, no GLX, 1280x800 | 510 | 70,720 | 77,688 | 19.5 % | 6,315 | 1,321 | 4,585 | 18.2 s |

How CRT was run: cool-retro-term is **not** in this box's apt sources (Debian 13), so it was not installed. I ran the unpacked Debian package (1.2.0) from /workspace/lterm-tools/crt/root, using LD_LIBRARY_PATH/QT_PLUGIN_PATH/QML2_IMPORT_PATH, an empty HOME, and its default profile and size (1024x768), against the same X server.

Other measurements:
- **The GLX penalty for plain/cpu only appears when no window manager is running.** I re-ran Phil's measure.sh with `--profile plain` at 1280x800 (out/rep/). Under xvfb-run with no WM, PD was 19,548 / 23,548 kB, with libLLVM and Mesa mapped. Under the same xvfb-run with xfwm4 running, it was 10,664 / 14,848 kB with no Mesa. With GDK_GL=disable and no WM, it was 10,672 / 14,864. So last night's +8.5 MB was an artifact of the WM-less harness. On a real desktop (which has a WM), plain and `--renderer cpu` do not load Mesa. GDK_GL=disable is still a safe belt-and-braces guard.
- Effects GPU textures (`stats-mem texture-bytes`, amber GL at 1280x800) total **28,721,152 B across 9 textures**:
  - src RGBA8: 4.1 MB
  - static RGBA16F: 8.2 MB
  - **out RGBA8: 4.1 MB, unused on screen**
  - 5 half-res RGBA16F (down, bloomA, bloomB, burn×2): 10.2 MB
  - noise: 2 MB
  
  On llvmpipe these live in process heap. Main arena was 35.5 MB and anon ≥1 MiB was 44 MB (out/rep/d61-amber-gl-after-groups.txt).
- CPU effects buffers (amber with no GLX, 1280x800): anon ≥1 MiB = 64.7 MB. Of that, `static_` is RGBA float (16 B/px = 16.4 MB), `warp_` is a float4 LUT (16.4 MB), down/bloomA/bloomB are float4 at half res (12.3 MB), plus src (4.1 MB) and the burn buffers (`--stats-every` / smaps-group.sh).
- Per-frame cost (`--stats`, 20 s run with `seq 1 200000`):
  - GL at 1024x768: effects-source 8.7 ms per content frame, tick 2.6 ms.
  - GL at 1280x800: effects-source 12.8 ms, tick 3.9 ms.
  - CPU at 1024x768: effects-source 13.0 ms, tick 9.8 ms.
  - plain: paint 0.46 ms.
  - The governor pushed the idle tick out to 118–187 ms (5–8 fps), down from 50 ms.
- **Parser cost, measured offline** (out/feedbench, no GUI or PTY): raw libvterm 0.3.3 takes **3,461 ms** for `seq 1 2000000` at 26x72, which is the plain grid at 1024x768. That is about 85 % of LT plain's 4,070–4,340 ms wall time. VtermSession::feed with its pre-scans is within 0–10 % of raw libvterm. The cost per scrolled line grows with rows×cols: 1.9 µs at 24x80, 4.7 µs at 48x128, 14.5 µs at 80x240.
- **Prototype libvterm fix** (out/lv-ring, about 40 lines in screen.c: a ring offset per buffer, so a whole-screen scroll-up rotates instead of memmoving every cell; it linearises before resize). Same 1M lines:
  - 26x72: 1,736 → 953 ms (1.8x)
  - 48x128: 4,727 → 1,390 ms (3.4x)
  - 80x240: 13,769 → 2,336 ms (5.9x)
  
  The final screen and scrollback output were byte-identical to stock libvterm on a randomised escape stream (scroll regions, SU/SD, IL/DL, RI/IND, 1049 altscreen, and resizes every 200 KB) and on the source dump. The gprof profile of what remains is dominated by `vterm_screen_get_cell` (one call per column per pushed line).
- The `glx-*` grid sizes are 26x72 at 1024x768 and 27x90 at 1280x800 (`stty size`).

Not measured:
- **Keystroke latency.** Xvfb has no vsync or real input path. My estimate from code: plain 0–17 ms plus paint; effects 0–33 ms plus 9–13 ms on llvmpipe.
- **Real Intel iris memory.** The editor's 47 MB vs 32 MB is not reproducible here. On llvmpipe, CRT is the heavier one: 106 vs 81 MB at 1024x768.

## 2. Findings ranked by impact

### P1. Flood throughput is 2.6–2.9x slower than CRT, and libvterm's screen scroll is the cause
- **Where:** system libvterm `screen.c` `moverect_internal` (memmove of every row on each scrolled line) and `sb_pushline_from_row` (`vterm_screen_get_cell` × cols), driven from vterm_session.cpp:329 (`vterm_input_write`).
- **Cost (measured):** seq 2M takes 4.3 s in LT plain against 1.67 s in CRT, and 4.8 s against 1.67 s in amber GL. Raw libvterm alone is 3.46 s, and the cost scales with window size. Full-screen 1080p would be worse: an estimated 10 µs+/line at 80x240.
- **Fix:** vendor libvterm 0.3.3 as a meson subproject and apply the ring-offset patch (the prototype is in out/lv-ring/src/screen.c). This also gives a home for the REP fix at screen.c:190. Next, give sb_pushline a fast path that copies ScreenCells directly instead of going through `vterm_screen_get_cell`. Offer both upstream.
- **Estimated result:** plain seq 2M at about 2.0–2.5 s (estimate: 4.1 s − (3.46 − 0.95) s). Beating CRT also needs P1b.
- **Effort:** M (2–3 days including tests, a fuzz pass and packaging).
- **P1b, scrollback push:** cbPushLine does one heap allocation per line (vterm_session.cpp:1120-1155, deque<SbLine> with two vectors each). A pooled ring of fixed 16 B cells, sized to the limit, removes about 2M malloc/free pairs per flood. Effort S–M. Gain estimated at 5–10 % of flood time.

### P2. GL effects textures: 8–12 MB wasted (process RAM on llvmpipe, VRAM/GTT on a GPU)
- gl_pipeline.cpp:190,196: `texOut_`/`fboOut_` (RGBA8 at full resolution, 4.1 MB at 1280x800, measured in texture-bytes) are only used by `renderToMemory` (gl_pipeline.cpp:386, headless tests). **Fix:** create them lazily in renderToMemory. Effort XS (1 h).
- gl_pipeline.cpp:16 (`kSizedFmt = GL_RGBA16F`), used for static (full res, 8.2 MB) and five half-res targets (10.2 MB). **Fix:** use GL_R11F_G11F_B10F (4 B/px, no alpha) for down/bloom and static. Burn-in needs alpha for the previous mask, so give burn RGBA8 or keep RGBA16F only there. gl-match tolerance has to be re-checked. **Saving (estimated from sizes):** about 4.1 MB (static) plus 3 × 1 MB (down/bloom), roughly 7 MB at 1280x800. Effort S (half a day with gl-match).
- **Combined estimate:** 28.7 MB of texture drops to about 17 MB. On iris this is the part that most likely separates 47 MB from 32 MB (unverified, needs the editor's hardware).

### P3. CPU effects path: about 25 MB of float buffers at 1280x800
- cpu_effects.cpp:39: `static_` is float RGBA at 16 B/px, 16.4 MB. Store it as uint8 RGB or uint16 (it is clamped and quantised on output) → 4–8 B/px. **Saving:** 8–12 MB (estimated).
- cpu_effects.cpp:86: the `warp_` LUT is float4 at 16 B/px, 16.4 MB. Store su/sv as int16 fixed point plus a uint8 distance/inScreen (6 B/px), or skip it entirely when curvature is 0. **Saving:** about 10 MB (estimated).
- cpu_effects.cpp:41-43: down/bloomA/bloomB are float4 at half res (12.3 MB). Make them RGB (no alpha) or quarter-res bloom. **Saving:** 3–9 MB.
- Effort M overall (one to two days, effects_test/gl-match parity). This matters wherever there is no GPU: VMs, and the no-GLX numbers above (70.7 MB fresh at 1280x800).

### P4. Idle CPU with effects equals the governor budget (about 17–22 % of a core on software GL/CPU)
- **Where:** terminal_view.hpp:32 `cpuBudget = 0.25`, governTick (terminal_view.hpp:245), effectsFps 20 (:25).
- **Measured:** 16.7–22.6 % idle. CRT is 31 %, so we are already lighter than CRT here. The governor stretched ticks to 5–8 fps.
- **Fix options:**
  - (a) Lower the default budget to 0.10–0.15. This is a one-line change and roughly proportional, so an estimated 8–12 %.
  - (b) After N seconds with no input or output, reduce the idle animation to 5 fps or freeze it, and resume on any event. The mode-specific animation is noise/flicker only (updateSource is not re-run on ticks, which is good).
  - (c) In GL mode, part of the idle cost is GtkGLArea's X11 readback, which happens outside the measured tick (tick 2.6 ms × 8 fps ≈ 2 % vs 17 % measured). That cost is fixed per frame, so fewer frames is the lever.
- Effort XS–S.
- On a real GPU the governor is off (software only), so idle is effectsFps × a cheap pass. Worth measuring on the editor's machine.

### P5. Content frames re-run the whole effects chain, and the effects frame cap adds latency
- gl_pipeline.cpp:247-338 (updateSource): one changed row (typing) re-runs downsample, a 41-tap × 2 blur, burn-in and the static pass over the full frame. That is 8.7–12.8 ms per content frame on llvmpipe (measured).
- **Fixes:**
  - (a) Scissor every pass to the dirty band plus the bloom radius. Typing then becomes about 1/20 of a frame (estimated). Effort M.
  - (b) Blur with the bilinear-tap trick, 21 taps instead of 41 (gl_shaders.hpp:47-63). Effort S. Halves blur cost (estimated).
  - (c) Cache the uniform locations. About 30 glGetUniformLocation string lookups per frame (gl_pipeline.cpp:244,270-338,351-380), and 65 weights uploaded each frame. Effort XS. The gain is small (estimated <0.1 ms) but free.
- terminal_view.cpp:796-826: requestFrame caps effects content frames at 30 fps (10 while flooding). Echo of a keystroke can wait up to 33 ms before the 9–13 ms effects pass (estimated, not measured). **Fix:** if a key was pressed in the last 100 ms and the last frame is more than 8 ms old, paint immediately (an "input boost"). Effort S. Plain mode has the same issue at 60 fps (up to 16.7 ms). Ideally this would be driven by the GdkFrameClock instead of g_timeout.

### P6. Small allocations and work per frame (low impact, cheap)
- terminal_view.cpp:752: a vector<char> is allocated every frame. Make it a member.
- terminal_view.cpp:696-711: fillGrid rebuilds the whole grid plus a selection loop each frame. Use only the damaged rows.
- grid_painter.cpp:118-177: the glyph cache is keyed by std::string, renders ARGB32 then converts to A8, is cleared wholesale at 8192 entries (:124), and does one cairo_mask_surface per cell (:217). Key it by codepoint+attrs (uint64), keep an LRU, and render A8 directly.
- terminal_view.cpp:648-653: the `out_` RGB24 w×h surface is always allocated. It is not resident unless used, so the RAM saving is nil, but it is free to skip outside CPU mode.
- Effort S each. The gain is mostly paint ms, which is already 0.46–0.8 ms median.

### P7. Process model and window size
- main.cpp:166 `APPLICATION_NON_UNIQUE`: every new window is a new process that pays the GTK and fontconfig base cost again, about 9–10 MB plain and much more with effects. Tabs are already shared. **Fix:** make the app unique (D-Bus activation, a new window per activate/command-line) with a `--separate` opt-out. Saves roughly 9 MB plus the effects base per extra window (estimated). Effort M (handling cwd/-e/env per instance).
- main.cpp:102,169: the default is a fixed 1280x800 and the size isn't remembered. Effects RAM and CPU scale with pixels at about 42 B/px (1280x800 vs 1024x768: +8–15 MB, +3 % CPU, measured above). Remember the last size, or default to 80x24 cells. Effort S.

### P8. Startup is good
510 ms to map against CRT's 2,514 ms (measured). Nothing to do here.

## 3. Usability (from code: terminal_window.cpp:523-553, terminal_view.cpp:1352-1387, main.cpp:102-160)
Present:
- Tabs: Ctrl+Shift+T/W, Ctrl+PgUp/PgDn.
- Find (Ctrl+Shift+F), settings, copy/paste (Ctrl+Shift+C/V).
- Shift+PgUp/PgDn/Home/End scrolling.
- PRIMARY selection with middle-click paste (terminal_view.cpp:1260,1293).
- Bracketed and sanitised paste.

Missing, in priority order:
1. **Font zoom**: Ctrl+= / Ctrl+- / Ctrl+0. This is expected in every terminal and also the cheapest way to fit more on screen. S.
2. **Fullscreen with F11.** CRT has it, and it matters for the retro look. XS–S.
3. **New window** (Ctrl+Shift+N) and "Open in new window". S (combines with P7).
4. **URL detection and Ctrl+click to open** (plus "Copy link" in the context menu). M.
5. **`--help` / `--version`.** `lunduke-terminal --help` currently prints "unknown option --help" and exits 2. `--quit-after` takes milliseconds but nothing documents that. XS.
6. The right-click menu only has Copy/Paste/Settings. Add Select All, New Tab, Find, Reset/Clear, and Fullscreen. S.
7. Alt+1..9 tab switching, and remembering window size and position. S.

## 4. Recommended order of work
1. XS/S quick wins (about 1–2 days total): lazy texOut_ (−4 MB GL), `--help`, F11, font zoom, cpuBudget 0.25→0.15, cached uniform locations, member scratch vector.
2. P1 vendored libvterm with the ring scroll and sb fast path (plus the REP fix at screen.c:190). This is the biggest measurable gap with CRT (2.6x slower throughput).
3. P2 texture formats (−7 MB GL) and P3 CPU-effects buffer formats (−20 MB+ CPU path).
4. P5 input boost (latency), then dirty-band scissoring for effects.
5. P7 single-instance app and remembered size. P6 painter/glyph-cache cleanups.
6. Re-measure on the editor's real iris machine with the same out/measure.sh (needs a WM; record grid size and profile), since llvmpipe can't show the 47 vs 32 MB gap.
