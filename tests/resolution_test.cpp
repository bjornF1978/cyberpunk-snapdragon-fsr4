// Tests the hidden maximum without the game. This program has two functions that begin with the same bytes as the game's
// own, lets resolution.cpp find and change them, and then calls them the way the game does.
// Run with: test.ps1 resolution
#include "../src/dll/mod.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>

// The rest of the mod, as little as needed.
static bool framedWindow = false, xess = true;
bool testMode() { return false; }
void logLine(const char *format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	printf("     ");
	vprintf(format, arguments);
	printf("\n");
	va_end(arguments);
}
namespace settings {
std::atomic<int> maxInternal{kOff};
bool gameIsFramedWindow() { return framedWindow; }
bool gameUsesXess() { return xess; }
}
static Size screenNow{};
namespace window {
void readSettings() {}
Size screen() { return screenNow; }
}

// What the game's functions do: one gives the chosen size, the other stores it.
static Size stored{};
static UINT64 readStored(int *width, int *height, int)
{
	*width = stored.w;
	*height = stored.h;
	return 1;
}
static UINT64 writeStored(int width, int height, int)
{
	stored = {width, height};
	return 1;
}

// The game's first 54 bytes (they read two addresses, here the 8 bytes after the function), then everything they saved is
// put back and the function above takes over.
#define BEGINNING(stack, a, b, c, d, e, f, g, h, i) \
	0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8B, 0xEC, 0x48, \
	0x83, 0xEC, stack, 0x48, 0x8B, 0x3D, 58, 0, 0, 0, a, b, c, 0x48, 0x8B, 0x1D, 48, 0, 0, 0, d, e, f, g, h, i
#define END(stack) \
	0x48, 0x83, 0xC4, stack, 0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C, 0x5D, 0x48, 0x8B, 0x7C, 0x24, 0x18, 0x48, 0x8B, 0x74, 0x24, 0x10, 0x48, 0x8B, 0x5C, 0x24, 0x08, \
	0xFF, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
#pragma section(".text")
__declspec(allocate(".text")) extern const unsigned char gameRead[] = {BEGINNING(0x70, 0x45, 0x8B, 0xF8, 0x4C, 0x8B, 0xE2, 0x4C, 0x8B, 0xE9), END(0x70)};
__declspec(allocate(".text")) extern const unsigned char gameWrite[] = {BEGINNING(0x60, 0x41, 0x8B, 0xF0, 0x44, 0x8B, 0xF2, 0x44, 0x8B, 0xF9), END(0x60)};

template <class Function> static void aim(const unsigned char *code, size_t size, Function target)
{
	DWORD before;
	auto *place = const_cast<unsigned char *>(code) + size - 8;
	VirtualProtect(place, 8, PAGE_EXECUTE_READWRITE, &before);
	memcpy(place, &target, 8);
	VirtualProtect(place, 8, before, &before);
}

int main()
{
	aim(gameRead, sizeof gameRead, &readStored);
	aim(gameWrite, sizeof gameWrite, &writeStored);
	auto *const volatile read = reinterpret_cast<UINT64 (*)(int *, int *, int)>(const_cast<unsigned char *>(gameRead));
	auto *const volatile write = reinterpret_cast<UINT64 (*)(int, int, int)>(const_cast<unsigned char *>(gameWrite));
	int wrong = 0;
	const auto check = [&](bool right, const char *text) {
		printf("%s  %s\n", right ? "ok   " : "WRONG", text);
		wrong += !right;
	};

	int w = 0, h = 0;
	write(1234, 567, 0);
	read(&w, &h, 0);
	check(w == 1234 && h == 567, "the made-up game works before it is changed");
	resolution::install();
	check(resolution::installed(), "both functions are found and changed");

	using namespace settings;
	static const char *names[] = {"off", "3/4", "2/3", "1/2"};
	static constexpr struct {
		Size screen, player;
		int share;
		bool xess, framed;
		Size engine;
	} cases[] = {
		{{2880, 1800}, {2880, 1800}, kOff, true, false, {2880, 1800}}, {{2880, 1800}, {2880, 1800}, kThreeQuarters, true, false, {2160, 1350}},
		{{2880, 1800}, {2880, 1800}, kTwoThirds, true, false, {1920, 1200}}, {{2880, 1800}, {2880, 1800}, kHalf, true, false, {1440, 900}},
		{{2880, 1800}, {2880, 1800}, kOff, false, false, {2880, 1800}}, {{2880, 1800}, {2880, 1800}, kThreeQuarters, false, false, {2160, 1350}},
		{{2880, 1800}, {2880, 1800}, kThreeQuarters, true, true, {2880, 1800}},
		{{2560, 1440}, {2560, 1440}, kOff, true, false, {2560, 1440}}, {{2560, 1440}, {2560, 1440}, kThreeQuarters, true, false, {1920, 1080}},
		{{2560, 1440}, {2560, 1440}, kTwoThirds, true, false, {1706, 960}}, {{2560, 1440}, {2560, 1440}, kHalf, true, false, {1280, 720}},
		{{2560, 1440}, {1920, 1080}, kOff, true, false, {1920, 1080}}, {{2560, 1440}, {1920, 1080}, kThreeQuarters, true, false, {1920, 1080}},
		{{2560, 1440}, {1920, 1080}, kTwoThirds, true, false, {1706, 960}}, {{2560, 1600}, {2560, 1600}, kThreeQuarters, true, false, {1920, 1200}},
		{{1920, 1080}, {1920, 1080}, kHalf, true, false, {960, 540}}, {{1280, 720}, {1280, 720}, kHalf, true, false, {1280, 720}},
		{{3840, 2160}, {3840, 2160}, kOff, true, false, {3840, 2160}}, {{3840, 2160}, {3840, 2160}, kThreeQuarters, true, false, {2560, 1440}},
		{{3840, 2160}, {3840, 2160}, kHalf, true, false, {1920, 1080}}, {{3440, 1440}, {3440, 1440}, kOff, true, false, {3440, 1440}}, {{3440, 1440}, {3440, 1440}, kThreeQuarters, true, false, {2560, 1072}}};
	for (const auto &c : cases) {
		maxInternal = c.share;
		screenNow = c.screen;
		xess = c.xess;
		framedWindow = c.framed;
		stored = c.player;
		read(&w, &h, 0);
		write(w, h, 0);                              // the engine writes its own size back, the player's must stay
		char text[200];
		snprintf(text, sizeof text, "screen %dx%d, chosen %dx%d, max %s%s%s: the engine gets %dx%d, the setting says %dx%d", c.screen.w, c.screen.h, c.player.w, c.player.h, names[c.share], c.xess ? "" : ", not XeSS", c.framed ? ", framed window" : "", w, h, stored.w, stored.h);
		check(Size{w, h} == c.engine && stored == c.player && resolution::reduced() == !(c.engine == c.player), text);
	}

	maxInternal = kOff;
	screenNow = {2880, 1800};
	xess = framedWindow = false;
	stored = {2880, 1800};
	read(&w, &h, 0);
	check(!resolution::restartNeeded(), "no restart needed with off");
	xess = true;
	check(!resolution::restartNeeded(), "nor when XeSS is chosen: off never limits");
	maxInternal = kThreeQuarters;
	xess = false;
	check(resolution::restartNeeded(), "restart needed when the maximum is changed");
	read(&w, &h, 0);
	check(!resolution::restartNeeded() && w == 2160, "not any more when the game has read it again");
	write(1920, 1200, 0);
	check(stored == Size{1920, 1200}, "a new choice by the player is stored as it is");

	printf(wrong ? "%d WRONG\n" : "all right\n", wrong);
	return wrong;
}
