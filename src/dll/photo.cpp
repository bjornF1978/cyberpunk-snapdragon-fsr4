// The photo key's file: the picture without our layers on the left and with them on the right, a label burned into each,
// saved as a PNG file in Pictures\npu-fsr4 (in the tests: beside their settings). While FSR 4 draws, the game's picture
// as FSR 4 got it comes first, each of its points enlarged to a block, so that what the game sent and what FSR 4
// made of it can be told apart. It is made on a thread of its own once the graphics card has copied the pictures, so the
// game does not wait for it.
#include "mod.h"
#include <objbase.h>
#include <shlobj.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
#include "../common/shared.h"
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "uuid.lib")

namespace photo {

static std::wstring folder(std::wstring *shown)
{
	wchar_t test[MAX_PATH];
	if (testMode() && GetEnvironmentVariableW(L"NPU_FSR4_TEST", test, MAX_PATH)) {
		*shown = std::wstring(test) + L"\\photos";
		return *shown;
	}
	PWSTR pictures = nullptr;
	std::wstring path;
	if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pictures))) path = std::wstring(pictures) + L"\\npu-fsr4";
	CoTaskMemFree(pictures);
	*shown = L"Pictures\\npu-fsr4";
	return path;
}

// The label in the top left corner of one half: the first line large in its colour (orange or blue: not everybody tells red
// from green), the others smaller in white, on a dark box.
static void label(HDC dc, int left, int height, const std::wstring &text, COLORREF colour)
{
	std::vector<std::wstring> lines;
	for (size_t start = 0;;) {
		const size_t end = text.find(L'\n', start);
		lines.push_back(text.substr(start, end - start));
		if (end == std::wstring::npos) break;
		start = end + 1;
	}
	const int big = std::max(20, height / 22), little = big * 2 / 3, border = big / 2;
	HFONT large = CreateFontW(-big, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
	HFONT normal = CreateFontW(-little, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
	int width = 0, total = 0;
	std::vector<SIZE> sizes;
	for (size_t i = 0; i < lines.size(); ++i) {
		SelectObject(dc, i ? normal : large);
		SIZE s{};
		GetTextExtentPoint32W(dc, lines[i].c_str(), int(lines[i].size()), &s);
		sizes.push_back(s);
		width = std::max(width, int(s.cx));
		total += s.cy;
	}
	const RECT box{left + border, border, left + 3 * border + width, 3 * border + total};
	HBRUSH brush = CreateSolidBrush(RGB(16, 18, 22));
	FillRect(dc, &box, brush);
	DeleteObject(brush);
	SetBkMode(dc, TRANSPARENT);
	int y = 2 * border;
	for (size_t i = 0; i < lines.size(); ++i) {
		SelectObject(dc, i ? normal : large);
		SetTextColor(dc, i ? RGB(240, 242, 245) : colour);
		TextOutW(dc, left + 2 * border, y, lines[i].c_str(), int(lines[i].size()));
		y += sizes[i].cy;
	}
	DeleteObject(large);
	DeleteObject(normal);
}

static bool writePng(const std::wstring &file, const void *pixels, UINT width, UINT height)
{
	ComPtr<IWICImagingFactory> factory;
	ComPtr<IWICStream> stream;
	ComPtr<IWICBitmapEncoder> encoder;
	ComPtr<IWICBitmapFrameEncode> frame;
	ComPtr<IWICBitmap> bitmap;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
		|| FAILED(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGR, width * 4, width * height * 4,
			static_cast<BYTE *>(const_cast<void *>(pixels)), &bitmap))
		|| FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE))
		|| FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))
		|| FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(width, height)))
		return false;
	WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
	return SUCCEEDED(frame->SetPixelFormat(&format)) && SUCCEEDED(frame->WriteSource(bitmap.Get(), nullptr)) && SUCCEEDED(frame->Commit())
		&& SUCCEEDED(encoder->Commit());
}

static bool reached(ID3D12Fence *fence, UINT64 signal)
{
	HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	if (event && fence->GetCompletedValue() < signal && SUCCEEDED(fence->SetEventOnCompletion(signal, event))) WaitForSingleObject(event, 5000);
	if (event) CloseHandle(event);
	return fence->GetCompletedValue() >= signal;
}

// The small floats of the game's pictures: 5 bits of exponent, as in a half, and the given bits of fraction.
static float smallFloat(UINT bits, int fraction)
{
	const UINT exponent = bits >> fraction & 31, part = bits & ((1u << fraction) - 1);
	if (exponent == 31) return part ? NAN : INFINITY;
	return std::ldexp(exponent ? 1 + float(part) / float(1u << fraction) : float(part) / float(1u << fraction), exponent ? int(exponent) - 15 : -14);
}

// The game's picture before FSR 4 as red, green and blue numbers, once the graphics card has copied it.
static bool decode(const Input &in, std::vector<float> &rgb)
{
	const UINT w = in.width, h = in.height;
	const int kind = in.format == DXGI_FORMAT_R11G11B10_FLOAT ? 1 : in.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 2 : in.format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 3 : 0;
	if (!kind || !w || !h || !reached(in.fence.Get(), in.signal)) return false;
	const D3D12_RANGE range{0, SIZE_T(in.pitch) * h};
	unsigned char *memory = nullptr;
	if (FAILED(in.pixels->Map(0, &range, reinterpret_cast<void **>(&memory)))) return false;
	rgb.assign(size_t(w) * h * 3, 0.f);
	const auto half = [](uint16_t u) { const float f = smallFloat(u & 0x7fff, 10); return u & 0x8000 ? -f : f; };
	for (UINT y = 0; y < h; ++y) {
		const unsigned char *row = memory + size_t(y) * in.pitch;
		for (UINT x = 0; x < w; ++x) {
			float *c = &rgb[(size_t(y) * w + x) * 3];
			if (kind == 1) {
				uint32_t u;
				memcpy(&u, row + x * 4, 4);
				c[0] = smallFloat(u & 0x7ff, 6), c[1] = smallFloat(u >> 11 & 0x7ff, 6), c[2] = smallFloat(u >> 22, 5);
			}
			else if (kind == 2) {
				uint16_t u[3];
				memcpy(u, row + x * 8, 6);
				for (int k = 0; k < 3; ++k) c[k] = half(u[k]);
			}
			else memcpy(c, row + x * 16, 12);
		}
	}
	const D3D12_RANGE nothing{0, 0};
	in.pixels->Unmap(0, &nothing);
	return true;
}

// It is light in numbers (no glow, tone or texts yet, those come after FSR 4), so a plain curve is put on it, with an
// exposure from its mean.
static float meanExposure(const std::vector<float> &rgb)
{
	double logs = 0;
	size_t counted = 0;
	for (size_t i = 0; i < rgb.size(); i += 3) {
		const float l = .2126f * rgb[i] + .7152f * rgb[i + 1] + .0722f * rgb[i + 2];
		if (std::isfinite(l) && l >= 0) logs += std::log(l + 1e-4), ++counted;
	}
	return counted ? float(.18 / std::exp(logs / double(counted))) : 1.f;
}

// As B, G, R bytes; points that are not numbers are blue.
static void toneMap(const std::vector<float> &rgb, float exposure, std::vector<uint32_t> &out)
{
	const auto shown = [&](float v) {
		v = std::max(v, 0.f) * exposure;
		v /= 1 + v;
		v = v <= .0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - .055f;
		return uint32_t(std::clamp(v, 0.f, 1.f) * 255 + .5f);
	};
	out.resize(rgb.size() / 3);
	for (size_t i = 0; i < out.size(); ++i) {
		const float *c = &rgb[i * 3];
		out[i] = std::isfinite(c[0]) && std::isfinite(c[1]) && std::isfinite(c[2]) ? shown(c[0]) << 16 | shown(c[1]) << 8 | shown(c[2]) : 0x0060ff;
	}
}

static bool readInput(const Input &in, std::vector<uint32_t> &out)
{
	std::vector<float> rgb;
	if (!decode(in, rgb)) return false;
	toneMap(rgb, meanExposure(rgb), out);
	return true;
}

static void make(Job &job)
{
	if (!reached(job.fence.Get(), job.signal)) return overlay::say(L"Photo: the graphics card did not finish it", 3000);
	std::vector<uint32_t> input;
	const bool hasInput = job.input.pixels && readInput(job.input, input);
	if (job.input.pixels && !hasInput) logLine("photo: the game's picture before FSR 4 could not be read (format %d, %ux%u)",
		int(job.input.format), job.input.width, job.input.height);

	// the parts into one picture that GDI can write on: B, G, R and a byte GDI may use
	const UINT w = job.width, h = job.height, parts = hasInput ? 3 : 2, all = parts * w, first = parts - 2;     // first: where the two always shown begin
	BITMAPINFO info{};
	info.bmiHeader = {sizeof info.bmiHeader, LONG(all), -LONG(h), 1, 32, BI_RGB};
	void *bits = nullptr;
	HDC dc = CreateCompatibleDC(nullptr);
	HBITMAP bitmap = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
	if (!bitmap) {
		if (dc) DeleteDC(dc);
		return overlay::say(L"Photo: no memory for it just now", 3000);
	}
	auto *out = static_cast<uint32_t *>(bits);
	ID3D12Resource *halves[2] = {job.without.Get(), job.with.Get()};
	bool read = true;
	for (UINT k = 0; k < 2 && read; ++k) {
		const D3D12_RANGE range{0, SIZE_T(job.pitch) * h};
		unsigned char *memory = nullptr;
		if (FAILED(halves[k]->Map(0, &range, reinterpret_cast<void **>(&memory)))) {
			read = false;
			break;
		}
		for (UINT y = 0; y < h; ++y) {
			const auto *row = reinterpret_cast<const uint32_t *>(memory + size_t(y) * job.pitch);
			uint32_t *to = out + size_t(y) * all + (first + k) * w;
			if (job.bgr) std::copy(row, row + w, to);
			else for (UINT x = 0; x < w; ++x) to[x] = (row[x] & 0xFF00) | (row[x] & 0xFF) << 16 | (row[x] >> 16 & 0xFF);
		}
		const D3D12_RANGE nothing{0, 0};
		halves[k]->Unmap(0, &nothing);
	}
	if (read && hasInput)                              // each point of the game's picture a block, the whole picture as large as the others
		for (UINT y = 0; y < h; ++y) {
			const uint32_t *row = input.data() + size_t(std::min(job.input.height - 1, y * job.input.height / h)) * job.input.width;
			uint32_t *to = out + size_t(y) * all;
			for (UINT x = 0; x < w; ++x) to[x] = row[std::min(job.input.width - 1, x * job.input.width / w)];
		}
	std::wstring shown;
	const std::wstring path = folder(&shown);
	SYSTEMTIME t;
	GetLocalTime(&t);
	wchar_t name[64];
	swprintf_s(name, L"npu-fsr4 %04d-%02d-%02d %02d.%02d.%02d.png", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
	bool saved = false;
	if (read && !path.empty()) {
		const HGDIOBJ before = SelectObject(dc, bitmap);
		if (hasInput) {
			wchar_t about[400];
			swprintf_s(about,
				L"BEFORE FSR 4\nThe game's picture as FSR 4 got it, %u x %u, each point a block\nA plain tone curve only: the game's glow, colours and texts come after FSR 4\n%ls",
				job.input.width, job.input.height,
					job.input.calm ? L"With Glint fix calm; points that are not numbers mended" : L"Points that are not numbers mended");
			label(dc, 0, int(h), about, RGB(240, 215, 90));
		}
		label(dc, int(first * w), int(h), job.withoutText, RGB(110, 175, 255));
		label(dc, int((first + 1) * w), int(h), job.withText, RGB(255, 170, 60));
		GdiFlush();
		SelectObject(dc, before);
		CreateDirectoryW(path.c_str(), nullptr);
		saved = writePng(path + L"\\" + name, bits, all, h);
	}
	DeleteObject(bitmap);
	DeleteDC(dc);
	if (saved) logLine("photo: %ls\\%ls", path.c_str(), name);
	overlay::say(saved ? L"Photo saved: " + shown + L"\\" + name : std::wstring(L"Photo: it could not be saved"), 4000);
}

// motion and depth beside the picture: width x height times three halves (motion x and y in points to where it was, depth)
static bool writeMoved(const std::wstring &path, const Input &in)
{
	const D3D12_RANGE range{0, SIZE_T(in.movedPitch) * in.height}, nothing{0, 0};
	unsigned char *memory = nullptr;
	if (FAILED(in.moved->Map(0, &range, reinterpret_cast<void **>(&memory)))) return false;
	std::vector<uint16_t> out(size_t(in.width) * in.height * 3);
	for (UINT y = 0; y < in.height; ++y)
		for (UINT x = 0; x < in.width; ++x) memcpy(&out[(size_t(y) * in.width + x) * 3], memory + size_t(y) * in.movedPitch + x * 8, 6);
	in.moved->Unmap(0, &nothing);
	FILE *file = nullptr;
	_wfopen_s(&file, path.c_str(), L"wb");
	if (!file) return false;
	const bool all = fwrite(out.data(), 2, out.size(), file) == out.size();
	return fclose(file) == 0 && all;
}

// The record key's folder: one PNG file for each picture, with the first one's exposure for all so that they can be compared,
// and film.txt with the lightest point of each.
static void makeFilm(Film &film)
{
	std::wstring shown;
	const std::wstring base = folder(&shown);
	SYSTEMTIME t;
	GetLocalTime(&t);
	wchar_t name[64];
	swprintf_s(name, L"npu-fsr4 film %04d-%02d-%02d %02d.%02d.%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
	const std::wstring path = base + L"\\" + name;
	if (base.empty() || (CreateDirectoryW(base.c_str(), nullptr), !CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS))
		return overlay::say(L"Record: the folder could not be made", 4000);
	FILE *notes = nullptr;
	_wfopen_s(&notes, (path + L"\\film.txt").c_str(), L"w");
	if (notes) fprintf(notes,
		"The game's picture before FSR 4, each one FSR 4 drew from (npu-fsr4 %s). Light: 1 is white with the first picture's exposure.\n", kVersion);
	float exposure = 0;
	int saved = 0;
	for (size_t i = 0; i < film.pictures.size(); ++i) {
		Input &in = film.pictures[i];
		std::vector<float> rgb;
		if (decode(in, rgb)) {
			if (!exposure) exposure = meanExposure(rgb);
			float most = 0;
			size_t at = 0, above = 0;
			for (size_t k = 0; k < rgb.size(); k += 3) {
				const float m = std::max({rgb[k], rgb[k + 1], rgb[k + 2]}) * exposure;
				if (!std::isfinite(m)) continue;
				if (m > most) most = m, at = k / 3;
				above += m > 1;
			}
			std::vector<uint32_t> out;
			toneMap(rgb, exposure, out);
			wchar_t file[96];
			swprintf_s(file, L"%04zu  %.3f s  picture %llu.png", i + 1, film.seconds[i], in.signal);
			saved += writePng(path + L"\\" + file, out.data(), in.width, in.height);
			swprintf_s(file, L"%04zu.motion", i + 1);
			const bool moved = in.moved && writeMoved(path + L"\\" + file, in);
			if (notes) fprintf(notes,
				"%4zu  %6.3f s  picture %llu  %ux%u%s  lightest %.1f at x %zu, y %zu  |  %zu points above 1  |  jitter %.4f %.4f%s\n",
				i + 1, film.seconds[i], in.signal,
				in.width, in.height, in.calm ? " calm" : "", most, at % in.width, at / in.width, above, in.jitter[0], in.jitter[1], moved ? "  motion" : "");
		}
		else if (notes) fprintf(notes, "%4zu  %6.3f s  picture %llu  could not be read\n", i + 1, film.seconds[i], in.signal);
		in = {};                                     // its memory back at once
	}
	if (notes) fclose(notes);
	logLine("record: %d of %zu pictures saved in %ls", saved, film.pictures.size(), path.c_str());
	overlay::say(L"Recorded " + std::to_wstring(saved) + L" pictures: " + shown + L"\\" + name, 5000);
}

// a film takes most of a core for half a minute after it is recorded, while the game is played: on a slow one, behind the game
static void stepAside()
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	if (!settings::slowCores) return;
	const std::vector<ULONG> slow = shared::slowCores();
	if (!slow.empty()) SetThreadSelectedCpuSets(GetCurrentThread(), slow.data(), ULONG(slow.size()));
}

void saveFilm(Film film)
{
	std::thread([film = std::move(film)]() mutable {
		stepAside();
		const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
		makeFilm(film);
		film = {};
		if (com) CoUninitialize();
	}).detach();
}

void save(Job job)
{
	std::thread([job = std::move(job)]() mutable {
		stepAside();
		const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
		make(job);
		job = {};                                    // the card's things go before COM does
		if (com) CoUninitialize();
	}).detach();
}

}
