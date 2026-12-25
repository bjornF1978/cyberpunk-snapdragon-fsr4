// The parts of FSR 4 that run on the graphics card. prepare() measures the exposure and writes the network's input to
// the memory shared with the NPU; finish() turns the network's answer and the history into the finished picture.
#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <vector>
#include "../common/shared.h"

class Fsr4Gpu {
public:
	template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
	struct Texture {
		Ptr<ID3D12Resource> resource;
		D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
	};
	struct Constants {                          // the shaders' own layout
		float inverseSize[2], scale[2], inverseScale[2], jitter[2], motionScale[2], outputSize[2], inputSize[2], motionJitter[2];
		UINT width, height, reset, inputWidth, inputHeight;
		float exposure, previousExposure;
		UINT sharpen;
		float sharpness;
		UINT networkWidth;                      // how far apart the rows of the network's picture lie
		UINT glintFix;                          // 1: the moved history stays within its four nearest points (network_input.hlsl)
		UINT showNow;                           // 1: finish() leaves the output alone, prepare() writes it (see there)
	};
	struct Format {                             // what the game hands over; a change means starting again
		UINT inputWidth = 0, inputHeight = 0, outputWidth = 0, outputHeight = 0;
		DXGI_FORMAT input = DXGI_FORMAT_UNKNOWN, output = DXGI_FORMAT_UNKNOWN;
		bool operator==(const Format &) const = default;
		bool ultraPerformance() const { return float(outputWidth) / inputWidth >= 2.99f; }
		UINT tilesX() const { return (inputWidth + 63) / 64; }
		UINT tilesY() const { return (inputHeight + 63) / 64; }
		// There are three network sizes. A smaller picture lies in the top left corner of the smallest network it fits in, and
		// the rest is left empty, as AMD does, so a screen of any shape works with the same files. The NPU works on all of it.
		bool fits1080p() const { return outputWidth <= 1920 && outputHeight <= 1080; }
		bool fits1440p() const { return outputWidth <= 2560 && outputHeight <= 1440; }
		bool supported() const { return outputWidth <= 3840 && outputHeight <= 2160 && outputWidth >= 960 && outputHeight >= 400; }
		int network() const { return (ultraPerformance() ? shared::kUltraPerformance : 0) | (fits1080p() ? shared::k1080p : fits1440p() ? 0 : shared::k2160p); }
		UINT networkWidth() const { return fits1080p() ? 1920 : fits1440p() ? 2560 : 3840; }
	};
	static constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

	bool start(ID3D12Device *device, HANDLE sharedMemory);
	// After this the next picture must be started with reset and first, the shared memory emptied, and the NPU must have
	// the network for the size.
	bool setFormat(const Format &format);
	const Format &format() const { return format_; }
	Constants constants(float jitterX, float jitterY, bool reset, bool first) const;
	// Colour, motion and depth must be readable by compute shaders.
	// output, or null: the screen's picture too, written here instead of by finish(): the finished picture, moved to where
	// everything is now, so that it is not one picture late. before: what keepMotion() made of the picture before, or null.
	void prepare(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, ID3D12Resource *motion, ID3D12Resource *depth,
		DXGI_FORMAT depthFormat, const Constants &constants,
		ID3D12Resource *output = nullptr, ID3D12Resource *before = nullptr);
	// The same colour and constants as in prepare(); output must be writable by compute shaders.
	void finish(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, ID3D12Resource *output, const Constants &constants, UINT watchPlace = kNoPlace);

	// The blink watch (see blink_watch.hlsl): watchBefore() measures the picture FSR 4 will read, just before prepare(), into
	// one of kWatchPlaces places; finish() with the same place adds the finished picture, which its last step measures while
	// writing it. What a place holds can be read once the card is past that finish().
	static constexpr UINT kWatchPlaces = 8, kWatchBytes = 80, kNoPlace = ~0u;
	void watchBefore(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, UINT place);
	// The game's picture into colour, which FSR 4 reads, before prepare(): points that are not numbers mended, and with
	// spots (Glint fix "calm", once FSR 4 has measured an exposure) small spots above white brought down. See
	// sparkle_calm.hlsl.
	// When compiled with BLINK_WATCH, it also zeroes the blink watch's place and counts mended points there before watchBefore().
	void copy(ID3D12GraphicsCommandList *list, ID3D12Resource *game, ID3D12Resource *motion, Texture &colour, bool spots, UINT watchPlace, const Constants &c,
		ID3D12Resource *depth = nullptr, DXGI_FORMAT depthFormat = DXGI_FORMAT_R32_FLOAT);     // depth: for the sparks where something ends
	// A copy of the texture into a new readback buffer, for the photo; its rows lie pitch bytes apart.
	bool readBack(ID3D12GraphicsCommandList *list, Texture &texture, Ptr<ID3D12Resource> &to, UINT &pitch);
	ID3D12Resource *exposure() const { return exposure_.resource.Get(); }     // R32_FLOAT 2x1; kept in kRead after copy()
#ifdef BLINK_WATCH
	D3D12_UNORDERED_ACCESS_VIEW_DESC watchView(UINT place);
	const UINT *watched(UINT place) const { return watchMemory_ + place % kWatchPlaces * (kWatchBytes / 4); }
#endif


	// Puts motion and depth together in a texture of their size with four half floats. Between prepare() and finish().
	void keepMotion(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, ID3D12Resource *motion, ID3D12Resource *depth,
		DXGI_FORMAT depthFormat, Texture &to);

	bool makeTexture(Texture &texture, UINT width, UINT height, DXGI_FORMAT format);
	void retire(Texture &texture);                  // the card may still be using it
	static void change(ID3D12GraphicsCommandList *list, Texture &texture, D3D12_RESOURCE_STATES state);
	static D3D12_RESOURCE_DESC buffer(UINT64 bytes, D3D12_RESOURCE_FLAGS flags);
	HRESULT error() const { return error_; }
	const char *failedStep() const { return failedStep_; }

private:
	enum Step { kExposure, kNetworkInput, kNetworkInputNow, kReconstruct, kReconstructUltra, kMotionDepth, kSparkleCalm, kSparkleMend, kSparkleSeamScan,
#ifdef BLINK_WATCH
		kWatchInput,
#endif
		kSteps };
	static constexpr UINT kReads = 19, kWrites = 12, kTable = kReads + kWrites;     // descriptors per step
	static constexpr UINT kRing = 8;                                                // pictures that may be on their way at once
	static constexpr UINT kTablesPerPicture = 6, kSizes = 4;
	static constexpr UINT kConstantBytes = 4096, kInputConstants = 512, kWeights = 1024, kFinishConstants = 2560;
	struct Pictures { UINT width = 0, height = 0; Texture history, reprojected, recurrent; };     // one set per output size
	struct Retired { Ptr<ID3D12Resource> resource; UINT picture; };

	bool check(HRESULT result, const char *step);
	bool setOutputSize(UINT width, UINT height);
	D3D12_CPU_DESCRIPTOR_HANDLE slot(UINT table, UINT index) const;
	void clear(UINT table);
	void read(UINT table, UINT index, ID3D12Resource *resource, DXGI_FORMAT format);
	void write(UINT table, UINT index, ID3D12Resource *resource, DXGI_FORMAT format);
	void bind(ID3D12GraphicsCommandList *list) const;
	void run(ID3D12GraphicsCommandList *list, Step step, UINT table, UINT64 constants, UINT groupsX, UINT groupsY) const;

	Ptr<ID3D12Device> device_;
	Ptr<ID3D12RootSignature> signature_;
	Ptr<ID3D12PipelineState> steps_[kSteps];
	Ptr<ID3D12DescriptorHeap> heap_;
	D3D12_CPU_DESCRIPTOR_HANDLE cpuStart_{};
	D3D12_GPU_DESCRIPTOR_HANDLE gpuStart_{};
	UINT descriptorBytes_ = 0;
	Ptr<ID3D12Resource> networkInput_, networkOutput_, constantBuffer_, seamFlag_, seamBits_, seamTiles_;
	UINT64 constantGpu_ = 0;
	UINT seamFrame_ = 1;
#ifdef BLINK_WATCH
	Texture watch_;                                  // the blink watch's places on the card, then copied to watchMemory_
	Ptr<ID3D12Resource> watchReadback_, watchZero_;
	const UINT *watchMemory_ = nullptr;
#endif
	unsigned char *constantMemory_ = nullptr;
	Texture kept_[2];                                // the game's pictures as mended, in half floats: copy() writes one and reads the other
	UINT keptIndex_ = 0;
	Texture exposure_, counter_, brightness_;        // brightness: one number for each 64x64 pixels of the game's picture
	Pictures pictures_[kSizes];
	UINT current_ = 0, nextSize_ = 0, picture_ = 0;
	std::vector<Retired> retired_;
	Format format_;
	HRESULT error_ = S_OK;
	const char *failedStep_ = "";
};
