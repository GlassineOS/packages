# SPDX-License-Identifier: GPL-2.0-or-later
# Sourced by inside.sh with SCALE set: a grey e-ink screen, and for each step the damage of
# every frame the panel daemon gets (OUT/steps.txt: the sink's FRAME, rect and SAID lines)
# and a screenshot of it.
SWAYSOCK=$(ls $XDG_RUNTIME_DIR/sway-ipc.*.sock); export SWAYSOCK
hold() { pointer "move $1 $2\nsleep 100\ndown\nsleep 1500\nup\n" "hold $1 $2"; }
sm() { swaymsg -- "$@" > /dev/null; sleep 3; }
step() {
	name=$1; shift
	n=$(wc -l < /out/sink.log)
	"$@"
	{ echo "== $name"; tail -n +$((n + 1)) /out/sink.log | grep -E '^FRAME|^  [0-9]+x|SAID|REFUSED' || true; } >> /out/steps.txt
	grim "/out/$name.png"
}
: > /out/steps.txt
start damage grey text.epub ''
step page tap 1300 900
step highlight hold 300 700
step dismiss tap 1300 1700
step menu tap 700 20
step menu-tab tap 420 40
step menu-close tap 700 1500
step fullscreen sm fullscreen enable
step unfullscreen sm fullscreen disable
step float sm floating enable, resize set 700 1300, move position 100 100
step float-scale sm output EPD-1 scale 2
step float-tap tap 600 600
step float-scale-back sm output EPD-1 scale 1
step border sm "border pixel 12, resize set 700 1200, move position 100 100"
# the bottom border dragged: sway says "resizing", and SDL puts off its ack until the end
step drag-resize pointer "move 450 1294\nsleep 200\ndown\nsleep 100\nmove 450 1400\nsleep 200\nmove 450 1550\nsleep 500\nup\n" drag
step drag-page tap 600 600
step tiled sm "floating disable, border none, output EPD-1 scale $SCALE"
step rotated sm output EPD-1 transform 90
step rotated-page tap 1300 500
step upright sm output EPD-1 transform normal
step closed sm kill
stop
grep -iE "protocol error|traceback|segfault|lua: |wl_display[#@]1\.error" /out/damage.log || true
cat /out/steps.txt
