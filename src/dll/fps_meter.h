// FPS from the exact time of every picture. The figure shown is the mean of the last 150 pictures: fitted to 12 of the game's
// own benchmarks, whose lowest and highest FPS it gives within about half a frame. Earlier, pictures were counted in
// half seconds, which jumped by two whole FPS and more.
#pragma once
#include <algorithm>
#include <mutex>

class FpsMeter {
public:
	struct Slow { double mean = 0, second = 0, picture = 0; };       // FPS, FPS of the slowest second, ms of the slowest picture
	void picture(double now)                         // milliseconds
	{
		std::lock_guard lock(mutex_);
		// loading, or another window
		if (count_ && (now - at(0) > 2000 || now < at(0))) count_ = 0, slowSecond_ = slowPicture_ = sum_ = 0, pictures_ = 0, back_ = 0;
		times_[next_] = now;
		next_ = (next_ + 1) % kRoom;
		count_ = std::min(count_ + 1, kRoom);
		if (count_ < 2) return;
		const double last = now - at(1);
		slowPicture_ = std::max(slowPicture_, last);
		sum_ += last;
		++pictures_;
		back_ = std::min(back_ + 1, count_ - 1);     // the shortest stretch of at least a second, ending now
		while (back_ > 1 && now - at(back_ - 1) >= 1000) --back_;
		if (const double time = now - at(back_); time >= 1000) {
			const double fps = back_ * 1000.0 / time;
			if (slowSecond_ == 0 || fps < slowSecond_) slowSecond_ = fps;
		}
	}
	double fps(double now)                           // 0: no pictures now
	{
		std::lock_guard lock(mutex_);
		const int n = std::min(count_ - 1, 150);
		if (n < 1 || now - at(0) > 2000 || at(0) <= at(n)) return 0;
		return n * 1000.0 / (at(0) - at(n));
	}
	Slow slowest()                                   // since the last call
	{
		std::lock_guard lock(mutex_);
		const Slow s{sum_ > 0 ? pictures_ * 1000.0 / sum_ : 0, slowSecond_, slowPicture_};
		slowSecond_ = slowPicture_ = sum_ = 0;
		pictures_ = 0;
		return s;
	}

private:
	static constexpr int kRoom = 1024;
	double at(int back) const { return times_[(next_ + 2 * kRoom - 1 - back) % kRoom]; }     // 0: the newest
	std::mutex mutex_;
	double times_[kRoom]{}, slowSecond_ = 0, slowPicture_ = 0, sum_ = 0;
	int next_ = 0, count_ = 0, pictures_ = 0, back_ = 0;
};
