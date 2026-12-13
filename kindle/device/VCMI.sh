#!/bin/sh
# Name: Heroes III (VCMI)
# Author: vcmi-kindle
# DontUseFBInk
#
# Kindle launcher shortcut (KPP Mods "Apps" tab / library): plays Heroes of
# Might and Magic III with VCMI from /mnt/us/vcmi, full screen on the e-ink
# panel (touch: tap = click, hold = right-click info, drag = drag).
#
# The Kindle UI keeps running underneath: the game puts back whatever it
# draws over the game (its clock), and follows the screen lock (power
# button: the screensaver shows; on wake the game is repainted). The game
# resets the Kindle's screensaver timer when you touch the screen (it has
# the touchscreen, so the Kindle doesn't see that). When the game ends, the
# home screen is redrawn. Like other launcher
# shortcuts, it detaches first and waits for the launcher to finish, so the
# home screen doesn't come back over the game.
#
# Log: /var/tmp/vcmi.log (and /mnt/us/vcmi/home/cache/vcmi/).
SELF=/mnt/us/documents/VCMI.sh
if [ "$1" != "--detached" ]; then
    setsid sh "$SELF" --detached > /dev/null 2>&1 < /dev/null &
    exit 0
fi
sleep 2
pidof vcmiclient > /dev/null && exit 0 # already running
for p in $(pidof ld-linux-armhf.so.3); do grep -q vcmiclient /proc/$p/cmdline 2>/dev/null && exit 0; done

resume() {
    # (preventScreenSaver blocks the power button too: never left set)
    lipc-set-prop com.lab126.powerd preventScreenSaver 0 2>/dev/null
    # The Kindle UI doesn't know the panel changed: open the home screen,
    # which redraws it.
    lipc-set-prop com.lab126.appmgrd start app://com.lab126.booklet.home 2>/dev/null
}
trap resume EXIT

# Screen lock listeners a crashed or killed game left behind (the game
# stops its own when it exits normally).
for p in $(pidof lipc-wait-event); do
    # (it splits its arguments at the comma in place: match one name)
    grep -q "outOfScreenSaver" /proc/$p/cmdline 2>/dev/null && kill $p
done
trap 'exit 1' INT TERM HUP

/mnt/us/vcmi/run.sh > /var/tmp/vcmi.log 2>&1 < /dev/null
