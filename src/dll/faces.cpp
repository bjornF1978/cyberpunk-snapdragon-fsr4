// See faces.h. Each picture that is shown becomes a job for the helper: search it for faces, and give one that was found
// before its look. When two faces are near, they take turns.
#include "faces.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "upscaler.h"
#include "faces_move.h"                    // the shaders, made by build.ps1
#include "faces_crop.h"
#include "faces_find.h"
#include "faces_arrive.h"
#include "faces_look.h"
#include "faces_sharpen.h"

Faces faces;

static constexpr UINT kPlaceWidth = 960, kPlaceHeight = 576, kSlots = shared::kFaceSlots, kConstantStep = 512, kBuffers = 8;
static constexpr UINT64 kOldest = 12;                        // pictures; an older answer is not used any more
static constexpr float kStrengths[shared::Faces::kLooks] = {0, 1.3f, 1.3f};     // the network is that much weaker at 160x160 than at 320x320
// for each distance, a face's part of the picture's height: no effect, full effect. Smaller ones are seldom found
static constexpr float kLimits[][2] = {{.18f, .26f}, {.12f, .18f}, {.07f, .11f}};
// the same for sharper faces, whatever the distance: small faces gain most. Of 91 the finder saw 74 % at 6 %, 57 % at 5 %, 14 % at 4 %
static constexpr float kSharpLimits[2] = {.045f, .06f};
static constexpr float kBoxSize = 1.6f, kBoxUp = .05f;       // the square around a face, in face heights
static constexpr float kSmall[2] = {184, 216};               // pixels: below the first a face is small, above the second no longer
enum Descriptor { kMotion = 0, kTable0 = kBuffers, kTable1 = kTable0 + 4, kPlaces = kTable1 + 4, kCrops = kPlaces + 2, kLooks, kSharps,
	kNothing, kAll = kNothing + 4 };
static_assert(kAll == Faces::kDescriptors);
static constexpr auto kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

bool Faces::check(HRESULT result, const char *step)
{
	if (FAILED(result)) logLine("faces: 0x%08lx from %s", result, step);
	return SUCCEEDED(result);
}
#define TRY(call) if (!check(call, #call)) return false

D3D12_CPU_DESCRIPTOR_HANDLE Faces::cpu(UINT i) const
{
	auto h = heap_->GetCPUDescriptorHandleForHeapStart();
	h.ptr += SIZE_T(first_ + i) * descriptorBytes_;
	return h;
}
D3D12_GPU_DESCRIPTOR_HANDLE Faces::gpu(UINT i) const
{
	auto h = heap_->GetGPUDescriptorHandleForHeapStart();
	h.ptr += UINT64(first_ + i) * descriptorBytes_;
	return h;
}

bool Faces::prepare(ID3D12Device *device, ID3D12DescriptorHeap *heap, UINT first)
{
	device_ = device;
	heap_ = heap;
	first_ = first;
	descriptorBytes_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_SHADER_RESOURCE_VIEW_DESC nothing{DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
	nothing.Texture2DArray = {0, 1, 0, kSlots, 0, 0};
	for (UINT i = 0; i < 4; ++i) device->CreateShaderResourceView(nullptr, &nothing, cpu(kNothing + i));
	const D3D12_HEAP_PROPERTIES upload{D3D12_HEAP_TYPE_UPLOAD};
	D3D12_RESOURCE_DESC b{};
	b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	b.Width = kConstantStep * kBuffers;
	b.Height = b.DepthOrArraySize = b.MipLevels = 1;
	b.SampleDesc.Count = 1;
	b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	static_assert(sizeof(Constants) == 416 && sizeof(Constants) <= kConstantStep);
	TRY(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
		IID_PPV_ARGS(constantBuffer_.ReleaseAndGetAddressOf())));
	TRY(constantBuffer_->Map(0, nullptr, reinterpret_cast<void **>(&constants_)));
	const D3D12_HEAP_PROPERTIES both{D3D12_HEAP_TYPE_CUSTOM, D3D12_CPU_PAGE_PROPERTY_WRITE_BACK, D3D12_MEMORY_POOL_L0};     // the card writes, we read
	b.Width = 512;
	b.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	TRY(device->CreateCommittedResource(&both, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COMMON, nullptr,
		IID_PPV_ARGS(arrived_.ReleaseAndGetAddressOf())));
	UINT *memory;
	TRY(arrived_->Map(0, nullptr, reinterpret_cast<void **>(&memory)));
	memset(memory, 0, 512);
	counts_ = memory + 24;
	sum_ = {};
	return true;
}

// The rest, when the faces are used for the first time.
bool Faces::start(HANDLE memory)
{
	if (started_ || failed_) return started_;
	failed_ = true;                                  // until everything has gone well

	ComPtr<ID3D12Device3> device3;
	ComPtr<ID3D12Heap> shared;
	TRY(device_.As(&device3));
	TRY(device3->OpenExistingHeapFromFileMapping(memory, IID_PPV_ARGS(&shared)));
	D3D12_RESOURCE_DESC b{};
	b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	b.Width = shared::kFaceInputBytes;
	b.Height = b.DepthOrArraySize = b.MipLevels = 1;
	b.SampleDesc.Count = 1;
	b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	b.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	TRY(device_->CreatePlacedResource(shared.Get(), 0, &b, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&inputs_)));
	b.Width = shared::kFaceAnswerStep * kSlots;
	b.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
	TRY(device_->CreatePlacedResource(shared.Get(), shared::kFaceAnswersOffset, &b, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&answers_)));
	b.Width = shared::kSharpStep * kSlots;
	TRY(device_->CreatePlacedResource(shared.Get(), shared::kSharpOffset, &b, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&sharpAnswers_)));
	b.Width = shared::kVistasStep * shared::kVistasPlaces;
	TRY(device_->CreatePlacedResource(shared.Get(), shared::kVistasOffset, &b, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&vistasAnswers_)));

	const auto texture = [&](Texture &t, UINT width, UINT height, DXGI_FORMAT format) {
		const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
		D3D12_RESOURCE_DESC d{};
		d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		d.Width = width;
		d.Height = height;
		d.DepthOrArraySize = kSlots;
		d.MipLevels = 1;
		d.Format = format;
		d.SampleDesc.Count = 1;
		d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		t.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		return device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, t.state, nullptr, IID_PPV_ARGS(&t.resource));
	};
	for (auto &p : places_) TRY(texture(p, kPlaceWidth, kPlaceHeight, DXGI_FORMAT_R16G16_FLOAT));
	TRY(texture(crops_, shared::kFaceSize, shared::kFaceSize, DXGI_FORMAT_R8G8B8A8_UNORM));
	TRY(texture(looks_, shared::kFaceSize, shared::kFaceSize, DXGI_FORMAT_R16G16B16A16_FLOAT));
	TRY(texture(sharps_, shared::kFaceSize * 2, shared::kFaceSize * 2, DXGI_FORMAT_R16G16B16A16_FLOAT));
	for (UINT i = 0; i < 2; ++i) {
		device_->CreateShaderResourceView(places_[i].resource.Get(), nullptr, cpu(i ? kTable1 : kTable0));
		device_->CreateShaderResourceView(looks_.resource.Get(), nullptr, cpu((i ? kTable1 : kTable0) + 1));
		device_->CreateShaderResourceView(crops_.resource.Get(), nullptr, cpu((i ? kTable1 : kTable0) + 2));
		device_->CreateShaderResourceView(sharps_.resource.Get(), nullptr, cpu((i ? kTable1 : kTable0) + 3));
		device_->CreateUnorderedAccessView(places_[i].resource.Get(), nullptr, nullptr, cpu(kPlaces + i));
	}
	device_->CreateUnorderedAccessView(crops_.resource.Get(), nullptr, nullptr, cpu(kCrops));
	device_->CreateUnorderedAccessView(looks_.resource.Get(), nullptr, nullptr, cpu(kLooks));
	device_->CreateUnorderedAccessView(sharps_.resource.Get(), nullptr, nullptr, cpu(kSharps));

	// constants, the picture, its motion, where everything was before and is now, the jobs' pictures, the shared memory
	const D3D12_DESCRIPTOR_RANGE ranges[] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, 0},
		{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, 0},
		{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 1, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 5, 0, 2}};
	D3D12_ROOT_PARAMETER p[11]{};
	p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	p[0].Constants = {0, 0, 1};
	p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	p[1].Descriptor = {1, 0};
	for (UINT i = 0; i < 5; ++i) {
		p[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		p[2 + i].DescriptorTable = {i == 4 ? 2u : 1u, ranges + i};
	}
	p[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
	p[7].Descriptor = {3, 0};
	p[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
	p[8].Descriptor = {3, 0};
	p[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
	p[9].Descriptor = {4, 0};
	p[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
	p[10].Descriptor = {4, 0};
	D3D12_STATIC_SAMPLER_DESC sampler{};
	sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.MaxLOD = D3D12_FLOAT32_MAX;
	sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
	const D3D12_ROOT_SIGNATURE_DESC signature{11, p, 1, &sampler};
	auto serialize = reinterpret_cast<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(GetProcAddress(GetModuleHandleW(L"d3d12.dll"), "D3D12SerializeRootSignature"));
	ComPtr<ID3DBlob> blob;
	TRY(serialize ? serialize(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr) : E_NOINTERFACE);
	TRY(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&signature_)));
	const D3D12_SHADER_BYTECODE shaders[kSteps] = {{faces_move, sizeof faces_move}, {faces_crop, sizeof faces_crop}, {faces_find,
		sizeof faces_find}, {faces_arrive, sizeof faces_arrive}, {faces_look, sizeof faces_look}, {faces_sharpen, sizeof faces_sharpen}};
	for (int i = 0; i < kSteps; ++i) {
		const D3D12_COMPUTE_PIPELINE_STATE_DESC d{signature_.Get(), shaders[i]};
		TRY(device_->CreateComputePipelineState(&d, IID_PPV_ARGS(&steps_[i])));
	}
	failed_ = false;
	started_ = true;
	logLine("faces: ready");
	return true;
}

void Faces::forget()                                 // the card has finished everything by now
{
	heap_.Reset();
	constantBuffer_.Reset();
	constants_ = nullptr;
	arrived_.Reset();
	counts_ = nullptr;
	signature_.Reset();
	for (auto &s : steps_) s.Reset();
	inputs_.Reset();
	answers_.Reset();
	sharpAnswers_.Reset();
	vistasAnswers_.Reset();
	shared_ = nullptr;
	vistasAsked_ = 0;
	for (auto &m : motions_) m.Reset();
	for (auto &p : places_) p.resource.Reset();
	crops_.resource.Reset();
	looks_.resource.Reset();
	sharps_.resource.Reset();
	for (auto &s : slots_) s = {};
	fence_.Reset();
	run_ = picture_ = 0;
	asked_ = found_ = pending_ = 0;
	lastLookJob_ = -1;
	lastAll_ = 0;
	still_ = 0;
	rate_ = busy_ = 0;
	changing_ = 0;
	limited_ = false;
	for (bool &c : chosen_) c = false;
	memset(region_, 0, sizeof region_);
	device_.Reset();
	started_ = failed_ = false;
	for (auto &n : near_) n = {};
}

void Faces::change(ID3D12GraphicsCommandList *list, Texture &t, bool write)
{
	const auto state = write ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : kRead;
	if (t.state == state) return;
	D3D12_RESOURCE_BARRIER b{};
	b.Transition = {t.resource.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, t.state, state};
	list->ResourceBarrier(1, &b);
	t.state = state;
}

bool Faces::ready()
{
	upscaler::FaceLink l;
	// Above 2K FSR 4's 4K network needs all of the NPU, so the faces and eyes rest.
	const bool chosen = settings::facesNow() || settings::eyesNow() || settings::sharpNow(), photoLook = settings::vistasNow() != 0,
		big = upscaler::bigNetwork(), on = (chosen || photoLook) && !hdr_ && !big;
	static const auto has = [](const wchar_t *file) { return GetFileAttributesW(modPath((std::wstring(L"models\\faces\\") + file).c_str()).c_str()) != INVALID_FILE_ATTRIBUTES; };
	// a package of its own
	static const bool faceFiles = has(L"find.onnx") && has(L"cnn_0.onnx");
	static const bool vistasFile = has(L"find.onnx") && has(L"vistas_0.onnx");
	static const bool sharpFile = has(L"sharp_0.onnx");
	if (!faceFiles && !vistasFile) {
		note_ = chosen ? Note::notInstalled : Note::none;
		vistasNote_ = photoLook ? Note::notInstalled : Note::none;
		return false;
	}
	if (!upscaler::faceLink(nullptr, l)) {
		note_ = chosen ? Note::onlyFsr4 : Note::none;
		vistasNote_ = photoLook ? Note::onlyFsr4 : Note::none;
		return false;
	}
	shared::storeRelease(l.shared->wanted, on ? settings::facesNow() : 0);
	shared::storeRelease(l.shared->eyes, int(on && settings::eyesNow()));
	shared::storeRelease(l.shared->sharp, int(on && settings::sharpNow()));
	shared::storeRelease(l.shared->vistas, int(on && photoLook));
	const int sharpState = shared::loadAcquire(l.shared->sharpState), vistasState = shared::loadAcquire(l.shared->vistasState);
	sharpNote_ = !settings::sharpNow() || (sharpFile && sharpState == shared::Faces::kReady) ? Note::none
		: !sharpFile ? Note::notInstalled : sharpState == shared::Faces::kNotPossible ? Note::notPossible : Note::gettingReady;
	told_ = on;                                      // when it is turned off, the helper must be told as well
	const int state = shared::loadAcquire(l.shared->state);
	const auto noteFor = [&](bool wanted, bool there, bool impossible, bool isReady) {
		if (!wanted) return Note::none;
		if (!there) return Note::notInstalled;
		if (big) return Note::bigNetwork;
		if (hdr_) return Note::notHdr;
		if (failed_ || impossible) return Note::notPossible;
		return isReady ? Note::none : Note::gettingReady;
	};
	note_ = noteFor(chosen, faceFiles, state == shared::Faces::kNotPossible, state == shared::Faces::kReady);
	vistasNote_ = noteFor(photoLook, vistasFile, state == shared::Faces::kNotPossible || vistasState == shared::Faces::kNotPossible,
		vistasState == shared::Faces::kReady);
	return on && !failed_ && state == shared::Faces::kReady;
}

// The helper has searched a picture. The squares follow calmly, but jump to a new face at once.
void Faces::newFaces(const shared::Faces &s, Size size, float perPixel)
{
	const long long found = shared::loadAcquire(s.found);
	if (found < 0 || found <= found_) return;
	shared::Faces::Found now[shared::kNearFaces];
	memcpy(static_cast<void *>(now), const_cast<const shared::Faces::Found *>(s.face), sizeof now);
	std::atomic_thread_fence(std::memory_order_acquire);
	if (shared::loadAcquire(s.found) != found) return;
	found_ = found;
	for (int i = 0; i < shared::kNearFaces; ++i) {
		Near &n = near_[i];
		if (now[i].score <= 0) {
			if (++n.missed > 5) n.seen = false;
			continue;
		}
		n.missed = 0;
		const float height = now[i].height * perPixel, x = now[i].x * perPixel, y = now[i].y * perPixel - kBoxUp * height, side = kBoxSize * height;
		const float jump = std::max(std::abs(x - n.x), std::abs(y - n.y));
		const float follow = !n.seen || jump > .5f * n.side ? 1.f : jump > .1f * n.side ? .7f : .35f;
		n.x += follow * (x - n.x);
		n.y += follow * (y - n.y);
		n.side += follow * (side - n.side);
		n.little = n.side < kSmall[n.little];
		n.seen = true;
		const auto &limit = kLimits[std::clamp(int(settings::faceDistance), 0, 2)];
		const auto within = [&](const float *l) {
			const float t = std::clamp((n.side / kBoxSize / size.h - l[0]) / (l[1] - l[0]), 0.f, 1.f);
			return t * t * (3 - 2 * t);
		};
		n.close = settings::facesNow() || settings::eyesNow() ? within(limit) : 0;
		n.closeSharp = within(kSharpLimits);
	}
}

Faces::Drawn Faces::record(ID3D12GraphicsCommandList *list, ID3D12CommandQueue *queue, UINT buffer, D3D12_GPU_DESCRIPTOR_HANDLE source, Size size)
{
	Constants c{};
	c.region[0] = c.region[1] = 2;                   // nowhere
	c.region[2] = c.region[3] = -1;
	auto *place = reinterpret_cast<unsigned char *>(constants_) + buffer * kConstantStep;
	const Drawn nothing{gpu(kNothing), constantBuffer_->GetGPUVirtualAddress() + buffer * kConstantStep, arrived_->GetGPUVirtualAddress()};
	memcpy(place, &c, sizeof c);
	pending_ = 0;
	shared_ = nullptr;
	now_ = {};

	upscaler::FaceLink link;
	if (!wanted() || !ready() || !upscaler::faceLink(queue, link) || !start(link.memory)) {
		for (auto &s : slots_) s.live = false;
		picture_ = 0;
		for (auto &n : near_) n = {};
		return nothing;
	}
	const shared::Faces &s = *(shared_ = link.shared);
	fence_ = link.fence;
	if (link.run != run_) {                          // a new helper goes on counting where the last one stopped
		run_ = link.run;
		shared::storeRelease(link.shared->answered, asked_);
		lastLookJob_ = asked_ - 1;
		picture_ = 0;
		for (auto &slot : slots_) slot = {};
	}

	// Is this the picture after the last one? Then everything moves along. The same one again has not moved.
	// what is shown may be the picture made between the last one and this one. Everything is half way there then, and the
	// network waits for the game's own picture: for all else it is still the one before.
	const bool half = link.between && picture_ && link.picture == picture_ + 1 && link.sameScene && link.motion;
	const bool same = link.picture == picture_ || half, next = picture_ && link.picture == picture_ + 1 && link.sameScene && link.motion;
	still_ = same ? still_ + 1 : 0;
	if (!same && !next)
		for (auto &slot : slots_) slot.live = false;
	if (!half) picture_ = link.picture;
	sum_.between += half;

	const long long answered = shared::loadAcquire(s.answered);
	UINT mayCome = 0;                                // before the card draws this picture
	long long newest[shared::kNearFaces]{}, secondNewest[shared::kNearFaces]{};
	for (UINT k = 0; k < kSlots; ++k) {
		Slot &slot = slots_[k];
		if (picture_ > slot.picture + kOldest) slot.live = false;
		if (slot.live && !slot.answered) {
			mayCome |= 1u << k;
			if (answered >= slot.job) slot.answered = slot.live = shared::loadAcquire(s.done[k]) == slot.job;     // or it was skipped
		}
		if (!slot.live || !slot.answered) continue;
		if (slot.job > newest[slot.face]) secondNewest[slot.face] = std::exchange(newest[slot.face], slot.job);
		else secondNewest[slot.face] = std::max(secondNewest[slot.face], slot.job);
	}
	for (auto &slot : slots_)
		if (slot.answered && slot.job < secondNewest[slot.face]) slot.live = false;     // only the two newest for each face are used
	const float shrink = std::min(float(shared::kFindWidth) / size.w, float(shared::kFindHeight) / size.h);
	const bool forFaces = settings::facesNow() || settings::eyesNow() || settings::sharpNow();
	if (forFaces) newFaces(s, size, 1 / shrink);
	else for (auto &n : near_) n = {};               // only the photo look: nobody is searched for
	c.findRows = std::min(UINT(size.h * shrink + .5f), UINT(shared::kFindHeight));
	shared::storeRelease(link.shared->findRows, int(c.findRows));
	npu_ = s.milliseconds;
	// How many faces the NPU keeps fresh, a new look for each at least every fourth picture. One look at most per picture.
	const UINT all = counts_[0];
	rate_ += .03f * (float(std::min(all - lastAll_, 2u)) - rate_);
	lastAll_ = all;
	const auto fsr4 = upscaler::load();
	const float look = s.milliseconds + 1.5f, can = s.milliseconds > 0 && fsr4.picture > 0 ? std::clamp((fsr4.picture - fsr4.npu - 2) / look, .05f, 1.f) : 1;
	int fit = 1;
	while (fit < settings::faceCount && (fit + 1) / can <= 4) ++fit;
	const ULONGLONG now = GetTickCount64();
	if (fit == allowed_) changing_ = 0;
	else if (!changing_) changing_ = now;
	else if (now - changing_ > 1500) allowed_ = fit, changing_ = 0;
	busy_ = fsr4.picture > 0 ? (fsr4.npu + rate_ * look) / fsr4.picture + costs::vistasNpu / 100 : 0;

	// the nearest faces get a look, as many as are wanted; one keeps it until another is clearly nearer
	const auto visible = [&](int i) { return near_[i].seen && still_ < 3 && near_[i].worth() > 0; };
	const int most = std::min(int(settings::faceCount), allowed_);
	int seen = 0;
	for (int i = 0; i < shared::kNearFaces; ++i) seen += visible(i);
	limited_ = seen > most && most < settings::faceCount;
	for (int i = 0; i < shared::kNearFaces; ++i) chosen_[i] = chosen_[i] && visible(i);
	for (;;) {
		int in = 0, best = -1, worst = -1;
		for (int i = 0; i < shared::kNearFaces; ++i)
			if (chosen_[i]) {
				++in;
				if (worst < 0 || near_[i].worth() < near_[worst].worth()) worst = i;
			}
			else if (visible(i) && (best < 0 || near_[i].worth() > near_[best].worth())) best = i;
		if (in > most) chosen_[worst] = false;
		else if (best < 0) break;
		else if (in < most) chosen_[best] = true;
		else if (near_[best].worth() > near_[worst].worth() + .15f) chosen_[worst] = false, chosen_[best] = true;
		else break;
	}
	int turn = -1, together = 0;                     // whose turn it is for a look
	float maxSide = 0;
	for (int i = 0; i < shared::kNearFaces; ++i) {
		Near &n = near_[i];
		const bool present = chosen_[i];
		n.fade = std::clamp(present ? n.close : 0.f, n.fade - .12f, n.fade + .08f);
		n.fadeSharp = std::clamp(present && settings::sharpNow() ? n.closeSharp : 0.f, n.fadeSharp - .12f, n.fadeSharp + .08f);
		if (!present || n.worth() <= 0) continue;
		++together;
		maxSide = std::max(maxSide, n.side);
	}
	// With everyOther, run at most one face look every other picture (<= 50 % total NPU load) even with multiple faces,
	// and spend more of those turns on the nearest face (4:2:1 by relative size) while keeping every face fresh (<= 8 jobs).
	if (together > 0 && (!settings::everyOther || lastLookJob_ != asked_)) {
		const long long nextJob = asked_ + 1;
		bool bestUrgent = false;
		long long bestScore = -1, bestAge = -1;
		for (int i = 0; i < shared::kNearFaces; ++i) {
			const Near &n = near_[i];
			if (!chosen_[i] || n.worth() <= 0) continue;
			if (!settings::everyOther) {
				if (turn < 0 || n.job < near_[turn].job) turn = i;
				continue;
			}
			const long long age = std::max(1LL, nextJob - n.job);
			const bool urgent = n.job == 0 || age >= 8;
			const int weight = n.side >= .85f * maxSide ? 4 : n.side >= .60f * maxSide ? 2 : 1;
			const long long score = urgent ? age : age * weight;
			const bool better = turn < 0
				|| (urgent != bestUrgent ? urgent
				: score != bestScore ? score > bestScore
				: n.side != near_[turn].side ? n.side > near_[turn].side
				: age > bestAge);
			if (better) {
				turn = i;
				bestUrgent = urgent;
				bestScore = score;
				bestAge = age;
			}
		}
	}

	// a new job, if a slot is free and the NPU is not already backed up behind two GPU-completed jobs (avoids wasted kFind/kCrop writes
	// without throttling pipelined GPU frames)
	const UINT64 gpuDone = fence_ ? fence_->GetCompletedValue() : 0;
	const bool npuBackedUp = fence_ && gpuDone != UINT64_MAX && static_cast<long long>(gpuDone) - answered >= 2;
	int fresh = -1;
	const bool photoTurn = !forFaces && (picture_ >= vistasAsked_ + 4 || picture_ < vistasAsked_);     // the photo look takes four a second
	if (!same && !npuBackedUp && (forFaces || photoTurn) && asked_ - answered < int(kSlots) - 2 * std::max(together, 1)) {
		pending_ = ++asked_;
		vistasAsked_ = picture_;
		const UINT k = UINT(asked_ % kSlots);
		Slot &slot = slots_[k];
		slot = {asked_, picture_, kStrengths[shared::loadAcquire(s.wanted)]};
		slot.live = turn >= 0;
		slot.sharp = slot.live && settings::sharpNow();
		if (slot.live) {
			Near &n = near_[turn];
			n.job = lastLookJob_ = asked_;
			slot.face = turn;
			if (n.close <= 0) slot.strength = 0;     // only sharpened
			shared::storeRelease(link.shared->model[k], int(n.close > 0));
			const float box[4] = {(n.x - n.side / 2) / size.w, (n.y - n.side / 2) / size.h, size.w / n.side, size.h / n.side}, height = n.side / kBoxSize;
			memcpy(slot.box, box, sizeof box);
			const float at[3] = {n.x * shrink, (n.y + kBoxUp * height) * shrink, height * shrink};
			for (int i = 0; i < 3; ++i) link.shared->at[k][i] = at[i];
			shared::storeRelease(link.shared->little[k], int(n.little));
			++sum_.looks;
			sum_.little += n.little;
		}
		shared::storeRelease(link.shared->sharpen[k], int(slot.sharp));
		shared::storeRelease(link.shared->look[k], int(slot.live));
		fresh = int(k);
	}

	bool any = false, shown = false, drawAny = false; // everywhere something is going on
	float region[4] = {1, 1, 0, 0};
	for (int k = 0; k < int(kSlots); ++k) {
		const Slot &slot = slots_[k];
		memcpy(c.boxes[k], slot.box, sizeof slot.box);
		if (!slot.live) continue;
		any = true;
		c.jobs[k] = UINT(slot.job);
		c.fresh[k] = k == fresh;
		c.ages[k] = UINT(picture_ - slot.picture);
		const float fade = near_[slot.face].fade;
		c.strengths[k] = fade * slot.strength;
		c.eyeStrengths[k] = settings::eyesNow() ? fade : 0;
		c.sharpStrengths[k] = slot.sharp ? near_[slot.face].fadeSharp : 0;
		c.whose[k] = UINT(slot.face);
		drawAny |= c.strengths[k] > 0 || c.eyeStrengths[k] > 0 || c.sharpStrengths[k] > 0;
		shown |= slot.answered && (fade > 0 || c.sharpStrengths[k] > 0);
		const float w = 1 / slot.box[2], h = 1 / slot.box[3];
		region[0] = std::min(region[0], slot.box[0] - w / 4);
		region[1] = std::min(region[1], slot.box[1] - h / 4);
		region[2] = std::max(region[2], slot.box[0] + w * 5 / 4);
		region[3] = std::max(region[3], slot.box[1] + h * 5 / 4);
	}
	for (float &r : region) r = std::clamp(r, 0.f, 1.f);
	c.part = half ? .5f : 1.f;
	c.placeSize[0] = kPlaceWidth;
	c.placeSize[1] = kPlaceHeight;
	c.findScale[0] = 1 / shrink / size.w;
	c.findScale[1] = 1 / shrink / size.h;
	memcpy(c.regionBefore, region_, sizeof region_);
	if (same && any) memcpy(region, region_, sizeof region);     // nothing is moved now, so it is still where it was
	if (any) memcpy(c.region, region, sizeof region);
	memcpy(region_, c.region, sizeof region_);
	memcpy(place, &c, sizeof c);

	const bool move = any && (!same || half);
	const bool photoLook = settings::vistasNow() && !same;
	if (any || fresh >= 0 || photoLook) {
		if (link.drawn) queue->Wait(link.drawn.Get(), link.drawnPicture);
		motions_[buffer] = link.motion;              // kept as long as the card may use it
		D3D12_SHADER_RESOURCE_VIEW_DESC none{DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
		none.Texture2D.MipLevels = 1;
		device_->CreateShaderResourceView(link.motion.Get(), link.motion ? nullptr : &none, cpu(kMotion + buffer));
	}
	now_ = {picture_, link.run, same, link.sameScene, link.motion != nullptr, pending_, gpu(kMotion + buffer)};
	if (any || fresh >= 0) {
		list->SetComputeRootSignature(signature_.Get());
		list->SetComputeRootConstantBufferView(1, nothing.constants);
		list->SetComputeRootDescriptorTable(2, source);
		list->SetComputeRootDescriptorTable(3, gpu(kMotion + buffer));
		list->SetComputeRootDescriptorTable(4, gpu(current_ ? kTable1 : kTable0));
		list->SetComputeRootDescriptorTable(5, gpu(kPlaces + 1 - current_));
		list->SetComputeRootDescriptorTable(6, gpu(kCrops));
		list->SetComputeRootUnorderedAccessView(7, inputs_->GetGPUVirtualAddress());
		list->SetComputeRootShaderResourceView(8, answers_->GetGPUVirtualAddress());
		list->SetComputeRootUnorderedAccessView(9, nothing.arrived);
		list->SetComputeRootShaderResourceView(10, sharpAnswers_->GetGPUVirtualAddress());
		const bool crop = fresh >= 0 && slots_[fresh].live;
		D3D12_RESOURCE_BARRIER batch[6]{};
		UINT bn = 0;
		const auto add = [&](Texture &t, bool write) {
			const auto state = write ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : kRead;
			if (t.state == state) return;
			batch[bn] = {};
			batch[bn++].Transition = {t.resource.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, t.state, state};
			t.state = state;
		};
		add(places_[current_], false);
		add(places_[1 - current_], true);
		add(crops_, true);
		add(looks_, true);
		add(sharps_, true);
		if (bn) list->ResourceBarrier(bn, batch);
		const auto run = [&](Step step, UINT slot, UINT across, UINT down) {
			list->SetPipelineState(steps_[step].Get());
			list->SetComputeRoot32BitConstant(0, slot, 0);
			list->Dispatch(across, down, 1);
		};
		if (move) {
			const UINT left = UINT(region[0] * kPlaceWidth), top = UINT(region[1] * kPlaceHeight);
			run(kMove, 0, (UINT(std::ceil(region[2] * kPlaceWidth)) - left + 7) / 8, (UINT(std::ceil(region[3] * kPlaceHeight)) - top + 7) / 8);
			if (!half) current_ = 1 - current_;      // half way is only for this once: the next picture goes on from the last
		}
		run(kArrive, 0, 1, 1);
		D3D12_RESOURCE_BARRIER b{D3D12_RESOURCE_BARRIER_TYPE_UAV};
		b.UAV.pResource = arrived_.Get();
		list->ResourceBarrier(1, &b);
		for (UINT k = 0; k < kSlots; ++k)
			if (mayCome & (1u << k)) run(kLook, k, shared::kFaceSize / 8, shared::kFaceSize / 8);
		for (UINT k = 0; k < kSlots; ++k)
			if ((mayCome & (1u << k)) && slots_[k].sharp) run(kSharpen, k, shared::kFaceSize / 4, shared::kFaceSize / 4);
		if (crop) run(kCrop, UINT(fresh), shared::kFaceSize / 32, shared::kFaceSize / 8);
		if (fresh >= 0) run(kFind, UINT(fresh), shared::kFindWidth / 32, shared::kFindHeight / 8);
		bn = 0;
		batch[bn] = {};
		batch[bn++].Transition = {arrived_.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead};
		add(places_[current_], false);
		add(places_[1 - current_], false);
		add(crops_, false);
		add(looks_, false);
		add(sharps_, false);
		list->ResourceBarrier(bn, batch);            // arrived_ forgets its state when the list is done, as all buffers do
	}
	else {
		D3D12_RESOURCE_BARRIER batch[4]{};
		UINT bn = 0;
		const auto add = [&](Texture &t) {
			if (t.state == kRead) return;
			batch[bn] = {};
			batch[bn++].Transition = {t.resource.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, t.state, kRead};
			t.state = kRead;
		};
		add(places_[current_]);
		add(crops_);
		add(looks_);
		add(sharps_);
		if (bn) list->ResourceBarrier(bn, batch);
	}
	++sum_.pictures;
	sum_.shown += shown;
	report(s);
	const bool inside = c.region[0] <= c.region[2] && c.region[1] <= c.region[3];
	return {gpu((half && move ? 1 - current_ : current_) ? kTable1 : kTable0), nothing.constants, nothing.arrived, drawAny && inside,
		{c.region[0], c.region[1], c.region[2], c.region[3]}};
}

void Faces::sent(ID3D12CommandQueue *queue)
{
	if (pending_ && fence_) queue->Signal(fence_.Get(), pending_);
	pending_ = 0;
}

void Faces::report(const shared::Faces &s)           // a line in the log every ten seconds
{
	const ULONGLONG now = GetTickCount64();
	if (now - reported_ < 10000 || !sum_.pictures) return;
	const UINT all = counts_[0], age = counts_[1], answers = all - sum_.answers;
	char little[48] = "";                             // high detail: how many of the looks were small faces, at 128
	if (s.wanted == shared::Faces::kClear && sum_.looks) sprintf_s(little, " | small faces at 128: %u %%", sum_.little * 100 / sum_.looks);
	if (answers) logLine("faces: in %d %% of %d pictures | a new look for %u %% of them, %.1f pictures late | NPU %.1f ms%s"
		" | %u of them made in between, half way (another picture than guessed %u times)", sum_.shown * 100 / sum_.pictures, sum_.pictures,
		answers * 100 / sum_.pictures, double(age - sum_.age) / answers, s.milliseconds, little, sum_.between, upscaler::otherThanGuessed.exchange(0));
	const ULONGLONG span = now - reported_;          // the first time: since the start, too long to tell
	reported_ = now;
	costs::facesNpu = answers && span < 60000 ? float(answers * s.milliseconds / span * 100) : 0.f;
	sum_ = {0, 0, all, age, 0, 0, 0};
}

Faces::Load Faces::load() const
{
	const auto fsr4 = upscaler::load();
	if (fsr4.late > .03f) return Load::tooHigh;
	const bool working = (settings::facesNow() || settings::eyesNow() || settings::sharpNow()) && note_ == Note::none;
	const float busy = working ? busy_ : fsr4.picture > 0 ? fsr4.npu / fsr4.picture : 0;
	if ((working && limited_) || busy > .85f) return Load::high;
	return busy < .5f ? Load::low : Load::ok;
}

int Faces::numbers(float *n) const
{
	const float all[] = {float(note_.load()), near_[0].fade, near_[0].x, near_[0].y, near_[0].side, float(near_[0].seen),
		float(counts_ ? counts_[0] : 0), float(counts_ ? counts_[2] : 0), float(counts_ ? counts_[1] : 0),
		near_[1].fade, near_[1].x, near_[1].y, near_[1].side};
	memcpy(n, all, sizeof all);
	return int(std::size(all));
}
