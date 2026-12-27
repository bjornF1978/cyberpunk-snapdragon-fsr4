// Tests the FPS meter (fps_meter.h) and how the delay from the hand to the picture is found (input_delay.h).
// Run with: test.ps1 meter
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <random>
#include <utility>
#include <vector>
#include "../src/dll/fps_meter.h"
#include "../src/dll/input_delay.h"

static int wrong = 0;
static void check(bool good, const char *what) { printf("%s: %s\n", good ? "ok" : "WRONG", what); wrong += !good; }

int main()
{
	FpsMeter meter;
	double t = 1000;
	const auto run = [&](int pictures, double each) { for (int i = 0; i < pictures; ++i) meter.picture(t += each); };
	const auto near_ = [](double a, double b) { return std::abs(a - b) < .05; };
	run(400, 20);
	check(near_(meter.fps(t), 50), "steady pictures of 20 ms are 50 FPS");
	double least = 1000, most = 0;                   // read at odd times, as the corner does
	for (int i = 0; i < 40; ++i) { run(25, 20); const double f = meter.fps(t + 7); least = std::min(least, f); most = std::max(most, f); }
	check(near_(least, 50) && near_(most, 50), "and do not jump");
	meter.slowest();
	run(200, 20); run(40, 30); run(200, 20);         // a dip of 1.2 s
	auto s = meter.slowest();
	check(std::abs(s.second - 1000 / 30.) < .8 && near_(s.picture, 30) && s.mean > 45, "a short dip is seen in the slowest second");
	run(100, 20); run(1, 200); run(100, 20);
	s = meter.slowest();
	check(near_(s.picture, 200), "one long picture is seen");
	check(meter.fps(t + 3000) == 0, "no pictures for a while: 0");
	run(1, 5000); run(1500, 3);
	s = meter.slowest();
	check(s.second > 300 && near_(meter.fps(t), 1000 / 3.), "loading does not count, and 333 FPS fits");
	// the corner's mouse response: pictures that jump 20 ms each way, a hand measured anew every 15 seconds
	{
		std::mt19937 dice(7);
		std::uniform_real_distribution<double> jump(-20, 20);
		SteadyResponse steady;
		double now = 1000, before = 0, lowest = 1e9, highest = 0;
		int changes = 0;
		for (int i = 0; i < 45 * 60; ++i, now += 22) {
			steady.add(now, 60 + jump(dice));
			const auto seen = steady.shown(now, int(now / 15000) % 2 ? 34 : 24);
			const double sum = seen.hand + seen.picture;
			if (i > 45 * 5) { lowest = std::min(lowest, sum); highest = std::max(highest, sum); changes += sum != before; }
			before = sum;
		}
		char text[160];
		sprintf_s(text, "the mouse response in the corner: 84 to 94 is shown as %.0f to %.0f, changed %d times in 55 s", lowest, highest, changes);
		check(lowest > 78 && highest < 100 && changes <= 56, text);
		for (int i = 0; i < 45 * 6; ++i, now += 22) steady.add(now, 110), steady.shown(now, 24);
		check(steady.shown(now, 24).picture == 110, "a slower game is seen within six seconds");
		check(steady.shown(now + 3000, 24).picture == 0, "no pictures for a while: not known");
	}
	// A made-up game: it reads the mouse once a picture, turns the camera by it and asks for XeSS a known while later
	std::mt19937 dice(5);
	const auto random = [&](double from, double to) { return std::uniform_real_distribution<double>(from, to)(dice); };
	struct Play { double delay, each, uneven, smooth; bool turns, bursts; };
	const auto play = [&](const Play &g) {
		MouseFit fit;
		double now = 5000, yaw = 1, held = 0, speed = 0;
		std::vector<std::pair<double, float>> late;      // pictures on their way
		for (int i = 0; i < 480; ++i) {
			const double each = g.each + random(-g.uneven, g.uneven);
			if (i % 12 == 0) speed = g.turns ? random(-3, 3) : 0;                  // counts a millisecond
			if (i % 60 > 40) speed = 0;              // the hand rests now and then
			for (double t = 0; t < each; t += 1) {
				const int move = int(std::lround(speed + random(-.5, .5)));
				if (g.turns && move) fit.mouse(g.bursts ? now + each + random(0, .3) : now + t, move);       // read at the end of the tick, or as it comes
				held += move;
			}
			now += each;
			const double used = held * (1 - g.smooth);       // some of it is saved for the next pictures
			held -= used;
			yaw -= used * .0011;
			const float way[3] = {float(std::cos(yaw)), float(std::sin(yaw)), 0};
			fit.picture(now + g.delay + random(-1, 1), way);
		}
		return fit.find();
	};
	const auto found = [&](const char *what, const Play &g, double off) {
		const auto f = play(g);
		char line[200];
		snprintf(line, sizeof line, "%s: %.1f ms found of %.1f, %.2f alike in %d pictures", what, f.delay, g.delay, f.likeness, f.turned);
		check(f.good && std::abs(f.delay - g.delay) < off, line);
	};
	found("the delay, steady", {30, 20, .5, 0, true, true}, 1.5);
	found("the delay, uneven pictures", {47, 22, 6, 0, true, true}, 2);
	found("the delay, more than two pictures", {75, 22, 3, 0, true, true}, 2);
	found("the delay, short", {8, 17, 2, 0, true, true}, 1.5);
	found("the delay, a mouse read as it comes", {40, 20, 3, 0, true, false}, 3);
	found("the delay, a game that smooths a little", {40, 20, 3, .25, true, true}, 9);
	check(!play({30, 20, .5, 0, false, true}).good, "a hand that rests gives no delay");
	check(std::abs(fpsGained(50, 1, -1) + 50. / 19) < .001, "1 ms spent at 50 FPS is 2.6 FPS");
	check(std::abs(fpsGained(100, 2, -1) + 100. / 19) < .001, "with pictures in between it is as many per cent of the FPS shown");
	check(std::abs(fpsGained(80, 2, 1) - (80 - 2000. / 26)) < .001, "1 ms saved at 40 drawn and 80 shown: 3.1 FPS would be lost without it");
	check(fpsGained(0, 2, 1) == 0 && fpsGained(900, 1, -1) == 0, "no FPS, or more ms than there are: nothing is said");
	LARGE_INTEGER ta, tb, tf;
	QueryPerformanceFrequency(&tf);
	QueryPerformanceCounter(&ta);
	for (int i = 0; i < 10; ++i) play({30, 20, .5, 0, true, true});
	QueryPerformanceCounter(&tb);
	printf("    (making up ten seconds and finding the delay: %.2f ms)\n", double(tb.QuadPart - ta.QuadPart) * 100 / double(tf.QuadPart));
	GameTick ticks[8];
	const auto look = [](GameTick &g, double yaw) { g.forward[0] = float(std::cos(yaw)); g.forward[1] = float(std::sin(yaw)); g.forward[2] = 0; };
	for (int i = 0; i < 8; ++i) look(ticks[i], .3 + i * .01);
	float way[3] = {float(std::cos(.35)), float(std::sin(.35)), 0};
	check(tickOf(ticks, 8, way) == 5, "the tick with the picture's camera is found");
	for (GameTick &g : ticks) look(g, .35);
	check(tickOf(ticks, 8, way) == -1, "a camera that stands still tells nothing");
	for (int i = 0; i < 8; ++i) look(ticks[i], .3 + i * .01 + .004);
	check(tickOf(ticks, 8, way) == -1, "a camera between two ticks is not taken for either");

	printf(wrong ? "%d WRONG\n" : "all right\n", wrong);
	return wrong != 0;
}
