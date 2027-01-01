#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# In the container of run.sh: /test is this folder, /apks holds the koreader package, /keys the
# repository's keys, /out takes screenshots and logs.
set -eu
cp /keys/*.pub /etc/apk/keys/
echo https://pkgs.glassine.org/alpine/v3.24/glassine >> /etc/apk/repositories
apk add -q sway-glassine grim python3 imagemagick font-dejavu mesa-dri-gallium mesa-egl mesa-gles \
	build-base wayland-dev wlr-protocols
apk add -q --allow-untrusted /apks/koreader-[0-9]*.apk
cd /tmp
xml=/usr/share/wlr-protocols/unstable/wlr-virtual-pointer-unstable-v1.xml
wayland-scanner client-header $xml wlr-virtual-pointer-unstable-v1-client-protocol.h
wayland-scanner private-code $xml vptr-protocol.c
cc -O2 -I. -o /usr/local/bin/vpointer /test/vpointer.c vptr-protocol.c -lwayland-client
mkdir -p /books /etc/glassine
python3 /test/books.py /books

export XDG_RUNTIME_DIR=/tmp/run WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman
mkdir -m 700 $XDG_RUNTIME_DIR
compositor=sway-glassine
[ ! -x /usr/local/bin/sway-test ] || compositor=sway-test
if [ -z "${SCALE:-}" ]; then
	printf 'output HEADLESS-1 mode 1404x1872 scale 1\ndefault_border none\n' > sway.conf
	$compositor -c sway.conf > /out/sway.log 2>&1 &
else
	# damage.sh: sway's output to the panel daemon, and its test sink in the daemon's place
	apk add -q sway    # swaymsg
	gcc -O2 -Wall -I/sway/sway -o /usr/local/bin/sink /sway/test/glassine-epd-sink.c -lm
	sink -s $XDG_RUNTIME_DIR/epd.sock > /out/sink.log 2>&1 &
	sleep 0.3
	printf 'output EPD-1 scale %s\noutput HEADLESS-1 disable\ndefault_border none\n' "$SCALE" > sway.conf
	GLASSINE_HANDWRITING_SERVICE= GLASSINE_EPD=1 GLASSINE_EPD_SOCK=$XDG_RUNTIME_DIR/epd.sock GLASSINE_EPD_SIZE=1404x1872 \
		$compositor -c sway.conf > /out/sway.log 2>&1 &
fi
i=0
until ls $XDG_RUNTIME_DIR/wayland-?.lock >/dev/null 2>&1; do i=$((i + 1)); [ $i -lt 100 ]; sleep 0.1; done
WAYLAND_DISPLAY=$(basename $XDG_RUNTIME_DIR/wayland-? ); export WAYLAND_DISPLAY
sleep 1

shot() { grim "/out/$case-$1.png"; echo "== shot $1" >> "/out/$case.log"; }
# (the pointer is new each time: KOReader needs a moment to take it up)
pointer() { echo "== $2" >> "/out/$case.log"; printf "sleep 500\n$1sleep 500\n" | vpointer 1404 1872; sleep 3; }
tap() { pointer "move $1 $2\nsleep 100\ndown\nsleep 80\nup\n" "tap $1 $2"; }
next_page() { tap 1300 900; }
# a swipe from corner to corner: KOReader's own screenshot
screenshot() { pointer "move 60 60\nsleep 100\ndown\nmove 400 500\nsleep 40\nmove 900 1200\nsleep 40\nmove 1340 1810\nsleep 40\nup\n" screenshot; }
# a slow drag upwards: KOReader's scroll mode redraws while it moves (twice a second at most here)
drag() { pointer "move 700 1500\nsleep 100\ndown\nsleep 50\nmove 700 1420\nsleep 600\nmove 700 1340\nsleep 600\nmove 700 1260\nsleep 600\nmove 700 1180\nsleep 600\nmove 700 1100\nsleep 600\nup\n" drag; }

# epd_conf grey|colour|none: the fake screen
epd_conf() {
	rm -f /etc/glassine/epd.conf
	case $1 in
	grey) printf 'panel_width=1872\npanel_height=1404\nrotation=ccw\n' > /etc/glassine/epd.conf ;;
	colour) printf 'panel_width=1872 # mounted rotated\npanel_color=yes\n' > /etc/glassine/epd.conf ;;
	esac
}
# resolved [VAR=VALUE...]: what glassine-screen.lua makes of the screen, the file and these
resolved() {
	(cd /usr/lib/koreader && env "$@" ./luajit -e 'package.path = "?.lua;" .. package.path
		local s = require("ffi/glassine_screen")
		print(("eink=%s color=%s opengl=%s grey8=%s"):format(tostring(s.eink), tostring(s.color),
			tostring(s.opengl), tostring(s.grey8)))')
}

# start CASE EPD(grey|colour|none) BOOK SETTINGS [VAR=VALUE...]
start() {
	case=$1 epd=$2 book=$3 settings=$4
	shift 4
	epd_conf $epd
	export HOME=/tmp/home-$case
	mkdir -p $HOME/.config/koreader
	# (a copy of its own: KOReader notes beside a book where it was left)
	cp /books/$book $HOME/
	printf 'return { ["quickstart_shown_version"] = 9999999999, %s }\n' "$settings" \
		> $HOME/.config/koreader/settings.reader.lua
	: > /out/$case.log
	resolved "$@" > /out/$case.settings
	echo "$case: $(cat /out/$case.settings)"
	env WAYLAND_DEBUG=1 "$@" koreader $HOME/$book >> /out/$case.log 2>&1 &
	koreader=$!
	sleep 12
	shot 1
}
stop() {
	pkill -f reader.lua || true
	wait $koreader || true
	sleep 1
}

if [ -n "${SCALE:-}" ]; then
	. /test/damage.sh
elif [ -n "${ONCE:-}" ]; then
	. /test/once.sh
else
	. /test/cases.sh
	sh /test/report.sh /out | tee /out/report.txt
fi
