/*
 * EinkPresenter.cpp, part of the VCMI Kindle port (vcmi-kindle).
 *
 * VCMI draws each frame into one 32-bit surface (ScreenHandler::screen) at
 * its logical resolution. Here, every frame:
 *
 *  1. The changed rows and columns are found by comparing with the
 *     previous frame (memcmp per row, then the exact columns).
 *  2. Only that rectangle is converted to gray and written into the
 *     framebuffer, turned (the panel is portrait, the game landscape) and
 *     scaled to fill the panel (layout(): 800x600 fills a 4:3 Kindle panel
 *     exactly, 3.1x on the Scribe, 2.12x on the Paperwhite).
 *  3. Changes are held until the picture stops changing (no changed frame
 *     for QUIET_MS, longer than the time between frames), then shown with
 *     one GC16 (full quality) refresh: a window, however many frames VCMI
 *     takes to draw it, appears in one clean step. Only changes that keep
 *     coming for longer than LONG_MS (dragging the map) are shown along the
 *     way, with GL16 (fast grayscale) at most every REFRESH_MS; the GC16
 *     refresh once they stop covers everything they touched.
 *
 * Fast mode (the default; EINK_MODE=normal turns it off): the Kindle
 * Scribe's driver doesn't turn big updates into slow REAGL ones (its "auto
 * REAGL", which goes through MediaTek's image pipeline).
 *
 * (Not DU, though it's faster: it shows black and white only, and the
 * panel then counts those pixels as up to date, so a later partial GC16
 * leaves them black and white; only a flashing full refresh would fix
 * them.)
 *
 * The very first frame is a flashing full refresh.
 *
 * The Kindle UI keeps running and may draw into the framebuffer too (its
 * clock, the screensaver, its home screen after unlock). So:
 *  - What was written to the panel is kept (`shadow`) and compared with the
 *    framebuffer: wherever something else drew, it's put back and
 *    refreshed. Reading the framebuffer is slow (it isn't cached: a whole
 *    Scribe panel takes a quarter of a second), so only every
 *    SAMPLE_ROWS-th row is compared every REPAIR_MS, and just after each
 *    minute every CLOCK_SAMPLE_ROWS-th of the top CLOCK_ROWS (where the
 *    Kindle redraws its clock); only when one differs is all of it.
 *  - The screen lock is followed (lipc-wait-event, a thread): while locked
 *    nothing is drawn (the screensaver shows) and touches are dropped;
 *    after unlock, once the Kindle is done redrawing, the whole panel is
 *    repainted with a flash.
 * Both happen in a thread of their own (`maintain`): when nothing changes,
 * VCMI doesn't render frames at all. A mutex keeps it and present() apart.
 *
 * Idle: once the picture has been still for IDLE_AFTER_MS, the time between
 * frames becomes a wait for SDL events (touches, messages from the game) of
 * up to IDLE_FRAME_MS (idleWait), instead of 10 frames a second.
 *
 * Touch input: EinkInput.cpp, started with the first frame.
 *
 * Environment: VCMI_EINK=1 enables it; EINK_ROTATE=ccw turns the picture
 * the other way; EINK_DEBUG=1 logs refreshes to stderr.
 *
 * License: GNU General Public License v2.0 or later (like VCMI).
 */
#include "EinkPresenter.h"
#include "EinkInput.h"

#include <SDL_surface.h>
#include <SDL_video.h>

#include <SDL_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <csignal>
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" {
#include "fbink.h"
}

namespace eink
{
namespace
{
constexpr int REFRESH_MS = 120;
constexpr int QUIET_MS = 150; // no changed frame for this long: the picture is done
constexpr int LONG_MS = 500;  // changing for longer: show progress along the way
constexpr int REPAIR_MS = 30000;     // how often the framebuffer is checked
constexpr int SAMPLE_ROWS = 32;      // (every 32nd row: anything drawn spans more)
constexpr int CLOCK_ROWS = 128;      // the Kindle's clock: at the top (portrait)
constexpr int CLOCK_SAMPLE_ROWS = 8;
constexpr int CLOCK_CHECK_MS = 1500; // after the minute: the Kindle's clock is redrawn by then
constexpr int UNLOCK_REPAINT_MS = 1000; // after unlock, the Kindle redraws first
constexpr int IDLE_AFTER_MS = 1500;
constexpr int IDLE_FRAME_MS = 5000; // (an event wakes it at once)

struct Rect
{
	int x1 = 0, y1 = 0, x2 = -1, y2 = -1; // inclusive; empty if x2 < x1

	bool empty() const { return x2 < x1; }
	void add(const Rect & r)
	{
		if(r.empty())
			return;
		if(empty())
		{
			*this = r;
			return;
		}
		x1 = std::min(x1, r.x1);
		y1 = std::min(y1, r.y1);
		x2 = std::max(x2, r.x2);
		y2 = std::max(y2, r.y2);
	}
};

using Clock = std::chrono::steady_clock;

struct State
{
	bool tried = false;
	bool ok = false;
	bool debug = false;
	bool ccw = false;
	bool fast = true;

	// framebuffer
	int fbfd = -1;
	uint8_t * map = nullptr;
	size_t mapLen = 0;
	int fbW = 0, fbH = 0, stride = 0;

	// FBInk
	int fbinkFd = -1;
	FBInkConfig cfg{};

	// frames (logical resolution) and where they go on the panel (layout())
	int lw = 0, lh = 0, picW = 0, picH = 0, offX = 0, offY = 0;
	std::vector<int> colSrc, rowSrc;  // panel column -> frame row, panel row -> frame column
	std::vector<int> colFirst, colLast, rowFirst, rowLast; // and back
	std::vector<uint8_t> gray;        // blit()'s scratch
	std::vector<uint32_t> prev; // the last frame, to diff against
	std::vector<uint8_t> shadow; // what was written to the panel (fbW x fbH)
	bool first = true;

	// the Kindle's screen lock (set by the lipc thread)
	std::atomic<bool> locked{false};
	std::atomic<bool> unlocked{false}; // just unlocked: repaint soon
	Clock::time_point unlockedAt{};
	Clock::time_point lastRepair{};
	std::mutex lock; // the framebuffer, shadow and schedule: present() vs maintain()

	// refresh scheduling, in logical coordinates
	Rect pending;   // changed, not refreshed yet
	Rect unsettled; // shown with GL16 along the way, since the last GC16
	Clock::time_point start = Clock::now();
	Clock::time_point lastRefresh{};
	Clock::time_point lastChange{};
	Clock::time_point runSince{}; // the current run of changes started
};

// Never destroyed: the threads (input, lock, maintain) may still use it
// while the program exits.
State & st = *new State;

int msSince(Clock::time_point t)
{
	return (int)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}

void watchLock();
void maintain();
extern std::mutex maintainLock;
extern std::condition_variable maintainWake;

bool init()
{
	st.tried = true;
	const char * env = getenv("VCMI_EINK");
	if(!env || !*env || !strcmp(env, "0"))
		return false;
	st.debug = getenv("EINK_DEBUG") != nullptr;
	const char * rot = getenv("EINK_ROTATE");
	st.ccw = rot && !strcmp(rot, "ccw");
	const char * mode = getenv("EINK_MODE");
	st.fast = !(mode && !strcmp(mode, "normal"));

	st.fbfd = open("/dev/fb0", O_RDWR);
	if(st.fbfd < 0)
	{
		perror("eink: /dev/fb0");
		return false;
	}
	fb_var_screeninfo var{};
	fb_fix_screeninfo fix{};
	if(ioctl(st.fbfd, FBIOGET_VSCREENINFO, &var) < 0 || ioctl(st.fbfd, FBIOGET_FSCREENINFO, &fix) < 0)
	{
		perror("eink: screen info");
		return false;
	}
	if(var.bits_per_pixel != 8)
	{
		fprintf(stderr, "eink: %u bpp framebuffer not supported (8 only)\n", var.bits_per_pixel);
		return false;
	}
	st.fbW = (int)var.xres;
	st.fbH = (int)var.yres;
	st.stride = (int)fix.line_length;
	st.mapLen = fix.smem_len;
	void * m = mmap(nullptr, st.mapLen, PROT_READ | PROT_WRITE, MAP_SHARED, st.fbfd, 0);
	if(m == MAP_FAILED)
	{
		perror("eink: mmap");
		return false;
	}
	st.map = static_cast<uint8_t *>(m);

	st.fbinkFd = fbink_open();
	st.cfg.is_quiet = true;
	if(st.fbinkFd < 0 || fbink_init(st.fbinkFd, &st.cfg) < 0)
	{
		fprintf(stderr, "eink: FBInk init failed\n");
		return false;
	}
	st.shadow.assign((size_t)st.fbW * st.fbH, 0);
	std::thread(watchLock).detach();
	std::thread(maintain).detach();
	if(st.fast)
	{
		// (Harmless on Kindles without it.) The setting is the driver's, for
		// everyone: back to normal when the game exits.
		fbink_mtk_toggle_auto_reagl(st.fbinkFd, false);
		atexit([] { fbink_mtk_toggle_auto_reagl(st.fbinkFd, true); });
	}
	fprintf(stderr, "eink: framebuffer %dx%d, stride %d, %s mode\n", st.fbW, st.fbH, st.stride, st.fast ? "fast" : "normal");
	return true;
}

/// The visible part of the framebuffer (the Kindle UI may pan between two
/// buffers).
uint8_t * screenBase()
{
	fb_var_screeninfo var{};
	if(ioctl(st.fbfd, FBIOGET_VSCREENINFO, &var) < 0)
		return st.map;
	size_t base = (size_t)var.yoffset * st.stride + var.xoffset;
	return base + (size_t)st.fbH * st.stride <= st.mapLen ? st.map + base : st.map;
}

/// Fits the frames (lw x lh, landscape) into the panel (portrait): turned,
/// scaled to fill it (not necessarily by a whole factor: Heroes 3's 800x600
/// fills a 4:3 panel exactly, e.g. 3.1x on the Kindle Scribe, 2.12x on the
/// Paperwhite), centered. Nearest neighbour: each panel pixel shows one game
/// pixel (some game pixels get one more panel pixel than others), no blur.
void layout()
{
	double s = std::min((double)st.fbW / st.lh, (double)st.fbH / st.lw);
	st.picW = std::min(st.fbW, (int)(st.lh * s + 0.5));
	st.picH = std::min(st.fbH, (int)(st.lw * s + 0.5));
	st.offX = (st.fbW - st.picW) / 2;
	st.offY = (st.fbH - st.picH) / 2;
	// panel column -> frame row, panel row -> frame column (-1: margin)
	st.colSrc.assign(st.fbW, -1);
	st.rowSrc.assign(st.fbH, -1);
	for(int i = 0; i < st.picW; i++)
	{
		int f = std::min(st.lh - 1, (int)(i * st.lh / (double)st.picW));
		st.colSrc[st.offX + i] = st.ccw ? f : st.lh - 1 - f;
	}
	for(int i = 0; i < st.picH; i++)
	{
		int f = std::min(st.lw - 1, (int)(i * st.lw / (double)st.picH));
		st.rowSrc[st.offY + i] = st.ccw ? st.lw - 1 - f : f;
	}
	// and back: frame row -> panel columns, frame column -> panel rows
	st.colFirst.assign(st.lh, st.fbW);
	st.colLast.assign(st.lh, -1);
	st.rowFirst.assign(st.lw, st.fbH);
	st.rowLast.assign(st.lw, -1);
	for(int px = 0; px < st.fbW; px++)
		if(int f = st.colSrc[px]; f >= 0)
		{
			st.colFirst[f] = std::min(st.colFirst[f], px);
			st.colLast[f] = std::max(st.colLast[f], px);
		}
	for(int py = 0; py < st.fbH; py++)
		if(int f = st.rowSrc[py]; f >= 0)
		{
			st.rowFirst[f] = std::min(st.rowFirst[f], py);
			st.rowLast[f] = std::max(st.rowLast[f], py);
		}
}

/// A frame rectangle in panel coordinates (x, y, w, h).
void toPanel(const Rect & r, int & x, int & y, int & w, int & h)
{
	int x1 = st.fbW, x2 = -1, y1 = st.fbH, y2 = -1;
	for(int f : {r.y1, r.y2})
	{
		x1 = std::min(x1, st.colFirst[f]);
		x2 = std::max(x2, st.colLast[f]);
	}
	for(int f : {r.x1, r.x2})
	{
		y1 = std::min(y1, st.rowFirst[f]);
		y2 = std::max(y2, st.rowLast[f]);
	}
	x = x1;
	y = y1;
	w = x2 - x1 + 1;
	h = y2 - y1 + 1;
}

/// Writes a rectangle of the frame into the framebuffer (and the shadow):
/// gray, scaled, turned.
void blit(const uint32_t * px, int pitchPx, const Rect & r)
{
	// the rectangle in gray, once; by frame column (a panel row shows one
	// frame column)
	int rw = r.x2 - r.x1 + 1, rh = r.y2 - r.y1 + 1;
	std::vector<uint8_t> & gray = st.gray;
	gray.resize((size_t)rw * rh);
	for(int y = 0; y < rh; y++)
	{
		const uint32_t * row = px + (size_t)(r.y1 + y) * pitchPx + r.x1;
		for(int x = 0; x < rw; x++)
		{
			uint32_t c = row[x];
			// ARGB8888: Rec. 601 luma
			gray[(size_t)x * rh + y] = (uint8_t)((((c >> 16) & 0xff) * 77 + ((c >> 8) & 0xff) * 150 + (c & 0xff) * 29) >> 8);
		}
	}
	// the panel pixels it covers, each from its frame pixel
	int x, y, w, h;
	toPanel(r, x, y, w, h);
	uint8_t * fb = screenBase();
	for(int py = y; py < y + h; py++)
	{
		const uint8_t * src = gray.data() + (size_t)(st.rowSrc[py] - r.x1) * rh; // panel row -> frame column
		uint8_t * d = fb + (size_t)py * st.stride;
		uint8_t * sh = st.shadow.data() + (size_t)py * st.fbW;
		for(int pxl = x; pxl < x + w; pxl++)
			d[pxl] = sh[pxl] = src[st.colSrc[pxl] - r.y1]; // panel column -> frame row
	}
}

void refreshPanel(int x, int y, int w, int h, WFM_MODE_INDEX_T mode, bool flash)
{
	FBInkConfig c = st.cfg;
	c.wfm_mode = mode;
	c.is_flashing = flash;
	fbink_refresh(st.fbinkFd, (uint32_t)y, (uint32_t)x, (uint32_t)w, (uint32_t)h, &c);
}

/// Copies the shadow back over a part of the framebuffer (panel rows y1..y2,
/// columns x1..x2).
void restore(int x1, int y1, int x2, int y2)
{
	uint8_t * fb = screenBase();
	for(int y = y1; y <= y2; y++)
		memcpy(fb + (size_t)y * st.stride + x1, st.shadow.data() + (size_t)y * st.fbW + x1, x2 - x1 + 1);
}

/// Does every `step`-th of the first `rows` rows of the framebuffer match
/// what was written?
bool looksIntact(int rows, int step)
{
	uint8_t * fb = screenBase();
	for(int y = 0; y < std::min(rows, st.fbH); y += step)
		if(memcmp(fb + (size_t)y * st.stride, st.shadow.data() + (size_t)y * st.fbW, st.fbW))
			return false;
	return true;
}

/// Milliseconds into the current minute (wall clock).
int msIntoMinute()
{
	timespec ts{};
	clock_gettime(CLOCK_REALTIME, &ts);
	return (int)(ts.tv_sec % 60) * 1000 + (int)(ts.tv_nsec / 1000000);
}

/// Wherever the framebuffer isn't what was written (the Kindle UI drew):
/// put it back. `clockOnly`: just the Kindle clock's strip is looked at
/// first.
void repair(bool clockOnly)
{
	if(clockOnly ? looksIntact(CLOCK_ROWS, CLOCK_SAMPLE_ROWS) : looksIntact(st.fbH, SAMPLE_ROWS))
		return;
	uint8_t * fb = screenBase();
	int x1 = st.fbW, y1 = st.fbH, x2 = -1, y2 = -1;
	int rows = clockOnly ? std::min(CLOCK_ROWS, st.fbH) : st.fbH; // (the clock: just its strip)
	for(int y = 0; y < rows; y++)
	{
		const uint8_t * a = fb + (size_t)y * st.stride;
		const uint8_t * b = st.shadow.data() + (size_t)y * st.fbW;
		if(!memcmp(a, b, st.fbW))
			continue;
		int l = 0, r = st.fbW - 1;
		while(a[l] == b[l])
			l++;
		while(a[r] == b[r])
			r--;
		x1 = std::min(x1, l);
		x2 = std::max(x2, r);
		y1 = std::min(y1, y);
		y2 = y;
	}
	if(x2 < 0)
		return;
	restore(x1, y1, x2, y2);
	refreshPanel(x1, y1, x2 - x1 + 1, y2 - y1 + 1, WFM_GC16, false);
	if(st.debug)
		fprintf(stderr, "eink: %7d ms  repaired %dx%d at %d,%d (drawn over)\n", msSince(st.start), x2 - x1 + 1, y2 - y1 + 1, x1, y1);
}

/// Follows the Kindle's screen lock (powerd's events, through
/// lipc-wait-event). Not on a Kindle: the thread just ends.
///
/// Read with read() on a plain pipe, not popen()/fgets(): a stdio stream
/// keeps its lock while a thread waits in fgets(), and exit() flushes every
/// stream, waiting for that lock forever: the game would hang on quit.
void watchLock()
{
	int fds[2];
	if(pipe(fds) < 0)
		return;
	pid_t child = fork();
	if(child < 0)
	{
		close(fds[0]);
		close(fds[1]);
		return;
	}
	if(child == 0)
	{
		dup2(fds[1], 1);
		close(fds[0]);
		close(fds[1]);
		int devnull = open("/dev/null", O_WRONLY);
		if(devnull >= 0)
			dup2(devnull, 2);
		execlp("lipc-wait-event", "lipc-wait-event", "-m", "com.lab126.powerd", "goingToScreenSaver,outOfScreenSaver", (char *)nullptr);
		_exit(127);
	}
	close(fds[1]);
	// It would outlive the game otherwise.
	static pid_t watcher;
	watcher = child;
	atexit([] { kill(watcher, SIGTERM); });
	std::string pending;
	char buf[256];
	ssize_t n;
	while((n = read(fds[0], buf, sizeof buf)) > 0)
	{
		pending.append(buf, n);
		size_t eol;
		while((eol = pending.find('\n')) != std::string::npos)
		{
			std::string line = pending.substr(0, eol);
			pending.erase(0, eol + 1);
			if(!line.compare(0, 18, "goingToScreenSaver"))
			{
				st.locked = true;
				if(st.debug)
					fprintf(stderr, "eink: %7d ms  locked\n", msSince(st.start));
			}
			else if(!line.compare(0, 16, "outOfScreenSaver"))
			{
				st.unlockedAt = Clock::now();
				st.unlocked = true;
				st.locked = false;
				maintainWake.notify_one();
				if(st.debug)
					fprintf(stderr, "eink: %7d ms  unlocked\n", msSince(st.start));
			}
		}
	}
	close(fds[0]);
}

/// Puts the game back on the panel when the Kindle UI drew over it: the
/// whole of it after unlock, otherwise wherever the framebuffer differs.
// maintain() sleeps on this until its next check is due; watchLock() wakes
// it on unlock.
std::mutex maintainLock;
std::condition_variable maintainWake;

void maintain()
{
	int clockChecked = -1; // the minute (of the hour) last checked after
	int sleepMs = REPAIR_MS;
	for(;;)
	{
		{
			std::unique_lock l(maintainLock);
			maintainWake.wait_for(l, std::chrono::milliseconds(std::max(50, sleepMs)));
		}
		std::scoped_lock guard(st.lock);
		sleepMs = REPAIR_MS;
		if(st.locked || st.first || st.lw == 0)
			continue;
		if(st.unlocked)
		{
			int left = UNLOCK_REPAINT_MS - msSince(st.unlockedAt);
			if(left > 0)
			{
				sleepMs = left;
				continue;
			}
			st.unlocked = false;
			restore(0, 0, st.fbW - 1, st.fbH - 1);
			refreshPanel(0, 0, st.fbW, st.fbH, WFM_GC16, true);
			st.lastRefresh = st.lastRepair = Clock::now();
			if(st.debug)
				fprintf(stderr, "eink: %7d ms  repainted after unlock\n", msSince(st.start));
			continue;
		}
		timespec ts{};
		clock_gettime(CLOCK_REALTIME, &ts);
		int minute = (int)((ts.tv_sec / 60) % 60);
		int m = msIntoMinute();
		bool clockTime = m >= CLOCK_CHECK_MS && clockChecked != minute;
		if(clockTime || msSince(st.lastRepair) >= REPAIR_MS)
		{
			// (not while the game's own changes are on their way: soon)
			if(!st.pending.empty() || !st.unsettled.empty())
			{
				sleepMs = 1000;
				continue;
			}
			bool regular = msSince(st.lastRepair) >= REPAIR_MS;
			if(clockTime)
				clockChecked = minute;
			if(regular)
				st.lastRepair = Clock::now();
			repair(!regular);
		}
		// next: the regular check, or just after the next minute
		int toClock = m < CLOCK_CHECK_MS ? CLOCK_CHECK_MS - m : 60000 - m + CLOCK_CHECK_MS;
		sleepMs = std::min(REPAIR_MS - msSince(st.lastRepair), toClock);
	}
}

void refresh(const Rect & r, WFM_MODE_INDEX_T mode, bool flash)
{
	int x, y, w, h;
	toPanel(r, x, y, w, h);
	FBInkConfig c = st.cfg;
	c.wfm_mode = mode;
	c.is_flashing = flash;
	fbink_refresh(st.fbinkFd, (uint32_t)y, (uint32_t)x, (uint32_t)w, (uint32_t)h, &c);
	if(st.debug)
		fprintf(stderr, "eink: %7d ms  %s%s %dx%d at %d,%d\n", msSince(st.start), mode == WFM_GC16 ? "GC16" : mode == WFM_DU ? "DU" : "GL16", flash ? " flash" : "", w, h, x, y);
}

/// The rectangle that differs from the previous frame.
Rect diff(const uint32_t * px, int pitchPx)
{
	Rect r;
	for(int y = 0; y < st.lh; y++)
	{
		const uint32_t * a = px + (size_t)y * pitchPx;
		const uint32_t * b = st.prev.data() + (size_t)y * st.lw;
		if(!memcmp(a, b, st.lw * 4))
			continue;
		int x1 = 0, x2 = st.lw - 1;
		while(a[x1] == b[x1])
			x1++;
		while(a[x2] == b[x2])
			x2--;
		r.add(Rect{x1, y, x2, y});
	}
	return r;
}
}

bool enabled()
{
	if(!st.tried)
		st.ok = init();
	return st.ok;
}

bool gameResolution(int & width, int & height)
{
	if(!enabled())
		return false;
	// Heroes 3's own size: every screen (battles, towns, dialogs) is made
	// for it; layout() scales it to fill the panel.
	width = 800;
	height = 600;
	return true;
}

namespace
{
// Waking the idle wait: SDL calls this for every event any thread adds
// (touches, the game's messages, timers). SDL_WaitEventTimeout would poll
// instead: with the off-screen video driver it checks every millisecond.
std::mutex wakeLock;
std::condition_variable wake;
uint64_t events = 0;

int SDLCALL onEvent(void *, SDL_Event *)
{
	{
		std::scoped_lock l(wakeLock);
		events++;
	}
	wake.notify_one();
	return 1;
}

/// Sleeps until an SDL event is added or `ms` pass; at once if one is
/// already queued.
void waitForEvent(int ms)
{
	static bool watching = false;
	if(!watching)
	{
		SDL_AddEventWatch(onEvent, nullptr);
		watching = true;
	}
	std::unique_lock l(wakeLock);
	uint64_t seen = events;
	if(SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) > 0)
		return;
	wake.wait_for(l, std::chrono::milliseconds(ms), [&] { return events != seen; });
}
}

bool isLocked()
{
	return st.ok && st.locked;
}

void idleWait()
{
	if(!enabled())
		return;
	bool still = st.pending.empty() && st.unsettled.empty() && !st.unlocked && msSince(st.lastChange) >= IDLE_AFTER_MS;
	static int frames, waits, woken, lastType;
	static Clock::time_point since = Clock::now();
	frames++;
	if(still || st.locked)
	{
		auto t = Clock::now();
		waitForEvent(IDLE_FRAME_MS); // (the event stays queued for VCMI)
		waits++;
		if(msSince(t) < IDLE_FRAME_MS - 50)
		{
			woken++;
			SDL_Event e;
			if(SDL_PeepEvents(&e, 1, SDL_PEEKEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) == 1)
				lastType = e.type;
		}
	}
	if(st.debug && msSince(since) >= 30000)
	{
		fprintf(stderr, "eink: %7d ms  last 30 s or so: %d frames, %d idle waits, %d woken early (last event 0x%x)\n", msSince(st.start), frames, waits, woken, lastType);
		frames = waits = woken = lastType = 0;
		since = Clock::now();
	}
}

void present(const SDL_Surface * screen, SDL_Window * window)
{
	if(!enabled() || !screen || screen->format->BytesPerPixel != 4)
		return;
	if(window)
	{
		int ww = 0, wh = 0;
		SDL_GetWindowSize(window, &ww, &wh);
		startInput(st.fbW, st.fbH, ww, wh, st.ccw);
		setInputWindow(window);
	}
	const auto * px = static_cast<const uint32_t *>(screen->pixels);
	int pitchPx = screen->pitch / 4;

	std::scoped_lock guard(st.lock);

	// Locked: the screensaver is up; draw nothing (the frames are caught up
	// with after unlock: maintain()).
	if(st.locked)
		return;

	if(screen->w != st.lw || screen->h != st.lh)
	{
		// New logical size: fit it in the panel.
		st.lw = screen->w;
		st.lh = screen->h;
		layout();
		st.prev.assign((size_t)st.lw * st.lh, 0);
		st.first = true;
		fprintf(stderr, "eink: frames %dx%d, on the panel %dx%d at %d,%d\n", st.lw, st.lh, st.picW, st.picH, st.offX, st.offY);
	}

	Rect changed = st.first ? Rect{0, 0, st.lw - 1, st.lh - 1} : diff(px, pitchPx);
	if(!changed.empty())
	{
		blit(px, pitchPx, changed);
		for(int y = changed.y1; y <= changed.y2; y++)
			memcpy(&st.prev[(size_t)y * st.lw + changed.x1], px + (size_t)y * pitchPx + changed.x1, (changed.x2 - changed.x1 + 1) * 4);
		if(st.pending.empty() && st.unsettled.empty())
			st.runSince = Clock::now();
		st.pending.add(changed);
		st.lastChange = Clock::now();
	}

	if(st.first)
	{
		// The whole panel, flashing: the margins around the picture (if
		// it doesn't fill the panel) black, whatever was there before.
		uint8_t * fb = screenBase();
		for(uint8_t * buf : {fb, st.shadow.data()})
		{
			int stride = buf == fb ? st.stride : st.fbW;
			for(int y = 0; y < st.fbH; y++)
			{
				uint8_t * row = buf + (size_t)y * stride;
				bool inY = y >= st.offY && y < st.offY + st.picH;
				if(!inY)
					memset(row, 0, st.fbW);
				else
				{
					memset(row, 0, st.offX);
					memset(row + st.offX + st.picW, 0, st.fbW - st.offX - st.picW);
				}
			}
		}
		FBInkConfig c = st.cfg;
		c.wfm_mode = WFM_GC16;
		c.is_flashing = true;
		fbink_refresh(st.fbinkFd, 0, 0, (uint32_t)st.fbW, (uint32_t)st.fbH, &c);
		st.first = false;
		st.pending = Rect{};
		st.unsettled = Rect{};
		st.lastRefresh = st.lastRepair = Clock::now();
		return;
	}



	bool changing = !st.pending.empty() || !st.unsettled.empty();
	if(changing && msSince(st.lastChange) >= QUIET_MS)
	{
		// The picture is done: one clean step, over everything changed.
		Rect r = st.pending;
		r.add(st.unsettled);
		refresh(r, WFM_GC16, false);
		st.pending = Rect{};
		st.unsettled = Rect{};
		st.lastRefresh = Clock::now();
	}
	else if(!st.pending.empty() && msSince(st.runSince) >= LONG_MS && msSince(st.lastRefresh) >= REFRESH_MS)
	{
		// Still changing after a while (dragging the map): show it so far.
		refresh(st.pending, WFM_GL16, false);
		st.unsettled.add(st.pending);
		st.pending = Rect{};
		st.lastRefresh = Clock::now();
	}
}
}
