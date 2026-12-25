#pragma once
#include "mod.h"
#include <functional>
#include "../../third_party/xess/xess.h"
#include "../../third_party/xess/xess_d3d12.h"
#include "../common/shared.h"

namespace upscaler {
// Draws the picture with FSR 4 on the game's command list, or calls xess(forget its history) to let Intel's XeSS do it.
xess_result_t draw(ID3D12GraphicsCommandList *list, const xess_d3d12_execute_params_t *parameters, const std::function<xess_result_t(bool)> &xess);
// What the faces need, when a picture is shown: which picture of FSR 4's it is (one before the last the card was given),
// how it moved since the one before, and the way to the NPU.
struct FaceLink {
	shared::Faces *shared;
	HANDLE memory;
	ComPtr<ID3D12Fence> fence;                       // "the input to job n is ready"
	UINT64 run, picture;                             // run: changes with each new helper, which counts jobs from 1 again
	ComPtr<ID3D12Resource> motion;                   // and depth; null: not known
	ComPtr<ID3D12Resource> people;                   // where they are in it (x skin and hair, y all of them), or null; for pixel shaders
	bool between = false;                            // what is shown is the picture made between this one and the one before
	bool sameScene;                                  // the game did not ask to forget the pictures before
	ComPtr<ID3D12Fence> drawn;                       // to wait for when the picture was drawn on another queue, or null
	UINT64 drawnPicture;
};
UINT64 lastSent();                                   // the last picture the card was given
extern std::atomic<unsigned> otherThanGuessed;       // how often faceLink() had taken another one than the simple rule
bool faceLink(ID3D12CommandQueue *queue, FaceLink &link);     // false: FSR 4 is not running
struct Load { float picture, npu, late; };       // milliseconds per picture, FSR 4's on the NPU, how often it was late (0 to 1)
Load load();
// for the tests: 2 = FSR 4 is running; which network is loaded, -1 while it changes
int testState();
int testNetwork();
extern ComPtr<ID3D12Resource> testPeople;        // stands in for what the effects find
}
