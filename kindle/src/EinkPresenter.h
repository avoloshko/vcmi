/*
 * EinkPresenter.h, part of the VCMI Kindle port (vcmi-kindle).
 *
 * Shows VCMI's frames on a Kindle e-ink panel: straight into the Linux
 * framebuffer, refreshed with FBInk. Enabled with VCMI_EINK=1 (run.sh);
 * otherwise VCMI presents through SDL as usual.
 *
 * License: GNU General Public License v2.0 or later (like VCMI).
 */
#pragma once

struct SDL_Surface;
struct SDL_Window;

namespace eink
{
/// VCMI_EINK is set and the framebuffer could be opened.
bool enabled();

/// The game's resolution: 800x600, Heroes 3's own (every screen is made for
/// it), which the presenter scales to fill the panel (a 4:3 Kindle panel
/// exactly: 3.1x on the Scribe, 2.12x on the Paperwhite). False when not
/// enabled.
bool gameResolution(int & width, int & height);

/// A finished frame (VCMI's 32-bit screen surface): shows what changed.
/// `window`: VCMI's (off-screen) window, for the touch input's events.
void present(const SDL_Surface * screen, SDL_Window * window);

/// Between frames (not holding VCMI's interface lock): once the picture
/// has been still for a while, waits for input or a message from the game
/// (SDL events) for up to a second instead of a frame's time, so an idle
/// game uses next to no CPU.
void idleWait();

/// The Kindle's screen is locked (screensaver): nothing is drawn, touches
/// are dropped.
bool isLocked();
}
