// Scene colour: deeper blacks where the game's are grey, and a little colour where it has none. The graphics card sends
// a tiny copy of the picture ten times a second; from that come a few numbers, and the final scaler does the rest.
// How black the darkest parts are and how light it feels is also measured for each part of the picture, in a grid: a grey
// corner gets deeper blacks even when something else in the picture is black already. Never less than for the whole.
#pragma once
#include <cstdint>

namespace scene {
constexpr unsigned kAcross = 96, kDown = 54, kCells = kAcross * kDown;
constexpr unsigned kGridAcross = 16, kGridDown = 9, kGrid = kGridAcross * kGridDown;     // 6 x 6 cells each

struct Look {
	float white[3] = {1, 1, 1};                      // white balance
	float black = 0;                                 // how light the darkest parts are
	float pivot = .3f;                               // colours from here up are left alone
	float vibrance = 0;
	float localBlack[kGrid]{}, localPivot[kGrid]{};   // black and pivot for each part, at least those of the whole
};
// cells: 10 bits each of red, green and blue. real: the same cells of the game's own brightness before FSR 4, where menus
// and the map are not drawn yet, or null. With it, cells that do not fit the rest (menus, the map, text) are not counted.
Look analyse(const uint32_t *cells, const float *real = nullptr, bool needLocal = true);
void measured(const uint32_t *cells, const float *real = nullptr, bool needLocal = true);     // a new tiny picture has come
unsigned menuCells();                                // how many cells the last one left out
Look now();                                          // glides towards the newest numbers, so that nothing jumps
}
