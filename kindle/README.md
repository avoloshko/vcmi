# VCMI for Kindle (e-ink)

Heroes of Might and Magic III on a Kindle, with [VCMI](https://github.com/vcmi/vcmi)
(the open-source Heroes 3 engine): full screen on the e-ink panel, played
by touch, with sound and music on Bluetooth headphones. Tested on a Kindle
Scribe and a Kindle Paperwhite (firmware 5.18+, the KPP Mods jailbreak).

Only the engine is here: you need the game files of a Heroes 3 you own.
None are, or may ever be, in this repository.

## How it works, in short

This fork of VCMI adds a Kindle mode: a few changes in VCMI's own source
and the files in this folder (`kindle/`). It's on when VCMI is built with
`-DENABLE_EINK=ON` *and* run with `VCMI_EINK=1`; any other build is VCMI as
upstream has it.

| Part | Where | What |
| --- | --- | --- |
| Display | `kindle/src/EinkPresenter.cpp` | VCMI's finished frames go to the Linux framebuffer, gray, turned to landscape and scaled to fill the panel; only changed areas are refreshed, with [FBInk](https://github.com/NiLuJe/FBInk) |
| Input | `kindle/src/EinkInput.cpp` | the touchscreen and pen (evdev, grabbed) become mouse events: tap = click, hold = right-click (info), drag = drag |
| E-ink behaviour | VCMI's source, `#ifdef VCMI_EINK` | no animations, a map that stays still, `SAVE<n>` save names, one autosave, audio off when nothing would be heard |
| Sound | `kindle/device/run.sh` | the game's audio goes through a FIFO to GStreamer's `mixersink`, the Kindle's Bluetooth audio |
| Kindle UI | `kindle/src/EinkPresenter.cpp`, `kindle/device/VCMI.sh` | keeps running underneath; the screen lock works; whatever the Kindle draws over the game is put back |

Details below.

## Download

[Releases](../../releases): `vcmi-kindle-<version>.zip`, built by GitHub
Actions (`.github/workflows/kindle.yml`, the only workflow in this fork)
from the tagged source, with a provenance attestation
(`gh attestation verify vcmi-kindle-<version>.zip -R <owner>/vcmi`). Every
push builds it too: the workflow run's artifact.

## Build

With Docker (on an Apple Silicon Mac, OrbStack or Docker Desktop), from the
repository's root:

```sh
kindle/build.sh            # cross-compiles (the first build takes a while)
kindle/build.sh package    # kindle/dist/vcmi/: the game, ready to copy
```

Or without Docker, on Debian trixie (a PC, a VM, a `debian:trixie`
container: what CI does):

```sh
sudo sh kindle/docker/install-deps.sh
kindle/build.sh --native package
```

- `kindle/docker/install-deps.sh`: the ARM hard-float cross compiler and
  every VCMI dependency as Debian's prebuilt armhf packages (the Docker
  image is just this).
- `kindle/build.sh` fetches FBInk (pinned revision) into
  `kindle/third_party/`; `kindle/build-inside.sh` builds it and configures
  VCMI in `kindle/build/` for the game only: no launcher, map editor,
  dedicated server, video, MMAI, Discord, tests or translations; SDL2
  backend; `ENABLE_EINK`.

`package` collects `kindle/dist/vcmi/`: the game, its config and mods,
**every shared library it uses plus Debian's dynamic loader and glibc**
(`lib/`), glibc's text encoding modules (`lib/gconv`), `run.sh`, the
launcher and default settings. The Kindle's own glibc (2.35) is older than
Debian's; the game runs with the bundled loader, so it doesn't matter
(`lib/ld-linux-armhf.so.3 --library-path lib vcmiclient`).

### Releasing

Push a tag `kindle-v<version>` (e.g. `kindle-v0.1.0`): the workflow builds
and publishes the release. (On a fork, Actions must be enabled once in the
repository's Actions tab.)

### Newer VCMI

Merge upstream's `develop` (`git pull https://github.com/vcmi/vcmi.git
develop`). Conflicts can come up in the files listed under "E-ink
behaviour" below, and in `.github/workflows/` (upstream's workflows are
deleted here: keep them deleted, `git rm`).

## Install

Over SSH (or USB: `/mnt/us` is the Kindle's USB drive):

| From | To |
| --- | --- |
| the release zip | `/mnt/us/` (it holds `vcmi/` and `documents/VCMI.sh`) |
| or a build: `kindle/dist/vcmi/` | `/mnt/us/vcmi/`, and its `VCMI.sh` to `/mnt/us/documents/` |
| your Heroes 3 `Data/` (required), `Maps/`, `Mp3/` (music) | `/mnt/us/vcmi/home/data/vcmi/` |

Updating: unzip or copy over the old one (your saves and
settings are in `home/`, which isn't in `dist/`). A running game crashes
when its files are replaced (`/mnt/us` is a FUSE file system); that's fine,
it was quit anyway.

## Play

Start **Heroes III (VCMI)** from the KPP Mods **Apps** tab (or the library).
Hold the Kindle in landscape.

| Touch | In the game |
| --- | --- |
| tap | left click |
| hold still 0.4 s | right button held (Heroes 3's info popups) until you lift |
| drag | drag (e.g. the map) |

The pen works like a finger. Saving needs no keyboard: the name is
`SAVE1`, `SAVE2`, ... (tap an existing save to overwrite it). The power
button works as usual: the screensaver shows; on wake the game is back.
Close other full-screen apps first (e.g. Jobman): one holding the
touchscreen keeps it from the game until it closes.

## How it works

### Display: `kindle/src/EinkPresenter.cpp`

VCMI draws every frame into one 32-bit surface (`ScreenHandler::screen`)
and hands it to `ScreenHandler::updateScreenTexture()`. The patch sends it
to the presenter instead, and SDL's video driver is the off-screen one (no
window system).

- **Resolution.** The game runs at 800x600, Heroes 3's own: every screen
  (battles, towns, dialogs) is made for it. Kindle panels are 4:3 too, so
  it fills the panel exactly: 3.1x on the Scribe (1860x2480), 2.12x on the
  Paperwhite (1272x1696). Nearest neighbour through lookup tables (each
  panel pixel shows one game pixel; some game pixels get one panel pixel
  more), turned 90 degrees (the panel is portrait). `EINK_ROTATE=ccw` turns
  it the other way.
- **Only what changed.** Each frame is compared with the last (`memcmp` per
  row, then the exact columns); only that rectangle is converted to gray
  (Rec. 601 luma), written to the framebuffer and refreshed.
- **One clean step per change.** Changes are held until the picture stops
  changing (no changed frame for 150 ms: a window takes VCMI several frames
  to draw), then refreshed once with GC16 (full quality, no flash). Only
  changes that keep coming for over half a second (dragging the map) are
  shown along the way with GL16, then cleaned up with one GC16 when they
  stop. Not DU: it's faster, but black and white only, and the panel then
  counts those pixels as up to date, so a later GC16 can't fix them.
- **The Scribe's "auto REAGL" off** (FBInk's MTK fast mode): the driver
  doesn't turn big updates into slow REAGL ones through MediaTek's image
  pipeline. Back on when the game exits. `EINK_MODE=normal` keeps it on.
- **The first frame** flashes the whole panel.

### The Kindle UI underneath

The Kindle UI (Xorg and its apps) keeps running: nothing is paused or
killed. It also draws into the framebuffer:

- **Repair.** What the presenter wrote is kept (`shadow`) and compared with
  the framebuffer by a thread (`maintain`): just after each minute the top
  rows (the Kindle redraws its clock there), and every 30 s every 32nd row
  of the panel. Wherever something else drew, the game's pixels are put
  back. (Reading the framebuffer is slow: it isn't cached.)
- **Screen lock.** A thread follows powerd's `goingToScreenSaver` /
  `outOfScreenSaver` events (`lipc-wait-event`, read through a plain pipe:
  a stdio stream would keep the game from exiting). While locked nothing is
  drawn and touches are dropped, so the screensaver shows; a second after
  unlock the whole panel is repainted with one flash.
- **Sleep timer.** The game has the touchscreen, so the Kindle doesn't see
  you're active: touches reset its screensaver timer (powerd's
  `touchScreenSaverTimeout`, at most every 30 s). (Not
  `preventScreenSaver`: it blocks the power button too.)

### Input: `kindle/src/EinkInput.cpp`

A thread reads every touchscreen and pen (`/dev/input/event*` with
multitouch, or X/Y plus a touch button), grabbed so the Kindle UI doesn't
get the touches (a grab another app holds is retried every 3 s), and pushes
SDL mouse events to VCMI's window. The window is 800x600 too, so panel
coordinates are just turned and scaled. The pointer only moves together
with a button (a hover highlight would be one more refresh) and leaves the
screen when the finger lifts. VCMI's own touch mode isn't used: it counts
fingers through SDL's touch devices, which don't know injected events.

### E-ink behaviour: changes in VCMI's source

| File | Change |
| --- | --- |
| `CMakeLists.txt` | option `ENABLE_EINK`: `VCMI_EINK` defined for every target |
| `clientsdl2/CMakeLists.txt` | the presenter and input (`kindle/src`) and FBInk in the SDL2 backend |
| `clientsdl2/render/ScreenHandler.cpp` | frames to the presenter; the idle wait; window and render size 800x600, whatever SDL's off-screen display claims |
| `clientsdl2/media/CAudioBase.cpp` | `VCMI_NO_AUDIO`: audio isn't opened, so sound and music are skipped (no decoding) |
| `client/battle/CreatureAnimation.cpp` | battles: creatures hold still while idle, the active one's outline doesn't pulse, obstacles don't move; attacks, hits, deaths, projectiles, spell effects and fades happen within one frame |
| `client/battle/BattleAnimationClasses.cpp` | a moving unit appears on its destination hex at once; a melee hit comes at once |
| `client/battle/BattleHero.cpp` | the heroes' flags don't wave; their poses are over at once |
| `client/widgets/Images.cpp` | animated images (town buildings, creature portraits) don't animate |
| `client/mapView/MapViewController.cpp` | the map stays still while your hero walks (unless he reaches its edge); enemy heroes aren't followed |
| `client/lobby/SelectionTab.{h,cpp}`, `CSavingScreen.cpp` | saving: nothing preselected, the next free `SAVE<n>` as the name |
| `lib/filesystem/SavegamePath.cpp` | one autosave per game (`Autosave-0`), overwritten, not one per day |

Every change in VCMI's own code checks `VCMI_EINK` (`VCMI_NO_AUDIO` for
audio) at run time, inside `#ifdef VCMI_EINK`: built without
`ENABLE_EINK`, it's VCMI as upstream has it (the checks are a compile-time
`false`).

### Sound

The Kindle has no sound card: Bluetooth audio goes through Amazon's
GStreamer element `mixersink` (to `audiomgrd`). `run.sh` makes a FIFO,
starts `gst-launch-1.0 filesrc ! rawaudioparse ! mixersink` reading it, and
the game's SDL writes its audio there with the "disk" driver (44.1 kHz
16-bit stereo, VCMI's format). The player is restarted if it stops; the
shell holds the FIFO open too, so the game neither blocks nor gets a broken
pipe.

Only when there's something to hear: headphones connected
(`audiomgrd audioOutputConnected`) and the sound or music volume above 0.
Otherwise `VCMI_NO_AUDIO=1`: audio isn't opened at all. Decided when the
game starts: connecting headphones later needs a restart.

### Idle CPU

An idle game uses next to no CPU (about 0.3-0.6% of one core, the minute
clock repair included):

- once the picture has been still for 1.5 s, the time between frames is a
  wait of up to 5 s that any SDL event ends at once (an event watch and a
  condition variable: SDL's own wait polls every millisecond with the
  off-screen driver), not VCMI's 10 frames a second;
- audio is off when nothing would be heard (VCMI would otherwise decode the
  music, about a quarter of a core);
- the repair checks sample the framebuffer, sparsely.

### Launcher and settings

- `kindle/device/VCMI.sh` (in `/mnt/us/documents/`): the Apps tab shortcut. It
  detaches, cleans up screen lock listeners a crashed game left, runs
  `run.sh`, and when the game ends makes sure `preventScreenSaver` is off
  and opens the home screen (redraws the panel).
- `kindle/device/run.sh`: environment (`HOME` and the XDG directories in
  `/mnt/us/vcmi/home`, `GCONV_PATH`, `VCMI_EINK=1`, SDL's off-screen video
  driver), settings, sound, then the game through the bundled loader.
- `kindle/device/settings.json`: the first run's settings (800x600, 10 fps, no
  vsync or intro, instant hero movement, no map animations, battle speed
  6, no dimming behind windows, map dragging, one autosave). `run.sh` adds
  the ones that matter to older settings files.

## Debugging

- Logs: `/var/tmp/vcmi.log` (stdout and stderr) and
  `/mnt/us/vcmi/home/cache/vcmi/VCMI_Client_log.txt`.
- `EINK_DEBUG=1 sh /mnt/us/documents/VCMI.sh`: every refresh, repair, lock
  and unlock, and every 30 s the idle frames and what woke them.
- A hung game: its main thread's stack can be read from
  `/proc/<pid>/mem` and its return addresses looked up with
  `addr2line` on `kindle/build/bin/vcmiclient` (the build isn't
  stripped).

## Licenses

VCMI is GPL-2.0-or-later; FBInk is GPL-3.0-or-later and linked in
statically, so the built game is distributed under GPL-3.0-or-later. The
Kindle port's code is GPL-2.0-or-later, like VCMI.
Heroes of Might and Magic III and its game files belong to their owners.
