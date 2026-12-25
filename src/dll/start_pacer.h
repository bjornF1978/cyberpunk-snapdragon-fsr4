// when shall the game begin on its next picture? It works two pictures ahead of the card, so each picture lies waiting and
// is old when it is shown. Here every beginning is put one picture's time (the card's) after the last, and a little later as long
// as the card has work waiting that it does not need: the queue gets shorter and the speed stays. All times in ms.
// spare: the least time that any of a picture's sends lay waiting for the card. It is known about three pictures after the
// picture was begun, and only of every third picture (the time stamps cost the card .13 ms), so what has been put off since
// then is counted already.
#pragma once
#include <algorithm>
#include <cmath>
#include <deque>

class StartPacer {
public:
	double margin = 4;                               // so much spare is left: pictures are not alike
	void clear() { *this = StartPacer(margin); }
	StartPacer() = default;
	explicit StartPacer(double m) : margin(m) {}

	void picture(double now, long long number, double begun, double spare)      // the card has got to all of this picture's work; when it began on it
	{
		if (!pictures_.empty() && (now - heard_ > kStale || begun <= pictures_.back().begun)) pictures_.clear();
		heard_ = now;
		pictures_.push_back({number, begun, spare});
		since_ = 0;
		for (const double s : shifts_) since_ += s;
		if (pictures_.size() > kKept) pictures_.pop_front();
	}

	// The game wants to begin on a picture now. Returns when it should: now, or a little later.
	double begin(double now)
	{
		const double each = period(now);
		double at = now;
		if (each > 0 && last_ > 0 && now - last_ < 3 * each) {
			double spare = 1e9;
			for (size_t i = pictures_.size() - kLowest; i < pictures_.size(); ++i) spare = std::min(spare, pictures_[i].spare);
			const bool empty = spare < .5;           // the card stood waiting, or nearly: no holding back
			spare -= since_;
			const double over = spare - margin;
			const double ideal = last_ + each + (over > 0 ? std::min(.15 * over, .04 * each) : std::max(.5 * over, -.3 * each));
			if (!empty) at = std::clamp(ideal, now, now + std::min(each, kMost));
			shifts_.push_back(std::clamp(at - last_ - each, -each, each));
			since_ += shifts_.back();
			if (shifts_.size() > kLate) shifts_.pop_front();
		}
		else shifts_.clear(), since_ = 0;
		last_ = at;
		return at;
	}

private:
	static constexpr size_t kKept = 7, kNeeded = 4, kLowest = 2, kLate = 3;
	static constexpr double kStale = 250, kMost = 40;
	struct Picture { long long number; double begun, spare; };
	std::deque<Picture> pictures_;
	std::deque<double> shifts_;                      // how much later than a picture's time after the last one, the newest ones
	double since_ = 0;                               // the sum of those that the last picture heard of does not show yet
	double heard_ = 0, last_ = 0;

	double period(double now) const                  // the card's time for a picture; 0: not steady enough to tell
	{
		if (pictures_.size() < kNeeded || now - heard_ > kStale) return 0;
		const double each = (pictures_.back().begun - pictures_.front().begun) / double(std::max(pictures_.back().number - pictures_.front().number, 1ll));
		return each > 3 && each < 70 ? each : 0;
	}
};
