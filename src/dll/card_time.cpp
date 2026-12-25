// How long the graphics card works on each picture: how busy Windows says its busiest part is (as in Task Manager, read
// in usage.cpp while the status or the menu is shown) times the time between two shown pictures. The corner and the log
// show it, so that the price of a setting can be seen even when the game holds back its frame rate and the card is then
// idle for part of every picture.
#include "mod.h"
#include <mutex>

namespace cardTime {

std::atomic<float> busy{0}, picture{0};
static std::mutex mutex;
static LARGE_INTEGER lastShown{};
static double qpcFrequency = 0, sumPeriod = 0, sumBusy = 0;
static int periods = 0, busyCount = 0;
static ULONGLONG reported = 0;

void presented()
{
	std::lock_guard lock(mutex);
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	if (!qpcFrequency) {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		qpcFrequency = double(f.QuadPart);
	}
	const double period = lastShown.QuadPart ? double(now.QuadPart - lastShown.QuadPart) * 1000 / qpcFrequency : 0;
	lastShown = now;
	if (period <= 0 || period > 500) return;
	picture = picture > 0 ? picture + .05f * (float(period) - picture) : float(period);
	sumPeriod += period;
	++periods;
}

void busyPercent(double percent)                     // once a second, from usage.cpp
{
	std::lock_guard lock(mutex);
	if (!(picture > 0) || percent < 0) {
		busy = 0;
		return;
	}
	const float ms = float(percent / 100 * picture);
	busy = busy > 0 ? busy + .3f * (ms - busy) : ms;
	sumBusy += percent;
	++busyCount;
	const ULONGLONG tick = GetTickCount64();
	if (tick - reported >= 10000 && busyCount && periods) {
		const double period = sumPeriod / periods, share = sumBusy / busyCount;
		logLine("graphics card: works %.1f ms of each picture's %.1f ms (%.0f %% busy), mean of %d seconds", share / 100 * period, period, share, busyCount);
		sumPeriod = sumBusy = 0;
		periods = busyCount = 0;
		reported = tick;
	}
}

}
