# Lunduke Terminal icon sources (Bob, 2026-12-02)

App id: `org.lunduke.LundukeTerminal` (desktop `Icon=`, XFCE helper `Icon=`, metainfo id).

The installed icon is the CRT Monitor drawing:

- `org.lunduke.LundukeTerminal.svg` here is the full 256px art. The same bytes are installed from `data/icons/hicolor/scalable/apps/`. Keep the two copies identical. The root `<svg` element has to begin at byte 256 or earlier: shared-mime-info will not call a later root element `image/svg+xml`, and gdk-pixbuf then loads nothing (XFCE shows no icon).
- `-mid.svg` is the simplified drawing the 48 and 64 PNGs were rendered from (no text, thicker strokes).
- `-32.svg`, `-24.svg` and `-16.svg` are hand-hinted drawings for those sizes.
- Installed PNGs: `data/icons/hicolor/<N>x<N>/apps/org.lunduke.LundukeTerminal.png` for 16, 24, 32, 48, 64, 128 and 256. 128 and 256 are the full art; 48 and 64 are the mid drawing; 16, 24 and 32 are the hinted drawings.

Tiers: 128/256 full art; 48/64 simplified (no text, thicker strokes); 16/24/32 separate hand-hinted drawings.
Regenerate: `python3 build.py && python3 make_sheet.py` (cairosvg, fontTools, Pillow). Those scripts are not in this repository. Text is converted to outlines (logo glyphs from lcos-logo-black.svg; "TERMINAL" in Overpass, OFL-1.1).
Glow is stacked translucent strokes (no SVG filters), so it renders the same in cairosvg, rsvg and Inkscape.
