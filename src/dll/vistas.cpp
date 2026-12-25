#include "vistas.h"
#include <algorithm>
#include <cmath>
#include <iterator>
#include "vistas_keep.h"                    // the shaders, made by build.ps1
#include "vistas_follow.h"

Vistas vistas;

static constexpr float kStrengths[4] = {0, .5f, 1, 1.4f};
static constexpr float kSlow = .5f, kFast = .07f;     // seconds to two thirds of the way to a new answer; the second for another scene
static constexpr UINT kPitch = shared::kVistasWidth * 8;
static_assert(kPitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT == 0 && shared::kVistasPart % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT == 0);

static constexpr auto kReadable = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
static constexpr auto kWritable = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

D3D12_GPU_DESCRIPTOR_HANDLE Vistas::gpu(UINT i) const
{
	auto h = heap_->GetGPUDescriptorHandleForHeapStart();
	h.ptr += UINT64(first_ + i) * descriptorBytes_;
	return h;
}
D3D12_GPU_DESCRIPTOR_HANDLE Vistas::table() const { return gpu(kMoved0 + UINT(current_)); }

static bool good(HRESULT result, const char *step)
{
	if (FAILED(result)) logLine("photo look: 0x%08lx from %s", result, step);
	return SUCCEEDED(result);
}
#define TRY(call) if (!good(call, #call)) return forget(), false

bool Vistas::prepare(ID3D12Device *device, ID3D12DescriptorHeap *heap, UINT first)
{
	heap_ = heap;
	first_ = first;
	descriptorBytes_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	const auto cpu = [&](UINT i) {
		auto h = heap->GetCPUDescriptorHandleForHeapStart();
		h.ptr += SIZE_T(first + i) * descriptorBytes_;
		return h;
	};
	D3D12_SHADER_RESOURCE_VIEW_DESC nothing{DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
	nothing.Texture2DArray = {0, 1, 0, 2, 0, 0};
	for (const UINT i : {kMoved0, kMoved1}) device->CreateShaderResourceView(nullptr, &nothing, cpu(i));     // the final scaler's shader always has one
	const auto texture = [&](ComPtr<ID3D12Resource> &t, UINT layers, DXGI_FORMAT format, bool written) {
		const D3D12_HEAP_PROPERTIES properties{D3D12_HEAP_TYPE_DEFAULT};
		D3D12_RESOURCE_DESC d{};
		d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		d.Width = shared::kVistasWidth;
		d.Height = shared::kVistasHeight;
		d.DepthOrArraySize = UINT16(layers);
		d.MipLevels = 1;
		d.Format = format;
		d.SampleDesc.Count = 1;
		if (written) d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		return device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &d, kReadable, nullptr, IID_PPV_ARGS(t.ReleaseAndGetAddressOf()));
	};
	TRY(texture(steps_, kSteps, DXGI_FORMAT_R16G16_FLOAT, true));
	for (auto &m : moved_) TRY(texture(m, 2, DXGI_FORMAT_R16G16B16A16_FLOAT, true));
	ComPtr<ID3D12Resource> newest;
	TRY(texture(newest, 2, DXGI_FORMAT_R16G16B16A16_FLOAT, false));
	for (UINT i = 0; i < 2; ++i) {
		device->CreateShaderResourceView(moved_[i].Get(), nullptr, cpu(kMoved0 + i));
		device->CreateUnorderedAccessView(moved_[i].Get(), nullptr, nullptr, cpu(kMovedOut0 + i));
	}
	device->CreateShaderResourceView(newest.Get(), nullptr, cpu(kNewest));
	device->CreateShaderResourceView(steps_.Get(), nullptr, cpu(kStepsIn));
	device->CreateUnorderedAccessView(steps_.Get(), nullptr, nullptr, cpu(kStepsOut));

	D3D12_DESCRIPTOR_RANGE ranges[6];
	D3D12_ROOT_PARAMETER p[7]{};
	p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	p[0].Constants = {0, 0, 8};
	for (UINT i = 0; i < 6; ++i) {                   // t0 to t3, u0 and u1
		ranges[i] = {i < 4 ? D3D12_DESCRIPTOR_RANGE_TYPE_SRV : D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, i < 4 ? i : i - 4, 0, 0};
		p[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		p[1 + i].DescriptorTable = {1, ranges + i};
	}
	D3D12_STATIC_SAMPLER_DESC sampler{};
	sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.MaxLOD = D3D12_FLOAT32_MAX;
	sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
	const D3D12_ROOT_SIGNATURE_DESC signature{7, p, 1, &sampler};
	auto serialize = reinterpret_cast<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(GetProcAddress(GetModuleHandleW(L"d3d12.dll"), "D3D12SerializeRootSignature"));
	ComPtr<ID3DBlob> blob;
	TRY(serialize ? serialize(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr) : E_NOINTERFACE);
	TRY(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(signature_.ReleaseAndGetAddressOf())));
	const D3D12_COMPUTE_PIPELINE_STATE_DESC keep{signature_.Get(), {vistas_keep, sizeof vistas_keep}}, follow{signature_.Get(),
		{vistas_follow, sizeof vistas_follow}};
	TRY(device->CreateComputePipelineState(&keep, IID_PPV_ARGS(keep_.ReleaseAndGetAddressOf())));
	TRY(device->CreateComputePipelineState(&follow, IID_PPV_ARGS(follow_.ReleaseAndGetAddressOf())));
	texture_ = newest;                               // last: with it, everything is there
	return true;
}

void Vistas::forget()                                // heap_ stays: the final scaler's shader always reads its table
{
	texture_.Reset();
	steps_.Reset();
	for (auto &m : moved_) m.Reset();
	keep_.Reset();
	follow_.Reset();
	signature_.Reset();
	any_ = false;
	picture_ = 0;
	made_ = reportedMade_ = 0;
	newestAt_ = 0;
	strength_ = 0;
}

static D3D12_RESOURCE_BARRIER change(ID3D12Resource *r, UINT part, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
	D3D12_RESOURCE_BARRIER b{};
	b.Transition = {r, part, from, to};
	return b;
}

// Each picture keeps the way back to the one before. The newest answer is fetched from where everything was in its own
// picture, and what lies there already comes along too, so the two can be mixed calmly without anything trailing behind.
void Vistas::follow(ID3D12GraphicsCommandList *list, const Shown &shown, float fillsX, float fillsY)
{
	const UINT now = UINT(step_ % kSteps), age = stays ? 0 : UINT(std::min<UINT64>(step_ - std::min(newestStep_, step_), kSteps - 1));
	const UINT64 left = shown.picture - picture_;    // more than one: a picture was not shown, it moved about as much
	const bool known = !stays && shown.motion && shown.scene && picture_ && shown.picture > picture_ && left <= 3 && shown.run == run_;
	// by the time, not by the picture, so that it is as calm at 40 pictures a second as at 90
	const auto time = std::chrono::steady_clock::now();
	const float seconds = std::clamp(std::chrono::duration<float>(time - followedAt_).count(), 0.f, .1f);
	followedAt_ = time;
	const struct { float fills[2]; UINT now, age; float stepScale; UINT first; float slow, fast; } c{{fillsX, fillsY}, now, age,
		known ? float(left) : 0.f, !any_, 1 - std::exp(-seconds / kSlow), 1 - std::exp(-seconds / kFast)};
	list->SetComputeRootSignature(signature_.Get());
	list->SetComputeRoot32BitConstants(0, sizeof c / 4, &c, 0);
	const D3D12_GPU_DESCRIPTOR_HANDLE tables[] = {shown.motionView, gpu(kStepsIn), gpu(kMoved0 + UINT(current_)), gpu(kNewest),
		gpu(kStepsOut), gpu(kMovedOut0 + 1 - UINT(current_))};
	for (UINT i = 0; i < 6; ++i) list->SetComputeRootDescriptorTable(1 + i, tables[i]);
	auto *to = moved_[1 - current_].Get();
	D3D12_RESOURCE_BARRIER b[2] = {change(steps_.Get(), now, kReadable, kWritable), change(to, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, kReadable, kWritable)};
	list->ResourceBarrier(2, b);
	list->SetPipelineState(keep_.Get());
	list->Dispatch(shared::kVistasWidth / 8, shared::kVistasHeight / 8, 1);
	for (auto &x : b) std::swap(x.Transition.StateBefore, x.Transition.StateAfter);
	list->ResourceBarrier(1, b);
	if (made_) {
		list->SetPipelineState(follow_.Get());
		list->Dispatch(shared::kVistasWidth / 8, shared::kVistasHeight / 8, 1);
		current_ = 1 - current_;
		any_ = true;
	}
	list->ResourceBarrier(1, b + 1);
	picture_ = shown.picture;
	run_ = shown.run;
}

Vistas::Drawn Vistas::record(ID3D12GraphicsCommandList *list, const shared::Faces *s, ID3D12Resource *answers, Size size, const Shown &shown)
{
	const int level = settings::vistasNow();
	const ULONGLONG now = GetTickCount64();
	if (!level || !texture_) {                       // off at once, to compare
		strength_ = 0;
		any_ = false;
		picture_ = 0;
		costs::vistasNpu = 0;
		return {};
	}
	const bool another = shown.picture && !(shown.same && shown.picture == picture_);
	if (another) ++step_;
	if (shown.job) asked_[shown.job % std::size(asked_)] = {shown.job, step_};
	const long long made = s && answers ? shared::loadAcquire(s->vistasMade) : 0;
	if (made && made != made_) {
		D3D12_RESOURCE_BARRIER b{};
		b.Transition = {texture_.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, kReadable, D3D12_RESOURCE_STATE_COPY_DEST};
		list->ResourceBarrier(1, &b);
		for (UINT part = 0; part < 2; ++part) {
			const D3D12_TEXTURE_COPY_LOCATION to{texture_.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {.SubresourceIndex = part}};
			D3D12_TEXTURE_COPY_LOCATION from{answers, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
			from.PlacedFootprint = {UINT64(made % shared::kVistasPlaces) * shared::kVistasStep + part * shared::kVistasPart,
				{DXGI_FORMAT_R16G16B16A16_FLOAT, UINT(shared::kVistasWidth), UINT(shared::kVistasHeight), 1, kPitch}};
			list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		}
		std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
		list->ResourceBarrier(1, &b);
		made_ = made;
		newestAt_ = now;
		const long long job = s->vistasFor[made % shared::kVistasPlaces];
		const auto &a = asked_[job % std::size(asked_)];
		newestStep_ = a.job == job ? a.step : step_;     // not known: as if it were for this picture
	}
	// The answers stop when FSR 4 does, in loading screens: then it fades away, and comes back the same way.
	const float to = made_ && now - newestAt_ < 2000 ? kStrengths[level & 3] : 0;
	strength_ += std::clamp(to - strength_, -.1f, .1f);
	if (now - reported_ >= 10000) {
		const long long more = made_ - reportedMade_;
		const float ms = s ? shared::loadAcquire(s->vistasMilliseconds) : 0;
		if (more > 0 && now - reported_ < 20000) {
			costs::vistasNpu = float(more * ms / double(now - reported_) * 100);
			logLine("photo look: %.1f answers a second, %.1f ms each on the NPU", more * 1000. / double(now - reported_), ms);
		}
		reported_ = now;
		reportedMade_ = made_;
	}
	const float shrink = std::min(float(shared::kFindWidth) / size.w, float(shared::kFindHeight) / size.h);     // as in faces.cpp
	const float fillsX = size.w * shrink / shared::kFindWidth, fillsY = size.h * shrink / shared::kFindHeight;
	if (another) follow(list, shown, fillsX, fillsY);
	return {any_ ? strength_ : 0, settings::vistasHues ? 1.f : 0.f, {fillsX, fillsY}};
}
