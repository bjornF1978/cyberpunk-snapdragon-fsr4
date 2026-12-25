// Lifelike faces: the biggest faces in the finished picture, up to three and if they are near, get their look from a network on
// the NPU. The network is too slow for the picture it saw, so its answer is moved along with the
// game's own motion vectors, kept to what is as far away as the face, and drawn into a later picture by the final scaler.
// The graphics card itself looks which answers have come, just before it draws. Livelier eyes use the same way, without a
// network of their own: the one that finds the faces tells where the eyes are.
#pragma once
#include "mod.h"
#include "vistas.h"
#include "../common/shared.h"

class Faces {
public:
	static constexpr UINT kDescriptors = 25;
	enum class Note { none, gettingReady, onlyFsr4, notPossible, notHdr, bigNetwork, notInstalled };
	// any: a face or eyes may be drawn in region
	struct Drawn { D3D12_GPU_DESCRIPTOR_HANDLE table; D3D12_GPU_VIRTUAL_ADDRESS constants, arrived; bool any = false; float region[4] = {2, 2, -1, -1}; };

	bool wanted() const { return settings::facesNow() || settings::eyesNow() || settings::sharpNow() || settings::vistasNow() || told_; }
	void possible(bool ordinary) { hdr_ = !ordinary; }
	bool ready();                                    // the network is loaded and FSR 4 is running
	Note note() const { return note_; }              // for the menu
	Note sharpNote() const { return note_ != Note::none ? Note(note_) : Note(sharpNote_); }
	Note vistasNote() const { return vistasNote_; }  // for the photo look, which goes the same way (vistas.h)
	const shared::Faces *helper() const { return shared_; }     // while record() reaches the helper, else null
	ID3D12Resource *vistasAnswers() const { return vistasAnswers_.Get(); }
	const Vistas::Shown &shown() const { return now_; }     // the picture of the last record(), for the photo look
	enum class Load { low, ok, high, tooHigh };
	Load load() const;                               // how busy the NPU is with what is chosen
	int allowed() const { return allowed_; }         // faces at once that the NPU keeps fresh now
	bool prepare(ID3D12Device *device, ID3D12DescriptorHeap *heap, UINT first);     // what the final scaler's shaders always need
	// Puts our steps on the final scaler's list, and gives what its shader needs. source: the finished picture.
	Drawn record(ID3D12GraphicsCommandList *list, ID3D12CommandQueue *queue, UINT buffer, D3D12_GPU_DESCRIPTOR_HANDLE source, Size size);
	void sent(ID3D12CommandQueue *queue);            // the list has been given to the card
	void forget();
	float milliseconds() const { return npu_; }
	int numbers(float *n) const;                     // for the tests

private:
	struct Constants {                               // as in faces_constants.hlsli
		float region[4], regionBefore[4], boxes[shared::kFaceSlots][4];
		UINT jobs[shared::kFaceSlots], fresh[shared::kFaceSlots], ages[shared::kFaceSlots];
		float strengths[shared::kFaceSlots], eyeStrengths[shared::kFaceSlots];
		UINT whose[shared::kFaceSlots];
		float placeSize[2], findScale[2];
		UINT findRows;
		float part;                              // of the way from the picture before that is gone in what is shown
		UINT unused[2];
		float sharpStrengths[shared::kFaceSlots];
	};
	struct Near {                                    // one of the two faces
		float x = 0, y = 0, side = 0;                // the square around it in pixels of the finished picture, x and y in the middle
		bool seen = false;
		int missed = 0;
		float close = 0, fade = 0;             // how near it is, 0 to 1, and how much of its look is shown
		float closeSharp = 0, fadeSharp = 0;         // the same for the sharpening, which reaches farther
		float worth() const { return close + (settings::sharpNow() ? closeSharp : 0); }     // above 0: something is done with it
		long long job = 0;                           // its last one
		bool little = false;                         // the square has few pixels, the 128 network is as good there
	};
	struct Slot { long long job = 0; UINT64 picture = 0; float strength = 0; int face = 0; bool live = false, answered = false,
		sharp = false; float box[4]{}; };
	struct Texture { ComPtr<ID3D12Resource> resource; D3D12_RESOURCE_STATES state; };
	enum Step { kMove, kCrop, kFind, kArrive, kLook, kSharpen, kSteps };

	bool start(HANDLE memory);
	bool check(HRESULT result, const char *step);
	void newFaces(const shared::Faces &s, Size size, float perPixel);
	void change(ID3D12GraphicsCommandList *list, Texture &texture, bool write);
	void report(const shared::Faces &s);
	D3D12_CPU_DESCRIPTOR_HANDLE cpu(UINT i) const;
	D3D12_GPU_DESCRIPTOR_HANDLE gpu(UINT i) const;

	ComPtr<ID3D12Device> device_;
	ComPtr<ID3D12DescriptorHeap> heap_;
	UINT first_ = 0, descriptorBytes_ = 0;
	ComPtr<ID3D12Resource> constantBuffer_, arrived_;
	Constants *constants_ = nullptr;
	const volatile UINT *counts_ = nullptr;          // of the answers, see faces_constants.hlsli
	ComPtr<ID3D12RootSignature> signature_;
	ComPtr<ID3D12PipelineState> steps_[kSteps];
	ComPtr<ID3D12Resource> inputs_, answers_, sharpAnswers_, vistasAnswers_, motions_[8];
	Texture places_[2], crops_, looks_, sharps_;
	int current_ = 0;                                // which of the two says where everything was
	bool started_ = false, failed_ = false, told_ = false, hdr_ = false;
	std::atomic<Note> note_{Note::none}, sharpNote_{Note::none}, vistasNote_{Note::none};
	const shared::Faces *shared_ = nullptr;
	Vistas::Shown now_;
	UINT64 vistasAsked_ = 0;                         // the last picture sent for the photo look alone

	Slot slots_[shared::kFaceSlots];
	UINT64 run_ = 0, picture_ = 0;
	long long asked_ = 0, found_ = 0, pending_ = 0, lastLookJob_ = -1;
	ComPtr<ID3D12Fence> fence_;
	Near near_[shared::kNearFaces];
	bool chosen_[shared::kNearFaces]{};              // the ones that get a look, at most settings::faceCount
	float npu_ = 0;                                  // the NPU's work on the last look
	float rate_ = 0, busy_ = 0;                      // new looks per picture, and the NPU's share of the time
	UINT lastAll_ = 0;
	int allowed_ = shared::kNearFaces;
	bool limited_ = false;
	ULONGLONG changing_ = 0;
	int still_ = 0;
	float region_[4]{};
	struct { int pictures, shown; UINT answers, age, looks, little, between; } sum_{};     // answers and age: at the last report
	ULONGLONG reported_ = 0;
};
extern Faces faces;
