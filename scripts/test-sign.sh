#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Host test of scripts/sign.sh, with made-up keys, recipes and packages, in containers
# (Docker; the network only to install abuild), and of the rule it exists for: nothing
# that runs a recipe is given the signing key.
#   scripts/test-sign.sh     exit 0 = all checks pass
set -eu
P=$(cd "$(dirname "$0")/.." && pwd)
if [ "${1:-}" != --inside ]; then
	fails=0
	ok() { echo "ok   $1"; }
	fail() { echo "FAIL $1"; fails=$((fails + 1)); }
	# the workflows: the secret and its environment in the sign job, nowhere else
	jobs=$(awk '/^jobs:/ { j = 1; next } j && /^  [a-z][a-z0-9_-]*:/ { job = $1 }
		/^ *#/ { next } /secrets\.ABUILD_PRIVKEY|environment: *release *$|name: *release *$/ { print FILENAME ":" job }' \
		"$P"/.github/workflows/*.yml | sed 's|.*/||' | sort -u)
	if [ "$jobs" = publish.yml:sign: ]; then ok "only the sign job has the key"; else fail "jobs with the key: $jobs"; fi
	if ABUILD_PRIVKEY=x "$P/scripts/docker-build.sh" keys/glassine-keys > /dev/null 2>&1; then fail "docker-build.sh takes a key"; else ok "docker-build.sh refuses a key"; fi
	if ABUILD_PRIVKEY=x sh "$P/scripts/build.sh" keys/glassine-keys > /dev/null 2>&1; then fail "build.sh takes a key"; else ok "build.sh refuses a key"; fi
	docker run --rm -v "$P:/src:ro" alpine:3.24 sh /src/scripts/test-sign.sh --inside || fails=$((fails + 1))
	[ "$fails" = 0 ] && echo "all checks pass" || { echo "$fails failed"; exit 1; }
	exit 0
fi

fails=0
ok() { echo "ok   $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
apk add -q abuild openssl
T=$(mktemp -d)
arch=x86_64
mkdir -p "$T/tree/scripts" "$T/tree/keys/glassine-keys" "$T/tree/work/sign/tools" "$T/k"
cp "$P/scripts/sign.sh" "$T/tree/scripts/"
# sign.sh installs its tools from files; here they are installed already, so any will do
(cd "$T/tree/work/sign/tools" && apk fetch -q abuild)
for k in repo next throwaway stranger; do
	openssl genrsa -out "$T/k/$k.rsa" 2048 2> /dev/null
	openssl rsa -in "$T/k/$k.rsa" -pubout -out "$T/k/$k.rsa.pub" 2> /dev/null
done
cp "$T/k/repo.rsa.pub" "$T/tree/keys/glassine-keys/"
echo "ABUILD_PRIVKEY repo 1-r0" > "$T/tree/keys/signing"
recipe() { mkdir -p "$T/tree/$1"; printf 'pkgname=%s\npkgver=%s\npkgrel=%s\n' "${1#*/}" "$2" "$3" > "$T/tree/$1/APKBUILD"; }
recipe glassine/tool 2.1 3
recipe glassine/other 1 0

# abuild's own tar format (apk_tar)
ptar() { tar --format=posix --pax-option=exthdr.name=%d/PaxHeaders/%f,atime:=0,ctime:=0 --no-recursion -f - -c "$@"; }
# pkg DIR KEY NAME VERSION [ORIGIN [ARCH]]: a package as abuild lays it out
pkg() {
	b=$(mktemp -d)
	mkdir -p "$b/d/usr/share" "$1"
	echo "$3 $4" > "$b/d/usr/share/$3"
	(cd "$b/d" && ptar usr usr/share "usr/share/$3" | abuild-tar --hash | gzip -n -9 > "$b/data.tar.gz")
	printf 'pkgname = %s\npkgver = %s\npkgdesc = test\nurl = https://example.org\nbuilddate = 1700000000\npackager = test\nsize = 10\narch = %s\norigin = %s\nlicense = MIT\n%sdatahash = %s\n' \
		"$3" "$4" "${6:-$arch}" "${5:-tool}" "${EXTRA:-}" "$(sha256sum < "$b/data.tar.gz" | cut -d ' ' -f 1)" > "$b/.PKGINFO"
	(cd "$b" && ptar .PKGINFO | abuild-tar --cut | gzip -n -9 > control.tar.gz)
	abuild-sign -q -k "$T/k/$2.rsa" -p "$2.rsa.pub" "$b/control.tar.gz"
	cat "$b/control.tar.gz" "$b/data.tar.gz" > "$1/$3-$4.apk"
	rm -rf "$b"
}
B=$T/tree/work/sign/built L=$T/tree/work/sign/published
reset() { rm -rf "$B" "$L" "$T/out"; mkdir -p "$B" "$L" "$T/out"; pkg "$B" throwaway tool 2.1-r3; }
KEY=repo KEY2=
run() { (cd / && ABUILD_PRIVKEY=$(cat "$T/k/$KEY.rsa") ABUILD_PRIVKEY_2=$([ -z "$KEY2" ] || cat "$T/k/$KEY2.rsa") BRANCH=test OUT=$T/out sh "$T/tree/scripts/sign.sh" "$arch" "$@") > "$T/log" 2>&1; }
good() { d=$1; shift; if run "$@"; then ok "$d"; else fail "$d: $(tail -n 3 "$T/log")"; fi; }
# refuses DESCRIPTION MESSAGE DIR...: it fails, for the reason meant, and makes no index
refuses() {
	d=$1 m=$2; shift 2
	if run "$@"; then fail "$d: signed"
	elif [ -e "$T/out/APKINDEX.tar.gz" ]; then fail "$d: left an index"
	elif grep -qF "$m" "$T/log"; then ok "$d"
	else fail "$d: failed for another reason: $(tail -n 3 "$T/log")"; fi
}
mkdir "$T/trust"; cp "$T/k/repo.rsa.pub" "$T/trust/"
mkdir "$T/other"; cp "$T/k/throwaway.rsa.pub" "$T/other/"
trusted() { apk --keys-dir "${2:-$T/trust}" verify "$1" > /dev/null 2>&1; }

reset
if trusted "$B/tool-2.1-r3.apk" "$T/other"; then ok "the test's packages are valid"; else fail "the test's packages are broken"; fi
if trusted "$B/tool-2.1-r3.apk"; then fail "the throwaway signature is trusted"; else ok "the throwaway signature isn't trusted"; fi
pkg "$B" throwaway tool-doc 2.1-r3 tool noarch
pkg "$L" repo tool 2.1-r2
pkg "$L" repo gone 1-r0 gone
good "signs a build, keeps what is published" glassine/tool
for f in tool-2.1-r3 tool-doc-2.1-r3 tool-2.1-r2 gone-1-r0; do
	if trusted "$T/out/$f.apk"; then ok "$f has the repository's signature"; else fail "$f: not trusted"; fi
done
if trusted "$T/out/APKINDEX.tar.gz"; then ok "so has the index"; else fail "index not trusted"; fi
n=$(tar -tzf "$T/out/tool-2.1-r3.apk" 2> /dev/null | grep '^\.SIGN' | tr '\n' ' ')
if [ "$n" = ".SIGN.RSA.repo.rsa.pub " ]; then ok "the throwaway signature is gone"; else fail "signatures: $n"; fi
n=$(tar -xzOf "$T/out/APKINDEX.tar.gz" APKINDEX | grep -c '^P:' || :)
if [ "$n" = 4 ]; then ok "the index has all four"; else fail "index has $n"; fi
# apk installs it with only the repository's key
mkdir -p "$T/root" "$T/repo"
cp -r "$T/out" "$T/repo/$arch"
if apk add -q --root "$T/root" --initdb --arch "$arch" --no-network --keys-dir "$T/trust" --repositories-file /dev/null \
	--repository "$T/repo" tool > "$T/log" 2>&1 && [ "$(cat "$T/root/usr/share/tool")" = "tool 2.1-r3" ]; then
	ok "apk installs it, trusting only the repository's key"; else fail "apk add: $(tail -n 3 "$T/log")"; fi

reset; rm "$B"/*; pkg "$L" repo tool 2.1-r2
good "nothing built: carries the published forward"
reset; pkg "$B" throwaway evil 1-r0 evil
refuses "a package of no recipe in this run" "is not a recipe of this run" glassine/tool
reset; pkg "$B" throwaway other 1-r0 other
refuses "a package of a recipe that wasn't to be built" "is not a recipe of this run" glassine/tool
reset; pkg "$B" throwaway tool-doc 999-r0
refuses "a version the recipe doesn't have" "is not a recipe of this run" glassine/tool
reset; pkg "$B" throwaway tool-doc 2.1-r3 tool riscv64
refuses "another architecture" "built for riscv64" glassine/tool
reset; mv "$B/tool-2.1-r3.apk" "$B/apk-tools-9-r9.apk"
refuses "a file under another name" "holds tool" glassine/tool
reset; EXTRA='pkgname = busybox
' pkg "$B" throwaway tool-doc 2.1-r3
refuses "two names in one package" "not exactly one pkgname" glassine/tool
reset; EXTRA='origin = other
' pkg "$B" throwaway tool-doc 2.1-r3
refuses "two origins in one package" "not exactly one origin" glassine/tool
# the control part of one package with the contents of another
reset; pkg "$T/swap" throwaway tool-doc 2.1-r3
(mkdir "$T/a" "$T/b"; cd "$T/a" && abuild-gzsplit < "$B/tool-2.1-r3.apk"; cd "$T/b" && abuild-gzsplit < "$T/swap/tool-doc-2.1-r3.apk")
cat "$T/a/signatures.tar.gz" "$T/a/control.tar.gz" "$T/b/data.tar.gz" > "$B/tool-2.1-r3.apk"
refuses "contents changed after the build" "don't match its datahash" glassine/tool
reset; echo junk > "$B/tool-2.1-r3.apk"
refuses "not a package at all" "not a package" glassine/tool
reset
refuses "a recipe without its package" "there is no package" glassine/tool glassine/other
reset; pkg "$L" stranger lib 1-r0
refuses "a published package signed by someone else" "doesn't verify" glassine/tool
reset; pkg "$L" throwaway lib 1-r0
refuses "a throwaway signature among the published" "doesn't verify" glassine/tool
reset; pkg "$L" repo lib 1-r0; mv "$L/lib-1-r0.apk" "$L/lib-2-r0.apk"
refuses "an old published package as a new version" "holds lib" glassine/tool
reset; pkg "$L" repo tool 2.1-r3
refuses "built and published at once" "both built and published" glassine/tool
reset; KEY=stranger
refuses "a key that isn't the repository's" "is not repo, the key keys/signing says" glassine/tool

# a key change: the old key alone, then both, then the new one alone
KEY=repo KEY2=next
signed() { tar -tzf "$1" 2> /dev/null | grep '^\.SIGN' | sed 's/^\.SIGN\.RSA\.//; s/\.rsa\.pub$//' | sort | tr '\n' ' '; }
sigs() { if [ "$(signed "$2")" = "$3" ]; then ok "$1"; else fail "$1: signed by '$(signed "$2")'"; fi; }
mkdir "$T/newtrust"; cp "$T/k/next.rsa.pub" "$T/newtrust/"
reset
good "a second secret that keys/signing doesn't name" glassine/tool
sigs "... isn't used" "$T/out/tool-2.1-r3.apk" "repo "
echo "ABUILD_PRIVKEY_2 next 1-r1" >> "$T/tree/keys/signing"
reset
refuses "a key in keys/signing without its public half" "no keys/glassine-keys/next.rsa.pub" glassine/tool
cp "$T/k/next.rsa.pub" "$T/tree/keys/glassine-keys/"
reset; KEY2=
refuses "a key in keys/signing whose secret is missing" "ABUILD_PRIVKEY_2 is not set" glassine/tool
reset; KEY2=stranger
refuses "a second secret that is another key" "is not next" glassine/tool
reset; KEY2=next; pkg "$L" repo tool 2.1-r2
good "both keys: signs" glassine/tool
for f in tool-2.1-r3.apk tool-2.1-r2.apk APKINDEX.tar.gz; do
	sigs "$f has both signatures" "$T/out/$f" "next repo "
	if trusted "$T/out/$f" && trusted "$T/out/$f" "$T/newtrust"; then ok "... and either is enough"; else fail "$f: one key isn't enough"; fi
done
for k in trust newtrust; do
	rm -rf "$T/root" "$T/repo"; mkdir -p "$T/root" "$T/repo"; cp -r "$T/out" "$T/repo/$arch"
	if apk add -q --root "$T/root" --initdb --arch "$arch" --no-network --keys-dir "$T/$k" --repositories-file /dev/null \
		--repository "$T/repo" tool > "$T/log" 2>&1; then ok "apk installs it with only $k"; else fail "apk add with $k: $(tail -n 3 "$T/log")"; fi
done
# the old key goes; what is published has both signatures, as the step before left it
mkdir "$T/both"; cp "$T/out"/tool-*.apk "$T/both/"
rm "$T/tree/keys/glassine-keys/repo.rsa.pub"
echo "ABUILD_PRIVKEY_2 next 1-r1" > "$T/tree/keys/signing"
reset; cp "$T/both/tool-2.1-r2.apk" "$L/"
good "the new key alone, the old secret still there" glassine/tool
for f in tool-2.1-r3.apk tool-2.1-r2.apk APKINDEX.tar.gz; do
	sigs "$f has only the new signature" "$T/out/$f" "next "
	if trusted "$T/out/$f"; then fail "$f: the old key still does"; else ok "... the old key isn't enough"; fi
done
reset; pkg "$L" repo lib 1-r0
refuses "a package only the retired key signed" "doesn't verify" glassine/tool
: > "$T/tree/keys/signing"; reset
refuses "no key at all" "names no key" glassine/tool
[ "$fails" = 0 ]
