#!/bin/sh
# Build the headless harness, run the file-operation checks and render screenshots.
# usage: tests/run.sh [outdir]    (needs gcc; PNGs need python3 + Pillow)
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/out}
mkdir -p "$out"
out=$(cd "$out" && pwd)
gcc -std=gnu11 -O1 -w -c -o "$out/miniz.o" "$here/../xplorer/src/miniz.c"     # the harness also writes test zips: writer kept
gcc -std=gnu11 -O1 -Wall -Wextra -Wno-unused-parameter -DXP_HEADLESS -I"$here/../xplorer/src" \
	-o "$out/xplorer-test" "$here/../xplorer/src/galla-xplorer.c" "$out/miniz.o" -lm
"$out/xplorer-test" "$out"
if python3 -c 'import PIL' 2>/dev/null; then
	python3 - "$out" <<'PY'
import sys, glob
from PIL import Image
for f in glob.glob(sys.argv[1] + "/*.ppm"):
    Image.open(f).save(f[:-4] + ".png")
PY
fi
