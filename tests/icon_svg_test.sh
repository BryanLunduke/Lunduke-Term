#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# The scalable icon has to be recognizable as image/svg+xml from its bytes.
# shared-mime-info matches "<svg" only inside a 256-byte window (the compiled
# rule is "<svg+256"). A later root element is application/xml, and gdk-pixbuf
# does not fall back to the .svg name when that guess is certain, so XFCE
# draws no icon. Usage: icon_svg_test.sh path/to/org.lunduke.LundukeTerminal.svg
set -eu
svg=$1
off=$(grep -abo -m1 '<svg' "$svg" | head -n 1 | cut -d: -f1)
if [ -z "$off" ] || [ "$off" -gt 256 ]; then
    echo "icon svg: <svg at offset '${off:-missing}', want <= 256" >&2
    exit 1
fi
# data/icons/hicolor/scalable/apps/X.svg -> data/icons/src/X.svg
src=$(CDPATH= cd -- "$(dirname "$svg")/../../.." && pwd)/src/$(basename "$svg")
if ! cmp -s "$svg" "$src"; then
    echo "icon svg: scalable copy differs from data/icons/src/$(basename "$svg")" >&2
    exit 1
fi
hicolor=$(CDPATH= cd -- "$(dirname "$svg")/../.." && pwd)
name=$(basename "$svg" .svg)
for size in 16 24 32 48 64 128 256; do
    png=$hicolor/${size}x${size}/apps/$name.png
    if [ ! -s "$png" ]; then
        echo "icon svg: missing $png" >&2
        exit 1
    fi
done
echo "icon svg: <svg at $off"
