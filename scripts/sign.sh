#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Second half of signing (scripts/docker-sign.sh), and the only script that is ever given
# the repository's signing keys. It runs in a container of its own, without network, and
# never runs anything from a recipe or a package: it only reads them as data.
#
#   scripts/sign.sh ARCH [DIR...]      DIR: the recipes that were built
#
# The packages come from builds that ran code from the internet, so nothing about them is
# taken on trust. Each one in built/ must be a package of a recipe in DIR, at the version
# that recipe has in this checkout, for ARCH, with contents that match its own hash. Its
# throwaway signature is replaced by the repository's. Each one in published/ must already
# carry a signature of a key in keys/glassine-keys, and is signed again when its signatures
# aren't the ones it would get now. Then the index is made and signed.
# This shows that a package came out of this run's build of that recipe. It can't show
# that the build was honest.
#
# Reads work/sign/{built,published,tools} in the checkout, writes to /out.
# Env: ABUILD_PRIVKEY, ABUILD_PRIVKEY_2 (PEM): the keys keys/signing names. With two of them
# everything gets both signatures. A key it doesn't name isn't used.
set -eu
[ $# -ge 1 ] || { echo "usage: $0 ARCH [DIR...]" >&2; exit 2; }
arch=$1; shift
cd "$(dirname "$0")/.."
in=$PWD/work/sign
out=${OUT:-/out}
die() { echo "sign.sh: $*" >&2; exit 1; }

key1=${ABUILD_PRIVKEY:-} key2=${ABUILD_PRIVKEY_2:-}
unset ABUILD_PRIVKEY ABUILD_PRIVKEY_2
apk add -q --no-network --repositories-file /dev/null "$in"/tools/*.apk

t=$(mktemp -d)
# also after a failure, or the next run on this checkout can't clean up
trap 'chown -R "$(stat -c %u:%g "$out")" "$out"' EXIT
mkdir "$t/keys" "$t/priv"
chmod 700 "$t/priv"
cp keys/glassine-keys/*.rsa.pub "$t/keys/"
grep -v '^#' keys/signing > "$t/signing" || die "keys/signing names no key"
while read -r secret name _; do
	case "$secret" in
	ABUILD_PRIVKEY) key=$key1 ;;
	ABUILD_PRIVKEY_2) key=$key2 ;;
	*) die "keys/signing: $secret is not a secret this script is given" ;;
	esac
	[ -f "$t/keys/$name.rsa.pub" ] || die "keys/signing: no keys/glassine-keys/$name.rsa.pub"
	[ -n "$key" ] || die "$secret is not set, and keys/signing says it holds $name"
	(umask 077; printf '%s\n' "$key" > "$t/priv/$name.rsa")
	pub=$(openssl rsa -in "$t/priv/$name.rsa" -pubout 2>/dev/null) || die "$secret is not an RSA key"
	[ "$(cat "$t/keys/$name.rsa.pub")" = "$pub" ] || die "$secret is not $name, the key keys/signing says it holds"
	echo ".SIGN.RSA.$name.rsa.pub"
done < "$t/signing" > "$t/names"
unset key key1 key2
[ -s "$t/names" ] || die "keys/signing names no key"
[ -z "$(sort "$t/names" | uniq -d)" ] || die "keys/signing names a key twice"
# sign FILE: every key's signature in front of it, as abuild-sign does for one key: a tar
# segment of its own, a file a signature
sign() {
	rm -rf "$t/s"; mkdir "$t/s"
	while read -r n; do
		k=${n#.SIGN.RSA.}
		openssl dgst -sha1 -sign "$t/priv/${k%.pub}" -out "$t/s/$n" "$1"
	done < "$t/names"
	# abuild-tar wants a pipe, where only the last command's failure counts: verify finds the rest
	(cd "$t/s" && tar --format=posix --pax-option=exthdr.name=%d/PaxHeaders/%f,atime:=0,ctime:=0 \
		--owner=0 --group=0 --numeric-owner --no-recursion -T "$t/names" -cf -) |
		abuild-tar --cut | gzip -n -9 > "$t/sig.gz"
	cat "$t/sig.gz" "$1" > "$t/signed"
	cat "$t/signed" > "$1"
}
verify() { apk --keys-dir "$t/keys" verify "$1" > /dev/null || die "${1##*/}: doesn't verify with a key of the repository"; }

# the last plain assignment of a variable in an APKBUILD, as scripts/unpublished.sh reads it
val() {
	v=$(sed -n "s/^$1=//p" "$2" | tail -n 1)
	v=${v#\"} v=${v%\"}
	case "$v" in '' | *[!A-Za-z0-9._+-]*) die "$2: $1 is not a plain value" ;; esac
	printf '%s' "$v"
}
# "origin version" of each recipe built
: > "$t/recipes"
for d in "$@"; do
	[ -f "$d/APKBUILD" ] || die "$d: no APKBUILD"
	# one a line: of several in one command, only the last one's failure would count
	n=$(val pkgname "$d/APKBUILD")
	v=$(val pkgver "$d/APKBUILD")
	r=$(val pkgrel "$d/APKBUILD")
	echo "$n $v-r$r" >> "$t/recipes"
done

# split FILE: its parts into $t/p, its .PKGINFO into $t/p/info
split() {
	rm -rf "$t/p"; mkdir "$t/p"
	(cd "$t/p" && abuild-gzsplit < "$1") || die "${1##*/}: not a package"
	[ -s "$t/p/control.tar.gz" ] && [ -s "$t/p/data.tar.gz" ] || die "${1##*/}: not a package"
	[ "$(tar -tzf "$t/p/control.tar.gz" | grep -cxF .PKGINFO)" = 1 ] || die "${1##*/}: not exactly one .PKGINFO"
	tar -xzOf "$t/p/control.tar.gz" .PKGINFO > "$t/p/info"
}
# field NAME FILE: a .PKGINFO field that must be there exactly once, as a plain value
field() {
	[ "$(grep -c "^$1 = " "$t/p/info")" = 1 ] || die "${2##*/}: not exactly one $1 in .PKGINFO"
	x=$(sed -n "s/^$1 = //p" "$t/p/info")
	case "$x" in '' | [.-]* | *[!A-Za-z0-9._+-]*) die "${2##*/}: $1 is not a plain value" ;; esac
	printf '%s' "$x"
}
# named FILE: the file name is the package's own name and version
named() {
	n=$(field pkgname "$1")
	v=$(field pkgver "$1")
	[ "${1##*/}" = "$n-$v.apk" ] || die "${1##*/}: holds $n $v"
}

for f in "$in"/built/*.apk; do
	[ -e "$f" ] || continue
	split "$f"
	named "$f"
	o=$(field origin "$f")
	a=$(field arch "$f")
	h=$(field datahash "$f")
	case "$a" in "$arch" | noarch) ;; *) die "${f##*/}: built for $a, not $arch" ;; esac
	grep -qxF "$o $v" "$t/recipes" || die "${f##*/}: $o $v is not a recipe of this run at its version"
	[ "$(sha256sum < "$t/p/data.tar.gz" | cut -d ' ' -f 1)" = "$h" ] || die "${f##*/}: its contents don't match its datahash"
	sign "$t/p/control.tar.gz"
	cat "$t/p/control.tar.gz" "$t/p/data.tar.gz" > "$out/${f##*/}"
	verify "$out/${f##*/}"
	echo "signed ${f##*/}"
done
while read -r n v; do
	[ -f "$out/$n-$v.apk" ] || die "$n $v: its recipe was built, but there is no package"
done < "$t/recipes"

for f in "$in"/published/*.apk; do
	[ -e "$f" ] || continue
	[ ! -e "$out/${f##*/}" ] || die "${f##*/}: both built and published"
	cp "$f" "$out/"
	verify "$out/${f##*/}"
	split "$out/${f##*/}"
	named "$f"
	if [ "$(tar -tzf "$t/p/signatures.tar.gz" | sort)" != "$(sort "$t/names")" ]; then
		sign "$t/p/control.tar.gz"
		cat "$t/p/control.tar.gz" "$t/p/data.tar.gz" > "$out/${f##*/}"
		verify "$out/${f##*/}"
		echo "signed again ${f##*/}"
	fi
done

cd "$out"
ls ./*.apk > /dev/null 2>&1 || die "no packages"
apk --keys-dir "$t/keys" index -q -o APKINDEX.tar.gz --rewrite-arch "$arch" \
	--description "GlassineOS ${BRANCH:?}" ./*.apk
sign "$out/APKINDEX.tar.gz"
verify "$out/APKINDEX.tar.gz"
ls -la "$out"
