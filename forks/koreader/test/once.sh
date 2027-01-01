# SPDX-License-Identifier: GPL-2.0-or-later
# KOReader runs once, sourced by inside.sh (ONCE=1): a second start opens its book in the
# running copy and ends.
apk add -q sway >/dev/null    # swaymsg
SWAYSOCK=$(ls $XDG_RUNTIME_DIR/sway-ipc*.sock); export SWAYSOCK
res=/out/once.txt
: > $res
ok() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: want [$3], got [$2]"; fi | tee -a $res; }
copies() { grep -lsx reader.lua /proc/[0-9]*/comm | wc -l; }
windows() { swaymsg -t get_tree | grep -c '"app_id": "luajit"' || true; }
# the book each copy last opened, from its history
last() { sed -n 's/.*\["file"\] = "\(.*\)".*/\1/p' $HOME/.config/koreader/history.lua | head -1; }
again() { timeout 10 koreader "$@" > /out/once-again.log 2>&1; echo $?; }

desk=/usr/share/applications/koreader.desktop
ok "the entry names the window" "$(sed -n 's/^StartupWMClass=//p' $desk)" luajit
start once grey text.epub ''
cp /books/colors.cbz $HOME/
ok "one window of that name" "$(windows)" 1
ok "the lock and the socket are the user's alone" "$(stat -c %a $XDG_RUNTIME_DIR/koreader.sock $XDG_RUNTIME_DIR/koreader.lock | tr '\n' ' ')" "600 600 "

next_page; shot page2
ok "the same book again: ends well" "$(again $HOME/text.epub)" 0
sleep 4; shot same
ok "  one copy" "$(copies) $(windows)" "1 1"
ok "  the page is untouched" "$(magick compare -metric AE /out/once-page2.png /out/once-same.png null: 2>&1 | cut -d' ' -f1)" 0
ok "without a book: ends well" "$(again)" 0
ok "another book: ends well" "$(again $HOME/colors.cbz)" 0
sleep 6; shot other
ok "  one copy" "$(copies) $(windows)" "1 1"
ok "  it is the open one" "$(last)" "$HOME/colors.cbz"
ok "  and seen" "$([ "$(magick compare -metric AE /out/once-same.png /out/once-other.png null: 2>&1 | cut -d. -f1 | cut -d' ' -f1)" -gt 1000 ] && echo yes)" yes
(cd $HOME && ok "a relative name" "$(again text.epub)" 0)
sleep 6
ok "  it is the open one" "$(last)" "$HOME/text.epub"
# a hidden app is frozen: what is handed over waits for it
pid=$(pgrep -f reader.lua | head -1)
kill -STOP $pid
ok "the running copy is frozen: ends well" "$(again $HOME/colors.cbz)" 0
kill -CONT $pid
sleep 6
ok "  it opens once it goes on" "$(last)" "$HOME/colors.cbz"
# killed: the socket stays behind and must not count
kill -KILL $pid; wait $koreader || true
ok "the socket is left behind" "$([ -S $XDG_RUNTIME_DIR/koreader.sock ] && echo yes)" yes
start once-after-kill grey text.epub ''
ok "starts after a kill" "$(copies) $(windows)" "1 1"
stop
# two taps at once
export HOME=/tmp/home-once
koreader $HOME/text.epub > /out/once-a.log 2>&1 & a=$!
koreader $HOME/colors.cbz > /out/once-b.log 2>&1 & b=$!
sleep 14
ok "two at once: one copy" "$(copies) $(windows)" "1 1"
pkill -f reader.lua; wait $a $b || true
# nowhere to meet: it starts as ever
(
	export XDG_RUNTIME_DIR_SAVED=$XDG_RUNTIME_DIR WAYLAND_DISPLAY=$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY
	unset XDG_RUNTIME_DIR
	koreader $HOME/text.epub > /out/once-nodir.log 2>&1 &
	sleep 12
	ok "without a runtime folder it starts" "$(copies) $(windows)" "1 1"
	pkill -f reader.lua || true
)
! grep -q '^FAIL' $res
