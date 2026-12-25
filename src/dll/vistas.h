// The photo look: the whole picture's colours and light as in photos of real streets, by HyPER-GAN's network trained on
// Mapillary Vistas (tools\make_vistas_model.py). The helper gets the small picture that the faces are searched in (faces.cpp),
// and answers with how the colours were changed in each part of it (src\helper\vistas_look.h), not with a picture. The final
// scaler lays that on the sharp picture, so nothing gets softer. An answer comes some pictures late, and only four times
// a second (as often as the NPU has time, the light jumped): the look glides there in about half a second.
// It is moved to where everything is now with the game's motion vectors (src\shaders\vistas.hlsl).
#pragma once
#include "mod.h"
#include <chrono>
#include "../common/shared.h"

class Vistas {
public:
	struct Drawn { float strength = 0, hues = 0, size[2] = {1, 1}; };     // size: how much of the answer the picture fills
	static constexpr UINT kDescriptors = 7;
	// Which picture is shown now, from Faces::record(). job: the one that was made of it, or 0.
	struct Shown { UINT64 picture = 0, run = 0; bool same = false, scene = false,
		motion = false; long long job = 0; D3D12_GPU_DESCRIPTOR_HANDLE motionView{}; };
	bool prepare(ID3D12Device *device, ID3D12DescriptorHeap *heap, UINT first);     // without it, there is only no photo look
	// Fetches the newest answer. s and answers are null when there is no helper to give any.
	Drawn record(ID3D12GraphicsCommandList *list, const shared::Faces *s, ID3D12Resource *answers, Size size, const Shown &shown);
	D3D12_GPU_DESCRIPTOR_HANDLE table() const;       // what the final scaler reads
	void forget();
	long long made() const { return made_; }         // for the tests
	std::atomic<bool> stays{false};                  // for the tests: the look is not moved

private:
	static constexpr UINT kSteps = 64;               // pictures back
	enum Place { kMoved0, kMoved1, kNewest, kStepsIn, kStepsOut, kMovedOut0, kMovedOut1, kPlaces };
	static_assert(kPlaces == kDescriptors);
	void follow(ID3D12GraphicsCommandList *list, const Shown &shown, float fillsX, float fillsY);
	D3D12_GPU_DESCRIPTOR_HANDLE gpu(UINT i) const;

	ComPtr<ID3D12DescriptorHeap> heap_;
	UINT first_ = 0, descriptorBytes_ = 0;
	ComPtr<ID3D12RootSignature> signature_;
	ComPtr<ID3D12PipelineState> keep_, follow_;
	ComPtr<ID3D12Resource> texture_, steps_, moved_[2];     // the newest answer; the way back from each picture; the look as it lies now
	int current_ = 0;                                // of moved_
	bool any_ = false;                               // there is something in it
	UINT64 step_ = 0, picture_ = 0, run_ = 0, newestStep_ = 0;     // step_: pictures so far; newestStep_: the answer's one
	struct { long long job; UINT64 step; } asked_[64]{};
	std::atomic<long long> made_{0};
	ULONGLONG newestAt_ = 0, reported_ = 0;
	std::chrono::steady_clock::time_point followedAt_{};
	long long reportedMade_ = 0;
	float strength_ = 0;
};
extern Vistas vistas;
