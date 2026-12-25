// The networks for lifelike faces, in the time that FSR 4 leaves on the NPU: the finder, and the looks cut into pieces.
// A look is loaded when it is first wanted, and kept.
// FSR 4 always goes first, and one piece at a time runs between its pictures.
#pragma once
#include <arm_neon.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "../../third_party/onnxruntime/onnxruntime_c_api.h"
#include "../common/shared.h"
#include "vistas_look.h"

// How awake the NPU is kept while it works. "burst" has the processor ask it over and over whether it is done: 2.4 to
// 2.7 ms of processor time for each picture of FSR 4 against 1.1, for 0.4 ms less on the NPU, which has a whole picture's time.
inline const char *atWork = "sustained_high_performance";

class FaceNetwork {
public:
	FaceNetwork(const OrtApi *ort, OrtEnv *env, OrtSessionOptions *options, std::wstring models, uint8_t *memory, shared::Faces *faces)
		: ort_(ort), env_(env), options_(options), models_(std::move(models)), memory_(memory), shared_(faces) {}

	void loadIfWanted()                              // on a thread of its own, FSR 4 goes on meanwhile
	{
		const int wanted = shared::loadAcquire(shared_->wanted), wantEyes = shared::loadAcquire(shared_->eyes),
			wantSharp = shared::loadAcquire(shared_->sharp), wantVistas = shared::loadAcquire(shared_->vistas);
		if (wanted < shared::Faces::kOff || wanted >= shared::Faces::kLooks || (!wanted && !wantEyes && !wantSharp && !wantVistas)) return;
		Look *const looks[] = {&onlyEyes_, &clear_, &clearSmall_};     // in the order of shared::Faces::Look
		static_assert(std::size(looks) == shared::Faces::kLooks);
		wanted_ = looks[wanted];
		const int wantedState = shared::loadAcquire(wanted_->state);
		shared::storeRelease(shared_->state, wantedState);
		// full detail: when it is ready, its 128 one too, for the small faces
		Look *const smaller = wantedState == shared::Faces::kReady ? wanted_->smaller : nullptr;
		const int sharpState = shared::loadAcquire(sharp_.state);
		shared::storeRelease(shared_->sharpState, sharpState);
		const int vistasState = shared::loadAcquire(vistas_.state);
		shared::storeRelease(shared_->vistasState, vistasState);
		Look *const next = wantedState == shared::Faces::kNotLoaded ? wanted_ : smaller
			&& shared::loadAcquire(smaller->state) == shared::Faces::kNotLoaded ? smaller
			: wantSharp && wantedState == shared::Faces::kReady && sharpState == shared::Faces::kNotLoaded ? &sharp_
			: wantVistas && wantedState == shared::Faces::kReady && vistasState == shared::Faces::kNotLoaded ? &vistas_ : nullptr;
		if (!next || shared::loadAcquire(loading_)) return;
		shared::storeRelease(loading_, next);
		shared::storeRelease(next->state, int(shared::Faces::kLoading));
		if (next == wanted_) shared::storeRelease(shared_->state, int(shared::Faces::kLoading));
		HANDLE thread = CreateThread(nullptr, 0, [](void *self) -> DWORD {
			auto &me = *static_cast<FaceNetwork *>(self);
			Look *target = shared::loadAcquire(me.loading_);
			const bool loaded = me.load(*target);
			SYSTEMTIME t;
			GetLocalTime(&t);
			printf("%02d:%02d:%02d faces: %ls %s\n", t.wHour, t.wMinute, t.wSecond, target->name, loaded ? "loaded" : "not possible");
			fflush(stdout);
			shared::storeRelease(target->state, int(loaded ? shared::Faces::kReady : shared::Faces::kNotPossible));
			shared::storeRelease(me.loading_, static_cast<Look *>(nullptr));
			return 0;
		}, this, 0, nullptr);
		if (thread) CloseHandle(thread);
		else {
			shared::storeRelease(next->state, int(shared::Faces::kNotPossible));
			shared::storeRelease(loading_, static_cast<Look *>(nullptr));
		}
	}
	void setBurst(bool on)
	{
		if (burst_ == on) return;
		const char *key = "ep.dynamic.qnn_htp_performance_mode";
		const char *value = on ? atWork : "power_saver";
		const auto apply = [&](OrtSession *s) {
			if (!s) return;
			if (OrtStatus *err = ort_->SetEpDynamicOptions(s, &key, &value, 1)) ort_->ReleaseStatus(err);
		};
		if (shared::loadAcquire(findReady_)) apply(find_.session);
		for (Look *l : {&clear_, &clearSmall_, &sharp_, &vistas_})
			if (shared::loadAcquire(l->state) == shared::Faces::kReady)
				for (Piece &p : l->pieces) apply(p.session);
		burst_ = on;
	}
	// Does one piece of work, if there is any that can be done in time. ready: the newest job whose pictures are in the memory.
	bool step(uint64_t ready, double millisecondsLeft)
	{
		if (!job_) {
			if (vistasJob_ && photoLook(ready, millisecondsLeft)) return true;
			if (!wanted_ || shared::loadAcquire(wanted_->state) != shared::Faces::kReady || ready == UINT64_MAX) return false;
			if ((long long)(ready) <= shared::loadAcquire(shared_->answered) || findTime_ > millisecondsLeft) return false;
			const bool noFaces = !shared::loadAcquire(shared_->wanted) && !shared::loadAcquire(shared_->eyes) && !shared::loadAcquire(shared_->sharp);
			if (shared::loadAcquire(shared_->vistas) && shared::loadAcquire(vistas_.state) == shared::Faces::kReady
				&& GetTickCount64() - vistasAt_ >= kPhotoEvery) vistasJob_ = (long long)(ready);
			// at an even pace, faces or not: the card glides between the answers, and the NPU has time for the rest
			if (noFaces) {                           // nobody to search for: only the photo look, next
				shared::storeRelease(shared_->answered, (long long)(ready));
				return vistasJob_ != 0;
			}
			job_ = (long long)(ready);               // older ones are skipped
			const size_t slot = size_t(job_ % shared::kFaceSlots);
			const int hasLook = shared::loadAcquire(shared_->look[slot]);
			look_ = wanted_;                         // stays the same until this job is done
			if (look_->smaller && shared::loadAcquire(look_->smaller->state) == shared::Faces::kReady
				&& shared::loadAcquire(shared_->little[slot])) look_ = look_->smaller;
			pieces_ = shared::loadAcquire(shared_->model[slot]) ? look_->pieces.size() : 0;
			sharpen_ = hasLook && shared::loadAcquire(shared_->sharpen[slot]) && shared::loadAcquire(sharp_.state) == shared::Faces::kReady;
			setSharp(slot, 0);
			piece_ = 0;
			work_ = 0;
			const bool good = timed(findTime_, [&] { return find(); });
			if (!good) return giveUp();
			if ((!shared::loadAcquire(shared_->wanted) && !shared::loadAcquire(shared_->eyes) && !sharpen_) || !hasLook) finished(false);
			else if (!pieces_ && !sharpen_) finished(true);
			return true;
		}
		const bool sharpening = piece_ == pieces_;           // last, after the look's own pieces
		Piece &piece = sharpening ? sharp_.pieces[0] : look_->pieces[piece_];
		if (piece.time > millisecondsLeft) {
			// Recover from a one-off slow run without decaying past what the hardware can actually do;
			// after 10 s without running, relax the floor slightly every 2 s so cooling can be detected.
			const ULONGLONG nowMs = GetTickCount64();
			if (piece.lastRun && nowMs - piece.lastRun > 10000 && nowMs - piece.lastRelax > 2000) {
				piece.best = std::max(1.0, piece.best * .98);
				piece.lastRelax = nowMs;
			}
			const double floor = piece.best > 0 ? std::max(1.0, piece.best * .9) : 0.;
			if (piece.time > floor && millisecondsLeft >= floor) piece.time = std::max(floor, piece.time * .995);
			return false;
		}
		double measured = 0;
		if (!timed(piece.time, [&] { return run(piece, int(job_ % shared::kFaceSlots)); }, nullptr, &measured)) {
			if (!sharpening) return giveUp();
			shared::storeRelease(sharp_.state, int(shared::Faces::kNotPossible));     // the look itself is good
			finished(true);
			return true;
		}
		piece.best = piece.best > 0 ? std::min(piece.best, measured) : measured;
		piece.lastRun = piece.lastRelax = GetTickCount64();
		if (sharpening) setSharp(size_t(job_ % shared::kFaceSlots), 1);
		++piece_;
		if (piece_ == pieces_ + sharpen_) {
			shared::storeRelease(shared_->milliseconds, float(work_));
			finished(true);
		}
		return true;
	}
	uint64_t next() const { return uint64_t(shared::loadAcquire(shared_->answered) + 1); }     // the job to wait for

private:
	// The photo look of a job's small picture, after its faces. The finder has seen the picture by now, so its black rows may
	// be filled: a mirror, or the network would think of a dark ground.
	bool photoLook(uint64_t ready, double millisecondsLeft)
	{
		// its place is soon used again
		if ((long long)(ready) >= vistasJob_ + shared::kFaceSlots - 2 || !shared::loadAcquire(shared_->vistas)) return vistasJob_ = 0, false;
		Piece &piece = vistas_.pieces[0];
		if (piece.time > millisecondsLeft) return false;
		const int slot = int(vistasJob_ % shared::kFaceSlots);
		uint8_t *const picture = memory_ + slot * shared::kFaceInputStep + shared::kFindOffset;
		const long long next = shared::loadAcquire(shared_->vistasMade) + 1;
		double work = 0;
		if (GetTickCount64() - vistasAt_ > 2000) photo_->forget();
		const bool good = timed(piece.time, [&] {
			constexpr size_t row = shared::kFindWidth * 3;
			const int rows = std::clamp(shared::loadAcquire(shared_->findRows), shared::kFindHeight / 2, shared::kFindHeight);
			for (int y = rows; y < shared::kFindHeight; ++y) memcpy(picture + y * row, picture + (2 * rows - 1 - y) * row, row);
			if (!run(piece, slot)) return false;
			photo_->work(picture, vistasAnswer_,
				reinterpret_cast<uint16_t *>(memory_ + shared::kVistasOffset + size_t(next % shared::kVistasPlaces) * shared::kVistasStep));
			return true;
		}, &work);
		const long long job = std::exchange(vistasJob_, 0);
		vistasAt_ = GetTickCount64();
		if (!good) {
			shared::storeRelease(vistas_.state, int(shared::Faces::kNotPossible));
			return false;
		}
		shared::storeRelease(shared_->vistasMilliseconds, float(work));
		shared_->vistasFor[next % shared::kVistasPlaces] = job;
		shared::storeRelease(shared_->vistasMade, next);
		return true;
	}

	static constexpr int kTrial = shared::kFaceSlots, kPlaces = kTrial + 1;     // one more place, for the first runs
	struct Cell { float x, y, w, h, score, eyes[4]; };
	struct Piece {
		OrtSession *session = nullptr;
		double time = 0, best = 0;                   // milliseconds: recent EMA and fastest observed run (floor)
		ULONGLONG lastRun = 0, lastRelax = 0;
		std::vector<std::string> inputNames, outputNames;
		std::vector<const char *> inputPtrs, outputPtrs;
		std::vector<OrtValue *> inputs[kPlaces], outputs[kPlaces];     // only the ends differ between the places
	};

	struct Look {
		const wchar_t *name;                         // of the files: name_0.onnx and so on
		size_t count;                                // how many pieces
		std::vector<Piece> pieces;
		volatile int state = shared::Faces::kNotLoaded;
		Look *smaller = nullptr;                     // as good for small faces, and faster
	};

	bool good(OrtStatus *status)                     // the game goes on without faces if something is wrong here
	{
		if (!status) return true;
		printf("faces: %s\n", ort_->GetErrorMessage(status));
		fflush(stdout);
		ort_->ReleaseStatus(status);
		return false;
	}
	template <class F> bool timed(double &usual, F f, double *total = nullptr, double *measured = nullptr)
	{
		static const double toMs = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return 1000.0 / q.QuadPart; }();
		LARGE_INTEGER a, b;
		QueryPerformanceCounter(&a);
		const bool result = f();
		QueryPerformanceCounter(&b);
		const double ms = double(b.QuadPart - a.QuadPart) * toMs;
		usual = usual ? usual + .1 * (std::min(ms, 2 * usual) - usual) : ms;
		*(total ? total : &work_) += ms;
		if (measured) *measured = ms;
		return result;
	}
	void setSharp(size_t slot,
		uint32_t made) { memcpy(memory_ + shared::kFaceAnswersOffset + slot * shared::kFaceAnswerStep + shared::kSharpMade, &made, sizeof made); }
	bool giveUp()
	{
		shared::storeRelease(look_->state, int(shared::Faces::kNotPossible));
		shared::storeRelease(shared_->state, int(shared::Faces::kNotPossible));
		job_ = 0;
		return false;
	}
	void finished(bool changed)
	{
		const long long slot = job_ % shared::kFaceSlots;
		if (changed) {
			shared::storeRelease(*reinterpret_cast<volatile uint32_t *>(memory_ + shared::kFaceAnswersOffset + (slot + 1) * shared::kFaceAnswerStep - 4), uint32_t(job_));
			shared::storeRelease(shared_->done[slot], job_);
		}
		shared::storeRelease(shared_->answered, job_);
		job_ = 0;
	}

	// A piece's inputs are the outputs of the ones before it, by name: "in_d0" is the "out_d0" of an earlier piece, and
	// "x" the last piece's "y". own gives the places of what comes from the game and goes back to it.
	bool open(const wchar_t *file, Piece &p, std::map<std::string, OrtValue *> &known, uint8_t *const *firstInput, uint8_t *const *lastOutput)
	{
		if (!good(ort_->CreateSession(env_, (models_ + file).c_str(), options_, &p.session))) return false;
		OrtAllocator *allocator;
		if (!good(ort_->GetAllocatorWithDefaultOptions(&allocator))) return false;
		for (const bool input : {true, false}) {
			size_t count;
			if (!good(input ? ort_->SessionGetInputCount(p.session, &count) : ort_->SessionGetOutputCount(p.session, &count))) return false;
			for (size_t i = 0; i < count; ++i) {
				char *text;
				OrtTypeInfo *info = nullptr;
				const OrtTensorTypeAndShapeInfo *tensor = nullptr;
				ONNXTensorElementDataType type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
				size_t dimensions = 0;
				if (!good(input ? ort_->SessionGetInputName(p.session, i, allocator, &text) : ort_->SessionGetOutputName(p.session, i,
					allocator, &text))) return false;
				const std::string name = text;
				(void)ort_->AllocatorFree(allocator, text);
				if (!good(input ? ort_->SessionGetInputTypeInfo(p.session, i, &info) : ort_->SessionGetOutputTypeInfo(p.session, i, &info))) return false;
				std::vector<int64_t> shape;
				const bool okInfo = good(ort_->CastTypeInfoToTensorInfo(info, &tensor)) && good(ort_->GetTensorElementType(tensor, &type)) &&
					good(ort_->GetDimensionsCount(tensor, &dimensions)) && (shape.resize(dimensions), good(ort_->GetDimensions(tensor,
						shape.data(), dimensions)));
				ort_->ReleaseTypeInfo(info);
				if (!okInfo) return false;
				size_t bytes = type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ? 4 : type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16 ? 2 : 1;
				for (const int64_t n : shape) bytes *= size_t(std::max<int64_t>(n, 1));

				(input ? p.inputNames : p.outputNames).push_back(name);
				uint8_t *const *own = input ? (name == "x" || name == "picture" ? firstInput : nullptr) : name == "y" ? lastOutput : nullptr;
				const std::string key = name.starts_with("in_") ? "out_" + name.substr(3) : name == "x" ? "y" : name;
				OrtValue *value = nullptr;
				if (!own) {
					if (input) value = known[key];
					else {
						storage_.emplace_back(bytes + 128);     // the NPU likes it aligned
						if (!good(tensorAt(reinterpret_cast<uint8_t *>((uintptr_t(storage_.back().data()) + 127) & ~uintptr_t(127)), bytes,
							shape, type, &value))) return false;
						made_[name] = value;
					}
					if (!value) {
						printf("faces: %ls has no %s\n", file, name.c_str());
						return false;
					}
				}
				for (int s = 0; s < kPlaces; ++s) {
					if (own && !good(tensorAt(own[s], bytes, shape, type, &value))) return false;
					(input ? p.inputs : p.outputs)[s].push_back(value);
				}
			}
		}
		for (auto &[name, value] : made_) known[name] = value;
		made_.clear();
		p.inputPtrs.clear();
		p.outputPtrs.clear();
		for (auto &n : p.inputNames) p.inputPtrs.push_back(n.c_str());
		for (auto &n : p.outputNames) p.outputPtrs.push_back(n.c_str());
		return true;
	}
	OrtStatus *tensorAt(uint8_t *memory, size_t bytes, const std::vector<int64_t> &shape, ONNXTensorElementDataType type, OrtValue **value)
	{
		if (!memoryInfo_)
			if (OrtStatus *s = ort_->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memoryInfo_)) return s;
		return ort_->CreateTensorWithDataAsOrtValue(memoryInfo_, memory, bytes, shape.data(), shape.size(), type, value);
	}
	bool run(Piece &p, int slot)
	{
		return good(ort_->Run(p.session, nullptr, p.inputPtrs.data(), p.inputs[slot].data(), p.inputPtrs.size(), p.outputPtrs.data(),
			p.outputPtrs.size(), p.outputs[slot].data()));
	}

	bool load(Look &look)
	{
		uint8_t *pictures[kPlaces], *crops[kPlaces], *answers[kPlaces];
		for (int s = 0; s < kPlaces; ++s) {
			crops[s] = memory_ + (s == kTrial ? shared::kFaceTrialOffset : s * shared::kFaceInputStep);
			pictures[s] = crops[s] + shared::kFindOffset;
			answers[s] = memory_ + (&look == &sharp_ ? shared::kSharpOffset + s * shared::kSharpStep : shared::kFaceAnswersOffset + s * shared::kFaceAnswerStep);
		}
		std::map<std::string, OrtValue *> known;
		if (!shared::loadAcquire(findReady_)) {
			Piece finder{};
			if (!open(L"find.onnx", finder, known, pictures, nullptr)) {
				if (finder.session) ort_->ReleaseSession(finder.session);
				return false;
			}
			static const char *names[] = {"cls", "obj", "bbox", "kps"};
			for (int n = 0; n < 4; ++n)
				for (int i = 0; i < 3; ++i) {
					OrtValue *v = known[std::string(names[n]) + "_" + std::to_string(8 << i)];
					if (!v || !good(ort_->GetTensorMutableData(v, reinterpret_cast<void **>(&found_[n][i])))) {
						ort_->ReleaseSession(finder.session);
						return false;
					}
				}
			if (!run(finder, kTrial)) {              // the first run is slow
				ort_->ReleaseSession(finder.session);
				return false;
			}
			find_ = std::move(finder);
			shared::storeRelease(findReady_, 1);
		}
		look.pieces.resize(look.count);
		for (size_t i = 0; i < look.pieces.size(); ++i)
			if (!open((look.name + (L"_" + std::to_wstring(i)) + L".onnx").c_str(), look.pieces[i], known,
				i ? nullptr : &look == &vistas_ ? pictures : crops, i + 1 < look.pieces.size() || &look == &vistas_ ? nullptr : answers)) return false;
		if (&look == &vistas_ && !good(ort_->GetTensorMutableData(look.pieces[0].outputs[0][0],
			reinterpret_cast<void **>(const_cast<uint16_t **>(&vistasAnswer_))))) return false;
		double trials = 0;
		const ULONGLONG nowMs = GetTickCount64();
		for (int i = 0; i < 2; ++i) {
			for (auto &p : look.pieces) {
				double time = 0;
				if (!timed(time, [&] { return run(p, kTrial); }, &trials)) return false;
				p.time = i ? std::min(p.time, time) : time;
				p.best = p.time;
				p.lastRun = p.lastRelax = nowMs;
			}
		}
		// the soft shape of a head with its hair, which the last piece has multiplied its answer by, see make_face_models.py
		if (!mask_.empty()) return true;             // the same for all looks, and faces may already use it
		mask_.resize(size_t(shared::kFaceSize) * shared::kFaceSize);
		for (int y = 0; y < shared::kFaceSize; ++y)
			for (int x = 0; x < shared::kFaceSize; ++x) {
				const float across = float(x) / shared::kFaceSize, down = float(y) / shared::kFaceSize,
					k = std::clamp((down - .34f) / .28f, 0.f, 1.f), t = k * k * (3 - 2 * k);
				const float distance = std::pow(std::abs(across - .5f) / (.485f - .03f * t), 4 - 2 * t) + std::pow(std::abs(down - .48f) / .475f, 4 - 2 * t);
				mask_[size_t(y) * shared::kFaceSize + x] = std::clamp((2.4f - .8f * t) * (1 - distance), 0.f, 1.f);
			}
		return true;
	}

	// The biggest faces, but rather the ones it found last time: the answers of all cells that mean the same face are mixed.
	bool find()
	{
		const int slot = int(job_ % shared::kFaceSlots);
		if (!run(find_, slot)) return false;
		std::vector<Cell> cells;
		for (int i = 0; i < 3; ++i) {
			const int stride = 8 << i, across = shared::kFindWidth / stride, down = shared::kFindHeight / stride;
			for (int n = 0; n < across * down; ++n) {
				const float score = std::sqrt(std::clamp(found_[0][i][n], 0.f, 1.f) * std::clamp(found_[1][i][n], 0.f, 1.f)),
					*b = found_[2][i] + n * 4, *e = found_[3][i] + n * 10;
				const auto x = [&](float v) { return (n % across + v) * stride; };
				const auto y = [&](float v) { return (n / across + v) * stride; };
				if (score > .5f) cells.push_back({x(b[0]), y(b[1]), std::exp(b[2]) * stride, std::exp(b[3]) * stride, score, {x(e[0]),
					y(e[1]), x(e[2]), y(e[3])}});
			}
		}
		const auto same = [](const Cell &a, const Cell &b) { return std::abs(a.x - b.x) < b.h / 2 && std::abs(a.y - b.y) < b.h / 2; };
		std::vector<Cell> faces;
		while (faces.size() < shared::kNearFaces) {
			const Cell *best = nullptr;
			float most = 0;
			for (const Cell &c : cells) {
				bool known = false;
				for (const Cell &l : last_) known |= l.score > 0 && same(c, l);
				const float value = c.h * c.score * (known ? 1.5f : 1.f);
				if ((known || c.score > .7f) && value > most) {
					most = value;
					best = &c;
				}
			}
			if (!best) break;
			const Cell main = *best;
			Cell face{};
			std::erase_if(cells, [&](const Cell &c) {
				const float w = std::min(c.x + c.w / 2, main.x + main.w / 2) - std::max(c.x - c.w / 2, main.x - main.w / 2);
				const float h = std::min(c.y + c.h / 2, main.y + main.h / 2) - std::max(c.y - c.h / 2, main.y - main.h / 2);
				const float both = w > 0 && h > 0 ? w * h / (c.w * c.h + main.w * main.h - w * h) : 0, k = c.score * c.score;
				if (both >= .6f) {
					face.x += k * c.x;
					face.y += k * c.y;
					face.h += k * c.h;
					for (int i = 0; i < 4; ++i) face.eyes[i] += k * c.eyes[i];
					face.score += k;
				}
				return both > .3f || same(c, main);
			});
			for (float *v : {&face.x, &face.y, &face.h, face.eyes, face.eyes + 1, face.eyes + 2, face.eyes + 3}) *v /= face.score;
			face.score = main.score;
			faces.push_back(face);
		}

		Cell now[shared::kNearFaces]{};              // each face keeps its place as long as it is seen
		bool placed[shared::kNearFaces]{};
		for (const int round : {0, 1, 2})            // its own place, else a free one, else any
			for (size_t f = 0; f < faces.size(); ++f)
				for (int i = 0; i < shared::kNearFaces && !placed[f]; ++i)
					if (now[i].score <= 0 && (round == 0 ? last_[i].score > 0 && same(faces[f], last_[i]) : round == 1 ? last_[i].score <= 0 : true)) {
						now[i] = faces[f];
						placed[f] = true;
					}
		for (int i = 0; i < shared::kNearFaces; ++i) {
			if (now[i].score > 0) {
				if (last_[i].score > 0 && same(now[i], last_[i]))     // the eyes sit still in the head, what the network says does not
					for (int v = 0; v < 4; ++v) {
						const float middle = v % 2 ? now[i].y : now[i].x, before = v % 2 ? last_[i].y : last_[i].x;
						now[i].eyes[v] += .5f * (middle + (last_[i].eyes[v] - before) / last_[i].h * now[i].h - now[i].eyes[v]);
					}
				last_[i] = now[i];
				lost_[i] = 0;
			}
			else if (++lost_[i] > 10) last_[i] = {};
		}
		eyes(slot, now);
		shared_->found = -1;
		MemoryBarrier();
		for (int i = 0; i < shared::kNearFaces; ++i) {
			auto &to = shared_->face[i];
			to.x = now[i].x;
			to.y = now[i].y;
			to.height = now[i].h;
			to.score = now[i].score;
		}
		MemoryBarrier();
		shared_->found = job_;
		return true;
	}
	// Tells the graphics card where the eyes of the job's face are. Less sure when the head is turned away.
	void eyes(int slot, const Cell *now)
	{
		float to[5]{};
		for (int i = 0; i < shared::kNearFaces; ++i) {
			const Cell &c = now[i];
			const float x = shared_->at[slot][0], y = shared_->at[slot][1], h = shared_->at[slot][2];
			if (c.score <= 0 || std::abs(c.x - x) > h / 2 || std::abs(c.y - y) > h / 2) continue;
			memcpy(to, c.eyes, sizeof c.eyes);
			const float t = std::clamp((std::hypot(c.eyes[2] - c.eyes[0], c.eyes[3] - c.eyes[1]) / c.h - .2f) / .1f, 0.f, 1.f);
			to[4] = t * t * (3 - 2 * t);
			break;
		}
		memcpy(memory_ + shared::kFaceAnswersOffset + slot * shared::kFaceAnswerStep + shared::kEyesOffset, to, sizeof to);
	}

	const OrtApi *ort_;
	OrtEnv *env_;
	OrtSessionOptions *options_;
	OrtMemoryInfo *memoryInfo_ = nullptr;
	std::wstring models_;
	uint8_t *memory_;
	shared::Faces *shared_;
	Piece find_;
	volatile int findReady_ = 0;
	bool burst_ = true;
	Look clearSmall_{L"cnn_128", 3}, clear_{L"cnn", 3, {}, shared::Faces::kNotLoaded, &clearSmall_}, onlyEyes_{L"eyes", 0},
		sharp_{L"sharp", 1}, vistas_{L"vistas", 1};
	std::unique_ptr<VistasLook> photo_ = std::make_unique<VistasLook>();     // more than a megabyte: too big for the stack
	const uint16_t *vistasAnswer_ = nullptr;         // of the network, blue, green, red
	long long vistasJob_ = 0;                        // whose picture is next, 0 = none
	static constexpr ULONGLONG kPhotoEvery = 230;     // milliseconds from one photo look to the next: four a second
	ULONGLONG vistasAt_ = 0;                         // when the last one was made
	Look *look_ = nullptr, *wanted_ = nullptr, *volatile loading_ = nullptr;
	std::vector<std::vector<uint8_t>> storage_;
	std::map<std::string, OrtValue *> made_;
	// for each cell: is it the middle of something, of a face, where are its edges, and its eyes, nose and mouth
	float *found_[4][3]{};
	std::vector<float> mask_;
	Cell last_[shared::kNearFaces]{};
	int lost_[shared::kNearFaces]{};
	long long job_ = 0;
	size_t piece_ = 0, pieces_ = 0;                  // pieces_: of the look; after them the sharpening, if sharpen_
	bool sharpen_ = false;
	double work_ = 0, findTime_ = 0;
};
