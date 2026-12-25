// Tests what we read of Windows' own log (npu_events.h). An NPU crash cannot be ordered, so: any real ones still in the log, and
// the listening itself with a source that writes often here (hardware errors). Run with: test.ps1 events
#include <utility>
#include "../src/dll/npu_events.h"
static int wrong = 0;
static void check(bool good, const char *what) { printf("%s: %s\n", good ? "ok" : "WRONG", what); wrong += !good; }
int main()
{
	using namespace npuEvents;
	Event e;
	e.text = "CDSP subsystem Crashed. Restarting...!";
	check(isCrash(e), "a crash is known by its text");
	e.text = "CDSP subsystem in Idle State!";
	check(!isCrash(e), "an NPU at rest is not a crash");
	Listener npu;
	check(npu.start(kNpu, true), "listens to the NPU's driver");
	Sleep(3000);
	int crashes = 0;
	for (const auto &x : npu.take()) {
		printf("   %02d:%02d:%02d.%03d  %d  %s\n", x.at.wHour, x.at.wMinute, x.at.wSecond, x.at.wMilliseconds, x.id, x.text.c_str());
		crashes += isCrash(x);
	}
	npu.stop();
	printf("   crashes still in Windows' log: %d\n", crashes);
	LARGE_INTEGER f, a, b;
	QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&a);
	const int errors = hardwareErrors(60);
	QueryPerformanceCounter(&b);
	printf("   hardware errors in the last minute: %d (asked in %.0f ms)\n", errors, 1000. * double(b.QuadPart - a.QuadPart) / double(f.QuadPart));
	check(errors >= 0, "Windows tells how many");
	Listener live;
	check(live.start(kHardware), "listens to new events");
	Sleep(20000);
	const auto got = live.take();
	live.stop();
	printf("   new ones in 20 s: %d%s%s\n", int(got.size()), got.empty() ? "" : ", the first: ", got.empty() ? "" : got[0].text.c_str());
	check(!got.empty() || errors == 0, "new events are heard");
	return wrong;
}
