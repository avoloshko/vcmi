#!/bin/sh
# Runs VCMI on the Kindle with the libraries and glibc it was built with
# (lib/, through Debian's loader), so the Kindle's own glibc doesn't matter.
# Frames go to the e-ink panel (VCMI_EINK: the framebuffer + FBInk), SDL's
# own window is off-screen.
#
# Settings, saves and logs go to home/; the Heroes 3 files to
# home/data/vcmi/{Data,Maps,Mp3}. The first run starts from
# defaults/settings.json: e-ink friendly (800x600, 10 fps, instant
# movement, no map animations, fastest battles, warnings-only log).
dir=$(cd "$(dirname "$0")" && pwd)
home=$dir/home
mkdir -p "$home/config/vcmi" "$home/cache" "$home/data/vcmi"
settings=$home/config/vcmi/settings.json
[ -f "$settings" ] || cp "$dir/defaults/settings.json" "$settings"
# Settings that matter here, added to older settings files too: no dimming
# behind windows (it redraws the whole screen); dragging the map with the
# (emulated) left button, the touch input's drag.
grep -q '"backgroundDimLevel"' "$settings" || sed -i 's/"adventure" : {/"adventure" : {\n\t\t"backgroundDimLevel" : 0,/' "$settings"
grep -q '"leftButtonDrag"' "$settings" || sed -i 's/"adventure" : {/"adventure" : {\n\t\t"leftButtonDrag" : true,/' "$settings"
# One autosave (the game overwrites the same file), not five.
if grep -q '"autosaveCountLimit"' "$settings"; then
    sed -i 's/"autosaveCountLimit" : [0-9]*/"autosaveCountLimit" : 1/' "$settings"
elif grep -q '"general" : {' "$settings"; then
    sed -i 's/"general" : {/"general" : {\n\t\t"autosaveCountLimit" : 1,/' "$settings"
else
    sed -i '1s/^{/{\n\t"general" : {\n\t\t"autosaveCountLimit" : 1\n\t},/' "$settings"
fi
# The log file: warnings and errors only. VCMI's default is everything
# (trace: a line per network message), written to /mnt/us, whose FUSE
# file system then takes half a core while the AI plays.
grep -q '"logging"' "$settings" || sed -i '1s/^{/{\n\t"logging" : {\n\t\t"loggers" : [ { "domain" : "global", "level" : "warn" } ]\n\t},/' "$settings"
export HOME="$home"
export XDG_DATA_HOME="$home/data" XDG_CONFIG_HOME="$home/config" XDG_CACHE_HOME="$home/cache"
export GCONV_PATH="$dir/lib/gconv"
export LANG=C.UTF-8
# (EINK_DEBUG=1 logs every panel refresh to stderr)
export VCMI_EINK=1 SDL_VIDEODRIVER=offscreen

# Sound: the Kindle has no sound card; Bluetooth audio goes through
# Amazon's GStreamer element mixersink (to audiomgrd). The game's SDL writes
# raw 44.1 kHz 16-bit stereo (VCMI's format) into a FIFO with its "disk"
# driver, and gst-launch plays it from there. The player is restarted if
# it stops (e.g. headphones disconnected); this shell holds the FIFO open
# too, so the game neither blocks nor gets a broken pipe without one.
#
# Only when there's something to hear: headphones connected (audiomgrd)
# and the sound or music volume above 0. Otherwise no audio at all
# (VCMI_NO_AUDIO, the patch: the game doesn't open audio, and skips sound
# and music altogether, using no CPU; with only SDL's dummy driver it would
# still decode the music, ~25% of a core). SDL's driver is then the dummy
# one (a missing driver would fail SDL's whole initialization).
# Checked at start: connecting headphones later needs a restart.
volume() { # the game's setting (general.music / general.sound), default 88
    v=$(sed -n "s/.*\"$1\" : \([0-9]*\).*/\1/p" "$settings" | head -1)
    echo "${v:-88}"
}
connected=$(lipc-get-prop com.lab126.audiomgrd audioOutputConnected 2> /dev/null)
player=
if [ -z "$SDL_AUDIODRIVER" ] && [ "$connected" = 1 ] && [ "$(volume music)$(volume sound)" != 00 ] \
    && command -v gst-launch-1.0 > /dev/null; then
    fifo=/tmp/vcmi-audio.pcm
    rm -f "$fifo"
    mkfifo "$fifo"
    (
        while :; do
            gst-launch-1.0 -q filesrc location="$fifo" \
                ! rawaudioparse use-sink-caps=false format=pcm pcm-format=s16le sample-rate=44100 num-channels=2 \
                ! queue ! mixersink > /dev/null 2>&1
            sleep 1
        done
    ) &
    player=$!
    exec 3<> "$fifo"
    export SDL_AUDIODRIVER=disk SDL_DISKAUDIOFILE="$fifo"
fi
if [ -z "$player" ] && [ -z "$SDL_AUDIODRIVER" ]; then
    export VCMI_NO_AUDIO=1
fi
export SDL_AUDIODRIVER=${SDL_AUDIODRIVER:-dummy}

cd "$dir"
"$dir/lib/ld-linux-armhf.so.3" --library-path "$dir/lib:$dir" "$dir/vcmiclient" "$@"
status=$?
if [ -n "$player" ]; then
    kill "$player" 2> /dev/null
    for p in $(pidof gst-launch-1.0); do
        grep -q vcmi-audio /proc/$p/cmdline 2> /dev/null && kill "$p"
    done
    exec 3>&-
    rm -f "$fifo"
fi
exit $status
