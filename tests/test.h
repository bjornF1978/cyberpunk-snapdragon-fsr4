// What the test programs share.
#pragma once
#include <windows.h>
#include <tlhelp32.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

inline int wrongs = 0;
inline void check(bool right, const char *format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	printf(right ? "ok     " : "WRONG  ");
	vprintf(format, arguments);
	printf("\n");
	fflush(stdout);
	va_end(arguments);
	wrongs += !right;
}
[[noreturn]] inline void finish()
{
	printf(wrongs ? "%d WRONG\n" : "all right\n", wrongs);
	fflush(stdout);
	ExitProcess(wrongs);
}
// Two programs that fight over the NPU and the graphics card can stop the game, so a test gives way to it.
inline void giveWayToTheGame()
{
	CloseHandle(CreateThread(nullptr, 0, [](void *) -> DWORD {
		for (;; Sleep(250)) {
			const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
			PROCESSENTRY32W e{sizeof e};
			for (BOOL more = Process32FirstW(all, &e); more; more = Process32NextW(all, &e))
				if (!_wcsicmp(e.szExeFile, L"Cyberpunk2077.exe")) {
					printf("stopped: the game has been started\n");
					fflush(stdout);
					TerminateProcess(GetCurrentProcess(), 101);
				}
			CloseHandle(all);
		}
	}, nullptr, 0, nullptr));
}
#define HR(call) do { const HRESULT result_ = (call); if (FAILED(result_)) { printf("WRONG  line %d: 0x%08lx from %s\n", __LINE__, result_, #call); fflush(stdout); ExitProcess(100); } } while (0)

// The mod reads its settings and the game's from this folder instead when the program is a test.
inline std::string testFolder()
{
	char folder[MAX_PATH];
	if (!GetEnvironmentVariableA("NPU_FSR4_TEST", folder, MAX_PATH)) { printf("start the tests with test.ps1\n"); ExitProcess(100); }
	return folder;
}
inline void writeFile(const std::string &name, const std::string &text)
{
	FILE *f = nullptr;
	if (fopen_s(&f, (testFolder() + "\\" + name).c_str(), "wb") || !f) return;
	fwrite(text.data(), 1, text.size(), f);
	fclose(f);
}
// test.ps1 -NoDelay: moved to now, as in the game. Without it each picture is judged as FSR 4 made it
inline bool noDelay() { return GetEnvironmentVariableA("NPU_FSR4_NO_DELAY", nullptr, 0) != 0; }
inline void writeSettings(int share, int sceneColour = 0)     // of the screen: 0 all of it, 1 three quarters, 2 two thirds, 3 a half
{
	writeFile("settings.ini", "[npu-fsr4]\r\ninternal_share=" + std::to_string(share) + "\r\nscene_colour=" + std::to_string(sceneColour) + "\r\npicture_delay=" + (noDelay() ? "0" : "1") + "\r\n");
	writeFile("UserSettings.json", "{ \"name\": \"WindowMode\", \"value\": \"BorderlessWindowed\" }, { \"name\": \"ResolutionScaling\", \"value\": \"XeSS\" }");
}

inline D3D12_RESOURCE_BARRIER transition(ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
	D3D12_RESOURCE_BARRIER b{};
	b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
	return b;
}
inline ComPtr<ID3D12Resource> makeBuffer(ID3D12Device *device, D3D12_HEAP_TYPE type, UINT64 bytes)
{
	const D3D12_HEAP_PROPERTIES heap{type};
	D3D12_RESOURCE_DESC d{};
	d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	d.Width = bytes;
	d.Height = d.DepthOrArraySize = d.MipLevels = 1;
	d.SampleDesc.Count = 1;
	d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> r;
	HR(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r)));
	return r;
}
inline ComPtr<ID3D12Resource> makeTexture(ID3D12Device *device, UINT w, UINT h, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
{
	const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
	D3D12_RESOURCE_DESC d{};
	d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	d.Width = w;
	d.Height = h;
	d.DepthOrArraySize = d.MipLevels = 1;
	d.Format = format;
	d.SampleDesc.Count = 1;
	d.Flags = flags;
	ComPtr<ID3D12Resource> r;
	HR(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r)));
	return r;
}
constexpr UINT rowBytes(UINT bytes) { return (bytes + 255) & ~255u; }
