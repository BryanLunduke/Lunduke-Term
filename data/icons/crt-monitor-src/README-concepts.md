# Lunduke Terminal icon concepts (Bob Ross, 2026-12-02)
Concepts only. No repo was touched. App id: org.lunduke.LundukeTerminal (Lunduke-Term data/*.desktop `Icon=` and metainfo).
Each concept: svg/ (full 256 art = <appid>.svg; -mid.svg for 48/64; -32/-24/-16.svg hand-hinted), png/<size>/<appid>.png (16,24,32,48,64,128,256, transparent).
Tiers: 128/256 full art; 48/64 simplified (no text, thicker strokes); 16/24/32 separate hand-hinted drawings.
Regenerate: python3 build.py && python3 make_sheet.py (cairosvg, fontTools, Pillow). Text is converted to outlines (logo glyphs from lcos-logo-black.svg; "TERMINAL" in Overpass, OFL).
Glow is stacked translucent strokes (no SVG filters), so it renders the same in cairosvg, rsvg, Inkscape.
