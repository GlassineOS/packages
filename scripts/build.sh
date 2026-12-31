#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build packages with abuild into one repository directory. Runs as root in a clean
# alpine container with this repository at /src (scripts/docker-build.sh starts it):
#
#   scripts/build.sh DIR...                    e.g. device/device-onyx-noteair
#
# The architecture is the container's (one repository directory per run).
# Output: out/alpine/<branch>/glassine/<arch>/ with *.apk and an APKINDEX, signed with a
# key made for this run and thrown away with the container.
#
# Never the repository's key. A recipe runs its upstream's build scripts and those of
# everything it downloads, as the same user abuild signs as, with the network, and can
# become root in this container through abuild's own means: any key in here is readable by
# all of that code. The publish workflow signs in a job of its own (scripts/docker-sign.sh).
set -eu

BRANCH=v3.24
[ $# -gt 0 ] || { echo "usage: $0 DIR..." >&2; exit 2; }
[ -z "${ABUILD_PRIVKEY:-}${ABUILD_PRIVKEY_2:-}" ] || { echo "$0: builds never get a signing key, unset ABUILD_PRIVKEY and ABUILD_PRIVKEY_2" >&2; exit 1; }

cd /src
arch=$(apk --print-arch)
out=/src/out/alpine/$BRANCH/glassine/$arch

apk add -q alpine-sdk
id builder >/dev/null 2>&1 || { adduser -D builder; addgroup builder abuild; }
home=/home/builder
mkdir -p "$home/.abuild" "$home/keys"

# the throwaway key
chown -R builder "$home"
su builder -c 'abuild-keygen -a -n -q' >/dev/null
name=$(basename "$(sed -n 's/^PACKAGER_PRIVKEY="\{0,1\}\([^"]*\)"\{0,1\}$/\1/p' "$home/.abuild/abuild.conf")")
cp "$home/.abuild/$name.pub" "$home/keys/"
# abuild -r installs packages built earlier in this run as makedepends
cp "$home"/keys/*.pub /etc/apk/keys/
echo "PACKAGER=\"GlassineOS CI <4208996+Biont@users.noreply.github.com>\"" >> "$home/.abuild/abuild.conf"

# build in a copy owned by the build user (the checkout belongs to the runner)
rm -rf "$home/work" "$home/repo"
mkdir -p "$home/work" "$home/repo"
for d in "$@"; do
	[ -f "$d/APKBUILD" ] || { echo "$d: no APKBUILD" >&2; exit 1; }
	mkdir -p "$home/work/$d"
	cp -a "$d/." "$home/work/$d/"
done
chown -R builder "$home"
for d in "$@"; do
	grep -qxF "$home/repo/${d%%/*}" /etc/apk/repositories || echo "$home/repo/${d%%/*}" >> /etc/apk/repositories
done
# a recipe that depends on a package of this repository which isn't rebuilt now gets
# it from the published repository (nothing is published for every arch: then only
# packages built in this run resolve)
cp keys/glassine-keys/*.rsa.pub /etc/apk/keys/
echo "https://pkgs.glassine.org/alpine/$BRANCH/glassine" >> /etc/apk/repositories
apk update -q || echo "no published repository for $arch"
for d in "$@"; do
	echo "::group::abuild $d"
	su builder -c "cd '$home/work/$d' && REPODEST='$home/repo' abuild -r"
	echo "::endgroup::"
done

# one flat repository: abuild sorts by the recipe's parent directory, we don't
rm -rf "$out"
mkdir -p "$out"
find "$home/repo" -name '*.apk' -path "*/$arch/*" -exec cp {} "$out/" \;
# index over what was built, signed with the same throwaway key
rm -f "$out/APKINDEX.tar.gz"
chown -R builder "$out"
su builder -c "cd '$out' && apk index -q -o APKINDEX.tar.gz --rewrite-arch $arch \
	--description 'GlassineOS $BRANCH' *.apk && abuild-sign -q APKINDEX.tar.gz"
chown -R "$(stat -c %u /src):$(stat -c %g /src)" /src/out
ls -la "$out"
