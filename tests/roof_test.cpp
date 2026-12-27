// The rule for ceilings that no ray meets (effects/src/roof_look.h) and the ones beside it (ground_under.h).
// And when the puddles rest (water_rest.h). Run with: test.ps1 roof
#include "../effects/src/ground_under.h"
#include "../effects/src/roof_look.h"
#include "../effects/src/water_rest.h"
#include <cstdio>
#include <functional>
static int wrong = 0;
static void check(bool yes, const char *what)
{
	printf("%s %s\n", yes ? "ok   " : "WRONG", what);
	wrong += !yes;
}
// a map round this place, as the card writes it: each cell's own word wherever the map begins; upside down as in the game
static RoofLook mapAt(float x, float y, bool turned, const std::function<float(float, float)> &height)
{
	std::vector<uint32_t> w(RoofLook::kHeader + RoofLook::kSize * RoofLook::kSize);
	const float from[2] = {x - 32, y - 32};
	memcpy(w.data(), from, 8);
	w[3] = 1;
	w[turned ? 9 : 8] = 400;
	for (int j = 0; j < 256; ++j) for (int i = 0; i < 256; ++i) {
		const float wx = from[0] + (i + .5f) * .25f, wy = from[1] + (j + .5f) * .25f;
		float h = height(wx, wy);
		if (h != RoofLook::kNothing && turned) h = -h;
		memcpy(&w[RoofLook::kHeader + (int(floorf(wy * 4)) & 255) * 256 + (int(floorf(wx * 4)) & 255)], &h, 4);
	}
	RoofLook r;
	r.take(w.data());
	return r;
}
int main()
{
	const float x = -2205.4f, y = 1779.9f;                               // the flat at Konpeki Plaza: floor at 163 m, the tower's top at 298
	for (const bool turned : {true, false}) {
		const RoofLook tower = mapAt(x, y, turned, [](float, float) { return 298.f; });
		float top = 0;
		check(tower.at(x + 5, y - 5, &top) == 2 && fabsf(top - 298) < .01f, turned ? "the height, map upside down" : "the height, map the right way up");
		check(whatIsAbove(tower, x + 5, y - 5, 163, 25, 240) == Above::high, "a flat high up in a tower");
		check(whatIsAbove(tower, x + 40, y, 163, 25, 240) == Above::notKnown, "beyond the map");
	}
	check(whatIsAbove(mapAt(x, y, true, [&](float wx, float) { return wx < x + .4f ? 298.f : 20.f; }), x, y, 163, 25, 240) == Above::high, "half a metre from the tower's edge");
	check(whatIsAbove(mapAt(x, y, true, [](float, float) { return 163.1f; }), x, y, 163, 25, 240) == Above::notHigh, "a terrace under the sky");
	check(whatIsAbove(mapAt(x, y, true, [](float, float) { return RoofLook::kNothing; }), x, y, 163, 25, 240) == Above::notHigh, "nothing on the map");
	check(whatIsAbove(mapAt(x, y, true, [](float, float) { return 319.f; }), x, y, 23, 25, 240) == Above::notHigh, "a street under a building higher than the ray goes");
	check(whatIsAbove(mapAt(x, y, true, [&](float wx, float) { return fabsf(wx - x) < .3f ? 52.f : 12.f; }), x, y, 12, 25, 240) == Above::notHigh, "a cable over the street");
	check(whatIsAbove(mapAt(x, y, true, [](float, float) { return 31.f; }), x, y, 12, 25, 240) == Above::notHigh, "a tree over the street");
	check(whatIsAbove(RoofLook{}, x, y, 163, 25, 240) == Above::notKnown, "no map yet");
	SecondLook s;
	check(!believe(s, true, 163, false, 163, true) && believe(s, true, 163, false, 163, true), "another answer counts the second time");

	// a walk, at 40 pictures a second: the game says inside or outside, the rain map has something or not, and so much of the
	// picture is open ground, which is only counted when asked for
	WaterRest r;
	uint64_t now = 5000;
	uint32_t open = 0, of = 0, asked = 0;
	const auto walk = [&](double seconds, int says, float map, float ground) {
		for (int i = 0; i < int(seconds * 40); ++i) {
			r.picture(now += 25, says, map, open, of);
			if (r.looks()) open += uint32_t(ground * 14400), of += 14400, ++asked;
		}
	};
	walk(3, 0, 1, 0);
	check(r.awake == 1 && r.inside == 0 && r.share == 1 && !asked, "outside the water never rests, whatever is in the picture");
	walk(.5, 1, 1, 0);
	check(r.awake == 1 && r.inside > .4f && r.inside < .6f, "through the door: the floor goes over to the game's own in a second");
	walk(3, 1, 1, 0);
	check(r.awake == 0 && r.inside == 1 && r.share == 1, "a room without a view: all rests");
	walk(.3, 1, 1, .02f);
	check(r.awake > .4f, "open ground comes into view: the water is on its way back at once");
	walk(.3, 1, 1, .02f);
	check(r.awake == 1, "and wholly there after half a second");
	walk(20, 1, 1, .02f);
	check(r.awake == 1, "it stays as long as the ground is seen");
	walk(.5, 1, 1, 0);
	check(r.awake == 1, "a glance away does not end it");
	walk(2, 1, 1, .0002f);
	check(r.awake == 0, "a few stray points are no ground");
	asked = 0;
	walk(3, 1, .001f, .5f);
	check(r.awake == 0 && r.share == 0, "a room kept apart from the city has no water");
	asked = 0;
	walk(1, 1, .001f, .5f);
	check(!asked, "and nobody looks for any");
	walk(3, -1, .001f, 0);
	check(r.awake == 0, "the same without an answer from the game");
	walk(.05, 0, .001f, 0);
	check(r.awake > 0, "out again: awake at once");
	walk(1.2, 0, 1, 0);
	check(r.awake == 1 && r.inside == 0 && r.share == 1, "and all of it back");
	printf(wrong ? "%d WRONG\n" : "all right\n", wrong);
	return wrong != 0;
}
