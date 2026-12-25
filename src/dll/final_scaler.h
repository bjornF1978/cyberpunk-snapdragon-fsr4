// Our own last step. The game gets pictures of its own size instead of the screen's, and when it shows one, we draw it
// over the whole real picture. The screen therefore never changes mode, also when the game asks for full screen.
// Scene colour and the faces are done in the same step, or in a step of its own when there is nothing to scale.
// This class also keeps what we know about the game's swap chain, whether the scaler runs or not.
#pragma once
#include "faces.h"
#include "mod.h"

class FinalScaler {
public:
	static constexpr UINT kMaxBuffers = 8;

	IDXGISwapChain3 *chain = nullptr;                // the game's; not counted, it belongs to the game
	HWND window = nullptr;
	ComPtr<ID3D12Device> device;
	ComPtr<ID3D12CommandQueue> queue;
	Size game{}, screen{};                           // game: the size the game believes in, also when we do not run
	UINT buffers = 0;
	ComPtr<ID3D12Resource> gamePictures[kMaxBuffers];
	bool running = false;
	bool failed = false;                             // could not start; Windows stretches the picture instead
	bool neverStretched = false;                     // the game made its swap chain so that Windows may not stretch it
	std::atomic<bool> fakeFullscreen{false};         // the game believes it has full screen
	std::atomic<bool> noSceneColour{false};          // chosen, but not possible for this kind of picture

	bool build(Size game, Size screen);              // the real pictures already have the screen's size
	void draw();                                     // the last step for the picture that is shown next
	void release();                                  // the pictures only
	ID3D12Resource *realPicture(UINT i) const { return running && i < buffers ? realPictures_[i].Get() : nullptr; }     // for the tests
	void forget();                                   // the swap chain is gone: everything that belongs to its device goes too
	void takePhoto() { photoWanted_ = true; }        // of the next picture, see photo::Job

private:
	bool check(HRESULT result, const char *step);
	bool makeFixedParts();
	bool makePipelines();
	bool startUnscaled(UINT i, ID3D12Resource *picture);
	HRESULT makePicture(const D3D12_RESOURCE_DESC &description, ComPtr<ID3D12Resource> &picture);
	void waitFor(UINT64 value);
	void measure(UINT buffer);
	D3D12_GPU_DESCRIPTOR_HANDLE findPeople(UINT buffer, bool wanted, bool &found);
	void measureScene(UINT buffer, D3D12_GPU_DESCRIPTOR_HANDLE source);
	bool photograph(ID3D12Resource *picture, const D3D12_RESOURCE_DESC &d, float *constants, photo::Job &job);

	std::atomic<bool> photoWanted_{false};
	DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN, pipelineFormat_ = DXGI_FORMAT_UNKNOWN;
	ComPtr<ID3D12Resource> realPictures_[kMaxBuffers];
	ComPtr<ID3D12CommandAllocator> allocators_[kMaxBuffers];
	ComPtr<ID3D12GraphicsCommandList> list_;
	ComPtr<ID3D12Fence> fence_;
	HANDLE event_ = nullptr;
	UINT64 lastSignal_ = 0, signals_[kMaxBuffers]{};
	ComPtr<ID3D12RootSignature> signature_;
	ComPtr<ID3D12PipelineState> scale_, scaleAndColour_, colour_, measureScene_;
	ComPtr<ID3D12PipelineState> scalePlain_, scaleAndColourPlain_, colourPlain_;     // the same without the faces
	ComPtr<ID3D12Resource> copy_;                    // of the real picture, when nothing is scaled
	ComPtr<ID3D12Resource> cells_, cellsReadback_;
	ComPtr<ID3D12Resource> grid_, gridTex_;          // scene colour 16x9 grid: upload staging ring + R16G16_FLOAT texture
	D3D12_RESOURCE_STATES gridState_ = D3D12_RESOURCE_STATE_COPY_DEST;
	bool gridNeutral_ = false;
	unsigned char *gridMemory_ = nullptr;
	const UINT *cellsRead_ = nullptr;
	UINT64 cellsSignal_ = 0;                         // they are on their way, and here when the fence says so
	bool cellsReal_ = false;                         // with the game's own brightness from before FSR 4
	ComPtr<ID3D12Resource> kept_[kMaxBuffers];       // where that brightness is, as long as the card may read it
	ULONGLONG cellsAsked_ = 0;
	ComPtr<ID3D12Resource> people_[kMaxBuffers];     // where the people are, as long as the card may read it
	// the first holds kMaxBuffers + 1 pictures, then what the faces need; the second one more for the photo
	ComPtr<ID3D12DescriptorHeap> pictureHeap_, targetHeap_;
	UINT pictureBytes_ = 0, targetBytes_ = 0;
	ComPtr<ID3D12QueryHeap> queries_;
	ComPtr<ID3D12Resource> readback_;
	const UINT64 *stamps_ = nullptr;
	UINT64 frequency_ = 0;
	static constexpr UINT kStamps = 5;               // per picture: start, after the copy, the faces, the scene measure, end
	double milliseconds_ = 0, parts_[kStamps - 1]{};
	int measured_ = 0;
	ULONGLONG reported_ = 0;
};
extern FinalScaler scaler;
