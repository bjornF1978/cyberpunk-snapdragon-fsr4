// The hidden maximum. The game's own setting, its menu and its file keep the resolution the player chose. Only the two
// places where the engine reads the size from that setting and writes it back are changed, in this process' memory.
// Both are found by their first bytes, at their known place in game version 2.x or else anywhere, and only if there is
// exactly one of each. Otherwise nothing is changed and the setting does nothing.
#include "mod.h"
#include <cstring>
#include <iterator>

namespace resolution {

std::atomic<Size> chosen{}, engine{};
static bool found = false;
static std::atomic<int> used{settings::kOff};
static thread_local bool gameReadsList = false;     // the game is filling its list of sizes, which must be the true ones

bool installed() { return found; }
bool reduced() { const Size e = engine; return e.w && !(e == chosen.load()); }
int usedMaximum() { return testMode() ? int(settings::maxInternal) : int(used); }
bool restartNeeded() { return (found || testMode()) && settings::maxInternal != usedMaximum(); }
bool hidden() { return !gameReadsList && reduced(); }

Size fit(Size wanted, Size box)
{
	if (wanted.w <= 0 || wanted.h <= 0 || wanted.w >= 16384 || wanted.h >= 16384 || (wanted.w <= box.w && wanted.h <= box.h)) return wanted;
	const auto even = [](int v) { return (v + 1) & ~1; };
	const bool wide = wanted.w * box.h >= wanted.h * box.w;
	const Size size = wide ? Size{box.w, even(wanted.h * box.w / wanted.w)} : Size{even(wanted.w * box.h / wanted.h), box.h};
	return size.w >= 960 && size.h >= 400 ? size : wanted;
}

// A share of the screen, so that our scaler enlarges by 4/3, 3/2 or 2; and never more than 2K, in a 16:9 box of 1440 rows.
// Off has no box: the game's own size. FSR 4 makes up to 4K, above 2K with a network that leaves no room for the faces.
Size limit(int share, Size screen)
{
	static constexpr int kTop[] = {1, 3, 2, 1}, kBottom[] = {1, 4, 3, 2};
	const int k = share >= 0 && share < settings::kShares ? share : settings::kOff;
	const Size biggest{settings::kBiggest * 16 / 9, settings::kBiggest};
	if (screen.w <= 0 || screen.h <= 0) screen = biggest;
	const Size part{(screen.w * kTop[k] / kBottom[k]) & ~1, (screen.h * kTop[k] / kBottom[k]) & ~1};
	return part.w <= biggest.w && part.h <= biggest.h ? part : fit(part, biggest);
}

Size engineFor(int share)
{
	const Size screen = window::screen();
	Size wanted = chosen;
	if (!wanted.w) wanted = screen;
	return share == settings::kOff ? wanted : fit(wanted, limit(share, screen));
}

// The game's functions: the first fills the list of choices and gives the chosen size, the second makes the setting show a size.
using Read = UINT64 (*)(int *width, int *height, int screen);
using Write = UINT64 (*)(int width, int height, int screen);
static Read gameRead;
static Write gameWrite;

static UINT64 readSize(int *width, int *height, int screen)
{
	gameReadsList = true;
	const UINT64 result = gameRead(width, height, screen);
	gameReadsList = false;
	const Size wanted{*width, *height};
	const int share = settings::maxInternal;
	// Off leaves the game's size alone (off means our scaler is not in it at all); the shares hold whichever
	// upscaler is chosen. A framed window is left alone.
	const bool applies = !settings::gameIsFramedWindow() && share != settings::kOff;
	const Size given = applies ? fit(wanted, limit(share, window::screen())) : wanted;
	used = share;
	chosen = wanted;
	engine = given;
	*width = given.w;
	*height = given.h;
	window::readSettings();
	logLine("resolution: the player chose %dx%d, the engine gets %dx%d", wanted.w, wanted.h, given.w, given.h);
	return result;
}

static UINT64 writeSize(int width, int height, int screen)
{
	if (reduced() && Size{width, height} == engine.load()) {
		const Size c = chosen;
		width = c.w;
		height = c.h;
	}
	gameReadsList = true;
	const UINT64 result = gameWrite(width, height, screen);
	gameReadsList = false;
	return result;
}

// The functions' first bytes. They are the same but for a few; -1 = an address, which differs between versions.
constexpr short kReadBytes[] = {
	0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56,
		0x41, 0x57, 0x48, 0x8B, 0xEC, 0x48,
	0x83, 0xEC, 0x70, 0x48, 0x8B, 0x3D, -1, -1, -1, -1, 0x45, 0x8B, 0xF8, 0x48, 0x8B, 0x1D, -1, -1, -1, -1, 0x4C, 0x8B, 0xE2, 0x4C, 0x8B, 0xE9};
constexpr short kWriteBytes[] = {
	0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56,
		0x41, 0x57, 0x48, 0x8B, 0xEC, 0x48,
	0x83, 0xEC, 0x60, 0x48, 0x8B, 0x3D, -1, -1, -1, -1, 0x41, 0x8B, 0xF0, 0x48, 0x8B, 0x1D, -1, -1, -1, -1, 0x44, 0x8B, 0xF2, 0x44, 0x8B, 0xF9};
constexpr size_t kBytes = std::size(kReadBytes);
static_assert(std::size(kWriteBytes) == kBytes);
constexpr size_t kKnownRead = 0x5F1FF0, kKnownWrite = 0x5F1E30;
constexpr size_t kMoved = 15;                        // the first three instructions, which can be moved as they are
constexpr size_t kJump = 14;

static bool matches(const unsigned char *code, const short (&bytes)[kBytes])
{
	for (size_t i = 0; i < kBytes; ++i)
		if (bytes[i] >= 0 && code[i] != bytes[i]) return false;
	return true;
}

static void writeJump(unsigned char *place, const void *target)
{
	place[0] = 0xFF;
	place[1] = 0x25;
	memset(place + 2, 0, 4);
	memcpy(place + 6, &target, 8);
}

static bool redirect(unsigned char *function, unsigned char *moved, const void *ours)
{
	memcpy(moved, function, kMoved);
	writeJump(moved + kMoved, function + kMoved);
	DWORD before;
	if (!VirtualProtect(function, kMoved, PAGE_EXECUTE_READWRITE, &before)) return false;
	writeJump(function, ours);
	memset(function + kJump, 0x90, kMoved - kJump);
	VirtualProtect(function, kMoved, before, &before);
	FlushInstructionCache(GetCurrentProcess(), function, kMoved);
	return true;
}

void install()
{
	used = int(settings::maxInternal);
	auto *base = reinterpret_cast<unsigned char *>(GetModuleHandleW(nullptr));
	const auto *headers = reinterpret_cast<IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<IMAGE_DOS_HEADER *>(base)->e_lfanew);
	const auto *section = IMAGE_FIRST_SECTION(headers);
	if (memcmp(section->Name, ".text", 6) || section->Misc.VirtualSize < 4096) return;
	unsigned char *text = base + section->VirtualAddress, *end = text + section->Misc.VirtualSize - kBytes, *read = nullptr, *write = nullptr;

	const auto known = [&](size_t address) { return address >= section->VirtualAddress && base + address < end ? base + address : nullptr; };
	if (known(kKnownRead) && known(kKnownWrite) && matches(base + kKnownRead, kReadBytes) && matches(base + kKnownWrite, kWriteBytes)) {
		read = base + kKnownRead;
		write = base + kKnownWrite;
	}
	else {
		int reads = 0, writes = 0;
		for (auto *p = text; p < end && (p = static_cast<unsigned char *>(memchr(p, 0x48, end - p))); ++p) {
			if (p[1] != 0x89 || p[2] != 0x5C) continue;
			if (matches(p, kReadBytes)) { read = p; ++reads; }
			else if (matches(p, kWriteBytes)) { write = p; ++writes; }
		}
		if (reads != 1 || writes != 1) {
			logLine("resolution: this version of the game is not recognised (%d, %d), the maximum cannot be used", reads, writes);
			return;
		}
	}

	auto *moved = static_cast<unsigned char *>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	if (!moved) return;
	gameRead = reinterpret_cast<Read>(moved);
	gameWrite = reinterpret_cast<Write>(moved + 64);
	// the one that writes first: alone it does nothing
	found = redirect(write, moved + 64, reinterpret_cast<const void *>(&writeSize)) && redirect(read, moved, reinterpret_cast<const void *>(&readSize));
	DWORD before;
	VirtualProtect(moved, 4096, PAGE_EXECUTE_READ, &before);
	FlushInstructionCache(GetCurrentProcess(), moved, 4096);
	logLine("resolution: %s (0x%llx, 0x%llx)", found ? "ready" : "could not be connected", UINT64(read - base), UINT64(write - base));
}

}
