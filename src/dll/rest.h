// the game's threads that wait, see rest.cpp.
#pragma once
#include <windows.h>
#include <atomic>

namespace rest {
struct Group { unsigned char before[0x18]; volatile long left; };   // the game's: a number of jobs somebody waits for

void workerWaits(HANDLE games);                // a worker thread has nothing to do; back when there is a job for it
void handOut(int jobs);                        // so many jobs more for workers that wait
void keep();                                   // this worker comes for work at once itself: what it hands out until handedOn() ...
void handedOn();                               // ... wakes nobody for the first job
void mainWaits(const Group *group);            // the main thread waits for this group; back after a short sleep or when it is done
void countedDown();                            // some group's count went down
void look(const volatile long *spare);         // the game's count of jobs that no waiting worker has been given

unsigned char *near4K(unsigned char *place);                // room for a few bytes of code that a call from there can reach
// microseconds; how many may look for work at once; own: see keep(); early, help: see countedDown()
struct Ways { std::atomic<int> main{1}, workers{1}, spin{50}, standing{1}, waking{3}, own{1}, early{1}, help{4}; };
extern Ways ways;
struct Counts { long long early, toHelp, ends, missed; double lateBy; long long handed, atOnce, standing, woken, forNothing, kept, sleeps,
	mainWaits, mainSleeps, mainLate; double mainAsleep, mainAwake, stoodBy; };
Counts counts();                               // since the start; the times in ms

void install();                                // in the game: only when its code is the one we know
bool installed();
extern std::atomic<unsigned> pictures;         // shown so far
void shown();                                  // one more
void report();                                 // a line in the log
DWORD WINAPI waitForSingleObject(HANDLE h, DWORD milliseconds);              // for the game's import table
BOOL WINAPI releaseSemaphore(HANDLE h, LONG jobs, LPLONG before);
}
extern "C" {
BOOL WINAPI restPeekStub(LPMSG, HWND, UINT, UINT, UINT);                    // rest_stub.asm
extern void *restPeekMessage;
}
