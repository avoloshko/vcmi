/*
 * EinkInput.h, part of the VCMI Kindle port (vcmi-kindle): the Kindle's
 * touchscreen and pen as SDL mouse events (see EinkInput.cpp).
 *
 * License: GNU General Public License v2.0 or later (like VCMI).
 */
#pragma once

struct SDL_Window;

namespace eink
{
/// Starts reading the touchscreen and pen (once). The panel is portrait
/// (panelW x panelH), the window landscape (winW x winH); ccw: the picture
/// is turned counter-clockwise.
void startInput(int panelW, int panelH, int winW, int winH, bool ccw);

/// The window mouse events are addressed to.
void setInputWindow(SDL_Window * window);
}
