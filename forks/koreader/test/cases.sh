# SPDX-License-Identifier: GPL-2.0-or-later
# The cases, sourced by inside.sh.
colored='["color_rendering"] = true'
page_turns() { next_page; shot 2; next_page; shot 3; }

# the settings: the environment, then koreader.conf, then the screen
check() { # EPD WANT [VAR=VALUE...]
	epd_conf $1
	want=$2
	shift 2
	got=$(resolved "$@")
	echo "$epd_of conf=[$(tr '\n' ' ' < /etc/glassine/koreader.conf)] env=[$*]: $got" >> /out/settings.txt
	[ "$got" = "$want" ] || echo "FAIL settings: want $want, got $got ($*)" | tee -a /out/settings.txt
}
: > /etc/glassine/koreader.conf
: > /out/settings.txt
epd_of=grey; check grey "eink=true color=false opengl=false grey8=true"
epd_of=colour; check colour "eink=true color=true opengl=false grey8=false"
check colour "eink=true color=true opengl=false grey8=false" KOREADER_GREY8=1
epd_of=none; check none "eink=false color=true opengl=false grey8=false"
check none "eink=false color=false opengl=false grey8=false" EMULATE_BW_SCREEN=1
check none "eink=true color=false opengl=false grey8=true" KOREADER_EINK=1
printf '# a comment\nKOREADER_EINK=1\nKOREADER_COLOR=1 # here\nKOREADER_OPENGL=1\n$(touch /tmp/ran)\n' > /etc/glassine/koreader.conf
check none "eink=true color=true opengl=true grey8=false"
check none "eink=false color=false opengl=true grey8=false" KOREADER_EINK=0 KOREADER_COLOR=0
check grey "eink=true color=true opengl=false grey8=false" KOREADER_OPENGL=0
check grey "eink=true color=false opengl=true grey8=false" EMULATE_BW_SCREEN=1
rm /etc/glassine/koreader.conf; : > /etc/glassine/koreader.conf
check grey "eink=true color=false opengl=true grey8=false" KOREADER_OPENGL=1 KOREADER_GREY8=1
[ ! -e /tmp/ran ] || echo "FAIL settings: koreader.conf was run" >> /out/settings.txt
rm /etc/glassine/koreader.conf

# grey e-ink: 8 bit, and the same in 32 bit to compare
for bits in 8 32; do
	if [ $bits = 8 ]; then grey8=KOREADER_GREY8=1; else grey8=KOREADER_GREY8=0; fi
	start grey$bits-cbz grey colors.cbz '' $grey8
	page_turns
	stop
	start grey$bits-epub grey text.epub '' $grey8
	page_turns
	tap 700 20; shot menu
	tap 700 1500; shot closed
	screenshot
	for f in $(find $HOME -name '*.png'); do cp "$f" /out/$case-koreader.png; done
	stop
	start grey$bits-night grey colors.cbz '["night_mode"] = true' $grey8
	page_turns
	stop
	start grey$bits-rotated grey colors.cbz '["kopt_rotation_mode"] = 1, ["lock_rotation"] = false' $grey8
	# (turned: forward is the top of the picture)
	tap 700 200; shot 2; tap 700 200; shot 3
	stop
done
# colour e-ink and a colour LCD
start colour-eink colour colors.cbz "$colored"
page_turns
stop
start colour-eink-first colour text.epub ''
shot notice
stop
start lcd none colors.cbz "$colored"
page_turns
stop
start lcd-opengl none colors.cbz "$colored" KOREADER_OPENGL=1
page_turns
stop
# a colour setting saved earlier must not bring colour back
start grey-saved-colour grey colors.cbz "$colored"
tap 700 1000
page_turns
stop
# e-ink drawn with OpenGL by hand
start grey-opengl grey colors.cbz '' KOREADER_OPENGL=1
page_turns
stop
# hints: a flash at the count, the person's "flashes in UI" and a scroll
start hints-count grey text.epub '["full_refresh_count"] = 3'
for n in 1 2 3 4 5 6 7; do next_page; done
stop
start hints-flashui grey text.epub '["avoid_flashing_ui"] = false'
tap 700 20; tap 700 1500
page_turns
stop
start hints-scroll grey text.epub '["copt_view_mode"] = 1'
drag; shot 2
stop
