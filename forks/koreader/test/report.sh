#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# What the run says (inside.sh ends with it, in the container): per case the settings, the hints sent (and whether each came right
# before a commit), errors, and for each screenshot its size and how many pixels aren't grey.
# Then the difference between 8 and 32 bit.
#
#   test/report.sh OUT
cd "$1"
grep -h . settings.txt
for f in *.log; do
	c=${f%.log}
	[ -f $c.settings ] || continue
	echo "== $c: $(cat $c.settings)"
	awk '
		/^== / { if (said != "") print "   " step ": " said; step = substr($0, 4); said = ""; next }
		/glassine_ink_surface_v1[#@][0-9]+\.set_content\(/ {
			v = $0; sub(/.*set_content\(/, "", v); sub(/\).*/, "", v); pending = v; next }
		pending != "" && /wl_surface[#@][0-9]+\.commit\(/ { said = said " " pending; pending = ""; next }
		pending != "" && / -> / && !/wl_surface[#@][0-9]+\.(attach|damage|damage_buffer|frame|set_buffer_scale|set_opaque_region)\(|wp_viewport|wl_callback|wp_presentation|wl_display|wl_buffer|wl_shm|zwp_linux|wp_linux|wl_drm|wp_fifo|wp_commit_timer/ {
			print "   NOT BEFORE A COMMIT: " pending " then " $0; pending = "" }
		END { if (said != "") print "   " step ": " said }
	' $f
	grep -c "set_areas\|set_brush" $f | sed 's/^0$//;/./s/^/   pen requests: /'
	grep -o "bind([0-9]*, \"glassine_ink_manager_v1\", [0-9]*" $f | sed 's/^/   /' | head -1
	grep -iE "lua: |stack traceback|segfault|error" $f | grep -v "wl_display\|-> " | head -5 | sed 's/^/   ERROR? /'
done
for p in *.png; do
	printf '%s: %s, coloured pixels %s\n' $p "$(magick identify -format '%wx%h %[type]' $p)" \
		"$(magick $p -colorspace HSL -channel G -separate -threshold 4% -format '%[fx:int(mean*w*h)]' info:)"
done
echo "== 8 bit against 32 bit: differing pixels, largest difference (of 255)"
for a in grey8-*.png; do
	b=grey32${a#grey8}
	[ -f $b ] || continue
	echo "$a: $(magick compare -metric AE $a $b null: 2>&1 | cut -d' ' -f1) pixels, $(magick $a $b -compose difference -composite -colorspace gray -format '%[fx:int(maxima*255)]' info:)"
done
