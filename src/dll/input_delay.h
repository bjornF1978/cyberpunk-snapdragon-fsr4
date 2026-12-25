// Measuring only: which hand movement a picture shows. The game never tells when it began on a picture, so it is
// found from outside in two ways. The mouse: how much the camera turned from one picture to the next is compared with how
// far the mouse had moved a while before; the while that fits best is the delay from the hand to the sent picture. The
// game's ticks (from the graphics effects): the first tick in which the game had the camera that the picture is drawn with.
#pragma once
#include <algorithm>
#include <cmath>
#include <deque>
#include <vector>
#include "../common/effects_api.h"

using effects::GameTick;

// The first of the ticks, oldest first, whose camera is the picture's. -1: the camera stands still, or none is like it.
inline int tickOf(const GameTick *ticks, int count, const float forward[3])
{
	const auto apart = [&](const GameTick &t) {
		const float x = t.forward[0] - forward[0], y = t.forward[1] - forward[1], z = t.forward[2] - forward[2];
		return std::sqrt(x * x + y * y + z * z);
	};
	int best = -1;
	float least = 3e-4f;                             // about a sixtieth of a degree
	for (int i = 0; i < count; ++i)
		if (const float d = apart(ticks[i]); d < least) least = d, best = i;
	if (best < 1) return -1;                         // the oldest one may have had it for long
	for (int i = 0; i < count; ++i)
		if (i != best && apart(ticks[i]) < 3 * least + 3e-4f) return -1;
	return best;
}

class MouseFit {
public:
	struct Found { double delay = 0, likeness = 0; int turned = 0; bool good = false; };      // ms from the reading of the mouse to the picture
	void mouse(double now, int across)               // ms; how far it moved since the last time
	{
		if (!moves_.empty() && now - moves_.back().now < .25) moves_.back().across += across;      // read in one go
		else if (moves_.size() < kMost) moves_.push_back({now, double(across)});
	}
	void picture(double now, const float forward[3])
	{
		if (pictures_.size() < kMost / 8) pictures_.push_back({now, std::atan2(double(forward[1]), double(forward[0]))});
	}
	void clear() { moves_.clear(); pictures_.clear(); }
	Found find() const
	{
		Found f;
		if (moves_.size() < 20 || pictures_.size() < 60) return f;
		// how far the mouse had gone at each millisecond
		const double start = pictures_.front().now - kLongest - 1, length = pictures_.back().now - start + 2;
		if (length <= 0 || length > 60000) return f;
		std::vector<float> gone(size_t(length) + 1);
		double sum = 0;
		size_t next = 0;
		for (size_t ms = 0; ms < gone.size(); ++ms) {
			for (; next < moves_.size() && moves_[next].now <= start + double(ms); ++next) sum += moves_[next].across;
			gone[ms] = float(sum);
		}
		struct Step { double before, now, turn; };
		std::vector<Step> steps;
		double turns = 0;
		for (size_t i = 1; i < pictures_.size(); ++i) {
			const double turn = std::remainder(pictures_[i].yaw - pictures_[i - 1].yaw, 6.283185307179586);
			if (pictures_[i].now - pictures_[i - 1].now > 100 || std::abs(turn) > .7) continue;     // a pause, or a cut
			steps.push_back({pictures_[i - 1].now - start, pictures_[i].now - start, turn});
			turns += turn * turn;
			f.turned += std::abs(turn) > 5e-4;
		}
		if (f.turned < 40) return f;
		double like[kLongest / kStep + 1] = {};
		int best = 0;
		for (int d = 0; d <= kLongest / kStep; ++d) {
			double both = 0, moved = 0;
			for (const Step &s : steps) {
				const double m = double(gone[size_t(s.now - d * kStep)]) - double(gone[size_t(s.before - d * kStep)]);
				both += m * s.turn;
				moved += m * m;
			}
			like[d] = moved > 0 ? std::abs(both) / std::sqrt(moved * turns) : 0;
			if (like[d] > like[best]) best = d;
		}
		// The game reads the mouse in one go, so every while within the same reading fits as well: the middle of them
		int from = best, to = best;
		while (from > 0 && like[from - 1] > like[best] - .02) --from;
		while (to < kLongest / kStep && like[to + 1] > like[best] - .02) ++to;
		const double middle = (from + to) * .5 * kStep;
		double ages = 0;
		int aged = 0;
		for (size_t i = 1, m = 0; i < pictures_.size(); ++i) {
			while (m < moves_.size() && moves_[m].now <= pictures_[i].now - middle) ++m;
			if (m && pictures_[i].now - moves_[m - 1].now < middle + 40) ages += pictures_[i].now - moves_[m - 1].now, ++aged;
		}
		f.likeness = like[best];
		f.delay = aged ? ages / aged : middle;
		f.good = f.likeness > .85 && to - from < 60 / kStep && to < kLongest / kStep;
		return f;
	}

private:
	static constexpr int kLongest = 200, kStep = 2;  // ms
	static constexpr size_t kMost = 40000;
	struct Move { double now, across; };
	struct Picture { double now, yaw; };
	std::vector<Move> moves_;
	std::vector<Picture> pictures_;
};

// the mouse response as the corner shows it. The middle of a second's pictures jumped too much to be read:
// now the middle of five seconds', changed once a second, and the hand's part goes to a new measurement over about as long.
class SteadyResponse {
public:
	void add(double now, double ms) { pictures_.push_back({now, ms}); }      // a picture was shown; now in ms
	void clear() { pictures_.clear(); at_ = 0; }     // another way of showing them: the old ones say nothing of it
	struct Shown { double hand = 0, picture = 0; };  // ms, 0 = not known
	Shown shown(double now, double hand)
	{
		while (!pictures_.empty() && now - pictures_.front().now > kWindow) pictures_.pop_front();
		if (pictures_.size() < 10 || now - pictures_.back().now > 2000) return at_ = 0, shown_ = {};
		if (at_ && now - at_ < 1000) return shown_;
		std::vector<double> v;
		for (const Picture &p : pictures_) v.push_back(p.ms);
		std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
		shown_.picture = v[v.size() / 2];
		shown_.hand = hand <= 0 || shown_.hand <= 0 || !at_ ? hand : shown_.hand + (hand - shown_.hand) * std::min(1., (now - at_) / kWindow);
		at_ = now;
		return shown_;
	}

private:
	static constexpr double kWindow = 5000;
	struct Picture { double now, ms; };
	std::deque<Picture> pictures_;
	double at_ = 0;
	Shown shown_;
};
