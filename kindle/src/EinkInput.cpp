/*
 * EinkInput.cpp, part of the VCMI Kindle port (vcmi-kindle).
 *
 * The Kindle's touchscreen and pen, read from evdev (grabbed, so the
 * Kindle UI doesn't get them) in a thread, turned into SDL mouse events
 * for VCMI's window: SDL's video driver is off-screen, so it has no input
 * of its own.
 *
 * Gestures (Heroes 3 is a mouse game; right-click shows info):
 *   tap                      left click
 *   hold still LONG_MS       right button, held until you lift (info popup)
 *   drag                     left button drag (from where it started)
 *
 * While the Kindle's screen is locked (screensaver), touches are dropped.
 * Since the touchscreen is grabbed, the Kindle doesn't see you're active:
 * touches reset its screensaver timer (powerd's touchScreenSaverTimeout,
 * at most every KEEP_AWAKE_MS), so it sleeps after its usual time without
 * any, and the power button works as usual.
 *
 * The pointer only moves together with a button (no hover highlight at
 * touch down: on e-ink that's an extra refresh), and leaves the screen once
 * the finger lifts, so no button stays highlighted.
 *
 * Coordinates: the panel is portrait, the picture landscape (rotated like
 * in EinkPresenter.cpp); the events are in the window's pixels, which is
 * the panel's landscape size, and SDL scales them to VCMI's logical size.
 *
 * License: GNU General Public License v2.0 or later (like VCMI).
 */
#include "EinkInput.h"
#include "EinkPresenter.h"

#include <SDL_events.h>
#include <SDL_timer.h>
#include <SDL_video.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace eink
{
namespace
{
constexpr int LONG_MS = 400;
constexpr int DRAG_PX = 24; // panel pixels before a touch counts as a drag
constexpr uint32_t KEEP_AWAKE_MS = 30000;
constexpr int GRAB_RETRY_MS = 3000;

void keepAwake()
{
	static uint32_t last = 0;
	uint32_t now = SDL_GetTicks();
	if(last && now - last < KEEP_AWAKE_MS)
		return;
	last = now;
	std::thread([] { system("lipc-set-prop com.lab126.powerd touchScreenSaverTimeout 1 >/dev/null 2>&1"); }).detach();
}

#define BIT(arr, n) ((arr)[(n) / 8] & (1 << ((n) % 8)))

struct Device
{
	int fd = -1;
	bool mt = false;
	int xMin = 0, xSpan = 1, yMin = 0, ySpan = 1;
	bool swap = false;
	// state of the frame being read
	int slot = 0, rawX = 0, rawY = 0;
	bool down = false;
	bool grabbed = false; // else another app has it: retried (GRAB_RETRY_MS)
};

struct Config
{
	int panelW, panelH; // portrait
	int winW, winH;     // landscape window
	bool ccw;
	std::atomic<uint32_t> windowID{0};
};

Config * cfg = nullptr;

std::vector<Device> openDevices(int panelW, int panelH)
{
	std::vector<Device> devs;
	for(int i = 0; i < 32; i++)
	{
		char path[32];
		snprintf(path, sizeof path, "/dev/input/event%d", i);
		int fd = open(path, O_RDONLY | O_NONBLOCK);
		if(fd < 0)
			continue;
		uint8_t abs[8] = {}, keys[96] = {};
		ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs);
		ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
		bool mt = BIT(abs, ABS_MT_POSITION_X) && BIT(abs, ABS_MT_POSITION_Y);
		bool xy = BIT(abs, ABS_X) && BIT(abs, ABS_Y);
		bool touch = BIT(keys, BTN_TOUCH);
		// a touchscreen or a pen; not accelerometers and the like
		if(!(mt || (xy && touch)))
		{
			close(fd);
			continue;
		}
		Device d;
		d.fd = fd;
		d.mt = mt;
		input_absinfo ax{}, ay{};
		ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_X : ABS_X), &ax);
		ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_Y : ABS_Y), &ay);
		d.xMin = ax.minimum;
		d.xSpan = std::max(1, ax.maximum - ax.minimum + 1);
		d.yMin = ay.minimum;
		d.ySpan = std::max(1, ay.maximum - ay.minimum + 1);
		d.swap = (d.xSpan > d.ySpan) != (panelW > panelH);
		d.grabbed = ioctl(fd, EVIOCGRAB, 1) == 0;
		bool grabbed = d.grabbed;
		char name[64] = {};
		ioctl(fd, EVIOCGNAME(sizeof name), name);
		fprintf(stderr, "eink: input %s (%s)%s%s\n", path, name, mt ? ", multitouch" : "", grabbed ? ", grabbed" : "");
		devs.push_back(d);
	}
	return devs;
}

/// A device's current point in landscape window pixels.
void toWindow(const Device & d, int & wx, int & wy)
{
	int fx = d.rawX - d.xMin, fy = d.rawY - d.yMin, sx = d.xSpan, sy = d.ySpan;
	if(d.swap)
	{
		std::swap(fx, fy);
		std::swap(sx, sy);
	}
	int px = (int)((long long)fx * cfg->panelW / sx); // portrait panel
	int py = (int)((long long)fy * cfg->panelH / sy);
	// Inverse of the picture's rotation (see EinkPresenter.cpp), scaled
	// from the panel to the window (both landscape now).
	if(!cfg->ccw)
	{
		wx = py * cfg->winW / cfg->panelH;
		wy = (cfg->panelW - 1 - px) * cfg->winH / cfg->panelW;
	}
	else
	{
		wx = (cfg->panelH - 1 - py) * cfg->winW / cfg->panelH;
		wy = px * cfg->winH / cfg->panelW;
	}
}

// The pointer's last position: motion events carry the distance from it
// (VCMI drags the map by it).
int pointerX = -1000, pointerY = -1000;

void pushMotion(int x, int y, uint32_t buttons)
{
	SDL_Event e{};
	e.type = SDL_MOUSEMOTION;
	e.motion.timestamp = SDL_GetTicks();
	e.motion.windowID = cfg->windowID.load();
	e.motion.state = buttons;
	e.motion.x = x;
	e.motion.y = y;
	// (a jump onto or off the screen isn't a drag)
	bool jump = pointerX < 0 || x < 0;
	e.motion.xrel = jump ? 0 : x - pointerX;
	e.motion.yrel = jump ? 0 : y - pointerY;
	pointerX = x;
	pointerY = y;
	SDL_PushEvent(&e);
}

void pushButton(int x, int y, uint8_t button, bool pressed)
{
	SDL_Event e{};
	e.type = pressed ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
	e.button.timestamp = SDL_GetTicks();
	e.button.windowID = cfg->windowID.load();
	e.button.button = button;
	e.button.state = pressed ? SDL_PRESSED : SDL_RELEASED;
	e.button.clicks = 1;
	e.button.x = x;
	e.button.y = y;
	SDL_PushEvent(&e);
}

enum class Gesture
{
	NONE,
	PENDING, // down, not yet a drag or a hold
	DRAG,    // left button down, following
	HOLD,    // right button down
};

void run()
{
	auto devs = openDevices(cfg->panelW, cfg->panelH);
	if(devs.empty())
	{
		fprintf(stderr, "eink: no touchscreen\n");
		return;
	}
	std::vector<pollfd> fds;
	for(auto & d : devs)
		fds.push_back({d.fd, POLLIN, 0});

	Gesture g = Gesture::NONE;
	int startX = 0, startY = 0, lastX = 0, lastY = 0;
	uint32_t downAt = 0;
	bool anyDown = false;

	for(;;)
	{
		// A device another app had grabbed (e.g. Jobman's screen open when
		// the game started): grab it once that app lets go.
		bool ungrabbed = false;
		for(auto & d : devs)
			if(!d.grabbed && !(d.grabbed = ioctl(d.fd, EVIOCGRAB, 1) == 0))
				ungrabbed = true;

		int timeout = g == Gesture::PENDING ? std::max(1, (int)(downAt + LONG_MS - SDL_GetTicks())) : -1;
		if(ungrabbed && (timeout < 0 || timeout > GRAB_RETRY_MS))
			timeout = GRAB_RETRY_MS;
		poll(fds.data(), fds.size(), timeout);

		// Read every device; each complete frame (SYN_REPORT) is a point.
		for(auto & d : devs)
		{
			input_event evs[64];
			ssize_t n;
			while((n = read(d.fd, evs, sizeof evs)) > 0)
			{
				for(int i = 0; i < n / (int)sizeof(input_event); i++)
				{
					const input_event & ev = evs[i];
					if(ev.type == EV_ABS)
					{
						if(ev.code == ABS_MT_SLOT)
							d.slot = ev.value;
						else if(d.slot == 0 && ev.code == ABS_MT_TRACKING_ID)
							d.down = ev.value >= 0;
						else if(d.slot == 0 && ev.code == ABS_MT_POSITION_X)
							d.rawX = ev.value;
						else if(d.slot == 0 && ev.code == ABS_MT_POSITION_Y)
							d.rawY = ev.value;
						else if(!d.mt && ev.code == ABS_X)
							d.rawX = ev.value;
						else if(!d.mt && ev.code == ABS_Y)
							d.rawY = ev.value;
					}
					else if(ev.type == EV_KEY && ev.code == BTN_TOUCH)
						d.down = ev.value != 0;
					else if(ev.type == EV_SYN && ev.code == SYN_REPORT)
					{
						if(isLocked())
						{
							// the screensaver is up: not for the game
							if(g == Gesture::DRAG)
								pushButton(lastX, lastY, SDL_BUTTON_LEFT, false);
							else if(g == Gesture::HOLD)
								pushButton(lastX, lastY, SDL_BUTTON_RIGHT, false);
							anyDown = false;
							g = Gesture::NONE;
							continue;
						}
						int x, y;
						toWindow(d, x, y);
						if(d.down && !anyDown)
						{
							// touch down: decide later (tap, hold or drag)
							keepAwake();
							anyDown = true;
							g = Gesture::PENDING;
							downAt = SDL_GetTicks();
							startX = lastX = x;
							startY = lastY = y;
						}
						else if(d.down && anyDown)
						{
							lastX = x;
							lastY = y;
							int dx = x - startX, dy = y - startY;
							int far = DRAG_PX * cfg->winW / cfg->panelH;
							if(g == Gesture::PENDING && dx * dx + dy * dy > far * far)
							{
								g = Gesture::DRAG;
								pushMotion(startX, startY, 0);
								pushButton(startX, startY, SDL_BUTTON_LEFT, true);
							}
							if(g == Gesture::DRAG)
								pushMotion(x, y, SDL_BUTTON_LMASK);
						}
						else if(!d.down && anyDown)
						{
							anyDown = false;
							if(g == Gesture::PENDING)
							{
								pushMotion(startX, startY, 0);
								pushButton(startX, startY, SDL_BUTTON_LEFT, true);
								pushButton(startX, startY, SDL_BUTTON_LEFT, false);
							}
							else if(g == Gesture::DRAG)
								pushButton(lastX, lastY, SDL_BUTTON_LEFT, false);
							else if(g == Gesture::HOLD)
								pushButton(lastX, lastY, SDL_BUTTON_RIGHT, false);
							pushMotion(-1000, -1000, 0); // off the screen: nothing stays highlighted
							g = Gesture::NONE;
						}
					}
				}
			}
		}

		// Held still long enough: right button (Heroes 3's info popup).
		if(g == Gesture::PENDING && SDL_GetTicks() - downAt >= (uint32_t)LONG_MS)
		{
			g = Gesture::HOLD;
			pushMotion(startX, startY, 0);
			pushButton(startX, startY, SDL_BUTTON_RIGHT, true);
		}
	}
}
}

void startInput(int panelW, int panelH, int winW, int winH, bool ccw)
{
	if(cfg)
		return;
	cfg = new Config{panelW, panelH, winW, winH, ccw};
	std::thread(run).detach();
}

void setInputWindow(SDL_Window * window)
{
	if(cfg && window)
		cfg->windowID = SDL_GetWindowID(window);
}
}
