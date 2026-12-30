#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Runs the KOReader package under headless sway in a container, with a grey e-ink screen, a
# colour one and an LCD (cases.sh): screenshots, resolved settings and a Wayland trace of each
# case into OUT, and what report.sh reads in them (OUT/report.txt).
#
#   test/run.sh APKDIR OUT      APKDIR: holds koreader-*.apk of this machine's architecture
#   SWAY=/path/sway-glassine    another build of it than the published one (protocol version 5)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
apks=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
exec docker run --rm -v "$here:/test:ro" -v "$apks:/apks:ro" -v "$here/../../../keys/glassine-keys:/keys:ro" \
	-v "$out:/out" ${SWAY:+-v "$SWAY:/usr/local/bin/sway-test:ro"} alpine:3.24 sh /test/inside.sh
