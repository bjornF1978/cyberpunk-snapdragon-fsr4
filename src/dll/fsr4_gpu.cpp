#include "fsr4_gpu.h"
#include <algorithm>
#include <cstring>
#include "../shaders/first_layer_weights.h"
#include "exposure.h"                  // the four shaders, made by build.ps1
#include "network_input.h"
#include "network_input_now.h"
#include "reconstruct.h"
#include "reconstruct_ultra.h"
#include "motion_depth.h"
#ifdef BLINK_WATCH
#include "blink_watch_input.h"
#endif
#include "sparkle_calm.h"
#include "sparkle_mend.h"
#include "sparkle_seam_scan.h"
#include <cstddef>

static_assert(offsetof(Fsr4Gpu::Constants, reset) == 4 * 16 + 8);
static_assert(sizeof(Fsr4Gpu::Constants) <= 31 * 16);

static constexpr auto kColour16 = DXGI_FORMAT_R16G16B16A16_FLOAT;
static constexpr UINT kWeightBytes = 68 * 16;     // what network_input.hlsl uses of the weights
static_assert(sizeof weights_normal >= kWeightBytes && sizeof weights_ultra >= kWeightBytes);

bool Fsr4Gpu::check(HRESULT result, const char *step)
{
	if (SUCCEEDED(result)) return true;
	if (SUCCEEDED(error_)) { error_ = result; failedStep_ = step; }
	return false;
}
#define TRY(call) if (!check(call, #call)) return false

D3D12_RESOURCE_DESC Fsr4Gpu::buffer(UINT64 bytes, D3D12_RESOURCE_FLAGS flags)
{
	D3D12_RESOURCE_DESC d{};
	d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	d.Width = bytes;
	d.Height = d.DepthOrArraySize = d.MipLevels = 1;
	d.SampleDesc.Count = 1;
	d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	d.Flags = flags;
	return d;
}

bool Fsr4Gpu::makeTexture(Texture &texture, UINT width, UINT height, DXGI_FORMAT format)
{
	const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
	D3D12_RESOURCE_DESC d{};
	d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	d.Width = width;
	d.Height = height;
	d.DepthOrArraySize = d.MipLevels = 1;
	d.Format = format;
	d.SampleDesc.Count = 1;
	d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	texture.state = kWrite;
	TRY(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, kWrite, nullptr, IID_PPV_ARGS(texture.resource.ReleaseAndGetAddressOf())));
	return true;
}

bool Fsr4Gpu::start(ID3D12Device *device, HANDLE sharedMemory)
{
	device_ = device;

	// the memory shared with the NPU, used directly by the shaders
	Ptr<ID3D12Device3> device3;
	Ptr<ID3D12Heap> heap;
	TRY(device_.As(&device3));
	TRY(device3->OpenExistingHeapFromFileMapping(sharedMemory, IID_PPV_ARGS(&heap)));
	const auto input = buffer(shared::kTensorBytes, D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	const auto output = buffer(shared::kTensorBytes, D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER);
	TRY(device_->CreatePlacedResource(heap.Get(), 0, &input, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&networkInput_)));
	TRY(device_->CreatePlacedResource(heap.Get(), shared::kOutputOffset, &output, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&networkOutput_)));

	// one root signature for all steps: constants, and a table of everything they read and write
	const D3D12_DESCRIPTOR_RANGE ranges[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kReads, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kWrites, 0, 0, kReads}};
	D3D12_ROOT_PARAMETER parameters[2]{};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[1].DescriptorTable = {2, ranges};
	D3D12_STATIC_SAMPLER_DESC sampler{};
	sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.MaxLOD = D3D12_FLOAT32_MAX;
	sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
	const D3D12_ROOT_SIGNATURE_DESC signature{2, parameters, 1, &sampler};
	auto serialize = reinterpret_cast<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(GetProcAddress(GetModuleHandleW(L"d3d12.dll"), "D3D12SerializeRootSignature"));
	Ptr<ID3DBlob> blob;
	TRY(serialize ? serialize(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr) : E_NOINTERFACE);
	TRY(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&signature_)));
	const D3D12_SHADER_BYTECODE shaders[kSteps] = {{::exposure, sizeof ::exposure}, {network_input, sizeof network_input},
		{network_input_now, sizeof network_input_now}, {reconstruct, sizeof reconstruct}, {reconstruct_ultra, sizeof reconstruct_ultra},
		{motion_depth, sizeof motion_depth},
		{sparkle_calm, sizeof sparkle_calm}, {sparkle_mend, sizeof sparkle_mend}, {sparkle_seam_scan, sizeof sparkle_seam_scan}
#ifdef BLINK_WATCH
		, {blink_watch_input, sizeof blink_watch_input}
#endif
	};
	for (int i = 0; i < kSteps; ++i) {
		D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
		d.pRootSignature = signature_.Get();
		d.CS = shaders[i];
		TRY(device_->CreateComputePipelineState(&d, IID_PPV_ARGS(&steps_[i])));
	}

	const D3D12_DESCRIPTOR_HEAP_DESC descriptors{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTable * kTablesPerPicture * kRing,
		D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
	TRY(device_->CreateDescriptorHeap(&descriptors, IID_PPV_ARGS(&heap_)));
	cpuStart_ = heap_->GetCPUDescriptorHandleForHeapStart();
	gpuStart_ = heap_->GetGPUDescriptorHandleForHeapStart();
	descriptorBytes_ = device_->GetDescriptorHandleIncrementSize(descriptors.Type);
	if (!makeTexture(exposure_, 2, 1, DXGI_FORMAT_R32_FLOAT) || !makeTexture(counter_, 1, 1, DXGI_FORMAT_R32_UINT)) return false;

	// Scratch buffers for sparkle_calm's 2-pass tile-seam bitmask (sized for up to 4096x4096, ~768 KB total).
	const D3D12_HEAP_PROPERTIES defaultHeap{D3D12_HEAP_TYPE_DEFAULT};
	constexpr UINT kSeamFlagBytes = 16, kSeamBitsBytes = 1024 * 128 * 4, kSeamTilesBytes = 256 * 256 * 4;
	const auto flagDesc = buffer(kSeamFlagBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	const auto bitsDesc = buffer(kSeamBitsBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	const auto tilesDesc = buffer(kSeamTilesBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	TRY(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &flagDesc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&seamFlag_)));
	TRY(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &bitsDesc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&seamBits_)));
	TRY(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &tilesDesc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&seamTiles_)));
	const auto writeRaw = [&](UINT table, UINT index, ID3D12Resource *res, UINT bytes) {
		D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
		v.Format = DXGI_FORMAT_R32_TYPELESS;
		v.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
		v.Buffer.NumElements = bytes / 4;
		v.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
		device_->CreateUnorderedAccessView(res, nullptr, &v, slot(table, kReads + index));
	};

	// Zero every descriptor table once and pre-write descriptors for resources that live as long as Fsr4Gpu.
	for (UINT t = 0; t < kTablesPerPicture * kRing; ++t) clear(t);
	D3D12_UNORDERED_ACCESS_VIEW_DESC rawIn{};
	rawIn.Format = DXGI_FORMAT_R32_TYPELESS;
	rawIn.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
	rawIn.Buffer.NumElements = shared::kTensorBytes / 4;
	rawIn.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
	D3D12_SHADER_RESOURCE_VIEW_DESC rawOut{};
	rawOut.Format = DXGI_FORMAT_R32_TYPELESS;
	rawOut.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
	rawOut.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	rawOut.Buffer.NumElements = shared::kTensorBytes / 4;
	rawOut.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
	for (UINT r = 0; r < kRing; ++r) {
		const UINT base = r * kTablesPerPicture;
		write(base, 0, counter_.resource.Get(), DXGI_FORMAT_R32_UINT);
		write(base, 2, exposure_.resource.Get(), DXGI_FORMAT_R32_FLOAT);
		read(base + 1, 17, exposure_.resource.Get(), DXGI_FORMAT_R32_FLOAT);
		device_->CreateUnorderedAccessView(networkInput_.Get(), nullptr, &rawIn, slot(base + 1, kReads + 11));
		read(base + 2, 17, exposure_.resource.Get(), DXGI_FORMAT_R32_FLOAT);
		device_->CreateShaderResourceView(networkOutput_.Get(), &rawOut, slot(base + 2, 11));
		read(base + 3, 17, exposure_.resource.Get(), DXGI_FORMAT_R32_FLOAT);
		read(base + 5, 1, exposure_.resource.Get(), DXGI_FORMAT_R32_FLOAT);
		writeRaw(base + 5, 3, seamFlag_.Get(), kSeamFlagBytes);
		writeRaw(base + 5, 4, seamBits_.Get(), kSeamBitsBytes);
		writeRaw(base + 5, 5, seamTiles_.Get(), kSeamTilesBytes);
	}

	const D3D12_HEAP_PROPERTIES upload{D3D12_HEAP_TYPE_UPLOAD};
	const auto constants = buffer(kConstantBytes * kRing, D3D12_RESOURCE_FLAG_NONE);
	TRY(device_->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &constants, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
		IID_PPV_ARGS(&constantBuffer_)));
	TRY(constantBuffer_->Map(0, nullptr, reinterpret_cast<void **>(&constantMemory_)));
	constantGpu_ = constantBuffer_->GetGPUVirtualAddress();

#ifdef BLINK_WATCH
	const D3D12_HEAP_PROPERTIES onCard{D3D12_HEAP_TYPE_DEFAULT}, readback{D3D12_HEAP_TYPE_READBACK};
	const auto places = buffer(kWatchBytes * kWatchPlaces, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), zero = buffer(kWatchBytes, D3D12_RESOURCE_FLAG_NONE);
	TRY(device_->CreateCommittedResource(&onCard, D3D12_HEAP_FLAG_NONE, &places, D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr, IID_PPV_ARGS(&watch_.resource)));
	watch_.state = D3D12_RESOURCE_STATE_COPY_SOURCE;
	const auto back = buffer(kWatchBytes * kWatchPlaces, D3D12_RESOURCE_FLAG_NONE);
	TRY(device_->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &back, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&watchReadback_)));
	TRY(watchReadback_->Map(0, nullptr, reinterpret_cast<void **>(const_cast<UINT **>(&watchMemory_))));
	TRY(device_->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &zero, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&watchZero_)));
	void *zeros = nullptr;
	TRY(watchZero_->Map(0, nullptr, &zeros));
	memset(zeros, 0, kWatchBytes);
	watchZero_->Unmap(0, nullptr);
#endif
	return true;
}

bool Fsr4Gpu::setFormat(const Format &format)
{
	format_ = format;
	// Exactly as big as the picture needs: the shader reads past the edge, where it must find zeros and not old numbers.
	retire(brightness_);
	for (Texture &k : kept_) retire(k);
	return makeTexture(brightness_, format.tilesX(), format.tilesY(), DXGI_FORMAT_R32_FLOAT) && makeTexture(kept_[0], format.inputWidth,
		format.inputHeight, kColour16) &&
		makeTexture(kept_[1], format.inputWidth, format.inputHeight, kColour16) && setOutputSize(format.outputWidth, format.outputHeight);
}

void Fsr4Gpu::retire(Texture &texture)
{
	if (texture.resource) retired_.push_back({texture.resource, picture_});
	texture = {};
}

bool Fsr4Gpu::setOutputSize(UINT width, UINT height)
{
	for (UINT i = 0; i < kSizes; ++i)
		if (pictures_[i].width == width && pictures_[i].height == height) { current_ = i; return true; }
	current_ = nextSize_;
	nextSize_ = (nextSize_ + 1) % kSizes;
	Pictures &p = pictures_[current_];
	for (Texture *t : {&p.history, &p.reprojected, &p.recurrent}) retire(*t);
	p = {};
	if (!makeTexture(p.history, width, height, kColour16) || !makeTexture(p.reprojected, width, height, kColour16)
		|| !makeTexture(p.recurrent, width, height, DXGI_FORMAT_R8G8B8A8_UNORM)) return false;
	p.width = width;
	p.height = height;
	return true;
}

Fsr4Gpu::Constants Fsr4Gpu::constants(float jitterX, float jitterY, bool reset, bool first) const
{
	const Format &f = format_;
	Constants c{};
	c.inverseSize[0] = 1.f / f.outputWidth;
	c.inverseSize[1] = 1.f / f.outputHeight;
	c.scale[0] = float(f.outputWidth) / f.inputWidth;
	c.scale[1] = float(f.outputHeight) / f.inputHeight;
	c.inverseScale[0] = 1 / c.scale[0];
	c.inverseScale[1] = 1 / c.scale[1];
	c.jitter[0] = jitterX;
	c.jitter[1] = jitterY;
	c.motionScale[0] = c.motionScale[1] = 1;
	c.outputSize[0] = float(f.outputWidth);
	c.outputSize[1] = float(f.outputHeight);
	c.inputSize[0] = float(f.inputWidth);
	c.inputSize[1] = float(f.inputHeight);
	c.width = f.outputWidth;
	c.height = f.outputHeight;
	c.reset = reset;
	c.inputWidth = f.inputWidth;
	c.inputHeight = f.inputHeight;
	c.exposure = 1;
	c.previousExposure = first ? 0.f : 1.f;
	c.networkWidth = f.networkWidth();
	return c;
}

D3D12_CPU_DESCRIPTOR_HANDLE Fsr4Gpu::slot(UINT table, UINT index) const
{
	return {cpuStart_.ptr + SIZE_T(table * kTable + index) * descriptorBytes_};
}

void Fsr4Gpu::read(UINT table, UINT index, ID3D12Resource *resource, DXGI_FORMAT format)
{
	D3D12_SHADER_RESOURCE_VIEW_DESC v{};
	v.Format = format;
	v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	v.Texture2D.MipLevels = 1;
	device_->CreateShaderResourceView(resource, &v, slot(table, index));
}

void Fsr4Gpu::write(UINT table, UINT index, ID3D12Resource *resource, DXGI_FORMAT format)
{
	D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
	v.Format = format;
	v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
	device_->CreateUnorderedAccessView(resource, nullptr, &v, slot(table, kReads + index));
}

void Fsr4Gpu::clear(UINT table)
{
	for (UINT i = 0; i < kReads; ++i) read(table, i, nullptr, DXGI_FORMAT_R32_FLOAT);
	for (UINT i = 0; i < kWrites; ++i) write(table, i, nullptr, DXGI_FORMAT_R32_FLOAT);
}

namespace {
struct Barriers {
	D3D12_RESOURCE_BARRIER b[8]{};
	UINT n = 0;
	void add(Fsr4Gpu::Texture &texture, D3D12_RESOURCE_STATES state)
	{
		if (texture.state != state) {
			b[n] = {};
			b[n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			b[n++].Transition = {texture.resource.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, texture.state, state};
			texture.state = state;
		}
		else if (state == Fsr4Gpu::kWrite) {
			b[n] = {};
			b[n].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
			b[n++].UAV.pResource = texture.resource.Get();
		}
	}
	void uav(ID3D12Resource *resource)
	{
		b[n] = {};
		b[n].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		b[n++].UAV.pResource = resource;
	}
	void flush(ID3D12GraphicsCommandList *list)
	{
		if (n) list->ResourceBarrier(n, b);
		n = 0;
	}
};
}

void Fsr4Gpu::change(ID3D12GraphicsCommandList *list, Texture &texture, D3D12_RESOURCE_STATES state)
{
	Barriers barriers;
	barriers.add(texture, state);
	barriers.flush(list);
}

void Fsr4Gpu::bind(ID3D12GraphicsCommandList *list) const
{
	ID3D12DescriptorHeap *heaps[] = {heap_.Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(signature_.Get());
}

void Fsr4Gpu::run(ID3D12GraphicsCommandList *list, Step step, UINT table, UINT64 constants, UINT groupsX, UINT groupsY) const
{
	const D3D12_GPU_DESCRIPTOR_HANDLE h{gpuStart_.ptr + UINT64(table * kTable) * descriptorBytes_};
	list->SetPipelineState(steps_[step].Get());
	list->SetComputeRootConstantBufferView(0, constantGpu_ + constants);
	list->SetComputeRootDescriptorTable(1, h);
	list->Dispatch(groupsX, groupsY, 1);
}

void Fsr4Gpu::prepare(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, ID3D12Resource *motion, ID3D12Resource *depth,
	DXGI_FORMAT depthFormat, const Constants &c, ID3D12Resource *output, ID3D12Resource *before)
{
	const UINT ring = picture_ % kRing, exposureTable = ring * kTablesPerPicture, inputTable = exposureTable + 1;
	const UINT64 constants = ring * UINT64(kConstantBytes);
	const UINT w = format_.inputWidth, h = format_.inputHeight;
	Pictures &p = pictures_[current_];

	const struct { UINT width, height, tilesX, tilesY; float texel[2], exposure, padding; } e{w, h, format_.tilesX(), format_.tilesY(),
		{1.f / w, 1.f / h}, 1, 0};
	memcpy(constantMemory_ + constants, &e, sizeof e);
	memcpy(constantMemory_ + constants + kInputConstants, &c, sizeof c);
	memcpy(constantMemory_ + constants + kWeights, format_.ultraPerformance() ? weights_ultra : weights_normal, kWeightBytes);

	read(exposureTable, 0, colour, format_.input);
	write(exposureTable, 1, brightness_.resource.Get(), DXGI_FORMAT_R32_FLOAT);

	read(inputTable, 0, p.history.resource.Get(), kColour16);
	read(inputTable, 1, motion, motion->GetDesc().Format);     // two numbers, or four with path tracing: the first two are the motion
	read(inputTable, 2, depth, depthFormat);
	read(inputTable, 3, colour, format_.input);
	read(inputTable, 4, p.recurrent.resource.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
	write(inputTable, 3, p.reprojected.resource.Get(), kColour16);
	if (output) {
		read(inputTable, 5, before, kColour16);      // null reads as far away: then nothing counts as having been hidden
		write(inputTable, 2, output, format_.output);
	}

	Barriers barriers;
	barriers.add(exposure_, kWrite);
	barriers.add(counter_, kWrite);
	barriers.add(brightness_, kWrite);
	barriers.flush(list);
	bind(list);
	run(list, kExposure, exposureTable, constants, format_.tilesX(), format_.tilesY());
	barriers.add(exposure_, kRead);
	barriers.add(p.history, kRead);
	barriers.add(p.recurrent, kRead);
	barriers.add(p.reprojected, kWrite);
	barriers.flush(list);
	run(list, output ? kNetworkInputNow : kNetworkInput, inputTable, constants + kInputConstants, (format_.outputWidth + 15) / 16,
		(format_.outputHeight + 15) / 16);
	barriers.uav(networkInput_.Get());
	barriers.flush(list);
}

void Fsr4Gpu::keepMotion(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, ID3D12Resource *motion, ID3D12Resource *depth,
	DXGI_FORMAT depthFormat, Texture &to)
{
	const UINT table = picture_ % kRing * kTablesPerPicture + 3;
	read(table, 0, colour, format_.input);
	read(table, 1, motion, motion->GetDesc().Format);
	read(table, 2, depth, depthFormat);
	write(table, 1, to.resource.Get(), kColour16);
	Barriers barriers;
	barriers.add(to, kWrite);
	barriers.add(exposure_, kRead);                  // when it comes before prepare(): the last picture's
	barriers.flush(list);
	bind(list);
	run(list, kMotionDepth, table, picture_ % kRing * UINT64(kConstantBytes), (format_.inputWidth + 7) / 8, (format_.inputHeight + 7) / 8);
	change(list, to, kRead);
}

void Fsr4Gpu::finish(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, ID3D12Resource *output, const Constants &c, UINT watchPlace)
{
	while (!retired_.empty() && picture_ - retired_.front().picture > 4 * kRing) retired_.erase(retired_.begin());
	const UINT ring = picture_++ % kRing, table = ring * kTablesPerPicture + 2;
	const UINT64 constants = ring * UINT64(kConstantBytes) + kFinishConstants;
	Pictures &p = pictures_[current_];
	memcpy(constantMemory_ + constants, &c, sizeof c);

	read(table, 3, colour, format_.input);
	read(table, 9, p.reprojected.resource.Get(), kColour16);
	write(table, 1, p.history.resource.Get(), kColour16);
	write(table, 2, output, format_.output);
	write(table, 6, p.recurrent.resource.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
	Barriers barriers;
#ifdef BLINK_WATCH
	const bool watching = watchPlace != kNoPlace;
	if (watching) {
		const auto view = watchView(watchPlace);
		device_->CreateUnorderedAccessView(watch_.resource.Get(), nullptr, &view, slot(table, kReads + 10));
		barriers.add(watch_, kWrite);
	}
#else
	(void)watchPlace;
#endif
	barriers.add(exposure_, kRead);
	barriers.add(p.reprojected, kRead);
	barriers.add(p.history, kWrite);
	barriers.add(p.recurrent, kWrite);
	barriers.flush(list);
	bind(list);
	run(list, format_.ultraPerformance() ? kReconstructUltra : kReconstruct, table, constants, (format_.outputWidth + 31) / 32,
		(format_.outputHeight + 31) / 32);
	// p.history and p.recurrent stay in kWrite until the next prepare() transitions them to kRead (which syncs the writes).
#ifdef BLINK_WATCH
	if (watching) {
		const UINT64 at = UINT64(watchPlace % kWatchPlaces) * kWatchBytes;
		change(list, watch_, D3D12_RESOURCE_STATE_COPY_SOURCE);
		list->CopyBufferRegion(watchReadback_.Get(), at, watch_.resource.Get(), at, kWatchBytes);
	}
#endif
}

#ifdef BLINK_WATCH
D3D12_UNORDERED_ACCESS_VIEW_DESC Fsr4Gpu::watchView(UINT place)
{
	D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
	raw.Format = DXGI_FORMAT_R32_TYPELESS;
	raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
	raw.Buffer.FirstElement = UINT64(place % kWatchPlaces) * kWatchBytes / 4;
	raw.Buffer.NumElements = kWatchBytes / 4;
	raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
	return raw;
}
#endif

void Fsr4Gpu::copy(ID3D12GraphicsCommandList *list, ID3D12Resource *game, ID3D12Resource *motion, Texture &colour, bool spots,
	UINT watchPlace, const Constants &c, ID3D12Resource *depth, DXGI_FORMAT depthFormat)
{
	const UINT ring = picture_ % kRing, table = ring * kTablesPerPicture + 5;     // prepare()'s picture, whose constants it reads
	const UINT64 cbOff = ring * UINT64(kConstantBytes) + kInputConstants;
	const UINT seamFrame = seamFrame_++;
	if (seamFrame_ == 0) seamFrame_ = 1;             // never 0, so zero-initialized seamTiles_ stays distinct
	memcpy(constantMemory_ + cbOff, &c, sizeof c);
	memcpy(constantMemory_ + cbOff + 31 * 16, &seamFrame, sizeof seamFrame);
	Texture &now = kept_[keptIndex_], &before = kept_[keptIndex_ ^ 1];
	keptIndex_ ^= 1;
	Barriers barriers;
#ifdef BLINK_WATCH
	change(list, watch_, D3D12_RESOURCE_STATE_COPY_DEST);     // the blink watch's place for this picture starts here
	list->CopyBufferRegion(watch_.resource.Get(), UINT64(watchPlace % kWatchPlaces) * kWatchBytes, watchZero_.Get(), 0, kWatchBytes);
	barriers.add(watch_, kWrite);
	const auto view = watchView(watchPlace);
	device_->CreateUnorderedAccessView(watch_.resource.Get(), nullptr, &view, slot(table, kReads + 2));
#else
	(void)watchPlace;
#endif
	read(table, 0, game, format_.input);
	read(table, 2, before.resource.Get(), kColour16);
	read(table, 3, motion, motion->GetDesc().Format);     // the first two numbers are the motion
	read(table, 4, depth, depthFormat);
	write(table, 0, colour.resource.Get(), format_.input);
	write(table, 1, now.resource.Get(), kColour16);
	barriers.add(exposure_, kRead);
	barriers.add(before, kRead);
	barriers.add(colour, kWrite);
	barriers.add(now, kWrite);
	barriers.flush(list);
	bind(list);
	const UINT w = format_.inputWidth, h = format_.inputHeight;
	const UINT seamLines = (w >= 18 ? (w - 2) / 16 : 0) + (w >= 17 ? (w - 17) / 16 + 1 : 0) + (h >= 18 ? (h - 2) / 16 : 0) + (h >= 17 ? (h - 17) / 16 + 1 : 0);
	const bool runScan = !c.reset && w <= 4096 && h <= 4096 && seamLines > 0;
	if (runScan) {
		run(list, kSparkleSeamScan, table, cbOff, (std::max(w, h) + 63) / 64, seamLines);
		barriers.uav(seamFlag_.Get());
		barriers.uav(seamBits_.Get());
		barriers.uav(seamTiles_.Get());
		barriers.flush(list);
	}
	run(list, spots ? kSparkleCalm : kSparkleMend, table, cbOff, (w + 15) / 16, (h + 7) / 8);
	barriers.add(colour, kRead);
	barriers.uav(seamFlag_.Get());                   // order next frame's scan after flag clear (and bits/tiles reads)
	if (runScan) {
		barriers.uav(seamBits_.Get());
		barriers.uav(seamTiles_.Get());
	}
	barriers.flush(list);
}

bool Fsr4Gpu::readBack(ID3D12GraphicsCommandList *list, Texture &texture, Ptr<ID3D12Resource> &to, UINT &pitch)
{
	const D3D12_RESOURCE_DESC d = texture.resource->GetDesc();
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
	UINT64 bytes = 0;
	device_->GetCopyableFootprints(&d, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
	const D3D12_HEAP_PROPERTIES readback{D3D12_HEAP_TYPE_READBACK};
	// the last row is not padded out to the pitch: with room for it, the rows can be read as pitch times height
	const auto b = buffer(std::max(bytes, UINT64(layout.Footprint.RowPitch) * layout.Footprint.Height), D3D12_RESOURCE_FLAG_NONE);
	if (FAILED(device_->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&to)))) return false;
	const D3D12_RESOURCE_STATES was = texture.state;
	change(list, texture, D3D12_RESOURCE_STATE_COPY_SOURCE);
	const D3D12_TEXTURE_COPY_LOCATION from{texture.resource.Get()}, copy{to.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {layout}};
	list->CopyTextureRegion(&copy, 0, 0, 0, &from, nullptr);
	change(list, texture, was);
	pitch = layout.Footprint.RowPitch;
	return true;
}

void Fsr4Gpu::watchBefore(ID3D12GraphicsCommandList *list, ID3D12Resource *colour, UINT place)
{
#ifdef BLINK_WATCH
	const UINT ring = picture_ % kRing, table = ring * kTablesPerPicture + 4;     // prepare()'s picture
	change(list, watch_, kWrite);                    // copy() has set the place to zero
	read(table, 0, colour, format_.input);
	const auto view = watchView(place);
	device_->CreateUnorderedAccessView(watch_.resource.Get(), nullptr, &view, slot(table, kReads));
	bind(list);
	run(list, kWatchInput, table, ring * UINT64(kConstantBytes), (format_.inputWidth + 15) / 16, (format_.inputHeight + 15) / 16);
#else
	(void)list; (void)colour; (void)place;
#endif
}
