#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Host test of scripts/rotate-key: a whole key change on copies of this repository and a
# made-up images repository, with a stand-in for gh and a made-up site. No network, no real
# key, nothing leaves the temporary folder.
#   scripts/test-rotate-key.sh     exit 0 = all checks pass
set -eu
P=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
export GIT_CONFIG_GLOBAL="$T/gitconfig" GIT_CONFIG_SYSTEM=/dev/null HOME="$T"
git config --global user.name t; git config --global user.email t@invalid; git config --global init.defaultBranch main
git config --global receive.denyCurrentBranch ignore; git config --global safe.directory '*'

mkdir -p "$T/pk/keys" "$T/pk/scripts" "$T/im/keys" "$T/im/stages/alpine" "$T/bin" "$T/site"
cp -r "$P/keys/." "$T/pk/keys/"; cp "$P/scripts/rotate-key" "$T/pk/scripts/"
# as if one key signed, whatever the real state is
K=$(sed -n '/^[^#]/{s/^[^ ]* \([^ ]*\).*/\1/p;q;}' "$P/keys/signing")
sed -i '/^[^#]/d' "$T/pk/keys/signing"; echo "ABUILD_PRIVKEY $K 1-r1" >> "$T/pk/keys/signing"
find "$T/pk/keys/glassine-keys" -name '*.rsa.pub' ! -name "$K.rsa.pub" -delete
cp "$T/pk/keys/glassine-keys/$K.rsa.pub" "$T/im/keys/"
lock() { for l in lock lock.armv7 lock.x86_64; do printf 'apk-tools=3\nglassine-keys=%s\n' "$1" > "$T/im/stages/alpine/$l"; done; (cd "$T/im" && git add -A && GIT_COMMITTER_DATE="$2" git commit -q -m "lock $1"); }
(cd "$T/pk" && git init -q && git add -A && git commit -q -m base)
(cd "$T/im" && git init -q); lock 1-r1 "$(date -d '90 days ago' +%s) +0000"
# gh: notes what it is asked, keeps the secret for the test to compare
cat > "$T/bin/gh" <<'GH'
#!/bin/sh
echo "$*" >> "$GHLOG"
case "$1 $2" in
"secret set") cat > "$GHLOG.secret" ;;
"pr create") echo https://github.com/GlassineOS/x/pull/1 ;;
esac
GH
chmod +x "$T/bin/gh"; export PATH="$T/bin:$PATH" GHLOG="$T/gh.log" ROTATE_KEY_TEST_PASS=made-up; : > "$GHLOG"
rk() { python3 "$T/pk/scripts/rotate-key" "$@" --packages "$T/pk" --images "$T/im" --site "file://$T/site" > "$T/o" 2>&1; }
# site KEY...: indexes with these signature files
site() { for a in aarch64 armv7 x86_64; do mkdir -p "$T/site/$a"; (cd "$T/site/$a" && rm -f .SIGN* && for k; do : > ".SIGN.RSA.$k.rsa.pub"; done && : > APKINDEX && tar -czf APKINDEX.tar.gz .SIGN* APKINDEX); done; }
site "$K"
N=glassine-$(date +%Y%m%d)
merge() { (cd "$T/$1" && git merge -q --ff-only "$2" && git branch -q -d "$2"); }
row() { grep -v '^#' "$T/pk/keys/signing" | tr '\n' ' '; }

ok "start without a backup file: refused" "! rk start && grep -q 'needs --backup' $T/o"
ok "retire with one key: refused" "! rk retire && grep -q 'only one key signs' $T/o"
ok "retire --due with one key: nothing, no error" "rk retire --due && grep -q 'nothing to retire' $T/o"
ok "start --dry-run: shows both changes, stores and pushes nothing" "rk start --dry-run && grep -q '^+ABUILD_PRIVKEY_2 $N' $T/o && [ ! -s $GHLOG ] && [ -z \"\$(cd $T/pk && git branch --list 'key-*')\" ]"
ok "... and shows no private key" "! grep -q 'PRIVATE KEY' $T/o"
ok "start" "rk start --backup $T/backup.pem"
ok "the secret went to the free slot of the release environment" "grep -qx 'secret set ABUILD_PRIVKEY_2 --env release -R GlassineOS/packages' $GHLOG"
ok "before the pull requests" "[ \"\$(grep -nE '^(secret set|pr create)' $GHLOG | cut -d ' ' -f 1 | cut -d : -f 2 | tr '\n' ' ')\" = 'secret pr pr ' ]"
ok "the backup is encrypted, only its owner's, and holds the secret's key" "grep -q 'BEGIN ENCRYPTED PRIVATE KEY' $T/backup.pem && [ \"\$(stat -c %a $T/backup.pem)\" = 600 ] && [ \"\$(openssl pkey -in $T/backup.pem -passin env:ROTATE_KEY_TEST_PASS -pubout)\" = \"\$(openssl pkey -in $GHLOG.secret -pubout)\" ]"
ok "a backup file is never overwritten" "! rk start --backup $T/backup.pem && grep -q 'is there already' $T/o"
merge pk "key-$N"; merge im "key-$N"
ok "both keys sign" "[ \"\$(row)\" = \"ABUILD_PRIVKEY $K 1-r1 ABUILD_PRIVKEY_2 $N \$(sed -n 's/^pkgver=//p' $T/pk/keys/glassine-keys/APKBUILD)-r\$(sed -n 's/^pkgrel=//p' $T/pk/keys/glassine-keys/APKBUILD) \" ]"
V=$(sed -n "s/^ABUILD_PRIVKEY_2 $N //p" "$T/pk/keys/signing")
ok "the public half is the secret's" "[ \"\$(cat $T/pk/keys/glassine-keys/$N.rsa.pub)\" = \"\$(openssl pkey -in $GHLOG.secret -pubout)\" ]"
ok "the images trust both" "[ -f $T/im/keys/$K.rsa.pub ] && cmp -s $T/im/keys/$N.rsa.pub $T/pk/keys/glassine-keys/$N.rsa.pub"
sums() { (cd "$T/pk/keys/glassine-keys" && sed -n '/^sha512sums="/,/^"/{/^[0-9a-f]/p}' APKBUILD | sha512sum -c --quiet) && [ "$(sed -n '/^sha512sums="/,/^"/{/^[0-9a-f]/p}' "$T/pk/keys/glassine-keys/APKBUILD" | wc -l)" = "$1" ]; }
ok "the recipe's checksums fit its files" "sums 3 && grep -q '^_keys=\".*$N.rsa.pub.*\"' $T/pk/keys/glassine-keys/APKBUILD"
ok "a third key: refused" "! rk start --backup $T/b2.pem && [ ! -e $T/b2.pem ]"

ok "retire before the images have the key: refused" "! rk retire && grep -q 'have $N yet' $T/o"
ok "... --due: waits, no error" ": > $GHLOG; rk retire --due && [ ! -s $GHLOG ]"
lock "$V" "$(date -d '10 days ago' +%s) +0000"
ok "after 10 days: refused, --due waits" "! rk retire && grep -q 'for 10 days' $T/o && rk retire --due && [ ! -s $GHLOG ]"
ok "--stolen before everything is published with the new key: refused" "! rk retire --stolen && grep -q 'not published with $N yet' $T/o"
site "$K" "$N"
ok "--stolen after that: doesn't wait for the days" "rk retire --stolen --dry-run && grep -q '^-ABUILD_PRIVKEY $K' $T/o"
(cd "$T/im" && git reset -q --hard HEAD~1); lock "$V" "$(date -d '40 days ago' +%s) +0000"
lock 1-r1 "$(date -d '20 days ago' +%s) +0000"; lock "$V" "$(date -d '5 days ago' +%s) +0000"
ok "a lock that went back counts from its return" "! rk retire && grep -q 'for 5 days' $T/o"
(cd "$T/im" && git reset -q --hard HEAD~2)
ok "--due after 40 days: opens the pull request" "rk retire --due && grep -q '^pr create.*--head retire-$K' $GHLOG"
ok "... once" ": > $GHLOG; rk retire --due && [ ! -s $GHLOG ]"
merge pk "retire-$K"
ok "only the new key signs, from its own secret" "[ \"\$(row)\" = \"ABUILD_PRIVKEY_2 $N $V \" ]"
ok "the old public key is gone, and on the retired list" "[ ! -e $T/pk/keys/glassine-keys/$K.rsa.pub ] && grep -qx \"\$(sha256sum < $T/im/keys/$K.rsa.pub | cut -d ' ' -f 1)  $K\" $T/pk/keys/glassine-keys/retired-keys && sums 2"
# the next change takes the first slot again, and tidies the images
sed -i "s/$N/glassine-20200101/" "$T/pk/keys/signing"; (cd "$T/pk/keys/glassine-keys" && mv "$N.rsa.pub" glassine-20200101.rsa.pub); (cd "$T/pk" && git add -A && git commit -q -m rename)
ok "the change after: the other slot, and the images drop the retired key" ": > $GHLOG; rk start --backup $T/b3.pem && grep -q 'secret set ABUILD_PRIVKEY --env' $GHLOG && (cd $T/im && git show --stat --format= key-$N | grep -q $K)"
ok "status names both" "merge pk key-$N && rk status && [ \"\$(grep -c signs $T/o)\" = 2 ]"
[ "$fails" = 0 ] && echo "all checks pass" || { echo "$fails failed"; cat "$T/o"; exit 1; }
