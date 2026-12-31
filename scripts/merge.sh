#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# First half of signing (scripts/docker-sign.sh): everything that needs the network, in a
# container that never has the signing key.
#
#   scripts/merge.sh ARCH URL
#
# Works in /work (work/sign of the checkout; the checkout itself is read-only at /src):
#   built/      in:  the packages the build made, not trusted
#   locks       in:  lock lines name=version (may be empty)
#   cache/      in:  the packages of the last publish with their APKINDEX.tar.gz, used
#                    instead of downloading when that index is the one published at URL
#   published/  out: the packages of the repository at URL that scripts/retain.sh keeps
#   tools/      out: Alpine's packages scripts/sign.sh needs, as it has no network
# Env: CAP (scripts/retain.sh). sign.sh checks all of it again and trusts none of it.
set -eu
[ $# = 2 ] || { echo "usage: $0 ARCH URL" >&2; exit 2; }
arch=$1 url=$2
[ -z "${ABUILD_PRIVKEY:-}${ABUILD_PRIVKEY_2:-}" ] || { echo "$0: the signing key doesn't belong here" >&2; exit 1; }
tmp=$(mktemp -d)
# also after a failure, or the next run on this checkout can't clean up
trap 'chown -R "$(stat -c %u:%g /work)" /work' EXIT
mkdir -p /work/published /work/tools

apk update -q
(cd /work/tools && apk fetch -q -R abuild openssl)

mkdir "$tmp/keys"
cp /src/keys/glassine-keys/*.rsa.pub "$tmp/keys/"
# only a 404 means "nothing published yet": taking any other failure for it would publish
# a site without the packages that are there
if ! wget -O "$tmp/APKINDEX.tar.gz" "$url/APKINDEX.tar.gz" 2> "$tmp/err"; then
	grep -q ' 404 ' "$tmp/err" || { cat "$tmp/err" >&2; echo "$0: can't read the index at $url" >&2; exit 1; }
	echo "nothing published at $url yet"
	exit 0
fi
apk --keys-dir "$tmp/keys" verify "$tmp/APKINDEX.tar.gz"
# name version origin buildtime size, one line per package (and version)
tar -xzOf "$tmp/APKINDEX.tar.gz" APKINDEX | awk -v RS= '{
	p = v = o = t = s = ""
	n = split($0, l, "\n")
	for (i = 1; i <= n; i++) {
		if (l[i] ~ /^P:/) p = substr(l[i], 3)
		if (l[i] ~ /^V:/) v = substr(l[i], 3)
		if (l[i] ~ /^o:/) o = substr(l[i], 3)
		if (l[i] ~ /^t:/) t = substr(l[i], 3)
		if (l[i] ~ /^S:/) s = substr(l[i], 3)
	}
	print p, v, o, t + 0, s + 0
}' > "$tmp/live"
# name version size of each package built now
for f in /work/built/*.apk; do
	[ -f "$f" ] || continue
	tar -xzOf "$f" .PKGINFO 2>/dev/null | awk -v s="$(stat -c %s "$f")" \
		'/^pkgname = /{p=$3} /^pkgver = /{v=$3} END{print p, v, s}'
done > "$tmp/built"
sh /src/scripts/changed.sh --arch "$arch" all | while read -r d; do basename "$d"; done > "$tmp/recipes"
[ -s "$tmp/recipes" ] || { echo "no recipe is published for $arch" >&2; exit 1; }
sh /src/scripts/retain.sh "$tmp/live" "$tmp/built" /work/locks "$tmp/recipes" > "$tmp/keep"
usecache=
if cmp -s /work/cache/APKINDEX.tar.gz "$tmp/APKINDEX.tar.gz"; then
	usecache=1; echo "taking the published packages from the cache"
fi
while read -r p v; do
	if [ -n "$usecache" ] && [ -f "/work/cache/$p-$v.apk" ]; then
		cp "/work/cache/$p-$v.apk" /work/published/
	else
		wget -q -O "/work/published/$p-$v.apk" "$url/$p-$v.apk"
	fi
done < "$tmp/keep"
