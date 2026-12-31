#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Sign what scripts/docker-build.sh built and merge it with the published repository: the
# publish workflow's sign job. It runs no code from a recipe, so it works for any
# architecture on any host.
#
#   ABUILD_PRIVKEY=... scripts/docker-sign.sh --arch ARCH --built IN --merge URL \
#       [--locks FILE] [--cache DIR] [DIR...]
#
# IN     where the build's packages are (any depth); DIR... the recipes they come from.
#        Without a DIR the published repository is carried forward.
# URL    the published repository of ARCH. Pages replaces the whole site on each deploy, so
#        each deploy carries everything: the newest version of each package whose recipe is
#        still published for ARCH, earlier versions for 30 days after they were replaced,
#        and every version a lock line in FILE (GlassineOS/images' stages/*/lock or
#        lock.<arch>) names, within CAP bytes (env). See scripts/retain.sh.
# Keys   ABUILD_PRIVKEY and ABUILD_PRIVKEY_2, those of them that keys/signing names.
# DIR    (--cache) the packages of the last publish, refreshed at the end.
# Output: out/alpine/<branch>/glassine/<arch>/ with the signed *.apk and APKINDEX.
#
# Two containers, so that the keys and the network never meet: scripts/merge.sh downloads
# and has no key, scripts/sign.sh has the keys and no network.
# Run it on a checkout no build has run in: a build can become root in its container and
# write to the checkout it's given, these scripts included.
set -eu
cd "$(dirname "$0")/.."
BRANCH=v3.24
arch= built= merge= locks= cache=
while :; do
	case "${1:-}" in
	--arch) arch=$2; shift 2 ;;
	--built) built=$2; shift 2 ;;
	--merge) merge=$2; shift 2 ;;
	--locks) locks=$2; shift 2 ;;
	--cache) cache=$2; shift 2 ;;
	-*) echo "$0: $1: unknown option" >&2; exit 2 ;;
	*) break ;;
	esac
done
[ -n "$arch" ] && [ -n "$merge" ] && { [ $# = 0 ] || [ -n "$built" ]; } ||
	{ echo "usage: $0 --arch ARCH --built IN --merge URL [--locks FILE] [--cache DIR] [DIR...]" >&2; exit 2; }

w=$PWD/work/sign
rm -rf "$w"
mkdir -p "$w/built" "$w/cache" "$w/out"
: > "$w/locks"
if [ $# -gt 0 ]; then find "$built" -type f -name '*.apk' -exec cp {} "$w/built/" \; ; fi
if [ -n "$locks" ]; then cp "$locks" "$w/locks"; fi
if [ -n "$cache" ] && [ -d "$cache" ]; then cp -R "$cache/." "$w/cache/"; fi

docker run --rm -e CAP -v "$PWD:/src:ro" -v "$w:/work" alpine:3.24 \
	sh /src/scripts/merge.sh "$arch" "$merge"
docker run --rm --network none -e ABUILD_PRIVKEY -e ABUILD_PRIVKEY_2 -e BRANCH="$BRANCH" -v "$PWD:/src:ro" -v "$w/out:/out" alpine:3.24 \
	sh /src/scripts/sign.sh "$arch" "$@"

out=out/alpine/$BRANCH/glassine/$arch
rm -rf "$out"
mkdir -p "$out"
cp "$w"/out/* "$out/"
# what the next publish compares with the published index
if [ -n "$cache" ]; then
	rm -rf "$cache"
	mkdir -p "$cache"
	cp "$w"/out/* "$cache/"
fi
rm -rf "$w"
