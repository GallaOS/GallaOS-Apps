#!/bin/sh
# Galla Xplorer launcher. Applications > Galla Xplorer runs this (galla-session: `sh "$rom"`).
# The binary is either baked into the image or dropped next to this script on the ROMS partition.
here="$(dirname "$0")"
for b in /usr/bin/galla-xplorer "$here/galla-xplorer/galla-xplorer"; do
	[ -x "$b" ] && exec "$b" "$@"
done
echo "galla-xplorer: binary not found" >&2
sleep 2
