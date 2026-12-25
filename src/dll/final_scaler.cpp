#include "final_scaler.h"
#include "scene_colour.h"
#include "upscaler.h"
#include "vistas.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <utility>
#include "final_scaler_vs.h"               // the shaders, made by build.ps1
#include "final_scaler_ps.h"
#include "final_scaler_ps_colour.h"
#include "final_scaler_ps_only_colour.h"
#include "final_scaler_ps_plain.h"
#include "final_scaler_ps_colour_plain.h"
#include "final_scaler_ps_only_colour_plain.h"
#include "scene_measure.h"

FinalScaler scaler;

static std::wstring text(const wchar_t *format, ...)
{
	wchar_t buffer[200];
	va_list arguments;
	va_start(arguments, format);
	_vsnwprintf_s(buffer, _TRUNCATE, format, arguments);
	va_end(arguments);
	return buffer;
}

// Sharpening: strength and overshoot. Measured on eight scenes, they give 93, 100, 108 and 118 % of the sharpness of
// FSR 4 straight to 2560x1440.
static constexpr float kSharpness[4][2] = {{0, 0}, {.3f, .1f}, {.3f, .25f}, {.6f, .25f}};
static constexpr float kSceneColour[4] = {0, .35f, .6f, 1};
static constexpr UINT kConstants = 17;
static constexpr UINT kKept = FinalScaler::kMaxBuffers + 1 + Faces::kDescriptors;     // in the picture heap: the brightness before FSR 4, one for each buffer
static constexpr UINT kGridSrv = kKept + FinalScaler::kMaxBuffers;
static constexpr UINT kPeople = kGridSrv + 1;                    // where the people are, one for each buffer
static constexpr UINT kVistas = kPeople + FinalScaler::kMaxBuffers;     // the photo look
static constexpr UINT kGridPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;          // 256 bytes (>= 16 * 4 bytes)
static constexpr UINT kGridStride = (kGridPitch * scene::kGridDown + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
static int notDrawn = 0;                                        // while scaling: pictures the screen got without our drawing, for the log
static_assert(scene::kGridAcross * 4 <= kGridPitch);

bool FinalScaler::check(HRESULT result, const char *step)
{
	if (FAILED(result)) logLine("final scaler: 0x%08lx from %s", result, step);
	return SUCCEEDED(result);
}
#define TRY(call) if (!check(call, #call)) return false

void FinalScaler::waitFor(UINT64 value)
{
	if (!fence_ || fence_->GetCompletedValue() >= value) return;
	fence_->SetEventOnCompletion(value, event_);
	WaitForSingleObject(event_, 2000);
}

void FinalScaler::release()
{
	if (!running && !gamePictures[0] && !realPictures_[0] && !copy_) return;
	waitFor(lastSignal_);
	for (auto &p : gamePictures) p.Reset();
	for (auto &p : realPictures_) p.Reset();
	copy_.Reset();
	running = false;
}

void FinalScaler::forget()
{
	release();
	for (auto &a : allocators_) a.Reset();
	for (auto &s : signals_) s = 0;
	lastSignal_ = 0;
	list_.Reset();
	fence_.Reset();
	signature_.Reset();
	scale_.Reset();
	scaleAndColour_.Reset();
	colour_.Reset();
	scalePlain_.Reset();
	scaleAndColourPlain_.Reset();
	colourPlain_.Reset();
	measureScene_.Reset();
	cells_.Reset();
	cellsReadback_.Reset();
	cellsRead_ = nullptr;
	cellsSignal_ = 0;
	for (auto &k : kept_) k.Reset();
	for (auto &p : people_) p.Reset();
	grid_.Reset();
	gridTex_.Reset();
	gridState_ = D3D12_RESOURCE_STATE_COPY_DEST;
	gridNeutral_ = false;
	gridMemory_ = nullptr;
	pictureHeap_.Reset();
	targetHeap_.Reset();
	queries_.Reset();
	readback_.Reset();
	stamps_ = nullptr;
	if (event_) CloseHandle(event_);
	event_ = nullptr;
	queue.Reset();
	faces.forget();
	vistas.forget();
	device.Reset();
	chain = nullptr;
	window = nullptr;
	fakeFullscreen = failed = neverStretched = false;
	game = {};
}

// The real pictures may be drawn to both as ordinary and as sRGB colours; an ordinary texture only if that is asked for
// when it is made.
HRESULT FinalScaler::makePicture(const D3D12_RESOURCE_DESC &d, ComPtr<ID3D12Resource> &picture)
{
	const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
	const DXGI_FORMAT srgb = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : d.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_UNKNOWN;
	D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
	ComPtr<ID3D12Device10> device10;
	if (srgb != DXGI_FORMAT_UNKNOWN && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof options))
		&& options.RelaxedFormatCastingSupported && SUCCEEDED(device.As(&device10))) {
		const DXGI_FORMAT both[2] = {d.Format, srgb};
		D3D12_RESOURCE_DESC1 d1{};
		d1.Dimension = d.Dimension;
		d1.Width = d.Width;
		d1.Height = d.Height;
		d1.DepthOrArraySize = d.DepthOrArraySize;
		d1.MipLevels = d.MipLevels;
		d1.Format = d.Format;
		d1.SampleDesc = d.SampleDesc;
		d1.Flags = d.Flags;
		if (SUCCEEDED(device10->CreateCommittedResource3(&heap, D3D12_HEAP_FLAG_NONE, &d1, D3D12_BARRIER_LAYOUT_COMMON, nullptr, nullptr,
			2, both, IID_PPV_ARGS(&picture)))) return S_OK;
	}
	return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&picture));
}

bool FinalScaler::makeFixedParts()         // what does not depend on the size
{
	if (signature_) return true;
	TRY(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence_.ReleaseAndGetAddressOf())));
	if (!event_) event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	for (auto &a : allocators_) TRY(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(a.ReleaseAndGetAddressOf())));
	TRY(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators_[0].Get(), nullptr, IID_PPV_ARGS(list_.ReleaseAndGetAddressOf())));
	list_->Close();

	const D3D12_DESCRIPTOR_HEAP_DESC pictures{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kVistas + Vistas::kDescriptors,
		D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE}, targets{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kMaxBuffers + 1};
	TRY(device->CreateDescriptorHeap(&pictures, IID_PPV_ARGS(pictureHeap_.ReleaseAndGetAddressOf())));
	TRY(device->CreateDescriptorHeap(&targets, IID_PPV_ARGS(targetHeap_.ReleaseAndGetAddressOf())));
	pictureBytes_ = device->GetDescriptorHandleIncrementSize(pictures.Type);
	targetBytes_ = device->GetDescriptorHandleIncrementSize(targets.Type);

	const D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kStamps * kMaxBuffers};
	const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_READBACK};
	D3D12_RESOURCE_DESC b{};
	b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	b.Width = 8 * kStamps * kMaxBuffers;
	b.Height = b.DepthOrArraySize = b.MipLevels = 1;
	b.SampleDesc.Count = 1;
	b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	TRY(device->CreateQueryHeap(&queries, IID_PPV_ARGS(queries_.ReleaseAndGetAddressOf())));
	TRY(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
		IID_PPV_ARGS(readback_.ReleaseAndGetAddressOf())));
	TRY(readback_->Map(0, nullptr, reinterpret_cast<void **>(const_cast<UINT64 **>(&stamps_))));
	queue->GetTimestampFrequency(&frequency_);
	b.Width = 2 * scene::kCells * sizeof(UINT);    // the colours, then the game's own brightness
	TRY(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
		IID_PPV_ARGS(cellsReadback_.ReleaseAndGetAddressOf())));
	TRY(cellsReadback_->Map(0, nullptr, reinterpret_cast<void **>(const_cast<UINT **>(&cellsRead_))));
	const D3D12_HEAP_PROPERTIES upload{D3D12_HEAP_TYPE_UPLOAD};          // scene colour's 16x9 grid staging ring, one slice per back buffer
	b.Width = kGridStride * kMaxBuffers;
	TRY(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
		IID_PPV_ARGS(grid_.ReleaseAndGetAddressOf())));
	TRY(grid_->Map(0, nullptr, reinterpret_cast<void **>(&gridMemory_)));
	const D3D12_HEAP_PROPERTIES onCard{D3D12_HEAP_TYPE_DEFAULT};
	D3D12_RESOURCE_DESC gd{};
	gd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	gd.Width = scene::kGridAcross;
	gd.Height = scene::kGridDown;
	gd.DepthOrArraySize = gd.MipLevels = 1;
	gd.Format = DXGI_FORMAT_R16G16_FLOAT;
	gd.SampleDesc.Count = 1;
	gridState_ = D3D12_RESOURCE_STATE_COPY_DEST;
	gridNeutral_ = false;
	TRY(device->CreateCommittedResource(&onCard, D3D12_HEAP_FLAG_NONE, &gd, gridState_, nullptr, IID_PPV_ARGS(gridTex_.ReleaseAndGetAddressOf())));
	auto gridCpu = pictureHeap_->GetCPUDescriptorHandleForHeapStart();
	gridCpu.ptr += SIZE_T(kGridSrv) * pictureBytes_;
	device->CreateShaderResourceView(gridTex_.Get(), nullptr, gridCpu);
	b.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	b.Width = 2 * scene::kCells * sizeof(UINT);    // as big as its copy above
	TRY(device->CreateCommittedResource(&onCard, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COMMON, nullptr,
		IID_PPV_ARGS(cells_.ReleaseAndGetAddressOf())));

	if (!faces.prepare(device.Get(), pictureHeap_.Get(), kMaxBuffers + 1)) return false;
	vistas.prepare(device.Get(), pictureHeap_.Get(), kVistas);

	const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0}, faceRange[]{{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 1, 0,
		0}, {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 8, 0, 3}},
		gridRange{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 6, 0, 0},
		peopleRange{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 7, 0, 0}, vistasRange{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 9, 0, 0};
	D3D12_ROOT_PARAMETER parameters[9]{};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	parameters[0].Constants = {0, 0, kConstants};
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[1].DescriptorTable = {1, &range};
	parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
	parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[3].DescriptorTable = {2, faceRange};
	parameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	parameters[4].Descriptor = {1, 0};
	parameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
	parameters[5].Descriptor = {4, 0};
	parameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[6].DescriptorTable = {1, &gridRange};
	parameters[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[7].DescriptorTable = {1, &peopleRange};
	parameters[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[8].DescriptorTable = {1, &vistasRange};
	D3D12_STATIC_SAMPLER_DESC sampler{};
	sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.MaxLOD = D3D12_FLOAT32_MAX;
	sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
	const D3D12_ROOT_SIGNATURE_DESC signature{UINT(std::size(parameters)), parameters, 1, &sampler};
	auto serialize = reinterpret_cast<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(GetProcAddress(GetModuleHandleW(L"d3d12.dll"), "D3D12SerializeRootSignature"));
	ComPtr<ID3DBlob> blob;
	TRY(serialize ? serialize(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr) : E_NOINTERFACE);
	TRY(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&signature_)));
	return true;
}

bool FinalScaler::makePipelines()
{
	if (colour_ && pipelineFormat_ == format_) return true;
	D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
	d.pRootSignature = signature_.Get();
	d.VS = {final_scaler_vs, sizeof final_scaler_vs};
	d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	d.SampleMask = UINT_MAX;
	d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	d.NumRenderTargets = 1;
	d.RTVFormats[0] = format_;
	d.SampleDesc.Count = 1;
	d.PS = {final_scaler_ps, sizeof final_scaler_ps};
	TRY(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(scale_.ReleaseAndGetAddressOf())));
	d.PS = {final_scaler_ps_colour, sizeof final_scaler_ps_colour};
	TRY(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(scaleAndColour_.ReleaseAndGetAddressOf())));
	const D3D12_COMPUTE_PIPELINE_STATE_DESC m{signature_.Get(), {scene_measure, sizeof scene_measure}};
	TRY(device->CreateComputePipelineState(&m, IID_PPV_ARGS(measureScene_.ReleaseAndGetAddressOf())));
	d.PS = {final_scaler_ps_only_colour, sizeof final_scaler_ps_only_colour};
	TRY(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(colour_.ReleaseAndGetAddressOf())));
	d.PS = {final_scaler_ps_plain, sizeof final_scaler_ps_plain};
	TRY(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(scalePlain_.ReleaseAndGetAddressOf())));
	d.PS = {final_scaler_ps_colour_plain, sizeof final_scaler_ps_colour_plain};
	TRY(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(scaleAndColourPlain_.ReleaseAndGetAddressOf())));
	d.PS = {final_scaler_ps_only_colour_plain, sizeof final_scaler_ps_only_colour_plain};
	TRY(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(colourPlain_.ReleaseAndGetAddressOf())));
	pipelineFormat_ = format_;
	return true;
}

bool FinalScaler::build(Size newGame, Size newScreen)
{
	window::InsideWindows inside;
	DXGI_SWAP_CHAIN_DESC1 c;
	TRY(chain->GetDesc1(&c));
	if (c.BufferCount > kMaxBuffers || c.SampleDesc.Count > 1) return false;
	buffers = c.BufferCount;
	format_ = c.Format;
	game = newGame;
	screen = newScreen;
	if (!makeFixedParts() || !makePipelines()) return false;

	D3D12_RESOURCE_DESC d{};
	d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	d.Width = game.w;
	d.Height = game.h;
	d.DepthOrArraySize = d.MipLevels = 1;
	d.Format = format_;
	d.SampleDesc.Count = 1;
	d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
	if (c.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS) d.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	for (UINT i = 0; i < buffers; ++i) {
		TRY(makePicture(d, gamePictures[i]));
		TRY(chain->GetBuffer(i, IID_PPV_ARGS(&realPictures_[i])));
		auto source = pictureHeap_->GetCPUDescriptorHandleForHeapStart(), target = targetHeap_->GetCPUDescriptorHandleForHeapStart();
		source.ptr += SIZE_T(i) * pictureBytes_;
		target.ptr += SIZE_T(i) * targetBytes_;
		device->CreateShaderResourceView(gamePictures[i].Get(), nullptr, source);
		device->CreateRenderTargetView(realPictures_[i].Get(), nullptr, target);
		signals_[i] = 0;
	}
	running = true;
	logLine("final scaler: the game's %dx%d to the screen's %dx%d, format %d, %u buffers", game.w, game.h, screen.w, screen.h, int(format_), buffers);
	return true;
}

void FinalScaler::measure(UINT i)          // a line in the log every ten seconds
{
	if (!signals_[i] || !frequency_) return;
	const UINT64 *t = stamps_ + i * kStamps;
	const double ms = double(t[kStamps - 1] - t[0]) * 1000 / frequency_;
	if (ms > 0 && ms < 50) {
		milliseconds_ += ms;
		for (UINT k = 0; k + 1 < kStamps; ++k) parts_[k] += double(t[k + 1] - t[k]) * 1000 / frequency_;
		++measured_;
	}
	const ULONGLONG now = GetTickCount64();
	if (now - reported_ < 10000 || !measured_) return;
	const double n = measured_;
	logLine("final scaler: %.2f ms on the card, mean of %d pictures: copy %.2f, faces %.2f, scene measure %.2f, drawing %.2f%s%s",
		milliseconds_ / n, measured_, parts_[0] / n, parts_[1] / n, parts_[2] / n, parts_[3] / n,
		notDrawn ? (" | NOT DRAWN: " + std::to_string(std::exchange(notDrawn, 0)) + " pictures").c_str() : "",
		!settings::sceneColour ? "" : cellsReal_ ? (" | scene colour left out " + std::to_string(scene::menuCells()) + " cells as menus").c_str() : " | scene colour without the game's brightness");
	costs::finalScaler = float((milliseconds_ - parts_[1]) / n);     // the faces have their own
	reported_ = now;
	milliseconds_ = 0;
	for (double &p : parts_) p = 0;
	measured_ = 0;
}

// Scene colour or faces with nothing to scale: the picture is copied first, and then drawn back from the copy.
bool FinalScaler::startUnscaled(UINT i, ID3D12Resource *picture)
{
	auto d = picture->GetDesc();
	if (copy_) {
		const auto c = copy_->GetDesc();
		if (c.Width != d.Width || c.Height != d.Height || c.Format != d.Format) release();
	}
	format_ = d.Format;
	if (!makeFixedParts() || !makePipelines()) return false;
	if (!copy_) {
		const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
		d.Flags = D3D12_RESOURCE_FLAG_NONE;
		TRY(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&copy_)));
		auto source = pictureHeap_->GetCPUDescriptorHandleForHeapStart();
		source.ptr += SIZE_T(kMaxBuffers) * pictureBytes_;
		device->CreateShaderResourceView(copy_.Get(), nullptr, source);
		logLine("final scaler: nothing to scale, only colours and faces, %ux%u", UINT(d.Width), d.Height);
	}
	auto target = targetHeap_->GetCPUDescriptorHandleForHeapStart();
	target.ptr += SIZE_T(i) * targetBytes_;
	device->CreateRenderTargetView(picture, nullptr, target);
	return true;
}

// Takes care of the tiny picture when it has come back, and asks for the next one.
void FinalScaler::measureScene(UINT i, D3D12_GPU_DESCRIPTOR_HANDLE source)
{
	if (cellsSignal_ && fence_->GetCompletedValue() >= cellsSignal_) {
		scene::measured(cellsRead_, cellsReal_ ? reinterpret_cast<const float *>(cellsRead_ + scene::kCells) : nullptr,
			settings::sceneNow() != 0 && !noSceneColour);
		cellsSignal_ = 0;
	}
	const ULONGLONG now = GetTickCount64();
	if (cellsSignal_ || now - cellsAsked_ < 100) return;
	cellsAsked_ = now;
	cellsSignal_ = lastSignal_ + 1;                  // the one draw() gives at the end

	// The game's own brightness of the picture shown now, from before FSR 4, if it was kept.
	upscaler::FaceLink link;
	kept_[i] = upscaler::faceLink(queue.Get(), link) ? link.motion : nullptr;
	cellsReal_ = kept_[i] != nullptr;
	if (cellsReal_ && link.drawn) queue->Wait(link.drawn.Get(), link.drawnPicture);
	D3D12_SHADER_RESOURCE_VIEW_DESC none{DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
	none.Texture2D.MipLevels = 1;
	auto keptCpu = pictureHeap_->GetCPUDescriptorHandleForHeapStart();
	auto keptGpu = pictureHeap_->GetGPUDescriptorHandleForHeapStart();
	keptCpu.ptr += SIZE_T(kKept + i) * pictureBytes_;
	keptGpu.ptr += UINT64(kKept + i) * pictureBytes_;
	device->CreateShaderResourceView(kept_[i].Get(), cellsReal_ ? nullptr : &none, keptCpu);

	list_->SetPipelineState(measureScene_.Get());
	list_->SetComputeRootSignature(signature_.Get());
	list_->SetComputeRootDescriptorTable(1, source);
	list_->SetComputeRootUnorderedAccessView(2, cells_->GetGPUVirtualAddress());
	list_->SetComputeRootDescriptorTable(6, keptGpu);
	list_->Dispatch(scene::kAcross / 8, scene::kDown / 6, 1);
	D3D12_RESOURCE_BARRIER b{};
	b.Transition = {cells_.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
	list_->ResourceBarrier(1, &b);
	list_->CopyResource(cellsReadback_.Get(), cells_.Get());
}

// where the people are in the picture shown now. Not found: nobody is anywhere, and scene colour treats all alike.
D3D12_GPU_DESCRIPTOR_HANDLE FinalScaler::findPeople(UINT i, bool wanted, bool &found)
{
	upscaler::FaceLink link;
	people_[i] = wanted && upscaler::faceLink(queue.Get(), link) ? link.people : nullptr;
	found = people_[i] != nullptr;
	if (found && link.drawn) queue->Wait(link.drawn.Get(), link.drawnPicture);
	D3D12_SHADER_RESOURCE_VIEW_DESC view{DXGI_FORMAT_R8G8_UNORM, D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
	view.Texture2D.MipLevels = 1;
	auto cpu = pictureHeap_->GetCPUDescriptorHandleForHeapStart();
	auto handle = pictureHeap_->GetGPUDescriptorHandleForHeapStart();
	cpu.ptr += SIZE_T(kPeople + i) * pictureBytes_;
	handle.ptr += UINT64(kPeople + i) * pictureBytes_;
	device->CreateShaderResourceView(people_[i].Get(), &view, cpu);
	static bool was = false;
	if (wanted && found != was) logLine("scene colour: %s",
		(was = found) ? "the people are found, and kept lighter" : "no word of where the people are now: all alike");
	return handle;
}

void FinalScaler::draw()
{
	const int level = settings::sceneNow();
	if (!level) noSceneColour = false;
	const bool wantFaces = faces.wanted();
	upscaler::photoWaiting();
	bool photo = photoWanted_.exchange(false);
	const auto noPhoto = [&](const wchar_t *why) { if (photo) overlay::say(std::wstring(L"Photo: ") + why, 3000); };
	if (!device || !queue || !(running || level || wantFaces)) return noPhoto(L"none of the mod's layers is on now, both sides would be the same");
	window::InsideWindows inside;
	const UINT i = chain->GetCurrentBackBufferIndex();
	if (i >= (running ? buffers : kMaxBuffers)) {
		notDrawn += running;
		return noPhoto(L"not possible just now");
	}
	ComPtr<ID3D12Resource> picture = realPictures_[i];
	if (!running && FAILED(chain->GetBuffer(i, IID_PPV_ARGS(&picture)))) return noPhoto(L"not possible just now");
	const auto d = picture->GetDesc();
	const bool ordinary = (d.Format == DXGI_FORMAT_R8G8B8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM)
		&& (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
	if (level) noSceneColour = !ordinary;
	faces.possible(ordinary);
	const bool colour = level && !noSceneColour;
	if (!running && !((colour || (wantFaces && ordinary && faces.ready())) && startUnscaled(i,
		picture.Get()))) return noPhoto(L"none of the mod's layers is on now, both sides would be the same");
	if (photo && !ordinary) {
		noPhoto(L"not for HDR pictures");
		photo = false;
	}

	waitFor(signals_[i]);
	measure(i);
	if (FAILED(allocators_[i]->Reset()) || FAILED(list_->Reset(allocators_[i].Get(), nullptr))) {
		notDrawn += running;
		return;
	}
	const auto stamp = [&](UINT k) { list_->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, i * kStamps + k); };
	stamp(0);
	constexpr auto kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	const auto sourceState = running ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_COPY_DEST;
	D3D12_RESOURCE_BARRIER b[2]{};
	b[0].Transition = {running ? gamePictures[i].Get() : copy_.Get(), 0, sourceState, kRead};
	b[1].Transition = {picture.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
	if (!running) {
		b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
		list_->ResourceBarrier(1, b + 1);
		list_->CopyResource(copy_.Get(), picture.Get());
		b[1].Transition.StateBefore = std::exchange(b[1].Transition.StateAfter, D3D12_RESOURCE_STATE_RENDER_TARGET);
	}
	list_->ResourceBarrier(2, b);
	stamp(1);

	ID3D12DescriptorHeap *heaps[] = {pictureHeap_.Get()};
	auto source = pictureHeap_->GetGPUDescriptorHandleForHeapStart();
	auto target = targetHeap_->GetCPUDescriptorHandleForHeapStart();
	source.ptr += UINT64(running ? i : kMaxBuffers) * pictureBytes_;
	target.ptr += SIZE_T(i) * targetBytes_;
	list_->SetDescriptorHeaps(1, heaps);

	const Size from = running ? game : Size{int(d.Width), int(d.Height)};
	const auto face = faces.record(list_.Get(), queue.Get(), i, source, from);
	stamp(2);
	const float width = float(d.Width), height = float(d.Height), *sharp = kSharpness[settings::sharpness & 3];
	float constants[kConstants] = {from.w / width, from.h / height, 1.f / from.w, 1.f / from.h, sharp[0], sharp[1], 1, 0, 1, 1, 1, 0, 0, 0, 1, 1, 0};
	const auto photoLook = vistas.record(list_.Get(), faces.helper(), faces.vistasAnswers(), from, faces.shown());
	constants[13] = photoLook.strength;
	constants[14] = photoLook.size[0];
	constants[15] = photoLook.size[1];
	constants[16] = photoLook.hues;
	if (colour) measureScene(i, source);
	stamp(3);
	const scene::Look look = colour ? scene::now() : scene::Look{};
	bool peopleFound = false;
	const auto where = findPeople(i, colour && settings::peopleNow(), peopleFound);
	if (peopleFound) constants[12] = settings::peopleNow() / 2.f;
	float amount = 0;
	if (colour) {
		amount = kSceneColour[level];
		const float *w = look.white;
		float white[3];
		for (int k = 0; k < 3; ++k) white[k] = 1 + amount * (w[k] - 1);
		const float brightness = .299f * white[0] + .587f * white[1] + .114f * white[2];
		constants[6] = 1 / look.pivot;
		constants[7] = amount * look.vibrance;
		for (int k = 0; k < 3; ++k) constants[8 + k] = white[k] / brightness;     // the tint changes, not the light
		constants[11] = 2 * amount * look.black;
	}
	if (colour || !gridNeutral_) {                   // upload R16G16_FLOAT grid (indexed by i < kMaxBuffers, synced via signals_[i])
		using DirectX::PackedVector::XMConvertFloatToHalf;
		const uint16_t zero = XMConvertFloatToHalf(0.f), one = XMConvertFloatToHalf(1.f);
		unsigned char *slice = gridMemory_ + SIZE_T(i) * kGridStride;
		for (unsigned y = 0; y < scene::kGridDown; ++y) {
			auto *row = reinterpret_cast<uint16_t *>(slice + SIZE_T(y) * kGridPitch);
			for (unsigned x = 0; x < scene::kGridAcross; ++x) {
				const unsigned k = y * scene::kGridAcross + x;
				row[2 * x] = colour ? XMConvertFloatToHalf(2 * amount * look.localBlack[k]) : zero;
				row[2 * x + 1] = colour ? XMConvertFloatToHalf(1 / std::max(look.localPivot[k], .15f)) : one;
			}
		}
		if (gridState_ != D3D12_RESOURCE_STATE_COPY_DEST) {
			D3D12_RESOURCE_BARRIER gb{};
			gb.Transition = {gridTex_.Get(), 0, gridState_, D3D12_RESOURCE_STATE_COPY_DEST};
			list_->ResourceBarrier(1, &gb);
		}
		const D3D12_TEXTURE_COPY_LOCATION dst{gridTex_.Get()};
		D3D12_TEXTURE_COPY_LOCATION src{grid_.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
		src.PlacedFootprint = {UINT64(i) * kGridStride, {DXGI_FORMAT_R16G16_FLOAT, scene::kGridAcross, scene::kGridDown, 1, kGridPitch}};
		list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
		D3D12_RESOURCE_BARRIER gb{};
		gb.Transition = {gridTex_.Get(), 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
		list_->ResourceBarrier(1, &gb);
		gridState_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		gridNeutral_ = !colour;
	}
	auto gridGpu = pictureHeap_->GetGPUDescriptorHandleForHeapStart();
	gridGpu.ptr += UINT64(kGridSrv) * pictureBytes_;
	const D3D12_VIEWPORT viewport{0, 0, width, height, 0, 1};
	const D3D12_RECT all{0, 0, LONG(d.Width), LONG(d.Height)};
	ID3D12PipelineState *const plainPso = (!running ? colourPlain_ : colour ? scaleAndColourPlain_ : scalePlain_).Get();
	ID3D12PipelineState *const facePso = (!running ? colour_ : colour ? scaleAndColour_ : scale_).Get();
	list_->SetPipelineState(plainPso);
	list_->SetGraphicsRootSignature(signature_.Get());
	list_->SetGraphicsRoot32BitConstants(0, kConstants, constants, 0);
	list_->SetGraphicsRootDescriptorTable(1, source);
	list_->SetGraphicsRootDescriptorTable(3, face.table);
	list_->SetGraphicsRootConstantBufferView(4, face.constants);
	list_->SetGraphicsRootShaderResourceView(5, face.arrived);
	list_->SetGraphicsRootDescriptorTable(6, gridGpu);
	list_->SetGraphicsRootDescriptorTable(7, where);
	list_->SetGraphicsRootDescriptorTable(8, vistas.table());
	list_->RSSetViewports(1, &viewport);
	list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const auto drawPass = [&] {
		const LONG W = LONG(d.Width), H = LONG(d.Height);
		LONG x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		if (face.any) {
			x0 = std::clamp(LONG(std::floor(face.region[0] * width)) - 1, 0L, W);
			y0 = std::clamp(LONG(std::floor(face.region[1] * height)) - 1, 0L, H);
			x1 = std::clamp(LONG(std::ceil(face.region[2] * width)) + 1, x0, W);
			y1 = std::clamp(LONG(std::ceil(face.region[3] * height)) + 1, y0, H);
		}
		if (x1 <= x0 || y1 <= y0) {
			list_->RSSetScissorRects(1, &all);
			list_->DrawInstanced(3, 1, 0, 0);
			return;
		}
		// Partition the whole target with NO_FACES strips around the face box so tiles outside stay at full occupancy.
		const D3D12_RECT strips[4] = {{0, 0, W, y0}, {0, y1, W, H}, {0, y0, x0, y1}, {x1, y0, W, y1}};
		for (const D3D12_RECT &r : strips) {
			if (r.right <= r.left || r.bottom <= r.top) continue;
			list_->RSSetScissorRects(1, &r);
			list_->DrawInstanced(3, 1, 0, 0);
		}
		const D3D12_RECT box{x0, y0, x1, y1};
		list_->SetPipelineState(facePso);
		list_->RSSetScissorRects(1, &box);
		list_->DrawInstanced(3, 1, 0, 0);
	};
	ComPtr<ID3D12GraphicsCommandList4> pass;
	if (SUCCEEDED(list_.As(&pass))) {               // every pixel is drawn anew: the card need not read the old ones first
		D3D12_RENDER_PASS_RENDER_TARGET_DESC t{};
		t.cpuDescriptor = target;
		t.BeginningAccess.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD;
		t.EndingAccess.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE;
		pass->BeginRenderPass(1, &t, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
		drawPass();
		pass->EndRenderPass();
	}
	else {
		list_->OMSetRenderTargets(1, &target, FALSE, nullptr);
		drawPass();
	}
	list_->RSSetScissorRects(1, &all);
	photo::Job job;
	if (photo && !photograph(picture.Get(), d, constants, job)) {
		noPhoto(L"no memory for it just now");
		photo = false;
	}

	b[0].Transition.StateBefore = kRead;
	b[0].Transition.StateAfter = sourceState;
	b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
	b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
	list_->ResourceBarrier(2, b);
	stamp(kStamps - 1);
	list_->ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, i * kStamps, kStamps, readback_.Get(), 8 * kStamps * UINT64(i));
	if (FAILED(list_->Close())) return;
	ID3D12CommandList *lists[] = {list_.Get()};
	queue->ExecuteCommandLists(1, lists);
	queue->Signal(fence_.Get(), signals_[i] = ++lastSignal_);
	faces.sent(queue.Get());
	if (photo) {
		job.fence = fence_;
		job.signal = lastSignal_;
		photo::save(std::move(job));
	}
}

// The photo key: the picture as drawn, and the same without our layers, both copied for photo.cpp. Without them is our
// scaler alone, or the picture as the game left it when nothing is scaled. Light that went in before FSR 4 is in both.
bool FinalScaler::photograph(ID3D12Resource *picture, const D3D12_RESOURCE_DESC &d, float *constants, photo::Job &job)
{
	const D3D12_HEAP_PROPERTIES onCard{D3D12_HEAP_TYPE_DEFAULT}, readback{D3D12_HEAP_TYPE_READBACK};
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
	UINT64 bytes = 0;
	device->GetCopyableFootprints(&d, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
	D3D12_RESOURCE_DESC b{};
	b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	b.Width = std::max(bytes, UINT64(layout.Footprint.RowPitch) * d.Height);     // photo.cpp reads pitch times height; the last row is not padded
	b.Height = b.DepthOrArraySize = b.MipLevels = 1;
	b.SampleDesc.Count = 1;
	b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	if (FAILED(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&job.with)))
		|| FAILED(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
			IID_PPV_ARGS(&job.without)))) return false;
	ID3D12Resource *without = copy_.Get();           // when nothing is scaled; it is ready to be read
	if (running) {
		D3D12_RESOURCE_DESC t{};
		t.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		t.Width = d.Width;
		t.Height = d.Height;
		t.DepthOrArraySize = t.MipLevels = 1;
		t.Format = d.Format;
		t.SampleDesc.Count = 1;
		t.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		if (FAILED(device->CreateCommittedResource(&onCard, D3D12_HEAP_FLAG_NONE, &t, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
			IID_PPV_ARGS(&job.held)))) return false;
		auto target = targetHeap_->GetCPUDescriptorHandleForHeapStart();
		target.ptr += SIZE_T(kMaxBuffers) * targetBytes_;
		device->CreateRenderTargetView(job.held.Get(), nullptr, target);
		constants[13] = 0;                           // no photo look; the plain pipeline has no faces and no scene colour
		list_->SetPipelineState(scalePlain_.Get());
		list_->SetGraphicsRoot32BitConstants(0, kConstants, constants, 0);
		list_->OMSetRenderTargets(1, &target, FALSE, nullptr);
		list_->DrawInstanced(3, 1, 0, 0);
		without = job.held.Get();
	}
	const auto kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	const D3D12_RESOURCE_STATES before[2] = {D3D12_RESOURCE_STATE_RENDER_TARGET, running ? D3D12_RESOURCE_STATE_RENDER_TARGET : kRead};
	ID3D12Resource *from[2] = {picture, without}, *to[2] = {job.with.Get(), job.without.Get()};
	D3D12_RESOURCE_BARRIER change[2]{};
	for (int k = 0; k < 2; ++k) change[k].Transition = {from[k], 0, before[k], D3D12_RESOURCE_STATE_COPY_SOURCE};
	list_->ResourceBarrier(2, change);
	for (int k = 0; k < 2; ++k) {
		const D3D12_TEXTURE_COPY_LOCATION source{from[k]}, copy{to[k], D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {layout}};
		list_->CopyTextureRegion(&copy, 0, 0, 0, &source, nullptr);
	}
	for (auto &c : change) std::swap(c.Transition.StateBefore, c.Transition.StateAfter);
	list_->ResourceBarrier(2, change);

	upscaler::photoInput(job.input);                 // the game's picture before FSR 4, when it drew this one
	job.width = UINT(d.Width);
	job.height = d.Height;
	job.pitch = layout.Footprint.RowPitch;
	job.bgr = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
	static const wchar_t *looks[shared::Faces::kLooks] = {L"off", L"full detail", L"half detail"}, *levels[] = {L"off", L"low", L"medium", L"high"};
	const auto status = upscaler::status();
	std::wstring layers;
	const auto add = [&](const std::wstring &part) { layers += (layers.empty() ? L"" : L"   ·   ") + part; };
	if (settings::facesNow()) add(std::wstring(L"Faces: ") + looks[settings::facesNow()]);
	if (settings::sharpNow()) add(L"Sharper faces");
	if (settings::eyesNow()) add(L"Livelier eyes");
	if (settings::vistasNow()) add(std::wstring(L"Photo look: ") + levels[settings::vistasNow()] + (settings::vistasHues ? L"" : L", the game's hues"));
	if (settings::sceneNow()) add(std::wstring(L"Colour and contrast: ") + levels[settings::sceneNow()]);
	const std::wstring upscaled = std::wstring(status.running ? (status.fsr4 ? L"FSR 4" : L"XeSS") : L"The game's picture")
		+ (running ? text(L", then the mod's scaler %dx%d  →  %ux%u", game.w, game.h, UINT(d.Width), d.Height) : L"");
	job.withText = text(L"WITH the mod's layers   (npu-fsr4 %hs)\n", kVersion) + layers + L"\n" + upscaled;
	job.withoutText = L"WITHOUT the mod's layers\n" + upscaled;
	return true;
}
