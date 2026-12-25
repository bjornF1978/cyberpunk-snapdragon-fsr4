// What the parts of the mod share.
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <atomic>
#include <string>
#include <vector>
#include "../common/version.h"

using Microsoft::WRL::ComPtr;

struct Size {
	int w, h;
	bool operator==(const Size &) const = default;
};
inline Size sizeOf(const RECT &r) { return {r.right - r.left, r.bottom - r.top}; }
inline bool sameShape(Size a, Size b) { return a.w && a.h && abs(a.w * b.h - a.h * b.w) * 100 < b.w * a.h; }     // within 1 %

void logLine(const char *format, ...);                       // a line in npu-fsr4\log.txt
std::wstring modPath(const wchar_t *name);                   // a file in the npu-fsr4 folder beside our DLL
bool testMode();                                             // started by one of our own test programs, not by the game
void replacePointer(void **place, void *value);              // in a function table that is write protected

// Measuring only (queue_watch.cpp): the sends, signals and waits on the card's queues, and a sample of its time
namespace qwatch {
using Execute = void(STDMETHODCALLTYPE *)(ID3D12CommandQueue *, UINT, ID3D12CommandList *const *);
inline std::atomic<float> cardWaits{0};                          // how long the card waits for the game's processor side, ms a picture (every ten seconds)
inline std::atomic<ULONGLONG> cardWaitsAt{0};                     // when that was measured (GetTickCount64), 0 not yet
void hook(void **queueTable, Execute execute);               // Signal and Wait of every queue; execute: the real ExecuteCommandLists
unsigned long long listsSent();                              // by the game, since the start
bool fromUs(const void *address);                            // a call from npu-fsr4 itself
// every send to the card passes here: room (count + kRoom places) may then hold the lists with time stamps before and after
constexpr UINT kRoom = 3;                                    // and one in front for the shorter queue
// how many there are then, 0: send them as they are
UINT wrap(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists, bool ours, ID3D12CommandList **room);
void presented(ID3D12CommandQueue *queue, double milliseconds);   // after the game's Present, and how long it took
// from the hand to the screen (input_delay.h)
void drawing(ID3D12GraphicsCommandList *list);               // XeSS is asked for the picture this list belongs to
void mouse(const RAWINPUT &input);                           // the game reads the mouse
}

// the game begins on its pictures later, so that they do not lie waiting for the card (short_queue.cpp)
namespace shortQueue {
void install();
bool here(const void *returnAddress);                        // the main loop's first question for messages in a round
void begin();                                                // waits there
void ended(ID3D12CommandQueue *queue, qwatch::Execute execute, HRESULT(STDMETHODCALLTYPE *signal)(ID3D12CommandQueue *, ID3D12Fence *, UINT64));
void drawn();
ID3D12CommandList *stamp(ID3D12CommandQueue *queue);
void shown(double milliseconds);
}

// from the mouse to the picture shown, see response.cpp
namespace response {
struct Parts { float hand = 0, picture = 0; };               // ms, 0 = not known
Parts parts();
Parts corner();                                              // the same, steady enough to be read: over five seconds, changed once a second
void drawing(ID3D12CommandList *list);                       // XeSS is asked for the picture this list belongs to
void sending(UINT count, ID3D12CommandList *const *lists);   // the game sends these to the card
// what is being shown: up to FSR 4's picture so and so (0 not known), or the one made between it and the one before
struct Now { UINT64 picture = 0; bool between = false; };
Now shownNow();
void between(bool ours, unsigned pictures);                  // the game asks for pictures in between, before the picture last sent
void showing(ID3D12CommandQueue *shown);                     // just before a picture is shown
void handFound(double milliseconds);                         // from the mouse to XeSS being asked, measured once more
void handKept(int milliseconds);                             // as it was the last time
void test(float picture, float hands);
}

// Our own settings (npu-fsr4\settings.ini, changed in the menu) and the few we read from the game's file.
namespace settings {
constexpr int kBiggest = 1440;                               // "2K": the biggest picture with all our layers (the shares stay below it)

// FSR 4 --------------------------------------------------------------------------------------------------------------
// The size FSR 4 makes, as a share of the screen, so that our scaler enlarges by an even step (2 is the evenest, then 1.5).
// Off: the game's own size, without our scaler.
enum Share { kOff, kThreeQuarters, kTwoThirds, kHalf, kShares };
extern std::atomic<int> maxInternal;                         // a Share
extern std::atomic<int> sharpness;                           // of the final scaler, 0 to 3
// FSR 4's memory of earlier pictures: 0 as AMD made it, 1 kept within its nearest points when it moves, 2 also small spots
// above white in the game's picture brought down before FSR 4
extern std::atomic<int> glintFix;
extern std::atomic<bool> ownFrames;                          // with the game's frame generation: the pictures in between are made by us, not by AMD (frames.cpp)
extern std::atomic<bool> noDelay;                            // the finished picture is moved to where everything is now, not shown one picture late (network_input.hlsl)
extern std::atomic<bool> shortQueue;                         // short_queue.cpp

// Scene ----------------------------------------------------------------------------------------------------------------
extern std::atomic<int> sceneColour;                         // deeper blacks and livelier colours, 0 (off) to 3
extern std::atomic<int> people;                              // people in it: 0 darker like the rest, 1 half way, 2 as light as in the game
extern std::atomic<bool> floors;                             // glossier floors inside
extern std::atomic<int> vistas;                              // the photo look (vistas.h), 0 (off) to 3
extern std::atomic<bool> vistasHues;                         // its hues too, not only its light and how strong the colours are

// Faces ----------------------------------------------------------------------------------------------------------------
extern std::atomic<int> faces;                               // a more lifelike face, a shared::Faces::Look
extern std::atomic<int> lastFaces;                           // the one that its key turns on again
extern std::atomic<bool> everyOther;                         // a new look only every other picture, which leaves the NPU cooler
extern std::atomic<int> faceCount;                           // how many faces at once, 1 to 3
extern std::atomic<int> faceDistance;                        // how far away a face may be: 0 near, 1 medium, 2 far
extern std::atomic<bool> eyes;                               // livelier eyes
extern std::atomic<bool> sharpFaces;                         // sharper faces, by a small upscaling network

// Water ----------------------------------------------------------------------------------------------------------------
extern std::atomic<bool> ownPuddles;                         // sharp reflections in puddles and on wet ground
extern std::atomic<int> ownPools;                            // more puddles outside: 0 no, 1 after rain, 2 always
extern std::atomic<int> poolMost;                            // how much of the ground they cover: 0 little, 1 medium, 2 a lot
extern std::atomic<bool> ownRipples;                         // waves on them

// Less detail (variable rate shading) ------------------------------------------------------------------------------------
extern std::atomic<int> coarseShading;                       // ground, walls and things, 0 (all of it) to 4 (least), see kCoarseNear in effects\src\control.h
extern std::atomic<int> coarsePeople;                        // people and cars: 0 all detail, 1 like the rest, 2 only the cars like the rest
extern std::atomic<bool> coarseDecals;                       // dirt, posters and the like
extern std::atomic<int> coarseLight;                         // the light put together coarser: 0 no, 1 where it does not show, 2 in more places

// Every other picture --------------------------------------------------------------------------------------------------
// Effects of the game that can run every other picture. They are split between even and odd pictures by their cost; the game's
// sharpening (CAS) is not one of them but off in every picture. "Light on clouds" is only the light: the clouds are drawn every
// picture with the light of the one before. The order is the menu's, and that of kEffects in effects\src\table.h.
struct OptDef { const wchar_t *key, *label; float rest; };    // rest: what is left of it in the pictures it skips, ms
constexpr int kOptEffects = 7, kOptWater = 4, kOptRipples = 5, kOptCas = 6;
inline constexpr OptDef kOpt[kOptEffects] = {
	{L"opt_gi", L"Indirect light (GI)", 0},
	{L"opt_local_shadows", L"Shadows from lamps", 0},
	{L"opt_clouds", L"Light on clouds", .1f},
	{L"opt_probes", L"Reflection probes", 0},
	{L"opt_water", L"Water waves", .1f},
	{L"opt_water_ripples", L"Ripples in water", .1f},
	{L"opt_cas", L"The game's sharpening (CAS)", 0},
};
extern std::atomic<uint32_t> opts;                           // bit i: effect i runs every other picture, or for CAS never
inline bool opt(int i) { return (opts >> i) & 1u; }
inline void setOpt(int i, bool on) { opts = on ? opts | (1u << i) : opts & ~(1u << i); }
extern std::atomic<int> casCost;                             // the game's sharpening, in 1/1000 ms, measured the last time it ran; 0 not yet

// The corner and the keys ------------------------------------------------------------------------------------------------
enum Corner { kCornerOff, kCornerLoads, kCornerStatus, kCornerGroups, kCornerParts, kCorners };     // only FPS and loads; the status; with the FPS of each group; of each part
extern std::atomic<int> corner;
inline std::atomic<int> cornerWas{kCornerOff};               // what the key "only FPS and load" goes back to
extern std::atomic<int> cornerThrough;                       // how much of the game is seen through it: 0 to 3, a quarter each
// What Page Up and Page Down do, each chosen in the menu from the same list. Four turn a whole group off and on: in Group's order.
enum Key { kNothing, kAllLayers, kOnlyFsrKey, kUpscalerKey, kPerformanceKey, kFacesGroupKey, kSceneKey, kWaterKey,
	kFacesKey, kEyesKey, kVistasKey, kPeopleKey, kFloorsKey, kCoarseKey, kCoarseLightKey, kHalfRateKey, kPhoto, kRecord, kOnlyLoadKey, kKeyActions };
extern std::atomic<int> pageUp, pageDown;                    // a Key

// The groups of the menu -------------------------------------------------------------------------------------------------
// Each is off, recommended or custom, whose own values are kept while another choice is used. Performance has medium in
// recommended's place, and high; it is off until it is chosen. The settings above always hold what is in use, so nothing else
// needs to know of groups.
enum Group { kPerformance, kFacesGroup, kScene, kWater, kGroups };
inline int groupKey(int group) { return kPerformanceKey + group; }     // the key action that turns it off and on
enum GroupChoice { kGroupOff, kGroupRecommended, kGroupCustom, kGroupHigh, kGroupMedium = kGroupRecommended };     // as numbered in the settings file
int groupChoice(int group);
void chooseGroup(int group, int choice);                     // puts its values in use; the caller saves
void stepGroup(int group, int direction);                    // to the next choice, in the menu's order
void toggleGroup(int group);                                 // off, and back to the choice before
void toggleOthers();                                         // every group off (what is left is the menu's FSR 4 part), and those that were on back
bool othersOff();                                            // they are off by that key: not to be forgotten
bool groupChanged(int group);                                // a key has changed one of its settings: not quite the choice now
bool isRecommended(const void *setting);                     // one of the settings above has the value that is recommended for it

// Turned off for a moment to compare, not saved ----------------------------------------------------------------------------
inline std::atomic<bool> layersOff{false};                   // all our layers
inline std::atomic<bool> halfRateOff{false};                 // all that runs every other picture
// The layers as they are to be drawn now. The menu shows the settings themselves.
inline int facesNow() { return layersOff ? 0 : int(faces); }
inline bool eyesNow() { return !layersOff && eyes; }
inline bool sharpNow() { return !layersOff && sharpFaces; }
inline int sceneNow() { return layersOff ? 0 : int(sceneColour); }
inline int vistasNow() { return layersOff ? 0 : int(vistas); }
inline int peopleNow() { return sceneNow() ? int(people) : 0; }

// Only in the settings file, for measuring and for finding faults ------------------------------------------------------------
extern std::atomic<int> menuFps;                             // menu_fps: at most so many pictures a second in menus, 0 = as many as it likes
extern int npuMode;                                          // npu_mode: how awake the NPU is kept: 0 burst, 1 sustained high performance, 2 high performance, 3 balanced
extern bool slowCores;                                       // slow_cores: our own threads and the NPU helper on the slow cores
// frames_rest: AMD's waiting threads, a sum: 1 our layers wait for the last picture sent, 2 on the slow cores, 4 sleep until the
// card is done, 8 rest when nobody listens, and 16 for each ms the game's own picture is sent earlier. 0 as AMD made them.
extern std::atomic<int> framesRest;

void load();
void save();
void keepHand(int milliseconds);                             // mouse_ms, see response.cpp
bool gameIsFramedWindow();
bool gameUsesXess();
ULONGLONG gameFileStamp();                                   // changes when the game saves its settings
bool gameFileIsWhole();                                      // false while the game is writing it
}

// The hidden maximum: the engine draws a smaller picture than the player chose, and the game's own setting never changes.
namespace resolution {
extern std::atomic<Size> chosen, engine;                     // what the player chose, and what the engine got
void install();
bool installed();                                            // false: this version of the game is not recognised
bool reduced();
bool hidden();                                               // shall the screen look as small as the engine's picture right now?
int usedMaximum();                                           // the maximum (a share) since the game last read its resolution
bool restartNeeded();                                        // the maximum has changed since then, or is needed first now
Size limit(int share, Size screen);                          // the box the engine's picture must fit in
Size fit(Size wanted, Size box);                             // the biggest size of the same shape inside the box
Size engineFor(int share);                                   // what the engine would draw with this share
}

// The game's window covers the screen while the game believes in its own smaller size.
namespace window {
struct InsideWindows {                                       // while this lives, calls come from Windows itself and must see the truth
	InsideWindows();
	~InsideWindows();
	bool before;
};
bool insideWindows();
void install();
void follow(HWND window);                                    // from now on this is the game's window
void update(UINT flags = 0);                                 // decide again: shall it cover the screen?
void readSettings();                                         // the settings may have changed
bool isMainWindow(HWND window, Size size);
bool framed();
bool scalingWanted();
bool shouldScale(Size game, Size screen);
HWND handle();
bool covering(Size *game = nullptr);
Size screen();
void resizeTarget(Size client);
void setRealFullscreen(bool on);
bool realFullscreen();
}

// The swap chain as the game sees it.
namespace swapchain { void install(); }

// FSR 4 in place of Intel's XeSS.
namespace photo { struct Input; }
namespace upscaler {
enum class Problem { none, gettingReady, notPossible, npuTryingAgain, npuGone, stopped };     // why XeSS draws although FSR 4 is chosen
struct Status {
	Size input, output;
	bool running, fsr4;                                      // running: the game uses its upscaler right now
	Problem problem;
};
Status status();
bool bigNetwork();                                           // FSR 4 makes more than 2K, with the 4K network: no room on the NPU for faces
extern std::atomic<bool> enabled;                            // false: Intel's XeSS instead
extern std::atomic<ULONGLONG> npuPictures;
extern std::atomic<unsigned long long> triedAgainAt;       // when the NPU is tried again (GetTickCount64), 0 = now
extern std::atomic<int> testProblem;                       // for the menu test: -1 none, else a made-up Problem
extern std::atomic<unsigned long> helperId;              // the helper's process, 0 = none yet
extern std::atomic<double> npuFaces;                 // milliseconds for the faces since the helper started
extern std::atomic<double> npuMilliseconds;
extern std::atomic<float> gpuMilliseconds;                   // FSR 4's part on the graphics card, a running mean
extern std::atomic<float> npuNow, npuBest;                   // FSR 4's network on the NPU: ms per picture in the last second, and its fastest second
// The photo key: while FSR 4 draws, its next picture first copies the game's picture that FSR 4 has just drawn
// from, which is the one the screen shows, and then asks the final scaler for the photo; else the photo is taken at once.
void takePhoto();
bool photoInput(photo::Input &input);                        // that copy, once, for the photo being taken
void photoWaiting();                                         // at each picture shown: a photo FSR 4 did not answer goes without it
// The record key: the game's picture before FSR 4 for the next seconds, each one FSR 4 draws from, then saved as
// PNG files by photo::saveFilm. False: FSR 4 does not draw now, or a recording runs already.
bool record();
}

// How long the graphics card works on each picture, the game's work and ours (card_time.cpp).
namespace cardTime {
extern std::atomic<float> busy, picture;                     // milliseconds, running means; 0 = not known
void presented();
void busyPercent(double percent);                            // how busy the card's busiest part is, once a second
}

// What our parts cost, for the menu: milliseconds on the graphics card (facesNpu: per cent of the NPU's time), means of the
// last ten seconds, 0 = not known.
namespace costs {
inline std::atomic<float> finalScaler{0}, facesNpu{0}, vistasNpu{0};
}

// How busy the processor, the graphics card and the NPU are, in percent, -1 = unknown.
namespace usage {
extern std::atomic<int> cpu, gpu, npu;
int others();                                                          // of the NPU, by Windows; -1 = not told
extern std::atomic<int> hottest, heatLimit, heatReasons, cpuClock;     // the hottest zone(s) in degrees, how far Windows lets them run (100 = all), why not
extern std::atomic<int> zoneLimit, zoneTemp, zoneReasons;              // lowest limit of any cooler zone (> 10 C below hottest, e.g. a chassis sensor)
void start();
}

// The menu (End) and the lines in the corner.
namespace overlay {
void start();
void draw(IDXGISwapChain *chain);
void testMenu(int key, const float *ema, double fps, float late);     // for the tests
int testMenuRow();
bool testMenuPicture(const wchar_t *file);
bool menuOpen();
bool swallows(UINT message, LPARAM l);                       // a message the game must not see while the menu is open
void say(const std::wstring &text, ULONGLONG milliseconds = 1500);     // a line in the corner for a moment, from any thread
}

// The photo key: the picture with and without our layers side by side, saved as a PNG file (photo.cpp). While FSR 4
// draws, the game's picture as FSR 4 got it comes first.
namespace photo {
struct Input {
	ComPtr<ID3D12Resource> pixels;                           // a readback buffer, rows of pitch bytes
	ComPtr<ID3D12Fence> fence;                               // they are there when it has reached signal
	UINT64 signal = 0;
	UINT width = 0, height = 0, pitch = 0;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	bool calm = false;                                       // with Glint fix "calm"
	ComPtr<ID3D12Resource> moved;                            // a film's first pictures: motion (points), depth, brightness as four halves
	UINT movedPitch = 0;
	float jitter[2] = {};
};
struct Job {
	ComPtr<ID3D12Fence> fence;                               // the pictures are there when it has reached signal
	UINT64 signal = 0;
	ComPtr<ID3D12Resource> with, without;                    // readback buffers, rows of pitch bytes
	ComPtr<ID3D12Resource> held;                             // what the card may still be drawing with until then
	UINT width = 0, height = 0, pitch = 0;
	bool bgr = false;                                        // B8G8R8A8 instead of R8G8B8A8
	std::wstring withText, withoutText;                      // what each side shows
	Input input;                                             // no pixels: no such part
};
void save(Job job);                                          // on a thread of its own; says when it is done
struct Film {
	std::vector<Input> pictures;
	std::vector<double> seconds;                             // from the first
};
void saveFilm(Film film);                                    // a folder of PNG files and film.txt, on a thread of its own
}
