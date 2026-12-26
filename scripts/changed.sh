#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Print the package directories to build, in build order (keys, glassine, forks,
# device: device packages depend on the others, nothing depends on them; a recipe comes
# after the listed ones whose packages it depends on): those changed between BASE and HEAD,
# or all with "all" (or no usable BASE).
#   scripts/changed.sh [--arch ARCH] BASE [HEAD]
# --arch ARCH: only the recipes published for ARCH: the recipe's arch= allows it (all,
# noarch or ARCH, and no !ARCH), and, if arches/ARCH exists, the recipe is listed there.
# With --arch, a change to a recipe that touches only its arch= line builds nothing for
# an ARCH it already built for (the published packages stay as they are); it builds
# for an ARCH it adds. A recipe that arches/ARCH lists since BASE is built too, changed or not.
set -eu
cd "$(dirname "$0")/.."
arch=
if [ "${1:-}" = --arch ]; then arch=$2; shift 2; fi
base=${1:-all}
head=${2:-HEAD}

# allows ARCH: the arch= value of an APKBUILD (on stdin) admits $arch
allows() {
	a=$(sed -n 's/^arch="\{0,1\}\([^"]*\)"\{0,1\}$/\1/p' | tail -n 1)
	ok=
	for t in $a; do
		case "$t" in
		all | noarch | "$arch") ok=1 ;;
		"!$arch") return 1 ;;
		esac
	done
	[ -n "$ok" ]
}
listed() {
	[ -f "arches/$arch" ] || return 0
	grep -v '^#' "arches/$arch" | grep -qxF "$1"
}

# listed for $arch at HEAD, but not yet at BASE
newly_listed() {
	[ -n "$arch" ] && [ -f "arches/$arch" ] || return 0
	git show "$base:arches/$arch" > /dev/null 2>&1 || return 0
	git show "$base:arches/$arch" | grep -v '^#' |
		{ cat; echo /; } | grep -vxFf - "arches/$arch" | grep -v '^#' || :
}

# the directories on stdin, in their order, except that a recipe comes after those it
# depends on: every name in a depends, makedepends or checkdepends that is a listed
# recipe's package (pkgname, pkgname-*, py3-pkgname*; the longest pkgname that fits)
deps_first() {
	awk '
	function owner(n,  i, p, b) {
		b = ""
		sub(/[<>=~].*/, "", n)
		for (i = 1; i <= count; i++) {
			p = name[dir[i]]
			if ((n == p || index(n, p "-") == 1 || n == "py3-" p || index(n, "py3-" p "-") == 1) &&
				(b == "" || length(p) > length(name[b]))) b = dir[i]
		}
		return b
	}
	function visit(d,  n, i, w, o) {
		if (seen[d]++) return
		n = split(deps[d], w, " ")
		for (i = 1; i <= n; i++) if ((o = owner(w[i])) != "") visit(o)
		print d
	}
	{
		dir[++count] = $0
		f = $0 "/APKBUILD"
		in_deps = 0
		while ((getline l < f) > 0) {
			if (l ~ /^pkgname=/) { name[$0] = l; sub(/^pkgname=/, "", name[$0]); gsub(/"/, "", name[$0]) }
			if (!in_deps && l ~ /^[ \t]*(make|check)?depends="/) { in_deps = 1; sub(/^[^"]*"/, "", l) }
			if (in_deps) {
				if (l ~ /"/) { in_deps = 0; sub(/".*/, "", l) }
				deps[$0] = deps[$0] " " l
			}
		}
		close(f)
	}
	END { for (i = 1; i <= count; i++) visit(dir[i]) }'
}

all=
if [ "$base" = all ] || ! git cat-file -e "$base^{commit}" 2>/dev/null; then
	all=1
	dirs=$(for f in ./*/*/APKBUILD; do [ -f "$f" ] && dirname "${f#./}"; done)
else
	new=$(newly_listed)
	dirs=$({ git diff --name-only "$base" "$head" -- keys device glassine forks | cut -d/ -f1,2; echo "$new"; } | sort -u)
fi
for top in keys glassine forks device; do
	for d in $dirs; do
		[ "${d%%/*}" = "$top" ] && [ -f "$d/APKBUILD" ] || continue
		if [ -n "$arch" ]; then
			listed "$d" && allows < "$d/APKBUILD" || continue
			# only arch= changed, and the recipe built for $arch before: nothing new
			if [ -z "$all" ] && ! echo "$new" | grep -qxF "$d" &&
				[ "$(git diff --name-only "$base" "$head" -- "$d")" = "$d/APKBUILD" ] &&
				git show "$base:$d/APKBUILD" 2>/dev/null | allows &&
				[ "$(git show "$base:$d/APKBUILD" | grep -v '^arch=')" = \
					"$(git show "$head:$d/APKBUILD" | grep -v '^arch=')" ]; then
				echo "$d: only arch= changed, $arch keeps its published packages" >&2
				continue
			fi
		fi
		echo "$d"
	done
done | deps_first
exit 0
