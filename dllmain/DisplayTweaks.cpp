#include <algorithm>
#include <iostream>
#include <vector>
#include <cmath>
#include <mutex>
#include "dllmain.h"
#include "ConsoleWnd.h"
#include "Game.h"
#include "Settings.h"
#include <timeapi.h>
#include <tlhelp32.h>

uintptr_t ptrGXCopyTex;
uintptr_t ptrAfterItemExamineHook;
uintptr_t ptrFilter03;
uintptr_t ptrAfterEsp04TransHook;

uintptr_t* ptrNonBlurryVertex;
uintptr_t* ptrBlurryVertex;

uint32_t* ptrLaserR;
uint32_t* ptrLaserG;
uint32_t* ptrLaserB;
uint32_t* ptrLaserA;

const uint8_t rgbcycle[360] = {
  0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 15, 17, 18, 20, 22, 24, 26, 28, 30, 32, 35, 37, 39,
 42, 44, 47, 49, 52, 55, 58, 60, 63, 66, 69, 72, 75, 78, 81, 85, 88, 91, 94, 97, 101, 104, 107, 111, 114, 117, 121, 124, 127, 131, 134, 137,
141, 144, 147, 150, 154, 157, 160, 163, 167, 170, 173, 176, 179, 182, 185, 188, 191, 194, 197, 200, 202, 205, 208, 210, 213, 215, 217, 220, 222, 224, 226, 229,
231, 232, 234, 236, 238, 239, 241, 242, 244, 245, 246, 248, 249, 250, 251, 251, 252, 253, 253, 254, 254, 255, 255, 255, 255, 255, 255, 255, 254, 254, 253, 253,
252, 251, 251, 250, 249, 248, 246, 245, 244, 242, 241, 239, 238, 236, 234, 232, 231, 229, 226, 224, 222, 220, 217, 215, 213, 210, 208, 205, 202, 200, 197, 194,
191, 188, 185, 182, 179, 176, 173, 170, 167, 163, 160, 157, 154, 150, 147, 144, 141, 137, 134, 131, 127, 124, 121, 117, 114, 111, 107, 104, 101, 97, 94, 91,
 88, 85, 81, 78, 75, 72, 69, 66, 63, 60, 58, 55, 52, 49, 47, 44, 42, 39, 37, 35, 32, 30, 28, 26, 24, 22, 20, 18, 17, 15, 13, 12,
 11, 9, 8, 7, 6, 5, 4, 3, 2, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

void __declspec(naked) ItemExamineHook()
{
	if (!re4t::cfg->bRestorePickupTransparency)
		_asm
		{
			call ptrGXCopyTex
			jmp ptrAfterItemExamineHook
		}
	else
		_asm {jmp ptrAfterItemExamineHook}
}

void __declspec(naked) Esp04TransHook()
{
	if (!re4t::cfg->bDisableFilmGrain)
		_asm
		{
			push ebp
			mov  ebp, esp
			sub  esp, 0x68
			jmp ptrAfterEsp04TransHook
		}
	else
		_asm {ret}
}

double FramelimiterFrequency = 0;
double FramelimiterPrevTicks = 0;
// Binocular zoom speed.
// The binoculars keep a zoom progress value (0..1, in the camera controller at +0x5B4) and the field of view is
// 45 - 42 * progress. Each tick the progress grows by a step that ramps up over ~10 ticks and then holds (0.063 at full
// stick), and none of that is scaled for the frame rate, so at 60 FPS the zoom ran twice as fast as at 30 FPS and at 120 FPS
// four times as fast. After each tick we rescale that tick's change by the frame time, and resample the ramp by real time,
// so a zoom looks and feels the same as it does at 30 FPS.
static void BinocularZoomFix()
{
	if (!CamCtrl || !re4t::cfg->bFixBinocularZoomSpeed)
		return;

	const float dt = GlobalPtr()->deltaTime_70;
	static float prevT = -1.0f;
	static int sign = 0;
	static std::vector<float> ramp; // per-tick steps the game took since the stick was pushed, i.e. the 30 FPS ramp

	float* pT = (float*)((uint8_t*)CamCtrl + 0x5B4);
	const float t = *pT;
	const float fovy = CamCtrl->Camera_60.CamPoint_A4.Fovy_1C;

	// Only while the binoculars are driving the camera
	const bool zoomActive = t >= 0.0f && t <= 1.0f && std::fabs(fovy - (45.0f - 42.0f * t)) < 0.05f;
	if (!zoomActive || dt >= 0.999f || prevT < 0.0f)
	{
		prevT = zoomActive ? t : -1.0f;
		ramp.clear();
		sign = 0;
		return;
	}

	const float delta = t - prevT;
	if (delta == 0.0f)
	{
		ramp.clear(); // stick released
		sign = 0;
		return;
	}
	if (std::fabs(delta) > 0.2f)
	{
		prevT = t; // a jump (e.g. the binoculars were just raised), not a stick zoom
		ramp.clear();
		sign = 0;
		return;
	}

	const int s = delta > 0.0f ? 1 : -1;
	if (s != sign)
	{
		ramp.clear();
		sign = s;
	}
	ramp.push_back(std::fabs(delta));

	// The tick index as it would be at 30 FPS, and the step the game took there
	const size_t k = ramp.size() - 1;
	const float idx = float(k) * dt;
	const size_t i0 = (size_t)idx;
	const size_t i1 = (i0 + 1 < k) ? i0 + 1 : k;
	const float frac = idx - float(i0);
	const float step = ramp[i0] * (1.0f - frac) + ramp[i1] * frac;

	float newT = prevT + float(s) * step * dt;
	newT = newT < 0.0f ? 0.0f : (newT > 1.0f ? 1.0f : newT);
	*pT = newT;
	prevT = newT;
}

// Binocular aiming speed.
// While the binoculars are up, the camera class at CamCtrl + 0x490 turns the view by a per-tick step computed from the
// stick (code around 0x598C00). The step is added to the aim angles (+0x100 vertical, +0x104 horizontal) and also turns the
// camera direction, and none of it is scaled for the frame rate, so at 60/120 FPS panning was 2x/4x as fast and the view
// could leave the angle limits. We scale the step by the frame time right where it is added to the angle, before it is
// clamped to the limits and before it rotates the camera direction.
static bool BinocularAimActive()
{
	if (!CamCtrl || !re4t::cfg->bFixBinocularZoomSpeed || GlobalPtr()->deltaTime_70 >= 0.999f)
		return false;

	const float t = *(float*)((uint8_t*)CamCtrl + 0x5B4);
	const float fovy = CamCtrl->Camera_60.CamPoint_A4.Fovy_1C;
	return t >= 0.0f && t <= 1.0f && std::fabs(fovy - (45.0f - 42.0f * t)) < 0.05f;
}

static void BinocularAimSpeedFix()
{
	struct HorizontalStep
	{
		void operator()(injector::reg_pack& regs)
		{
			float* step = (float*)(regs.ebp - 0x14);
			if (BinocularAimActive())
				*step *= GlobalPtr()->deltaTime_70;
			float sum = *step + *(float*)(regs.esi + 0x104);
			_asm {fld sum}
		}
	};

	struct VerticalStep
	{
		void operator()(injector::reg_pack& regs)
		{
			float* step = (float*)(regs.ebp - 0x14);
			if (BinocularAimActive())
				*step *= GlobalPtr()->deltaTime_70;
			float sum = *(float*)(regs.esi + 0x100) + *step;
			_asm {fld sum}
		}
	};

	// flds -0x14(%ebp); fadds 0x104(%esi); flds 0x110(%esi) ... (two input paths use this)
	auto pattern = hook::pattern("D9 45 EC D8 86 04 01 00 00 D9 86 10 01 00 00 D8 D9");
	if (pattern.size() == 2)
	{
		injector::MakeInline<HorizontalStep>(pattern.get(0).get<uint8_t>(0), pattern.get(0).get<uint8_t>(9));
		injector::MakeInline<HorizontalStep>(pattern.get(1).get<uint8_t>(0), pattern.get(1).get<uint8_t>(9));
	}
	else
		spd::log()->info("{} -> horizontal step pattern not found ({} matches)", __FUNCTION__, pattern.size());

	// flds 0x100(%esi); fadds -0x14(%ebp); flds 0x10c(%esi) ...
	pattern = hook::pattern("D9 86 00 01 00 00 D8 45 EC D9 86 0C 01 00 00 D8 D9");
	if (pattern.size() == 1)
		injector::MakeInline<VerticalStep>(pattern.get(0).get<uint8_t>(0), pattern.get(0).get<uint8_t>(9));
	else
		spd::log()->info("{} -> vertical step pattern not found ({} matches)", __FUNCTION__, pattern.size());

	spd::log()->info("{} -> binocular aim speed fix applied", __FUNCTION__);
}

// Debug: find the code that raises the animation event flag (the player's Motion_1D8.Seq_old_B0, which the footstep and
// other event code reads and clears) by write-protecting the memory page it sits on and catching the faults.
static uint8_t* s_evPage = nullptr;
static volatile uint32_t* s_evTarget = nullptr;
static bool s_evStepping = false;
static uint32_t s_evPendingEip = 0, s_evPendingOld = 0;
static char s_evPendingCallers[200] = "";
static int s_evLogged = 0;

static LONG CALLBACK EventWatch_Handler(EXCEPTION_POINTERS* ep)
{
	const DWORD code = ep->ExceptionRecord->ExceptionCode;

	if (code == EXCEPTION_ACCESS_VIOLATION && s_evPage && ep->ExceptionRecord->NumberParameters >= 2 && ep->ExceptionRecord->ExceptionInformation[0] == 1)
	{
		const uintptr_t addr = ep->ExceptionRecord->ExceptionInformation[1];
		if (addr >= (uintptr_t)s_evPage && addr < (uintptr_t)s_evPage + 0x1000)
		{
			s_evPendingEip = 0;
			if (addr >= (uintptr_t)s_evTarget && addr < (uintptr_t)s_evTarget + 4)
			{
				s_evPendingEip = ep->ContextRecord->Eip;
				s_evPendingOld = *s_evTarget;

				s_evPendingCallers[0] = 0;
				const uint32_t* stack = (const uint32_t*)ep->ContextRecord->Esp;
				const uint32_t* stackTop = (const uint32_t*)((NT_TIB*)NtCurrentTeb())->StackBase;
				int found = 0;
				for (int i = 0; i < 200 && found < 6 && (stack + i) < stackTop; i++)
				{
					uint32_t v = stack[i];
					if (v < 0x401000 || v > 0xB00000)
						continue;
					const uint8_t* p = (const uint8_t*)v;
					if (p[-5] == 0xE8 || p[-6] == 0xFF || p[-2] == 0xFF)
					{
						char tmp[16];
						sprintf_s(tmp, "%x ", v);
						strcat_s(s_evPendingCallers, tmp);
						found++;
					}
				}
			}

			DWORD old;
			VirtualProtect(s_evPage, 0x1000, PAGE_READWRITE, &old);
			ep->ContextRecord->EFlags |= 0x100; // trap flag: stop after this one instruction to protect the page again
			s_evStepping = true;
			return EXCEPTION_CONTINUE_EXECUTION;
		}
	}

	if (code == EXCEPTION_SINGLE_STEP && s_evStepping)
	{
		s_evStepping = false;
		ep->ContextRecord->EFlags &= ~0x100;

		if (s_evPendingEip && s_evLogged < 1500)
		{
			const uint32_t now = *s_evTarget;
			spd::log()->info("[EventWatch] frame {} fps {} | writer eip {:x} | flag {:#010x} -> {:#010x} | via {}",
				GlobalPtr()->frameCounter_530C, GetGameVariableFrameRate(), s_evPendingEip, s_evPendingOld, now, s_evPendingCallers);
			s_evLogged++;
		}
		s_evPendingEip = 0;

		DWORD old;
		if (s_evPage)
			VirtualProtect(s_evPage, 0x1000, PAGE_READONLY, &old);
		return EXCEPTION_CONTINUE_EXECUTION;
	}

	return EXCEPTION_CONTINUE_SEARCH;
}

static void EventWatch_Update()
{
	static bool handlerAdded = false;
	// Watch the binocular aim angle (CamCtrl + 0x494) while the binoculars are up
	volatile uint32_t* target = nullptr;
	if (CamCtrl)
	{
		const float zt = *(float*)((uint8_t*)CamCtrl + 0x5B4);
		const float zf = CamCtrl->Camera_60.CamPoint_A4.Fovy_1C;
		if (zt >= 0.0f && zt <= 1.0f && std::fabs(zf - (45.0f - 42.0f * zt)) < 0.05f)
			target = (volatile uint32_t*)((uint8_t*)CamCtrl + 0x594);
	}
	if (target == s_evTarget)
		return;

	DWORD old;
	if (s_evPage)
		VirtualProtect(s_evPage, 0x1000, PAGE_READWRITE, &old);
	s_evPage = nullptr;
	s_evTarget = target;
	if (!target)
		return;

	if (!handlerAdded)
	{
		AddVectoredExceptionHandler(1, EventWatch_Handler);
		handlerAdded = true;
	}

	s_evPage = (uint8_t*)((uintptr_t)target & ~(uintptr_t)0xFFF);
	if (VirtualProtect(s_evPage, 0x1000, PAGE_READONLY, &old))
		spd::log()->info("{} -> watching writes to {:p} (page {:p})", __FUNCTION__, (void*)target, (void*)s_evPage);
	else
	{
		spd::log()->info("{} -> VirtualProtect failed ({})", __FUNCTION__, GetLastError());
		s_evPage = nullptr;
	}
}

// Debug (VerboseLog): watchdog for soft locks. If the frame limiter is not reached for a few seconds, logs where the main
// thread is (registers and code addresses found on its stack), once a second while it stays stuck.
static volatile LONG s_wdTicks = 0;
static HANDLE s_wdMainThread = nullptr;

static DWORD WINAPI Watchdog_Thread(LPVOID)
{
	// Samples where the main thread is. Automatically when the frame limiter has not been reached for 3 seconds
	// (a hang), or on demand with the End key (a soft lock where frames still run): 60 samples over ~1.5 seconds.
	LONG last = s_wdTicks;
	int still = 0, bursts = 0;
	bool endWasDown = false;
	for (;;)
	{
		Sleep(100);
		const bool endDown = (GetAsyncKeyState(VK_END) & 0x8000) != 0;
		bool burst = endDown && !endWasDown;
		endWasDown = endDown;

		static int counter = 0;
		if (++counter >= 10)
		{
			counter = 0;
			const LONG now = s_wdTicks;
			if (now != last) { last = now; still = 0; }
			else if (++still >= 3 && still % 3 == 0)
				burst = true;
		}
		if (!burst || bursts >= 30 || !s_wdMainThread)
			continue;
		bursts++;

		struct Sample { uint32_t eip; int n; std::string via; };
		std::vector<Sample> samples;
		for (int i = 0; i < 60; i++)
		{
			if (SuspendThread(s_wdMainThread) != (DWORD)-1)
			{
				CONTEXT ctx = {};
				ctx.ContextFlags = CONTEXT_FULL;
				if (GetThreadContext(s_wdMainThread, &ctx))
				{
					std::string callers;
					const uint32_t* stack = (const uint32_t*)ctx.Esp;
					int found = 0;
					for (int j = 0; j < 400 && found < 8; j++)
					{
						uint32_t v = 0;
						if (!ReadProcessMemory(GetCurrentProcess(), stack + j, &v, 4, nullptr))
							break;
						if (v < 0x401000 || v > 0xB00000)
							continue;
						uint8_t b[6] = {};
						if (!ReadProcessMemory(GetCurrentProcess(), (void*)(uintptr_t)(v - 6), b, 6, nullptr))
							continue;
						if (b[1] == 0xE8 || b[0] == 0xFF || b[4] == 0xFF)
						{
							callers += fmt::format("{:x} ", v);
							found++;
						}
					}
					bool seen = false;
					for (auto& sm : samples)
						if (sm.eip == ctx.Eip && sm.via == callers) { sm.n++; seen = true; break; }
					if (!seen)
						samples.push_back({ ctx.Eip, 1, callers });
				}
				ResumeThread(s_wdMainThread);
			}
			Sleep(25);
		}
		// All other threads of the process: a few rounds of samples each, one line per thread
		{
			struct TSample { DWORD tid; std::vector<uint32_t> eips; std::string via; };
			std::vector<TSample> threads;
			HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
			if (snap != INVALID_HANDLE_VALUE)
			{
				THREADENTRY32 te = { sizeof(te) };
				const DWORD myPid = GetCurrentProcessId(), myTid = GetCurrentThreadId(), mainTid = GetThreadId(s_wdMainThread);
				for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
					if (te.th32OwnerProcessID == myPid && te.th32ThreadID != myTid)
						threads.push_back({ te.th32ThreadID, {}, "" });
				CloseHandle(snap);
				for (auto& t : threads)
				{
					HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, t.tid);
					if (!h)
						continue;
					for (int r = 0; r < 6; r++)
					{
						if (SuspendThread(h) != (DWORD)-1)
						{
							CONTEXT ctx = {};
							ctx.ContextFlags = CONTEXT_FULL;
							if (GetThreadContext(h, &ctx))
							{
								t.eips.push_back(ctx.Eip);
								if (t.via.empty())
								{
									const uint32_t* stack = (const uint32_t*)ctx.Esp;
									int found = 0;
									for (int j = 0; j < 300 && found < 6; j++)
									{
										uint32_t v = 0;
										if (!ReadProcessMemory(GetCurrentProcess(), stack + j, &v, 4, nullptr))
											break;
										if (v < 0x401000 || v > 0xB00000)
											continue;
										uint8_t b[6] = {};
										if (ReadProcessMemory(GetCurrentProcess(), (void*)(uintptr_t)(v - 6), b, 6, nullptr) && (b[1] == 0xE8 || b[0] == 0xFF || b[4] == 0xFF))
										{
											t.via += fmt::format("{:x} ", v);
											found++;
										}
									}
								}
							}
							ResumeThread(h);
						}
						Sleep(8);
					}
					CloseHandle(h);
				}
				for (auto& t : threads)
				{
					if (t.eips.empty())
						continue;
					std::string e;
					for (auto v : t.eips)
						e += fmt::format("{:x} ", v);
					spd::log()->info("[Watchdog]   thread {}{} | eips {}| via {}", t.tid, t.tid == mainTid ? " (main)" : "", e, t.via);
				}
			}
		}

		std::sort(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) { return a.n > b.n; });
		spd::log()->info("[Watchdog] burst {} | frame {} fps {} | {} distinct positions", bursts, GlobalPtr() ? (int)GlobalPtr()->frameCounter_530C : -1, GetGameVariableFrameRate(), samples.size());
		for (size_t i = 0; i < samples.size() && i < 12; i++)
			spd::log()->info("[Watchdog]   {:2} x eip {:x} | via {}", samples[i].n, samples[i].eip, samples[i].via);
	}
	return 0;
}

void Framelimiter_Hook(uint8_t isAliveEvt_result)
{
	if (re4t::cfg->bVerboseLog)
	{
		static bool wdStarted = false;
		if (!wdStarted)
		{
			wdStarted = true;
			DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_wdMainThread, 0, FALSE, DUPLICATE_SAME_ACCESS);
			CreateThread(nullptr, 0, Watchdog_Thread, nullptr, 0, nullptr);
		}
		InterlockedIncrement(&s_wdTicks);
	}

	// Change thread to core 0 before running QueryPerformance* funcs, game does this, so guess we should too
	HANDLE curThread = GetCurrentThread();
	DWORD_PTR prevAffinityMask = SetThreadAffinityMask(curThread, 0);

	static bool framelimiterInited = false;
	if (!framelimiterInited)
	{
		LARGE_INTEGER result;
		QueryPerformanceFrequency(&result);
		FramelimiterFrequency = (double)result.QuadPart / 1000.0;

		QueryPerformanceCounter(&result);
		FramelimiterPrevTicks = (double)result.QuadPart / FramelimiterFrequency;

		typedef MMRESULT(__stdcall* timeBeginPeriod_Fn) (UINT Period);
		timeBeginPeriod_Fn timeBeginPeriod_actual = (timeBeginPeriod_Fn)GetProcAddress(LoadLibraryA("winmm.dll"), "timeBeginPeriod");
		timeBeginPeriod_actual(1);

		framelimiterInited = true;
	}

	void ApplyPendingFrameRateOverride(); // Game.cpp
	ApplyPendingFrameRateOverride();

	int gameFramerate = GetGameVariableFrameRate();

	// 120FPS runs on a fixed timestep like 30/60, so the IsAliveEvt special-casing below must not apply to it
	const bool bFixedStepFramerate = gameFramerate >= 120;

	// The games IsAliveEvt check seems to (indirectly) result in framelimiter loop limiting to 60FPS
	// maybe a remnant of some time when more framerate options were available?
	if (isAliveEvt_result && gameFramerate != 30 && !bFixedStepFramerate)
		gameFramerate = 60;

	double TargetFrametime = 1000.0 / (double)gameFramerate;

	double timeElapsed = 0;
	double timeCurrent = 0;
	do
	{
		// Framelimiter based on FPS_ACCURATE code from
		// https://github.com/ThirteenAG/d3d9-wrapper/blob/c1480b0c1b40e0ba7b55b8660bd67f911a967421/source/dllmain.cpp#L46

		LARGE_INTEGER counter;
		QueryPerformanceCounter(&counter);
		timeCurrent = (double)counter.QuadPart / FramelimiterFrequency;
		timeElapsed = timeCurrent - FramelimiterPrevTicks;

		if (TargetFrametime <= timeElapsed || re4t::cfg->bDisableFramelimiting)
			break;
		else if (TargetFrametime - timeElapsed > 2.0) // > 2ms
			Sleep(1); // Sleep for ~1ms
		else
			Sleep(0); // yield thread's time-slice (does not actually sleep)
	}
	while (TargetFrametime > timeElapsed);

	FramelimiterPrevTicks = timeCurrent;

	// HACK: workaround for chandelier flicker/shake bug in r117s10 cutscene
	// during gameplay a chandelier object has a motion animation enabled, afterward object gets left with a neutral animation running
	// when cutscene happens the (isAliveEvt_result && gameFramerate != 30) block below would be ran instead, resulting in deltaTimes like 0.500000122, varying a small amount each frame
	// anim code that handles the neutral animation doesn't like the varying frametimes, resulting in the chandelier flickering/shaking around during cutscene
	// (this doesn't happen in movie browser though since the chandelier won't have any motion animation applied to it there, anim gets applied during gameplay, and ends up carrying over to the cutscene)
	// this bug happens with the vanilla framelimiter code, and ended up being copied in this reimpl, fortunately we can get around it here though
	// more info at https://github.com/nipkownix/re4_tweaks/issues/333#issuecomment-1257052215
	// TODO: find an actual fix for the broken motion code instead, would likely fix other motion issues at non 60/30 framerates too...
	// TODO2: alternately, find a way to disable the neutral animation properly after the anim has played out?
	if (isAliveEvt_result)
	{
		// Only let isAliveEvt_result remain as true if r117s10 isn't playing:
		isAliveEvt_result = EvtMgr->IsAliveEvt("event/evd/r117s10.evd", 0, AliveEvtType::AliveEvtTypeNormal) == false;
	}

	// Not really sure what the second part of IsAliveEvt check is doing
	// Seems to skip setting timeElapsed to the fixed FramelimiterTargetFrametime at least
	// Guess that means the true timeElapsed gets passed to the game? (after being limited to 60 like above)
	if (isAliveEvt_result && gameFramerate != 30 && !bFixedStepFramerate)
	{
		if (timeElapsed > 33.333333333333333)
			timeElapsed = 33.333333333333333;
	}
	else
	{
		// TODO: using the actual time elapsed since last frame instead of FramelimiterTargetFrametime would solve slowdown issues
		// (similar to https://github.com/nipkownix/re4_tweaks/pull/25)
		// but it's not known how well the game works with values that aren't 0.5 (60fps) or 1 (30fps)
		// so for now we'll just work pretty much the same as the game itself, unless UseDynamicFrametime is set
		if (!re4t::cfg->bUseDynamicFrametime)
			timeElapsed = TargetFrametime;
	}

	GlobalPtr()->deltaTime_70 = float((timeElapsed / 1000) * 30.0);

	void CorpseSinkFix_Update(); // FrameRateFixes.cpp
	CorpseSinkFix_Update();

	BinocularZoomFix();

	// Debug aid for finding frame rate dependent game states (menus, pause, etc), enabled by VerboseLog
	if (re4t::cfg->bVerboseLog)
	{
		static uint32_t prevStop = 0xFFFFFFFF, prevSys = 0xFFFFFFFF, prevDisp = 0xFFFFFFFF;
		uint32_t stop = GlobalPtr()->flags_STOP_0_170[0];
		uint32_t sys = GlobalPtr()->Flags_SYSTEM_0_54[0];
		uint32_t disp = GlobalPtr()->Flags_DISP_0_58[0];
		if (stop != prevStop || sys != prevSys || disp != prevDisp)
		{
			spd::log()->info("[StateTrace] frame {} fps {} dt {:.3f} | STOP {:#010x} SYSTEM {:#010x} DISP {:#010x}",
				GlobalPtr()->frameCounter_530C, gameFramerate, GlobalPtr()->deltaTime_70, stop, sys, disp);
			prevStop = stop; prevSys = sys; prevDisp = disp;
		}

		// Scope / binocular zoom: log the camera's field of view, zoom values and stick input whenever any of them changes
		if (CamCtrl)
		{
			static float prev[6] = { -1, -1, -1, -1, -1, -1 };
			float cur[6] = { CamCtrl->Camera_60.CamPoint_A4.Fovy_1C, CamCtrl->m_scope_zoom_20, CamCtrl->m_QuasiFPS_278.m_zoom_ratio_1AC,
				CamCtrl->m_QuasiFPS_278.CamPoint_A4.Fovy_1C, CamCtrl->m_scope_ang_x_24, CamCtrl->Camera_60.Distance_F4 };
			if (memcmp(cur, prev, sizeof(cur)) != 0)
			{
				spd::log()->info("[ZoomTrace] frame {} fps {} dt {:.3f} | weapon {} | fovy {:.5f} scopeZoom {:.5f} qfpsZoom {:.5f} qfpsFovy {:.5f} angx {:.5f} dist {:.3f} | state {:#010x}",
					GlobalPtr()->frameCounter_530C, gameFramerate, GlobalPtr()->deltaTime_70, GlobalPtr()->weapon_no_4FC0,
					cur[0], cur[1], cur[2], cur[3], cur[4], cur[5], CamCtrl->m_state_flag_30);
				memcpy(prev, cur, sizeof(cur));
			}
		}

		// Binocular pan: while the binoculars drive the camera, log which dwords of the camera controller changed this tick
		if (CamCtrl)
		{
			const float zt = *(float*)((uint8_t*)CamCtrl + 0x5B4);
			const float zf = CamCtrl->Camera_60.CamPoint_A4.Fovy_1C;
			const bool bino = zt >= 0.0f && zt <= 1.0f && std::fabs(zf - (45.0f - 42.0f * zt)) < 0.05f;
			static uint32_t snap[0x768 / 4];
			static bool haveSnap = false;
			static int logged = 0;
			const uint32_t* now = (const uint32_t*)CamCtrl;
			if (bino && haveSnap && logged < 0)
			{
				std::string line;
				int n = 0;
				for (int i = 0; i < 0x768 / 4 && n < 24; i++)
				{
					if (now[i] != snap[i])
					{
						float f; memcpy(&f, &now[i], 4);
						line += fmt::format(" +{:#x}:{:#x}({:.5f})", i * 4, now[i], f);
						n++;
					}
				}
				if (n)
				{
					spd::log()->info("[BinoPan] frame {} fps {} dt {:.3f} |{}", GlobalPtr()->frameCounter_530C, gameFramerate, GlobalPtr()->deltaTime_70, line);
					logged++;
				}
			}
			if (bino)
			{
				memcpy(snap, now, sizeof(snap));
				haveSnap = true;
			}
			else
				haveSnap = false;
		}

		// Binocular camera object (CamCtrl->m_pProc_710): log which of its dwords change each tick while the binoculars are up
		if (CamCtrl && CamCtrl->m_pProc_710)
		{
			const float zt = *(float*)((uint8_t*)CamCtrl + 0x5B4);
			const float zf = CamCtrl->Camera_60.CamPoint_A4.Fovy_1C;
			const bool bino = zt >= 0.0f && zt <= 1.0f && std::fabs(zf - (45.0f - 42.0f * zt)) < 0.05f;
			static uint32_t psnap[0x400 / 4];
			static const void* pobj = nullptr;
			static bool pvalid = false;
			static int plogged = 0;
			const uint32_t* now = (const uint32_t*)CamCtrl->m_pProc_710;
			if (bino && pvalid && pobj == (const void*)now && plogged < 0)
			{
				std::string line;
				int n = 0;
				for (int i = 0; i < 0x400 / 4 && n < 30; i++)
				{
					if (now[i] != psnap[i])
					{
						float f; memcpy(&f, &now[i], 4);
						line += fmt::format(" +{:#x}:{:#x}({:.5f})", i * 4, now[i], f);
						n++;
					}
				}
				if (n)
				{
					spd::log()->info("[BinoProc] frame {} fps {} obj {:p} vtbl {:#x} |{}", GlobalPtr()->frameCounter_530C, gameFramerate, (const void*)now, now[0], line);
					plogged++;
				}
			}
			if (bino)
			{
				memcpy(psnap, now, sizeof(psnap));
				pobj = now;
				pvalid = true;
			}
			else
				pvalid = false;
		}

		// Door entities (em id 0x51): log them on every tick where their pose, motion or routine numbers change
		if (cEmMgr* emMgr = EmMgrPtr())
		{
			struct DoorState { const void* em; float mot, seq, ay, px, pz; uint32_t rno; };
			static DoorState prev[8] = {};
			int slot = 0;
			for (auto& em : *emMgr)
			{
				if (!em.IsValid() || em.id_100 != 0x51)
					continue;
				if (slot >= 8)
					break;
				const auto& mi = em.Motion_1D8;
				uint32_t rno = em.r_no_0_FC | (em.r_no_1_FD << 8) | (em.r_no_2_FE << 16) | (em.r_no_3_FF << 24);
				DoorState cur = { &em, mi.Mot_frame_24, mi.Seq_frame_B8, em.ang_A0.y, em.pos_94.x, em.pos_94.z, rno };
				DoorState& p = prev[slot++];
				if (p.em != cur.em || p.mot != cur.mot || p.seq != cur.seq || p.ay != cur.ay || p.px != cur.px || p.pz != cur.pz || p.rno != cur.rno)
				{
					spd::log()->info("[DoorTrace] frame {} fps {} dt {:.3f} | em {} rno {:08x} | mot {:.3f} seq {:.3f} spd {:.2f} | ang.y {:.4f} pos {:.2f} {:.2f}",
						GlobalPtr()->frameCounter_530C, gameFramerate, GlobalPtr()->deltaTime_70, (const void*)&em, rno, mi.Mot_frame_24, mi.Seq_frame_B8, mi.Seq_speed_C0, em.ang_A0.y, em.pos_94.x, em.pos_94.z);
					p = cur;
				}
			}
		}
	}

	SetThreadAffinityMask(curThread, prevAffinityMask);
}

std::recursive_mutex g_D3DMutex;

void __cdecl D3D_LockMutex_Hook() // hooks 0x9391C0
{
	g_D3DMutex.lock();
}

void __cdecl D3D_UnlockMutex_Hook() // hooks 0x9391D0
{
	g_D3DMutex.unlock();
}

int(__stdcall* D3DXCreateTextureFromFileInMemoryEx_Orig)(
	int a1,
	int a2,
	int a3,
	int a4,
	int a5,
	int a6,
	int a7,
	int a8,
	int a9,
	int a10,
	int a11,
	int a12,
	int a13,
	int a14,
	int a15);

int __stdcall D3DXCreateTextureFromFileInMemoryEx_Hook(
	int a1,
	int a2,
	int a3,
	int a4,
	int a5,
	int a6,
	int a7,
	int a8,
	int a9,
	int a10,
	int a11,
	int a12,
	int a13,
	int a14,
	int a15)
{
	auto ret = D3DXCreateTextureFromFileInMemoryEx_Orig(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15);
	D3D_UnlockMutex_Hook();
	return ret;
}

void re4t::init::MultithreadFix()
{
	// Clear D3DCREATE_MULTITHREADED flag from D3D CreateDevice call for slight FPS improvement
	auto pattern = hook::pattern("68 ? ? ? ? 68 ? ? ? ? 6A 44 56 8B 35");
	auto ptr_CreateDevice_BehaviorFlags = pattern.count(1).get(0).get<uint8_t>(0xB);
	Patch(ptr_CreateDevice_BehaviorFlags, uint8_t(*ptr_CreateDevice_BehaviorFlags & ~D3DCREATE_MULTITHREADED));

	// Game has a pair of nullsubs that are always called just before graphics-threading related code is used
	// Kinda seems like they were meant to be a pair of funcs for locking/unlocking a mutex, but that's just a guess.
	// Restore these so that flag removal above can be made more stable
	pattern = hook::pattern("E8 ? ? ? ? A1 ? ? ? ? A3 ? ? ? ? 89 1D ? ? ? ? A3 ? ? ? ? E8 ? ? ? ? 8B 35");
	auto ptr_D3D_LockMutex = injector::GetBranchDestination(pattern.count(1).get(0).get<uint32_t>(0)).as_int();
	InjectHook(ptr_D3D_LockMutex, D3D_LockMutex_Hook);

	pattern = hook::pattern("E8 ? ? ? ? 68 ? ? ? ? FF 15 ? ? ? ? A1 ? ? ? ? 50 FF 15");
	auto ptr_D3D_UnlockMutex = injector::GetBranchDestination(pattern.count(1).get(0).get<uint32_t>(0)).as_int();
	InjectHook(ptr_D3D_UnlockMutex, D3D_UnlockMutex_Hook);

	// Game calls D3D_LockDevice before D3DXCreateTextureFromFileInMemoryEx
	// LockDevice returns pointer to D3D device, so they probably used that as a quick way to retrieve it, but forgot/didn't care about using UnlockDevice afterward
	// Hook the misbehaving calls so we can add UnlockMutex calls to them
	// (not sure if this is safest way to do it though - game seems to do something with the ptr returned by D3DXCreate...
	// maybe UnlockMutex should be after it's finished with that ptr, would be harder to patch in tho...)
	pattern = hook::pattern("53 E8 ? ? ? ? 50 E8 ? ? ? ? 8B 36 8B 0E 8D 55 ?");
	auto ptr_caller1 = pattern.count(1).get(0).get<uint32_t>(7); // 0x98009D
	ReadCall(ptr_caller1, D3DXCreateTextureFromFileInMemoryEx_Orig);
	InjectHook(ptr_caller1, D3DXCreateTextureFromFileInMemoryEx_Hook);

	pattern = hook::pattern("57 E8 ? ? ? ? 50 E8 ? ? ? ? 8B 06 8B 10 8B 52 ? 8D 4D ?"); // 0x980234 & 0x981049
	InjectHook(pattern.count(2).get(0).get<uint32_t>(7), D3DXCreateTextureFromFileInMemoryEx_Hook);
	InjectHook(pattern.count(2).get(1).get<uint32_t>(7), D3DXCreateTextureFromFileInMemoryEx_Hook);

	pattern = hook::pattern("53 E8 ? ? ? ? 50 E8 ? ? ? ? 8B 36 8B 0E 8D 55 ? 52"); // 0x9E4B82, unused?
	InjectHook(pattern.count(1).get(0).get<uint32_t>(7), D3DXCreateTextureFromFileInMemoryEx_Hook);

	pattern = hook::pattern("57 E8 ? ? ? ? 50 E8 ? ? ? ? 8D 4D ? 8B F8 8B 06 8B 10 8B 52 ?"); // 0x9E6619
	InjectHook(pattern.count(1).get(0).get<uint32_t>(7), D3DXCreateTextureFromFileInMemoryEx_Hook);

	// Lone UnlockMutex call at 0x955792 - doesn't have a LockMutex call before it for some reason
	// this would cause game crash on startup, and skipping it caused game crash on exit - nopping it instead seems to fix both
	pattern = hook::pattern("89 0D ? ? ? ? A3 ? ? ? ? 89 99 ? ? ? ? 89 99 ? ? ? ? E8 ? ? ? ?");
	Nop(pattern.count(1).get(0).get<uint8_t>(0x17), 5);

	spd::log()->info("MultithreadFix applied");
}

void re4t::init::DisplayTweaks()
{
	re4t::init::DisplayModeFix();

	BinocularAimSpeedFix();

	// Implements new reduced-CPU-usage limiter
	if (re4t::cfg->bReplaceFramelimiter)
	{
		// nop beginning of framelimiter code (sets up thread affinity to core 0)
		auto pattern = hook::pattern("A3 ? ? ? ? 6A 00 FF 15 ? ? ? ? 50 FF");
		uint8_t* framelimiterStart = pattern.count(1).get(0).get<uint8_t>(5);
		pattern = hook::pattern("E8 ? ? ? ? 85 C0 75 ? D9 EE EB ?");
		uint8_t* framelimiterEnd = pattern.count(1).get(0).get<uint8_t>(0);
		Nop(framelimiterStart, framelimiterEnd - framelimiterStart); // 6549C3 to 6549D9 (1.1.0)

		pattern = hook::pattern("B9 ? ? ? ? E8 ? ? ? ? 84 C0 74 ? E8 ? ? ? ? 83 F8 1E");
		framelimiterStart = pattern.count(1).get(0).get<uint8_t>(0xA); // 654A1E
		pattern = hook::pattern("8D 85 ? ? ? ? 50 FF D3 DF AD ? ? ? ? 8D 8D");
		framelimiterEnd = pattern.count(1).get(0).get<uint8_t>(0); // 654B0A

		Nop(framelimiterStart, framelimiterEnd - framelimiterStart);

		Patch(framelimiterStart, uint8_t(0x50)); // push eax (pass return value of EventMgr::IsAliveEvt)
		InjectHook(framelimiterStart + 1, Framelimiter_Hook, HookType::Call);
		Patch(framelimiterStart + 1 + 5, { 0x83, 0xc4, 0x04 }); // add esp, 4 (needed to allow WinMain to exit properly)

		spd::log()->info("Framelimiter replaced");
	}

	// Fix broken effects
	re4t::init::FilterXXFixes();

	// Install a D3D9 hook
	re4t::init::D3D9Hook();

	// Aspect ratio-related tweaks
	re4t::init::AspectRatioTweaks();

	// Hook function that loads the FOV
	{
		auto pattern = hook::pattern("D9 45 ? 89 4E ? D9 5E ? 8B 8D ? ? ? ? 89 46 ? 8B 85 ? ? ? ? 8D 7E");
		struct ScaleFOV
		{
			void operator()(injector::reg_pack& regs)
			{
				float FOV = *(float*)(regs.ebp - 0x34);

				if (re4t::cfg->fFOVAdditional > 0.0f)
					FOV += re4t::cfg->fFOVAdditional;

				_asm {fld FOV}

				*(int32_t*)(regs.esi + 0x4) = regs.ecx;
			}
		}; injector::MakeInline<ScaleFOV>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		if (re4t::cfg->fFOVAdditional > 0.0f)
			spd::log()->info("FOV increased");
	}

	// Force v-sync off
	if (re4t::cfg->bDisableVsync)
	{
		// See D3D9Hook.cpp -> hook_Direct3D9::CreateDevice and hook_Direct3D9::Reset

		auto pattern = hook::pattern("8B 56 ? 8B 85 ? ? ? ? 83 C4 ? 52 68 ? ? ? ? 50");
		struct WriteIniHook
		{
			void operator()(injector::reg_pack& regs)
			{
				regs.edx = 0; // This is what the game will write as the v-sync value inside config.ini

				regs.eax = *(int32_t*)(regs.ebp - 0x808);
			}
		}; injector::MakeInline<WriteIniHook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(9));

		spd::log()->info("Vsync disabled");
	}

	// Restore missing transparency in the item pickup screen by
	// removing a call to GXCopyTex inside ItemExamine::gxDraw
	{
		auto pattern = hook::pattern("E8 ? ? ? ? D9 05 ? ? ? ? D9 7D ? 6A ? 0F B7 45");
		ptrGXCopyTex = injector::GetBranchDestination(pattern.get_first(0)).as_int();
		ptrAfterItemExamineHook = (uintptr_t)pattern.count(1).get(0).get<uint32_t>(5);
		injector::MakeNOP(pattern.get_first(0), 5);
		injector::MakeJMP(pattern.get_first(0), ItemExamineHook, true);

		if (re4t::cfg->bRestorePickupTransparency)
			spd::log()->info("RestorePickupTransparency enabled");
	}

	// Override laser sight colors
	{
		auto pattern = hook::pattern("D9 05 ? ? ? ? D9 99 ? ? ? ? 8B 55 ? D9 05 ? ? ? ? D9");
		ptrLaserR = *pattern.count(1).get(0).get<uint32_t*>(2);
		ptrLaserG = *pattern.count(1).get(0).get<uint32_t*>(17);
		ptrLaserB = *pattern.count(1).get(0).get<uint32_t*>(32);
		ptrLaserA = *pattern.count(1).get(0).get<uint32_t*>(47);

		static int rgbindex = 0;

		struct DrawLaserStruct
		{
			void operator()(injector::reg_pack& regs)
			{
				if (re4t::cfg->bOverrideLaserColor)
				{
					if (re4t::cfg->bRainbowLaser)
					{
						*(float*)(ptrLaserR) = rgbcycle[(rgbindex + 120) % 360];
						*(float*)(ptrLaserG) = rgbcycle[rgbindex];
						*(float*)(ptrLaserB) = rgbcycle[(rgbindex + 240) % 360];

						rgbindex++;
						if (rgbindex > 360)
							rgbindex = 0;
					}
					else
					{
						*(float*)(ptrLaserR) = (float)re4t::cfg->iLaserR;
						*(float*)(ptrLaserG) = (float)re4t::cfg->iLaserG;
						*(float*)(ptrLaserB) = (float)re4t::cfg->iLaserB;

					}

					// Seems the game disables reading custom RGB colors if the alpha is set to 255?
					// The alpha value also seems to be doing nothing useful. It does affect the opacity of the laser dot, but not the line itself.
					// Forcing 220 makes it look okay-ish.
					*(int8_t*)(ptrLaserA) = (int8_t)220;
				}
				else
				{
					*(float*)(ptrLaserR) = 255.0f;
					*(float*)(ptrLaserG) = 0.0f;
					*(float*)(ptrLaserB) = 0.0f;
					*(int8_t*)(ptrLaserA) = (int8_t)255;
				}

				regs.eax = *(int8_t*)(ptrLaserA);
			}
		}; 
		
		pattern = hook::pattern("A1 ? ? ? ? D9 5D ? 83 F8 ? 75 ? 8B 15 ? ? ? ? D9 45 ? 8B 0D ? ? ? ? 83");
		injector::MakeInline<DrawLaserStruct>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));

		pattern = hook::pattern("a1 ? ? ? ? 83 f8 ? 75 ? 8b 0d ? ? ? ? d9 45 ? 8b 15 ? ? ? ? 83 ec");
		injector::MakeInline<DrawLaserStruct>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));
	}

	// Disable Filter03 for now, as we have yet to find a way to actually fix it
	{
		auto pattern = hook::pattern("E8 ? ? ? ? B9 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? 39 1D");
		ptrFilter03 = injector::GetBranchDestination(pattern.get_first(0)).as_int();
		struct DisableBrokenFilter03
		{
			void operator()(injector::reg_pack& regs)
			{
				if (!re4t::cfg->bDisableBrokenFilter03)
					_asm {call ptrFilter03}
			}
		}; injector::MakeInline<DisableBrokenFilter03>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));

		spd::log()->info("DisableBrokenFilter03 applied");
	}

	// Fix a problem related to a vertex buffer that caused the image to be slightly blurred
	{
		auto pattern = hook::pattern("E8 ? ? ? ? 8B 15 ? ? ? ? A1 ? ? ? ? 8B 08 6A ? 6A ? 52");
		ptrNonBlurryVertex = *pattern.count(1).get(0).get<uint32_t*>(7); // Replacement buffer

		// Hook struct
		struct BlurryBuffer
		{
			void operator()(injector::reg_pack& regs)
			{
				if (!re4t::cfg->bFixBlurryImage)
					regs.edx = *(int32_t*)ptrBlurryVertex;
				else
					regs.edx = *(int32_t*)ptrNonBlurryVertex;
			}
		};

		// First buffer
		pattern = hook::pattern("8B 15 ? ? ? ? A1 ? ? ? ? 8B 08 56 57 6A ? 6A");
		ptrBlurryVertex = *pattern.count(1).get(0).get<uint32_t*>(2);
		injector::MakeInline<BlurryBuffer>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		// Second buffer
		pattern = hook::pattern("D9 5D ? FF D0 D9 E8 A1 ? ? ? ? 8B 08 8B 91 ? ? ? ? 6A ? 51 D9 1C ? 68");
		injector::MakeInline<BlurryBuffer>(pattern.count(1).get(0).get<uint32_t>(40), pattern.count(1).get(0).get<uint32_t>(46));

		if (re4t::cfg->bFixBlurryImage)
			spd::log()->info("FixBlurryImage enabled");
	}

	// Disable film grain (Esp04)
	{
		auto pattern = hook::pattern("55 8B EC 83 EC ? A1 ? ? ? ? 33 C5 89 45 ? 56 8B 75 ? 0F B6 4E");
		ptrAfterEsp04TransHook = (uintptr_t)pattern.count(1).get(0).get<uint32_t>(6);
		injector::MakeNOP(pattern.get_first(0), 6);
		injector::MakeJMP(pattern.get_first(0), Esp04TransHook, true);

		if (re4t::cfg->bDisableFilmGrain)
			spd::log()->info("DisableFilmGrain applied");
	}

	// Improve Water
	{
		auto pattern = hook::pattern("DC 0D ? ? ? ? D9 59 ? 3C ? 72 ? C6 45 ? ? 8B 9D");
		struct FixWaterScaling
		{
			void operator()(injector::reg_pack& regs)
			{
				double multi = 0.25; // Original value

				if (re4t::cfg->bImproveWater)
					multi = 2.0;

				__asm {fmul multi}
			}
		}; injector::MakeInline<FixWaterScaling>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		spd::log()->info("ImproveWater applied");
	}

	// Disable Windows DPI scaling
	if (re4t::cfg->bFixDPIScale)
	{
		SetProcessDPIAware();
	}

	// Multithread flag removal + deadlock fixes
	if (re4t::cfg->bMultithreadFix)
	{
		re4t::init::MultithreadFix();
	}
}
