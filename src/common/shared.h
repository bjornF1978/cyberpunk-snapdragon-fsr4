// What the game's side (libxess.dll, x64) and the NPU helper (npu_helper.exe, ARM64) share.
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <vector>

namespace shared {

// Explicit acquire/release helpers for cross-process shared memory (required on weakly-ordered ARM64 under /volatile:iso).
template <class T> inline T loadAcquire(const volatile T &v)
{
	const T value = v;
	std::atomic_thread_fence(std::memory_order_acquire);
	return value;
}
template <class T> inline void storeRelease(volatile T &v, T value)
{
	std::atomic_thread_fence(std::memory_order_release);
	v = value;
}

// the processor's slow cores, as Windows numbers its "CPU sets"; none when all cores are alike.
inline std::vector<ULONG> slowCores()
{
	ULONG bytes = 0;
	GetSystemCpuSetInformation(nullptr, 0, &bytes, GetCurrentProcess(), 0);
	std::vector<unsigned char> memory(bytes);
	if (!bytes || !GetSystemCpuSetInformation(reinterpret_cast<SYSTEM_CPU_SET_INFORMATION *>(memory.data()), bytes, &bytes, GetCurrentProcess(), 0)) return {};
	std::vector<ULONG> ids[2];                       // the slowest kind, and all others
	int slowest = 256;
	for (int pass = 0; pass < 2; ++pass)
		for (ULONG at = 0; at + sizeof(SYSTEM_CPU_SET_INFORMATION) <= bytes;) {
			const auto &set = *reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION *>(memory.data() + at);
			if (set.Size == 0) break;
			if (set.Type == CpuSetInformation) {
				const int kind = set.CpuSet.EfficiencyClass;
				if (pass == 0) slowest = kind < slowest ? kind : slowest;
				else ids[kind != slowest].push_back(set.CpuSet.Id);
			}
			at += set.Size;
		}
	return ids[1].empty() ? std::vector<ULONG>{} : ids[0];
}

// One block of memory that both the graphics card and the NPU use directly: the network's input, then its output.
constexpr size_t kTensorBytes = 1920 * 1080 * 16;    // for the biggest network, a finished picture of 3840x2160
constexpr size_t kOutputOffset = 32 << 20;
constexpr size_t kMemoryBytes = 64 << 20;
constexpr int kHistory = 16;

// Which network: AMD has one file for native to performance and one for ultra performance, each here in three sizes:
// 1080p, 2K (neither bit) and 4K. 4K is there to show that it works: it leaves no room on the NPU for the faces.
enum Network { kUltraPerformance = 1, k1080p = 2, k2160p = 4, kNetworks = 6 };

// Faces: the finished picture, made small, for the network that finds faces, and a square around the face for the one that
// gives it its look. Four jobs take turns with the places in a memory block of their own.
constexpr int kNearFaces = 3, kFaceSlots = 8, kFaceSize = 160, kFindWidth = 640, kFindHeight = 384;
constexpr size_t kFaceCropBytes = kFaceSize * kFaceSize * 3, kFindBytes = kFindWidth * kFindHeight * 3;     // red, green, blue; blue, green, red
constexpr size_t kFaceAnswerBytes = kFaceCropBytes * 2;                                                      // half floats, what to add
// an answer's last four bytes tell which job it is for, kEyesOffset where its eyes are
constexpr size_t kFaceInputStep = 896 << 10, kFindOffset = 128 << 10, kFaceAnswerStep = 256 << 10;
// five floats: both eyes in the small picture, how sure
constexpr size_t kEyesOffset = kFaceAnswerStep - 64;
constexpr size_t kFaceInputBytes = kFaceInputStep * kFaceSlots, kFaceAnswersOffset = 8 << 20, kFaceTrialOffset = 11 << 20;
// sharper faces: 2x2 new pixels for each of the square's, colour by colour, half floats (tools\make_sharp_model.py)
constexpr size_t kSharpBytes = kFaceSize * kFaceSize * 12 * 2, kSharpStep = 640 << 10, kSharpOffset = 12 << 20;
// in the answer, after the eyes: 1 if there is one
constexpr size_t kSharpMade = kEyesOffset + 20;
// the photo look: how it changes the colours in 160x96 parts of the small picture, half floats: first the slopes, then
// the rest (src\helper\vistas_look.h). The answers take turns, so the card never reads one that is being written.
constexpr int kVistasWidth = 160, kVistasHeight = 96, kVistasPlaces = 6;
constexpr size_t kVistasPart = kVistasWidth * kVistasHeight * 8, kVistasStep = 256 << 10, kVistasOffset = 18 << 20, kFaceMemoryBytes = 20 << 20;
static_assert(kSharpBytes <= kSharpStep && kSharpOffset + (kFaceSlots + 1) * kSharpStep <= kVistasOffset);
static_assert(2 * kVistasPart <= kVistasStep && kVistasOffset + kVistasPlaces * kVistasStep <= kFaceMemoryBytes);

struct Faces {
	enum State { kNotLoaded, kLoading, kReady, kNotPossible };
	enum Look { kOff, kClear, kClearSmall, kLooks };     // the network at 160 (full detail) and at 128 (half detail, faster); the settings file has these numbers
	volatile int wanted;                           // a Look
	volatile int eyes;                             // where the eyes are is wanted too, or only that
	volatile int sharp;                            // sharper faces are wanted too, or only that
	volatile int state;                            // of the network that is wanted
	volatile int sharpState;                       // and of the sharpening one
	volatile int look[kFaceSlots];                 // job n (at n % kFaceSlots) has a face to change, not only a picture to search
	volatile int sharpen[kFaceSlots];              // and it is to be sharpened
	volatile int model[kFaceSlots];                // and near enough for the look too: farther away it is only sharpened
	volatile float at[kFaceSlots][3];              // that face's middle and height in the small picture
	volatile int little[kFaceSlots];               // that face is small in the picture: the 128 network sees all there is of it
	volatile long long done[kFaceSlots];           // the job whose answer lies there
	volatile long long answered;                   // all jobs up to this one are done, or were skipped for a newer one
	volatile long long found;                      // the last job whose picture was searched, -1 while the next ones are written
	struct Found { volatile float x, y, height, score; } face[kNearFaces];     // the biggest; each keeps its place as long as it is seen; score 0 = none
	volatile float milliseconds;                   // the NPU's work on the last face
	volatile int vistas, vistasState;              // the photo look is wanted; its state
	volatile int findRows;                         // how many rows of the small picture are used, the rest is black
	volatile long long vistasMade;                 // answer n lies at n % kVistasPlaces; 0 = none yet
	volatile long long vistasFor[kVistasPlaces];   // the job whose picture each answer is for
	volatile float vistasMilliseconds;             // the NPU's and our work on the last one
	volatile double busy;                          // and on all of them together
};

struct Header {
	LUID graphicsCard;                             // the one the game uses
	volatile int ready;                            // the helper has loaded its first network
	volatile int wantedNetwork, loadedNetwork;     // no pictures are sent until they are the same
	volatile long long answerTime[kHistory];       // when the answer to picture i % kHistory was ready (QPC)
	volatile long long workTime[kHistory];         // how long the NPU worked on it
	volatile float cardTime;                       // milliseconds the graphics card needs for its part of FSR 4, 0 = not known
	Faces faces;
};

// The names carry the game's process id, so that two games can never mix. The fences are new for each helper (run).
struct Names {
	wchar_t memory[64], header[64], faces[64], gpuFence[64], npuFence[64], faceFence[64];
	Names(unsigned long gameId, unsigned long run)
	{
		swprintf_s(memory, L"Local\\npu_fsr4_%lu_memory", gameId);
		swprintf_s(header, L"Local\\npu_fsr4_%lu_header", gameId);
		swprintf_s(faces, L"Local\\npu_fsr4_%lu_faces", gameId);
		swprintf_s(gpuFence, L"Local\\npu_fsr4_%lu_gpu_%lu", gameId, run);
		swprintf_s(npuFence, L"Local\\npu_fsr4_%lu_npu_%lu", gameId, run);
		swprintf_s(faceFence, L"Local\\npu_fsr4_%lu_face_%lu", gameId, run);
	}
};

}
