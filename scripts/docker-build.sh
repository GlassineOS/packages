#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Run scripts/build.sh in a clean Alpine container, natively (on an arm64 host the
# packages are aarch64, on an x86-64 host x86_64). ARCH=armv7 builds for 32-bit ARM, on an
# arm64 host whose processor runs 32-bit programs. Same arguments as build.sh.
# The packages carry a throwaway signature. The repository's key must never get in here
# (scripts/build.sh says why); scripts/docker-sign.sh signs what is published.
set -eu
[ -z "${ABUILD_PRIVKEY:-}${ABUILD_PRIVKEY_2:-}" ] || { echo "$0: builds never get a signing key, unset ABUILD_PRIVKEY and ABUILD_PRIVKEY_2" >&2; exit 1; }
cd "$(dirname "$0")/.."
if [ "${ARCH:-}" = armv7 ]; then
	# linux32: build systems that ask uname get a 32-bit machine. A processor without 32-bit ARM
	# refuses it; the emulator used there answers uname that way by itself
	exec docker run --rm --platform linux/arm/v7 -v "$PWD:/src" alpine:3.24 \
		sh -c 'if linux32 true 2>/dev/null; then exec linux32 sh "$@"; fi; exec sh "$@"' sh /src/scripts/build.sh "$@"
fi
exec docker run --rm -v "$PWD:/src" alpine:3.24 sh /src/scripts/build.sh "$@"
