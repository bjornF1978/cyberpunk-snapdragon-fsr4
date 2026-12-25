// The pictures in between. The game asks AMD's library for them through ffxDispatch: once a picture with its motion and depth
// ("prepare"), once with the finished picture, for the one between it and the one before. We answer in AMD's place and draw it
// ourselves (frames.hlsl). When and how the pictures are shown stays AMD's. Whatever we do not know goes on to AMD.
#include "mod.h"
#include "frames.h"
#include "final_scaler.h"
#include "upscaler.h"
#include <algorithm>
#include <mutex>
#include <vector>
#include "../../third_party/ffx/ffx_api.h"
#include "../../third_party/ffx/ffx_api_dx12.h"
#include "../../third_party/ffx/ffx_framegeneration.h"
#include "../../third_party/ffx/ffx_framegeneration_dx12.h"
#include <tlhelp32.h>
#include "frames_keep.h"                     // the shaders, made by build.ps1
#include "frames_find.h"
#include "frames_gather.h"
#include "frames_main.h"

namespace frames {

unsigned long long made = 0;
static PfnFfxDispatch amdsDispatch;
static PfnFfxConfigure amdsConfigure;
static std::mutex mutex;                     // for everything below; the pictures may be asked for on a thread of AMD's

static constexpr UINT kRing = 4, kTables = 32, kReads = 9, kWrites = 2, kSlots = kReads + kWrites, kStamps = 16;
static constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
struct Texture {
	ComPtr<ID3D12Resource> resource;
	D3D12_RESOURCE_STATES state = kWrite;
};
struct Constants { float size[2], drawn[2], motionScale[2]; UINT hasHudless, first; };
struct Kept { Texture moved, colour; UINT64 moment = ~0ull, shown = ~0ull; UINT width = 0, height = 0; };     // of the game's picture with that number
static Kept ring[kRing];
static Texture tiles, around;
static ComPtr<ID3D12Device> device;
static ComPtr<ID3D12RootSignature> signature;
static ComPtr<ID3D12PipelineState> steps[4];
static ComPtr<ID3D12DescriptorHeap> heap;
static ComPtr<ID3D12QueryHeap> queries;
static ComPtr<ID3D12Resource> stamps;
static const UINT64 *stamped;
static UINT increment, table;
static bool failed = false, amdBehind = false;
static FfxApiResource hudless{};
static struct { ComPtr<ID3D12Resource> resource; ULONGLONG at; } retired[64];
static UINT retiredNext = 0;
static struct { bool taken, ours; } stampUsed[kStamps];
static UINT stampNext = 0;
static double sum[2];
static UINT count[2];
static std::atomic<float> costs_[2]{};
static std::atomic<ULONGLONG> seen{0};
static ULONGLONG reported = 0, told = 0;

Cost cost() { return {costs_[0], costs_[1]}; }
bool running() { return GetTickCount64() - seen < 1000; }

static void why(const char *text)                            // why AMD's own is used although ours is chosen; not every picture
{
	const ULONGLONG now = GetTickCount64();
	if (told && now - told < 30000) return;
	told = now;
	logLine("pictures in between: AMD makes them, %s", text);
}

static void retire(ComPtr<ID3D12Resource> &r)                // the card may still be drawing with it
{
	if (!r) return;
	auto &place = retired[retiredNext++ % std::size(retired)];
	place.resource = std::move(r);
	place.at = GetTickCount64();
	for (auto &old : retired) if (old.resource && GetTickCount64() - old.at > 3000) old.resource = nullptr;
}

static bool make(Texture &t, UINT width, UINT height, DXGI_FORMAT format)
{
	if (t.resource) {
		const auto d = t.resource->GetDesc();
		if (d.Width == width && d.Height == height && d.Format == format) return true;
		retire(t.resource);
	}
	const D3D12_HEAP_PROPERTIES p{D3D12_HEAP_TYPE_DEFAULT};
	D3D12_RESOURCE_DESC d{};
	d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	d.Width = width;
	d.Height = height;
	d.DepthOrArraySize = d.MipLevels = 1;
	d.Format = format;
	d.SampleDesc.Count = 1;
	d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	t.state = kWrite;
	return SUCCEEDED(device->CreateCommittedResource(&p, D3D12_HEAP_FLAG_NONE, &d, t.state, nullptr, IID_PPV_ARGS(&t.resource)));
}

static bool start(ID3D12GraphicsCommandList *list)
{
	ComPtr<ID3D12Device> now;
	if (FAILED(list->GetDevice(IID_PPV_ARGS(&now)))) return false;
	if (now == device) return !failed;
	for (Kept &k : ring) k = {};
	tiles = around = {};
	device = now;
	failed = true;                                   // until everything has gone well
	const D3D12_DESCRIPTOR_RANGE ranges[] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kReads, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kWrites, 0, 0, kReads}};
	D3D12_ROOT_PARAMETER p[2]{};
	p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	p[0].Constants = {0, 0, sizeof(Constants) / 4};
	p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	p[1].DescriptorTable = {2, ranges};
	D3D12_STATIC_SAMPLER_DESC samplers[2]{};
	for (UINT i = 0; i < 2; ++i) {
		samplers[i].Filter = i ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
		samplers[i].AddressU = samplers[i].AddressV = samplers[i].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		samplers[i].MaxLOD = D3D12_FLOAT32_MAX;
		samplers[i].ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		samplers[i].ShaderRegister = i;
	}
	const D3D12_ROOT_SIGNATURE_DESC s{2, p, 2, samplers};
	auto serialize = reinterpret_cast<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(GetProcAddress(GetModuleHandleW(L"d3d12.dll"), "D3D12SerializeRootSignature"));
	ComPtr<ID3DBlob> blob;
	if (!serialize || FAILED(serialize(&s, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))) return false;
	if (FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(signature.ReleaseAndGetAddressOf())))) return false;
	const D3D12_SHADER_BYTECODE shaders[] = {{frames_keep, sizeof frames_keep}, {frames_find, sizeof frames_find}, {frames_gather,
		sizeof frames_gather}, {frames_main, sizeof frames_main}};
	for (int i = 0; i < 4; ++i) {
		const D3D12_COMPUTE_PIPELINE_STATE_DESC d{signature.Get(), shaders[i]};
		if (FAILED(device->CreateComputePipelineState(&d, IID_PPV_ARGS(steps[i].ReleaseAndGetAddressOf())))) return false;
	}
	const D3D12_DESCRIPTOR_HEAP_DESC h{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTables * kSlots, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
	if (FAILED(device->CreateDescriptorHeap(&h, IID_PPV_ARGS(heap.ReleaseAndGetAddressOf())))) return false;
	increment = device->GetDescriptorHandleIncrementSize(h.Type);
	const D3D12_QUERY_HEAP_DESC q{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kStamps};
	const D3D12_HEAP_PROPERTIES readback{D3D12_HEAP_TYPE_READBACK};
	D3D12_RESOURCE_DESC b{};
	b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	b.Width = 2 * kStamps * sizeof(UINT64);
	b.Height = b.DepthOrArraySize = b.MipLevels = 1;
	b.SampleDesc.Count = 1;
	b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	if (FAILED(device->CreateQueryHeap(&q, IID_PPV_ARGS(queries.ReleaseAndGetAddressOf())))) return false;
	if (FAILED(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
		IID_PPV_ARGS(stamps.ReleaseAndGetAddressOf())))) return false;
	void *memory = nullptr;
	if (FAILED(stamps->Map(0, nullptr, &memory))) return false;
	stamped = static_cast<const UINT64 *>(memory);
	for (auto &u : stampUsed) u = {};
	failed = false;
	return true;
}

// The card's time for each picture in between, whoever made it. A place is read when its turn comes again, 16 pictures later.
static void stamp(ID3D12GraphicsCommandList *list, bool begin, bool ours)
{
	const UINT at = stampNext % kStamps;
	if (begin) {
		if (stampUsed[at].taken && stamped[2 * at + 1] > stamped[2 * at]) {
			UINT64 perSecond = 0;
			if (scaler.queue) scaler.queue->GetTimestampFrequency(&perSecond);
			if (perSecond) {
				const int who = stampUsed[at].ours ? 0 : 1;
				sum[who] += double(stamped[2 * at + 1] - stamped[2 * at]) * 1000 / double(perSecond);
				++count[who];
			}
		}
		stampUsed[at] = {true, ours};
		list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * at);
		return;
	}
	list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * at + 1);
	list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * at, 2, stamps.Get(), 2 * at * sizeof(UINT64));
	++stampNext;
	const ULONGLONG now = GetTickCount64();
	for (int who = 0; who < 2; ++who) if (count[who]) costs_[who] = float(sum[who] / count[who]);
	if (now - reported < 10000 || !(count[0] + count[1])) return;
	reported = now;
	logLine("pictures in between: %u by us, %.2f ms each on the card | %u by AMD, %.2f ms", count[0], count[0] ? sum[0] / count[0] : 0.,
		count[1], count[1] ? sum[1] / count[1] : 0.);
	sum[0] = sum[1] = 0;
	count[0] = count[1] = 0;
}

static D3D12_RESOURCE_STATES stateOf(uint32_t s)
{
	D3D12_RESOURCE_STATES r = D3D12_RESOURCE_STATE_COMMON;
	if (s & FFX_API_RESOURCE_STATE_UNORDERED_ACCESS) return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	if (s & FFX_API_RESOURCE_STATE_COPY_DEST) return D3D12_RESOURCE_STATE_COPY_DEST;
	if (s & FFX_API_RESOURCE_STATE_RENDER_TARGET) return D3D12_RESOURCE_STATE_RENDER_TARGET;
	if (s & FFX_API_RESOURCE_STATE_COMPUTE_READ) r |= D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	if (s & FFX_API_RESOURCE_STATE_PIXEL_READ) r |= D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	if (s & FFX_API_RESOURCE_STATE_COPY_SRC) r |= D3D12_RESOURCE_STATE_COPY_SOURCE;
	return r;
}
class Borrowed {                                             // one of the game's or AMD's, put back in its state afterwards
public:
	Borrowed(ID3D12GraphicsCommandList *list, const FfxApiResource &r, D3D12_RESOURCE_STATES want) : list_(list),
		resource_(static_cast<ID3D12Resource *>(r.resource)), was_(stateOf(r.state)), want_(want)
	{
		if (resource_) move(was_, want_);
	}
	~Borrowed() { if (resource_) move(want_, was_); }
	Borrowed(const Borrowed &) = delete;
private:
	void move(D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
	{
		if (was_ == want_ || (want_ != kWrite && (was_ & want_) == want_)) return;     // it can be read as it is
		D3D12_RESOURCE_BARRIER b{};
		b.Transition = {resource_, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
		list_->ResourceBarrier(1, &b);
	}
	ID3D12GraphicsCommandList *list_;
	ID3D12Resource *resource_;
	D3D12_RESOURCE_STATES was_, want_;
};
static void change(ID3D12GraphicsCommandList *list, Texture &t, D3D12_RESOURCE_STATES to)
{
	if (t.state == to) return;
	D3D12_RESOURCE_BARRIER b{};
	b.Transition = {t.resource.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, t.state, to};
	list->ResourceBarrier(1, &b);
	t.state = to;
}

static DXGI_FORMAT viewed(DXGI_FORMAT f)                     // as numbers a shader reads and writes
{
	switch (f) {
	case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
	case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
	case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
	case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
	case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
	case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
	case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
	default: return f;
	}
}
static bool pictureFormat(DXGI_FORMAT f)
{
	f = viewed(f);
	return f == DXGI_FORMAT_R8G8B8A8_UNORM || f == DXGI_FORMAT_B8G8R8A8_UNORM || f == DXGI_FORMAT_R10G10B10A2_UNORM
		|| f == DXGI_FORMAT_R16G16B16A16_FLOAT || f == DXGI_FORMAT_R11G11B10_FLOAT;
}

static void step(ID3D12GraphicsCommandList *list, int which, const Constants &c, std::initializer_list<ID3D12Resource *> reads,
	std::initializer_list<ID3D12Resource *> writes, UINT across, UINT down)
{
	const UINT first = table++ % kTables * kSlots;
	auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
	cpu.ptr += SIZE_T(first) * increment;
	auto gpu = heap->GetGPUDescriptorHandleForHeapStart();
	gpu.ptr += UINT64(first) * increment;
	const auto one = [&](ID3D12Resource *r, bool write) {
		const DXGI_FORMAT f = r ? viewed(r->GetDesc().Format) : DXGI_FORMAT_R16G16B16A16_FLOAT;
		if (write) {
			D3D12_UNORDERED_ACCESS_VIEW_DESC v{f, D3D12_UAV_DIMENSION_TEXTURE2D};
			device->CreateUnorderedAccessView(r, nullptr, &v, cpu);
		}
		else {
			D3D12_SHADER_RESOURCE_VIEW_DESC v{f, D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
			v.Texture2D.MipLevels = 1;
			device->CreateShaderResourceView(r, &v, cpu);
		}
		cpu.ptr += increment;
	};
	for (UINT i = 0; i < kReads; ++i) one(i < reads.size() ? reads.begin()[i] : nullptr, false);
	for (UINT i = 0; i < kWrites; ++i) one(i < writes.size() ? writes.begin()[i] : nullptr, true);
	ID3D12DescriptorHeap *h = heap.Get();
	list->SetDescriptorHeaps(1, &h);
	list->SetComputeRootSignature(signature.Get());
	list->SetPipelineState(steps[which].Get());
	list->SetComputeRoot32BitConstants(0, sizeof c / 4, &c, 0);
	list->SetComputeRootDescriptorTable(1, gpu);
	list->Dispatch((across + 7) / 8, (down + 7) / 8, 1);
}

// Prepare: motion and depth of picture n. Both of AMD's ways to say it begin alike.
static bool prepare(ID3D12GraphicsCommandList *list, UINT64 n, UINT width, UINT height, float scaleX, float scaleY,
	const FfxApiResource &depth, const FfxApiResource &motion)
{
	auto *d = static_cast<ID3D12Resource *>(depth.resource), *m = static_cast<ID3D12Resource *>(motion.resource);
	if (!list || !d || !m || !width || !height || !start(list)) return false;
	const auto md = m->GetDesc(), dd = d->GetDesc();
	if (md.Width < width || md.Height < height || dd.Width < width || dd.Height < height || md.SampleDesc.Count > 1 || dd.SampleDesc.Count > 1) return false;
	Kept &k = ring[n % kRing];
	k.moment = ~0ull;
	if (!make(k.moved, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT)) return false;
	{
		const Borrowed a(list, motion, kRead), b(list, depth, kRead);
		change(list, k.moved, kWrite);
		Constants c{};
		c.motionScale[0] = scaleX / float(width);
		c.motionScale[1] = scaleY / float(height);
		step(list, 0, c, {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, m, d}, {k.moved.resource.Get()}, width, height);
		change(list, k.moved, kRead);
	}
	k.moment = n;
	k.width = width;
	k.height = height;
	return true;
}

static bool between(const ffxDispatchDescFrameGeneration &g)
{
	auto *list = static_cast<ID3D12GraphicsCommandList *>(g.commandList);
	auto *shown = static_cast<ID3D12Resource *>(g.presentColor.resource), *to = static_cast<ID3D12Resource *>(g.outputs[0].resource);
	if (g.numGeneratedFrames != 1 || !list || !shown || !to || !start(list)) return why("more than one at a time, or something is missing"), false;
	const auto s = shown->GetDesc(), o = to->GetDesc();
	const UINT width = UINT(s.Width), height = s.Height;
	if (o.Width != width || o.Height != height || !pictureFormat(s.Format) || !pictureFormat(o.Format)
		|| !(o.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) return why("the picture's kind is not known to us"), false;
	if (g.generationRect.left || g.generationRect.top || (g.generationRect.width && g.generationRect.width != int(width))
		|| (g.generationRect.height && g.generationRect.height != int(height)))
		return why("only a part of the screen is played on"), false;
	// one picture late without "No picture delay": what is shown now is the picture before, and so are its motion and depth
	const auto status = upscaler::status();
	const UINT64 late = status.running && status.fsr4 && !settings::noDelay ? 1 : 0, n = g.frameID;
	if (n < late + 1) return false;
	const Kept &m1 = ring[(n - late) % kRing], &m0 = ring[(n - late - 1) % kRing];
	if (ring[n % kRing].moment != n) return why("the motion of this picture has not come"), false;
	Kept &now = ring[n % kRing], &before = ring[(n - 1) % kRing];
	const UINT across = (now.width + 15) / 16, down = (now.height + 15) / 16;
	if (!make(now.colour, width, height, viewed(s.Format)) || !make(tiles, across, down, DXGI_FORMAT_R16G16B16A16_FLOAT) || !make(around,
		3 * across, 2 * down, DXGI_FORMAT_R16G16B16A16_FLOAT)) return why("no memory for it"), false;
	auto *withoutTexts = static_cast<ID3D12Resource *>(hudless.resource);
	if (withoutTexts) {
		const auto h = withoutTexts->GetDesc();
		if (h.Width != width || h.Height != height || !pictureFormat(h.Format) || withoutTexts == shown) withoutTexts = nullptr;
	}
	const auto fits = [&](const Kept &k, UINT64 moment) { return k.moment == moment && k.width == now.width && k.height == now.height; };
	bool first = g.reset || before.shown != n - 1 || !before.colour.resource || !fits(m1, n - late) || !fits(m0, n - late - 1);
	if (!first) {
		const auto b = before.colour.resource->GetDesc();
		first = b.Width != width || b.Height != height || b.Format != viewed(s.Format);
	}
	const Borrowed a(list, g.presentColor, kRead), b(list, g.outputs[0], kWrite), h(list, withoutTexts ? hudless : FfxApiResource{}, kRead);
	const Constants c{{float(width), float(height)}, {float(now.width), float(now.height)}, {}, withoutTexts != nullptr, first};
	if (!first) {
		change(list, tiles, kWrite);
		step(list, 1, c, {nullptr, nullptr, m1.moved.resource.Get()}, {tiles.resource.Get()}, across, down);
		change(list, tiles, kRead);
		change(list, around, kWrite);
		step(list, 2, c, {nullptr, nullptr, m1.moved.resource.Get(), nullptr, tiles.resource.Get()}, {around.resource.Get()}, across, down);
		change(list, before.colour, kRead);
	}
	change(list, tiles, kRead);
	change(list, around, kRead);
	change(list, now.colour, kWrite);
	step(list, 3, c, {shown, first ? nullptr : before.colour.resource.Get(), first ? nullptr : m1.moved.resource.Get(),
		first ? nullptr : m0.moved.resource.Get(), tiles.resource.Get(), withoutTexts, nullptr, nullptr, around.resource.Get()}, {to,
		now.colour.resource.Get()}, width, height);
	change(list, now.colour, kRead);
	now.shown = n;
	++made;
	return true;
}

static ffxReturnCode_t dispatch(ffxContext *context, const ffxDispatchDescHeader *desc)
{
	if (!desc) return amdsDispatch(context, desc);
	const bool ours = settings::ownFrames;
	if (desc->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE || desc->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2) {
		seen = GetTickCount64();
		if (ours) {
			std::lock_guard lock(mutex);
			bool done;
			if (desc->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE) {
				const auto &p = *reinterpret_cast<const ffxDispatchDescFrameGenerationPrepare *>(desc);
				done = prepare(static_cast<ID3D12GraphicsCommandList *>(p.commandList), p.frameID, p.renderSize.width, p.renderSize.height,
					p.motionVectorScale.x, p.motionVectorScale.y, p.depth, p.motionVectors);
			}
			else {
				const auto &p = *reinterpret_cast<const ffxDispatchDescFrameGenerationPrepareV2 *>(desc);
				done = prepare(static_cast<ID3D12GraphicsCommandList *>(p.commandList), p.frameID, p.renderSize.width, p.renderSize.height,
					p.motionVectorScale.x, p.motionVectorScale.y, p.depth, p.motionVectors);
			}
			if (!done) why("the motion and depth are of a kind not known to us");
			else {
				static bool once = false;
				if (!once) once = true, logLine("pictures in between: the first motion and depth from the game");
				return FFX_API_RETURN_OK;            // AMD's half of the work is not needed
			}
		}
	}
	else if (desc->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION) {
		seen = GetTickCount64();
		auto g = *reinterpret_cast<const ffxDispatchDescFrameGeneration *>(desc);
		auto *list = static_cast<ID3D12GraphicsCommandList *>(g.commandList);
		std::lock_guard lock(mutex);
		const bool timed = list && start(list);
		if (timed) stamp(list, true, ours);
		const bool done = ours && between(g);
		ffxReturnCode_t result = FFX_API_RETURN_OK;
		if (done) amdBehind = true;
		else {
			if (amdBehind) g.reset = true;           // AMD's own memory is of before we took over
			amdBehind = ours;
			if (timed) stampUsed[stampNext % kStamps].ours = false;
			result = amdsDispatch(context, &g.header);
		}
		if (timed) stamp(list, false, done);
		response::between(done, std::max(g.numGeneratedFrames, 1u));
		return result;
	}
	return amdsDispatch(context, desc);
}

static ffxReturnCode_t configure(ffxContext *context, const ffxConfigureDescHeader *desc)
{
	if (desc && desc->type == FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION) {
		const auto &c = *reinterpret_cast<const ffxConfigureDescFrameGeneration *>(desc);
		std::lock_guard lock(mutex);
		static int was = -1;
		const int is = (c.frameGenerationEnabled ? 1 : 0) | (c.HUDLessColor.resource ? 2 : 0) | (c.allowAsyncWorkloads ? 4 : 0);
		if (is != was) logLine("pictures in between: the game says %s%s%s", is & 1 ? "on" : "off",
			is & 2 ? ", with a picture without texts" : "", is & 4 ? ", beside its other work" : "");
		was = is;
		hudless = c.HUDLessColor;
	}
	return amdsConfigure(context, desc);
}

// AMD's threads. The one that follows the card never rests (a whole core), and two more wait for the right moment to show a
// picture by asking the clock over and over: together more than two cores, taken from the game. AMD's own setting lets them
// sleep until the card is done, the third can be made to rest, and Windows can keep them on the slow cores.
// AMD's other setting, to sleep also while waiting for the clock (allowHybridSpin), was tried and left out: the pictures came
// late and unevenly.
struct PacingTuning {                                        // FfxApiSwapchainFramePacingTuning (AMD's ffx_api_types.h, 1.1.4)
	float safetyMarginInMs = .1f, varianceFactor = .1f;       // AMD's defaults
	bool allowHybridSpin = false;                             // sleep, then ask the clock over and over only at the end
	uint32_t hybridSpinTime = 2;
	bool allowWaitForSingleObjectOnFence = false;             // sleep until the card is done
};
static PfnFfxCreateContext amdsCreate;
static PfnFfxDestroyContext amdsDestroy;
static std::mutex chainMutex;
static ffxContext chainContext = nullptr;                    // the one that shows the pictures

static void tune()                                           // with chainMutex held
{
	if (!chainContext || !amdsConfigure) return;
	PacingTuning t;
	t.allowWaitForSingleObjectOnFence = (settings::framesRest & 4) != 0;
	if (settings::framesRest >= 16) t.safetyMarginInMs = float(settings::framesRest / 16);      // the game's own picture so much earlier, see frames_rest
	ffxConfigureDescFrameGenerationSwapChainKeyValueDX12 k{};
	k.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_KEYVALUE_DX12;
	k.key = FFX_API_CONFIGURE_FG_SWAPCHAIN_KEY_FRAMEPACINGTUNING;
	k.ptr = &t;
	const auto result = amdsConfigure(&chainContext, &k.header);
	logLine("pictures in between: AMD's threads are to %s while they wait for the card, the game's own picture %d ms early: %s (%d)",
		settings::framesRest & 4 ? "sleep" : "stay awake", settings::framesRest / 16, result == FFX_API_RETURN_OK ? "done" : "refused", int(result));
}

// The third thread tells the game that there is room for one more picture, then waits for the next one shown. Cyberpunk never
// asks, so the count is soon full, the call fails at once, and AMD tries again without end: a whole core for nothing.
static decltype(&SignalObjectAndWait) signalAndWait;
static DWORD WINAPI restWhenFull(HANDLE tell, HANDLE wait, DWORD milliseconds, BOOL alertable)
{
	const DWORD result = signalAndWait(tell, wait, milliseconds, alertable);
	if (result == WAIT_FAILED && (settings::framesRest & 8)) {
		const DWORD error = GetLastError();
		Sleep(1);
		SetLastError(error);
	}
	return result;
}
static void restTheThird()
{
	static bool once = false;
	if (once) return;
	once = true;
	auto *base = reinterpret_cast<unsigned char *>(GetModuleHandleW(L"amd_fidelityfx_framegeneration_dx12.dll"));
	if (base) {
		const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<const IMAGE_DOS_HEADER *>(base)->e_lfanew);
		const auto &directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
		for (auto *d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + directory.VirtualAddress); directory.VirtualAddress && d->Name; ++d) {
			if (!d->OriginalFirstThunk) continue;
			const auto *names = reinterpret_cast<const IMAGE_THUNK_DATA64 *>(base + d->OriginalFirstThunk);
			auto *places = reinterpret_cast<void **>(base + d->FirstThunk);
			for (; names->u1.AddressOfData; ++names, ++places)
				if (!(names->u1.Ordinal & IMAGE_ORDINAL_FLAG64)
					&& !strcmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData)->Name, "SignalObjectAndWait")) {
					signalAndWait = reinterpret_cast<decltype(signalAndWait)>(*places);
					replacePointer(places, reinterpret_cast<void *>(&restWhenFull));
				}
		}
	}
	logLine("pictures in between: AMD's third thread %s", signalAndWait ? "rests when nobody listens to it" : "is not as we know it, and is left alone");
}

static ffxReturnCode_t create(ffxContext *context, ffxCreateContextDescHeader *desc, const ffxAllocationCallbacks *memory)
{
	const bool chain = desc && (desc->type == FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WRAP_DX12 ||
		desc->type == FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_NEW_DX12
			|| desc->type == FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12);
	const auto result = amdsCreate(context, desc, memory);
	if (result == FFX_API_RETURN_OK && context && chain) {
		std::lock_guard lock(chainMutex);
		chainContext = *context;
		restTheThird();
		if (settings::framesRest & ~11) tune();
	}
	return result;
}

static ffxReturnCode_t destroy(ffxContext *context, const ffxAllocationCallbacks *memory)
{
	{
		std::lock_guard lock(chainMutex);
		if (context && *context == chainContext) chainContext = nullptr;
	}
	return amdsDestroy(context, memory);
}

void rest(int how)                                           // the test's, see framesRest
{
	settings::framesRest = how;
	{
		std::lock_guard lock(chainMutex);
		tune();
	}
	moveThreads();
}

// Called every few seconds: the threads come and go with the game's swap chain.
void moveThreads()
{
	static std::mutex one;
	static std::vector<std::pair<DWORD, bool>> moved;         // thread, on the slow cores
	std::lock_guard lock(one);
	const bool slow = settings::framesRest & 2;
	if (!slow && moved.empty()) return;
	static const std::vector<ULONG> cores = shared::slowCores();
	if (cores.empty()) return;
	const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	if (list == INVALID_HANDLE_VALUE) return;
	std::vector<std::pair<DWORD, bool>> now;
	int changed = 0;
	THREADENTRY32 e{sizeof e};
	for (BOOL more = Thread32First(list, &e); more; more = Thread32Next(list, &e)) {
		if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
		const HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_SET_LIMITED_INFORMATION, FALSE, e.th32ThreadID);
		if (!thread) continue;
		PWSTR name = nullptr;
		if (SUCCEEDED(GetThreadDescription(thread, &name)) && name) {
			if (!wcsncmp(name, L"AMD FSR ", 8)) {
				const auto was = std::find_if(moved.begin(), moved.end(), [&](const auto &m) { return m.first == e.th32ThreadID; });
				bool is = was != moved.end() && was->second;
				if (is != slow && SetThreadSelectedCpuSets(thread, slow ? cores.data() : nullptr, slow ? ULONG(cores.size()) : 0)) is = slow, ++changed;
				now.push_back({e.th32ThreadID, is});
			}
			LocalFree(name);
		}
		CloseHandle(thread);
	}
	CloseHandle(list);
	moved = std::move(now);
	if (changed) logLine("pictures in between: %d of AMD's threads moved to %s", changed, slow ? "the slow cores" : "any core");
}

// The game is linked to AMD's library by name, so its table of outside functions has the places we want.
void hook(HMODULE game)
{
	auto *base = reinterpret_cast<unsigned char *>(game);
	const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<const IMAGE_DOS_HEADER *>(base)->e_lfanew);
	const auto &directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	if (!directory.VirtualAddress) return;
	for (auto *d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + directory.VirtualAddress); d->Name; ++d) {
		if (_stricmp(reinterpret_cast<const char *>(base + d->Name), "amd_fidelityfx_loader_dx12.dll") || !d->OriginalFirstThunk) continue;
		const auto *names = reinterpret_cast<const IMAGE_THUNK_DATA64 *>(base + d->OriginalFirstThunk);
		auto *places = reinterpret_cast<void **>(base + d->FirstThunk);
		for (; names->u1.AddressOfData; ++names, ++places) {
			if (names->u1.Ordinal & IMAGE_ORDINAL_FLAG64) continue;
			const char *name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData)->Name;
			if (!strcmp(name, "ffxDispatch")) amdsDispatch = reinterpret_cast<PfnFfxDispatch>(*places), replacePointer(places,
				reinterpret_cast<void *>(&dispatch));
			else if (!strcmp(name, "ffxConfigure")) amdsConfigure = reinterpret_cast<PfnFfxConfigure>(*places), replacePointer(places,
				reinterpret_cast<void *>(&configure));
			else if (!strcmp(name, "ffxCreateContext")) amdsCreate = reinterpret_cast<PfnFfxCreateContext>(*places), replacePointer(places,
				reinterpret_cast<void *>(&create));
			else if (!strcmp(name, "ffxDestroyContext")) amdsDestroy = reinterpret_cast<PfnFfxDestroyContext>(*places),
				replacePointer(places, reinterpret_cast<void *>(&destroy));
		}
	}
	logLine("pictures in between: %s", amdsDispatch
		&& amdsConfigure ? "ready to make them when the game's FSR frame generation is on" : "AMD's library is not where it was, so they stay AMD's");
}
}
