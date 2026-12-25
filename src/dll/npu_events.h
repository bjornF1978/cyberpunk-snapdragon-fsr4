// what Windows says of the NPU. When it crashes the driver writes "CDSP subsystem Crashed" in Windows' System log, but
// that log may reach only half an hour back. So we listen, and keep the line in our own log. No game needed: tests.
#pragma once
#include <windows.h>
#include <winevt.h>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#pragma comment(lib, "wevtapi.lib")

namespace npuEvents {

constexpr wchar_t kNpu[] = L"Qualcomm-Combined-Subsystem-Driver", kHardware[] = L"Microsoft-Windows-WHEA-Logger";
struct Event { int id = 0; SYSTEMTIME at{}; std::string text; };     // local time

inline std::wstring filter(const wchar_t *source,
	const wchar_t *more = L"") { return std::wstring(L"*[System[Provider[@Name='") + source + L"']" + more + L"]]"; }

inline Event read(EVT_HANDLE event)
{
	Event out;
	static const EVT_HANDLE parts = EvtCreateRenderContext(0, nullptr, EvtRenderContextSystem);
	std::vector<unsigned char> room(4096);
	DWORD used = 0, count = 0;
	std::wstring source;
	if (parts && EvtRender(parts, event, EvtRenderEventValues, DWORD(room.size()), room.data(), &used, &count) && count > EvtSystemTimeCreated) {
		const auto *v = reinterpret_cast<const EVT_VARIANT *>(room.data());
		if (v[EvtSystemProviderName].Type == EvtVarTypeString) source = v[EvtSystemProviderName].StringVal;
		if (v[EvtSystemEventID].Type == EvtVarTypeUInt16) out.id = v[EvtSystemEventID].UInt16Val;
		if (v[EvtSystemTimeCreated].Type == EvtVarTypeFileTime) {
			const FILETIME t{DWORD(v[EvtSystemTimeCreated].FileTimeVal), DWORD(v[EvtSystemTimeCreated].FileTimeVal >> 32)};
			SYSTEMTIME utc;
			if (FileTimeToSystemTime(&t, &utc)) SystemTimeToTzSpecificLocalTime(nullptr, &utc, &out.at);
		}
	}
	wchar_t text[400] = L"";
	if (const EVT_HANDLE maker = source.empty() ? nullptr : EvtOpenPublisherMetadata(nullptr, source.c_str(), nullptr, 0, 0)) {
		DWORD length = 0;
		if (!EvtFormatMessage(maker, event, 0, 0, nullptr, EvtFormatMessageEvent, 400, text, &length)) text[0] = 0;
		text[399] = 0;
		EvtClose(maker);
	}
	for (const wchar_t *c = text; *c && *c != L'\r' && *c != L'\n'; ++c) out.text += *c < 128 ? char(*c) : '?';
	return out;
}
inline bool isCrash(const Event &e) { return e.text.find("rash") != std::string::npos; }     // "CDSP subsystem Crashed. Restarting...!"

class Listener {
	std::mutex lock;
	std::vector<Event> waiting;
	EVT_HANDLE handle = nullptr;
	static DWORD WINAPI heard(EVT_SUBSCRIBE_NOTIFY_ACTION what, PVOID self, EVT_HANDLE event)
	{
		if (what != EvtSubscribeActionDeliver) return 0;
		Event e = read(event);
		auto &me = *static_cast<Listener *>(self);
		std::lock_guard hold(me.lock);
		if (me.waiting.size() < 50) me.waiting.push_back(std::move(e));
		return 0;
	}
public:
	bool start(const wchar_t *source = kNpu, bool alsoOld = false)
	{
		handle = EvtSubscribe(nullptr, nullptr, L"System", filter(source).c_str(), nullptr, this, &heard,
			alsoOld ? EvtSubscribeStartAtOldestRecord : EvtSubscribeToFutureEvents);
		return handle != nullptr;
	}
	std::vector<Event> take()
	{
		std::lock_guard hold(lock);
		return std::exchange(waiting, {});
	}
	void stop() { if (handle) EvtClose(std::exchange(handle, nullptr)); }
};

// how many hardware errors Windows has logged in the last so many seconds, at most `most`; -1 = no answer
inline int hardwareErrors(int seconds, int most = 5000)
{
	wchar_t when[96];
	swprintf_s(when, L" and TimeCreated[timediff(@SystemTime) <= %d]", seconds * 1000);
	const EVT_HANDLE found = EvtQuery(nullptr, L"System", filter(kHardware, when).c_str(), EvtQueryChannelPath | EvtQueryReverseDirection);
	if (!found) return -1;
	int n = 0;
	EVT_HANDLE some[64];
	for (DWORD got = 0; n < most && EvtNext(found, 64, some, 2000, 0, &got); n += int(got))
		for (DWORD i = 0; i < got; ++i) EvtClose(some[i]);
	EvtClose(found);
	return n;
}

}
