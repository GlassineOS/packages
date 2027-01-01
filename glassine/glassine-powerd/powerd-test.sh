#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# glassine-powerd as a daemon on stand-in trees: GLASSINE_ROOT replaces / for every
# system path, the input devices are FIFOs, nmcli and the hooks are stand-ins. Nothing
# of the machine's own /sys, /proc or /dev is used (/dev/zero and /dev/null apart).
#   powerd-test.sh POWERD DIR   (POWERD: built with -DMINUTE=2; DIR: made anew)
set -u
BIN=$1 T=$2 R=$2/root P=
LB=$(getconf LONG_BIT)

fail() { echo "powerd-test: $CASE: $*" >&2; [ ! -f "$T/log" ] || cat "$T/log" >&2; stop; exit 1; }
put() { mkdir -p "$(dirname "$R/$1")" && echo "$2" > "$R/$1"; }
# (the daemon writes as to sysfs, without truncating: a value is the first line)
is() { [ "$(head -n 1 "$R/$1" 2>/dev/null)" = "$2" ]; }
logged() { [ "$(grep -c -- "$1" "$T/log")" -ge "${2:-1}" ]; }
until_() {          # until_ SECONDS COMMAND...: until it succeeds
	s=$(( $1 * 10 )); shift
	until "$@" 2>/dev/null; do
		[ $s -gt 0 ] || fail "not '$*'"
		sleep 0.1; s=$((s - 1))
	done
}
# the sysfs bitmap of the given bits: hex words of a long, the highest first
bitmap() {
	out= w=$(( 768 / LB - 1 ))
	while [ $w -ge 0 ]; do
		v=0
		for b in "$@"; do [ $((b / LB)) != $w ] || v=$((v | 1 << (b % LB))); done
		if [ $v != 0 ] || [ -n "$out" ] || [ $w = 0 ]; then out="$out $(printf %x $v)"; fi
		w=$((w - 1))
	done
	echo $out
}
input() {           # input N NAME KEY_BITS SW_BITS: an event device; its FIFO stays open
	mkdir -p "$R/dev/input"; mkfifo "$R/dev/input/event$1"
	put sys/class/input/event$1/device/name "$2"
	put sys/class/input/event$1/device/capabilities/key "$(bitmap $3)"
	put sys/class/input/event$1/device/capabilities/sw "$(bitmap $4)"
	eval "exec $((5 + $1))<>\"\$R/dev/input/event$1\""
}
le16() { printf "\\$(printf %o $(($1 & 255)))\\$(printf %o $(($1 >> 8 & 255)))"; }
ev() {              # ev N TYPE CODE VALUE: one struct input_event, written at once
	{ head -c $((LB / 4)) /dev/zero; le16 $2; le16 $3; le16 $4; le16 0; } > "$T/ev"
	cat "$T/ev" > "$R/dev/input/event$1"
}
power() { ev 0 1 116 1; ev 0 1 116 0; }
lid() { ev 0 5 0 $1; }

tree() {            # an empty tree with what every machine has
	stop; rm -rf "$T"; mkdir -p "$T/bin" "$T/run" "$R/var/lib" "$R/usr/sbin"
	put sys/power/state ''; put proc/interrupts ''; put sys/class/rtc/rtc0/wakealarm ''
	cat > "$T/bin/nmcli" <<-S
	#!/bin/sh
	echo "\$*" >> "$T/nmcli"
	[ "\$*" != "radio wifi" ] || echo enabled
	S
	chmod +x "$T/bin/nmcli"; : > "$T/nmcli"; : > "$T/hw"
}
# the shape of an e-reader: one backlight without warmth, one gpio-keys device with the
# power key, the cover, a home and a brightness key, two chargers, Wi-Fi alone
reader() {
	tree
	b=sys/class/power_supply
	put $b/a-pen/type Battery; put $b/a-pen/scope Device; put $b/a-pen/capacity 5
	put $b/rn5t618-battery/type Battery; put $b/rn5t618-battery/capacity 80; put $b/rn5t618-battery/voltage_now 3900000
	put $b/rn5t618-adp/type Mains; put $b/rn5t618-adp/online 0
	put $b/rn5t618-usb/type USB; put $b/rn5t618-usb/online 0
	put sys/class/backlight/lamp/type raw; put sys/class/backlight/lamp/max_brightness 255
	put sys/class/backlight/lamp/brightness 137
	put sys/class/rfkill/rfkill0/type wlan; put sys/class/rfkill/rfkill0/state 1
	input 0 gpio-keys "116 172 243" "0"
}
start() {           # start POWER_CONF
	printf "$1" > "$T/power.conf"
	GLASSINE_ROOT="$R" GLASSINE_RUN="$T/run" GLASSINE_POWER_CONF="$T/power.conf" GLASSINE_POWERD_HW="$T/hw" \
		PATH="$T/bin:$PATH" "$BIN" 2> "$T/log" &
	P=$!
	sleep 1.7       # past the grace time, in which a press is ignored
}
stop() {
	[ -z "$P" ] || { kill $P 2>/dev/null; wait $P 2>/dev/null; }
	P=
	exec 5<&- 6<&-
}
asleep() { until_ 8 is sys/power/state mem; }
awake() { until_ ${2:-8} logged 'awake after' $1; sleep 1.7; : > "$R/sys/power/state"; }
alive() { kill -0 $P 2>/dev/null || fail "the daemon is gone"; }
lamp=sys/class/backlight/lamp/brightness

CASE=idle
reader; start 'idle_sleep_min=1\n'
until_ 15 logged 'sleep (idle)'; asleep     # (the daemon looks every 10 s)
is $lamp 0 || fail "the light stays on"
printf 'idle_sleep_min=0\n' > "$T/power.conf"; power
awake 1; logged 'woken by power key' || fail "not woken by the key"

CASE="power key"
reader; start 'idle_sleep_min=0\n'
ev 0 1 172 1; ev 0 1 172 0; ev 0 1 243 1; ev 0 1 243 0; sleep 1
! logged 'sleep (' || fail "a home or brightness key sleeps"
power; until_ 3 logged 'sleep (power key)'; asleep
is $lamp 0 || fail "the light stays on"
grep -qx 'radio wifi off' "$T/nmcli" || fail "Wi-Fi stays on"
ev 0 1 172 1; ev 0 1 172 0; sleep 1.5
! logged 'woken' || fail "a home key wakes"
power; awake 1
logged 'woken by power key' || fail "not woken by the key"
is $lamp 137 || fail "the light is $(cat "$R/$lamp"), not the old 137"
grep -qx 'radio wifi on' "$T/nmcli" || fail "Wi-Fi not back on"
logged 'battery 80% -> 80%, 3900 -> 3900 mV' || fail "not the machine's battery"
! logged bluetooth && is sys/class/rfkill/rfkill0/state 1 || fail "no Bluetooth, yet a switch touched"
! logged 'usb:' || fail "a USB rebind without one named"
[ $(grep -c 'sleep (' "$T/log") = 1 ] || fail "asleep again after the wake"
alive

CASE="cover"
reader; start 'idle_sleep_min=0\n'
lid 1; until_ 3 logged 'sleep (cover)'; asleep
lid 1; sleep 1.5; ! logged woken || fail "the closed cover wakes"
lid 0; awake 1; logged 'woken by cover' || fail "not woken by the cover"
is $lamp 137 || fail "the light is not restored"
printf 'idle_sleep_min=0\ncover=ignore\n' > "$T/power.conf"; sleep 0.3
lid 1; sleep 1; [ $(grep -c 'sleep (' "$T/log") = 1 ] || fail "cover=ignore sleeps"

CASE="saved brightness"
reader; start 'idle_sleep_min=0\nlight_br=14\nlight_ct=12\nlight_managed=1\n'
is $lamp 64 || fail "at start: $(cat "$R/$lamp"), not 64"
power; asleep; is $lamp 0 || fail "the light stays on"
power; awake 1; is $lamp 64 || fail "after the wake: $(cat "$R/$lamp"), not 64"
[ ! -e "$T/run/glassine-light" ] || fail "a managed light without a second colour"

CASE="charger online"
for c in rn5t618-usb rn5t618-adp; do
	reader; put sys/class/power_supply/$c/online 1; start 'idle_sleep_min=1\n'
	until_ 15 logged 'idle, no sleep: USB connected'
	power; until_ 3 logged 'power key: USB connected, suspend impossible, ignored'
	is sys/power/state '' && is $lamp 137 || fail "$c: slept with a charger"
done

CASE="sleep_on_charger=0"
reader; put sys/class/power_supply/rn5t618-usb/online 1; echo sleep_on_charger=0 > "$T/hw"; start 'idle_sleep_min=0\n'
power; until_ 3 logged 'power key: USB connected, suspend impossible, ignored'
is sys/power/state '' || fail "slept with a charger"

CASE="sleep on the charger"
usb=sys/class/power_supply/rn5t618-usb/online
reader; put $usb 1; echo sleep_on_charger=1 > "$T/hw"; start 'idle_sleep_min=1\n'
until_ 15 logged 'idle, no sleep: USB connected'
is sys/power/state '' && ! logged 'sleep (' || fail "idle sleep with a charger"
printf 'idle_sleep_min=0\n' > "$T/power.conf"
power; until_ 3 logged 'sleep (power key)'; asleep
is $lamp 0 || fail "the light stays on"
sleep 1; put $usb 0; sleep 1.5; put $usb 1; sleep 6
! logged 'woken' && ! logged 'awake after' || fail "a charger ends the sleep"
power; awake 1 14; logged 'woken by power key' || fail "not woken by the key"
n=$(sed -n 's/.*awake after .*, \([0-9]*\) spurious.*/\1/p' "$T/log")
[ "$n" -le 17 ] || fail "$n suspends in 9 s: a hot loop"
lid 1; until_ 3 logged 'sleep (cover)'; asleep; sleep 1; ! logged 'awake after' 2 || fail "the cover's sleep ends"
lid 0; awake 2
kill -USR1 $P; until_ 3 logged 'sleep (menu)'; asleep; power; awake 3

# a sleep on a charger doesn't end in a hibernate; unplugged, the next deadline does
CASE="no hibernate on the charger"
reader; put $usb 1; echo sleep_on_charger=1 > "$T/hw"
printf '#!/bin/sh\nexit 0\n' > "$R/usr/sbin/glassine-hibernate"; chmod +x "$R/usr/sbin/glassine-hibernate"
start 'idle_sleep_min=0\nhibernate_after_min=1\n'
power; asleep; sleep 5
! logged 'hibernat[ei]' 2 && ! logged 'awake after' || fail "hibernated on the charger"
put $usb 0; until_ 8 logged 'slept 1 min: hibernate'; awake 1

# one press is one thing: its repeats and release neither wake nor sleep, and what
# follows the waking press within the grace time is not a new sleep
CASE="one press, one action"
reader; start 'idle_sleep_min=0\n'
ev 0 1 116 1; until_ 3 logged 'sleep (power key)'
ev 0 1 116 2                       # held while the sleep is prepared
asleep; ev 0 1 116 2; sleep 1; ev 0 1 116 2; ev 0 1 116 0; sleep 1
! logged 'woken' || fail "the sleeping press wakes"
ev 0 1 116 1; until_ 8 logged 'awake after'
ev 0 1 116 2; ev 0 1 116 0; power; sleep 2.5
[ $(grep -c 'sleep (' "$T/log") = 1 ] || fail "the waking press sleeps again"
: > "$R/sys/power/state"; power; until_ 3 logged 'sleep (power key)' 2; asleep
power; awake 2

# a PC: ACPI's button says KEY_WAKEUP (143) for the waking press, and there are more
# input devices than an e-reader has
CASE="a wake-up key"
reader; put $usb 1; printf 'sleep_on_charger=1\nsleep_needs_battery=1\n' > "$T/hw"
for i in $(seq 20 50); do mkfifo "$R/dev/input/event$i"; done
exec 7<>"$R/dev/input/event20"
start 'idle_sleep_min=0\n'
ev 0 1 143 1; ev 0 1 143 0; sleep 1; ! logged 'sleep (' || fail "a wake-up key sleeps"
power; until_ 3 logged 'sleep (power key)'; asleep; sleep 1
ev 0 1 143 1; ev 0 1 143 0; awake 1; logged 'woken by a wake-up key' || fail "not woken"

# ACPI sends it after every resume: an alarm of our own (due all the time here, and put
# off on the charger) and a refused suspend are nobody's press
CASE="a wake-up key after an alarm"
reader; put $usb 1; echo sleep_on_charger=1 > "$T/hw"
printf '#!/bin/sh\nexit 0\n' > "$R/usr/sbin/glassine-hibernate"; chmod +x "$R/usr/sbin/glassine-hibernate"
start 'idle_sleep_min=0\nhibernate_after_min=1\n'
power; asleep; sleep 1; ev 0 1 143 1; ev 0 1 143 0; sleep 3; ! logged 'woken' || fail "an alarm wakes"
power; awake 1; logged 'woken by power key' || fail "not woken"

CASE="a wake-up key after a refused suspend"
reader; rm "$R/sys/power/state"; mkdir "$R/sys/power/state"; start 'idle_sleep_min=0\n'
power; until_ 8 logged 'suspend refused (1)'
ev 0 1 143 1; ev 0 1 143 0; sleep 3; ! logged 'woken' || fail "a refused suspend wakes"
rmdir "$R/sys/power/state"; : > "$R/sys/power/state"
power; awake 1 12; logged 'woken by power key' || fail "not woken"

CASE="no battery"
reader; rm -r "$R/sys/class/power_supply/rn5t618-battery"; echo sleep_needs_battery=1 > "$T/hw"
start 'idle_sleep_min=1\n'
power; lid 1; sleep 12; ! logged 'sleep (' && is sys/power/state '' || fail "a desktop PC sleeps"
kill -USR1 $P; until_ 3 logged 'sleep (menu)'; asleep; power; awake 1

CASE="refused suspend"
reader; rm "$R/sys/power/state"; mkdir "$R/sys/power/state"; start 'idle_sleep_min=0\n'
power; until_ 8 logged 'suspend refused (1)'
sleep 4; rmdir "$R/sys/power/state"; : > "$R/sys/power/state"
until_ 12 logged 'suspended after'
n=$(sed -n 's/.*suspended after \([0-9]*\) refused.*/\1/p' "$T/log")
[ "$n" -ge 2 ] && [ "$n" -le 4 ] || fail "$n attempts in 4 s: no back-off"
power; awake 1 12; is $lamp 137 || fail "the light is not restored"

CASE="suspend returns at once"
reader; start 'idle_sleep_min=0\n'
power; until_ 12 logged 'suspend returned at once 10 times'
sleep 6; power; awake 1 14
n=$(sed -n 's/.*awake after .*, \([0-9]*\) spurious.*/\1/p' "$T/log")
[ "$n" -ge 10 ] && [ "$n" -le 16 ] || fail "$n suspends in 11 s: a hot loop"

# the hook: its phase and what the light and /sys/power/state were when it ran
hook() {            # hook BODY
	reader
	cat > "$R/usr/sbin/sleep-hook" <<-S
	#!/bin/sh
	echo "\$1 [\$(cat "$R/sys/power/state")]" >> "$T/hooks"
	$1
	S
	chmod +x "$R/usr/sbin/sleep-hook"
	printf 'sleep_hook = /usr/sbin/sleep-hook\nsleep_hook_timeout=1\n' > "$T/hw"
}
CASE="hook"
hook :; printf '#!/bin/sh\nexit 0\n' > "$R/usr/sbin/glassine-hibernate"; chmod +x "$R/usr/sbin/glassine-hibernate"
start 'idle_sleep_min=0\n'
power; asleep; power; awake 1
[ "$(tr '\n' ' ' < "$T/hooks")" = "sleep [] wake [mem] " ] || fail "calls: $(cat "$T/hooks")"
: > "$T/hooks"; kill -USR2 $P; awake 2
[ "$(tr '\n' ' ' < "$T/hooks")" = "hibernate [] wake [] " ] || fail "calls: $(cat "$T/hooks")"

CASE="hanging hook"
hook 'sleep 61; :'
start 'idle_sleep_min=0\n'
power; asleep; power; awake 1
logged 'sleep hook sleep: still running after 1 s, killed' && logged 'sleep hook wake: still running after 1 s, killed' \
	|| fail "not killed"
is $lamp 137 || fail "the light is not restored"
! pgrep -f 'sleep 61' >/dev/null || fail "the hook's child lives on"
alive

CASE="nothing known"
tree; start 'idle_sleep_min=1\nlight_br=14\n'
kill -USR1 $P; until_ 3 logged 'menu: no power key or cover to wake by, not sleeping'
until_ 15 logged 'idle: no power key or cover'
alive; is sys/power/state '' || fail "suspended with no way to wake"
[ ! -s "$T/nmcli" ] || ! grep -q ' o' "$T/nmcli" || fail "a radio switched"

CASE="interrupt name not there"
reader; echo 'wake_irq=some-key' > "$T/hw"; start 'idle_sleep_min=0\n'
power; asleep; power; awake 1; logged 'woken by power key' || fail "the input event doesn't wake"

# two banks, named interrupts, sensor streams, sleep stats and a USB rebind: all from
# the hardware file
CASE="two banks, named interrupts"
tree
b=sys/class/power_supply
put $b/bat/type Battery; put $b/bat/capacity 50; put $b/chg/type USB; put $b/chg/online 0
for l in warm cool; do put sys/class/backlight/$l/max_brightness 255; put sys/class/backlight/$l/brightness 7; done
put sys/bus/i2c/devices/4-0038/current_a 1; put sys/bus/i2c/devices/4-0038/current_b 1
put sys/bus/iio/devices/iio:device0/name hub-accel; put sys/bus/iio/devices/iio:device0/buffer/enable 1
put sys/kernel/config/usb_gadget/g/UDC udc0; put sys/class/udc/udc0 ''
put sys/bus/platform/drivers/glue/bind ''; put sys/bus/platform/drivers/glue/unbind ''
printf 'Count: 1\nAccumulated Duration: 0\n' > "$T/stat"; put sys/kernel/debug/stats/deep "$(cat "$T/stat")"
printf ' 9:  0  x  Key Irq\n' > "$R/proc/interrupts"
input 0 the-key "116" ""; input 1 the-cover "116" "0"
cat > "$T/hw" <<'S'
power_input=the-key
cover_input=the-cover
wake_irq=Key Irq,plug
charger=chg
light_warm=warm
light_cool=cool
light_current_warm=/sys/bus/i2c/devices/*-0038/current_a
light_current_cool=/sys/bus/i2c/devices/*-0038/current_b
light_current=31
sensor_pause=hub-
sleep_stats_dir=/sys/kernel/debug/stats
sleep_stats=deep
sleep_stats_hz=1000
usb_rebind_driver=/sys/bus/platform/drivers/glue
usb_rebind_device=glue.usb
S
start 'idle_sleep_min=0\nlight_br=14\nlight_ct=12\n'
is sys/class/backlight/warm/brightness 32 && is sys/class/backlight/cool/brightness 32 || fail "the banks at start"
ev 1 1 116 1; sleep 0.5; ! logged 'sleep (' || fail "a key on a device not named for it sleeps"
power; asleep
is sys/class/backlight/warm/brightness 0 && is sys/class/backlight/cool/brightness 0 || fail "the banks stay on"
is sys/bus/i2c/devices/4-0038/current_a 31 && is sys/bus/i2c/devices/4-0038/current_b 31 || fail "current"
is sys/bus/iio/devices/iio:device0/buffer/enable 0 || fail "the sensor stream runs on"
is sys/kernel/config/usb_gadget/g/UDC '' || fail "the gadget stays attached"
power; ev 1 5 0 0; sleep 1.5; ! logged woken || fail "an event wakes although the interrupts are named"
printf ' 9:  1  x  Key Irq\n' > "$R/proc/interrupts"; awake 1
logged 'woken by Key Irq' && logged 'deep +0' && logged 'glue rebind deferred' || fail "the wake's log"
is sys/bus/iio/devices/iio:device0/buffer/enable 1 || fail "the sensor stream stays off"
is sys/class/backlight/warm/brightness 32 || fail "the banks after the wake"
is sys/bus/platform/drivers/glue/bind '' || fail "rebound on battery"
put $b/chg/online 1; until_ 6 logged 'gadget udc0 re-attached'
is sys/bus/platform/drivers/glue/unbind glue.usb && is sys/bus/platform/drivers/glue/bind glue.usb \
	&& is sys/kernel/config/usb_gadget/g/UDC udc0 || fail "the rebind"

stop
echo "powerd-test: all cases pass"
