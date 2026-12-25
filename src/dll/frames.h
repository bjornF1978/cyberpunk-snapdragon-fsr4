// the pictures in between (the game's FSR frame generation) made by us instead of by AMD, see frames.cpp.
#pragma once
#include <d3d12.h>

namespace frames {
void hook(HMODULE game);                                     // puts ourselves between the game and AMD's ffxDispatch and ffxConfigure
struct Cost { float ours = 0, amds = 0; };                   // ms on the card for each, 0: not seen yet
Cost cost();
bool running();                                              // the game makes pictures in between right now
void moveThreads();                                          // AMD's waiting threads to the slow cores
void rest(int how);                                          // the test's
extern unsigned long long made;                              // by us
}
