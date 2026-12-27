#include <cmath>
#include <iostream>
#include "dllmain.h"
#include "Game.h"
#include "Settings.h"

uint32_t ModelForceRenderAll_EndTick = 0;

// Called by AddOtModelPosRadius to check if model is in view of camera
bool(*collision_sphere_hexahedron)(void*, void*);
bool collision_sphere_hexahedron_Hook(void* a1, void* a2)
{
	if (ModelForceRenderAll_EndTick > GlobalPtr()->frameCounter_530C)
		return true;
	return collision_sphere_hexahedron(a1, a2);
}

void(*NowLoadingOff)();
void NowLoadingOff_Hook()
{
	NowLoadingOff();

	// Enable model hack for 1 tick after loading
	// Forces game to fully process all models (rendering etc)
	// Without this game could lag significantly when many newly-seen models are on screen
	// By forcing this processing for all models, it seems something is cached
	// which stops lag from occurring when the models are viewed later on
	// (by enabling this hack after load screen, the player will also view any perf drop from it as part of loading too :)
	if (re4t::cfg->bPrecacheModels)
		ModelForceRenderAll_EndTick = GlobalPtr()->frameCounter_530C + 1;
}

// QLOC dun goofed this one. This function is supposed to handle the opening of generic boxes/chests in the game.
// It handles both chests that are opening, and chests that are already open (if you save the game after opening one, for exemple.)
// Apparently they thought  it only handled chests that are opening, and applied GlobalPtr()->deltaTime_70 to correct the speed at higher fps,
// but they also applied it to the section of the function that sets up the position of boxes that are already open. This means that open chests would
// only by open half-way through at 60 fps, and even less at higher fps.
// Instead of hooking every single wrong multiplication here (there are many), we just temporarily 
// overwrite deltaTime_70 itself to 1 for the duration of the function, and restore it once it is done.
void(__cdecl* OpenBoxMain_orig)(int type, bool openedFlag, __int16 seId, int smdId0, int smdId1, int itemAtNo0);
void __cdecl OpenBoxMain_hook(int type, bool openedFlag, __int16 seId, int smdId0, int smdId1, int itemAtNo0)
{
	static float deltaTimeBackup = 1.0f;

	// Temporarily overwrite deltaTime_70 if openedFlag is set
	if (openedFlag)
	{
		deltaTimeBackup = GlobalPtr()->deltaTime_70;
		GlobalPtr()->deltaTime_70 = 1.0f;
	}

	OpenBoxMain_orig(type, openedFlag, seId, smdId0, smdId1, itemAtNo0);

	// Restore deltaTime_70
	if (openedFlag)
		GlobalPtr()->deltaTime_70 = deltaTimeBackup;
}

// The game's menu input code (hold-to-repeat for D-pad/stick/keys) only knows about 30 and 60 FPS.
// It checks for exactly 60 to pick a code path, and uses 10/20 frames (30/60 FPS) as the repeat delays.
// At 120 FPS it would fall into the 30FPS path with 20 frame delays, making menu movement 2-3x too fast.
static int __cdecl InputFrameRate_Hook()
{
	int fps = GetGameVariableFrameRate();
	return fps >= 120 ? 60 : fps; // 120FPS uses the 60FPS code path
}

// ----- Debug trace of the game's sound effect player (SndSePlay), enabled by VerboseLog -----
// Used to find game code that fires sounds on every frame instead of once, which gets worse as the frame rate goes up.
static uint8_t* SePlay_trampoline = nullptr;

static void __cdecl SePlay_Trace(const uint32_t* stack)
{
	// stack[0] = return address, stack[1] = SND_SE* argument
	const uint32_t* pse = (const uint32_t*)stack[1];
	if (!pse)
		return;

	// Walk the stack for likely return addresses (an address in the game's code with a call right before it), to see who
	// started the sound, since the direct caller is only the game's sound request dispatcher
	char callers[160] = "";
	int found = 0;
	// Never read past the top of this thread's stack
	const uint32_t* stackTop = (const uint32_t*)((NT_TIB*)NtCurrentTeb())->StackBase;
	for (int i = 2; i < 96 && found < 5 && (stack + i) < stackTop; i++)
	{
		uint32_t v = stack[i];
		if (v < 0x401000 || v > 0xB00000)
			continue;
		const uint8_t* p = (const uint8_t*)v;
		if (p[-5] == 0xE8 || p[-6] == 0xFF || p[-2] == 0xFF)
		{
			char tmp[16];
			sprintf_s(tmp, "%x ", v);
			strcat_s(callers, tmp);
			found++;
		}
	}

	spd::log()->info("[SeTrace] frame {} fps {} dt {:.3f} | se: {:#x} {:#x} {:#x} | via {}",
		GlobalPtr()->frameCounter_530C, GetGameVariableFrameRate(), GlobalPtr()->deltaTime_70, pse[0], pse[1], pse[2], callers);
}

static void __declspec(naked) SePlay_Stub()
{
	__asm
	{
		pushad
		pushfd
		lea eax, [esp + 0x24] // return address, then the arguments
		push eax
		call SePlay_Trace
		add esp, 4
		popfd
		popad
		jmp dword ptr[SePlay_trampoline]
	}
}

// Second trace: the game's sound request function (called by gameplay code, unlike SndSePlay which a sound thread runs)
static uint8_t* SeCall_trampoline = nullptr;

static void __cdecl SeCall_Trace(const uint32_t* stack)
{
	spd::log()->info("[SeCall] frame {} fps {} | caller {:x} | args {:#x} {:#x} {:#x} {:#x} {:#x} {:#x}",
		GlobalPtr()->frameCounter_530C, GetGameVariableFrameRate(), stack[0], stack[1], stack[2], stack[3], stack[4], stack[5], stack[6]);
}

static void __declspec(naked) SeCall_Stub()
{
	__asm
	{
		pushad
		pushfd
		lea eax, [esp + 0x24]
		push eax
		call SeCall_Trace
		add esp, 4
		popfd
		popad
		jmp dword ptr[SeCall_trampoline]
	}
}

// Sound request queue allocator hook.
// An animation event (footstep, door kick, etc.) queues its sound whenever the animation sits on the event's frame. At
// 120 FPS the animation only advances 0.25 of a frame per tick, so the same event is found on several ticks in a row and
// its sound is queued 2-3 times (very loud). The queue's slot allocator returns NULL when it can't give a slot, so every
// caller already handles that: refuse a request that comes from the same call chain as one accepted less than one
// animation frame (fps/30 ticks) ago.
static uint8_t* SeAlloc_trampoline = nullptr;
static uint8_t SeAlloc_suppress = 0;

struct SeAllocHistory
{
	uint32_t sig = 0;
	uint32_t frame = 0;
};
static SeAllocHistory s_seAllocHistory[64];

static uint8_t __cdecl SeAlloc_Filter(const uint32_t* stack)
{
	const uint32_t* stackTop = (const uint32_t*)((NT_TIB*)NtCurrentTeb())->StackBase;
	uint32_t calls[8] = {};
	char callers[200] = "";
	int found = 0;
	for (int i = 1; i < 128 && found < 8 && (stack + i) < stackTop; i++)
	{
		uint32_t v = stack[i];
		if (v < 0x401000 || v > 0xB00000)
			continue;
		const uint8_t* p = (const uint8_t*)v;
		if (p[-5] == 0xE8 || p[-6] == 0xFF || p[-2] == 0xFF)
		{
			calls[found++] = v;
			char tmp[16];
			sprintf_s(tmp, "%x ", v);
			strcat_s(callers, tmp);
		}
	}

	const uint32_t frame = (uint32_t)GlobalPtr()->frameCounter_530C;
	const uint32_t window = CurrentFrameRate() / 30; // ticks in one animation frame

	uint32_t sig = 2166136261u; // FNV-1a over the call chain
	for (int i = 0; i < found; i++)
		sig = (sig ^ calls[i]) * 16777619u;

	bool suppress = false;
	if (false && window > 2) // old chain based sound suppression, superseded by AnimEventRepeatFix
	{
		SeAllocHistory& h = s_seAllocHistory[sig & 63];
		if (h.sig == sig && frame >= h.frame && frame - h.frame < window)
			suppress = true;
		else
		{
			h.sig = sig;
			h.frame = frame;
		}
	}

	static constexpr bool kLogSeAlloc = true; // noisy, only active with VerboseLog while investigating sounds
	static int s_logged = 0;
	if (kLogSeAlloc && re4t::cfg->bVerboseLog && s_logged < 3000)
	{
		s_logged++;
		float motFrame = -1, seqFrame = -1;
		if (cPlayer* player = PlayerPtr())
		{
			motFrame = player->Motion_1D8.Mot_frame_24;
			seqFrame = player->Motion_1D8.Seq_frame_B8;
		}
		spd::log()->info("[SeAlloc] frame {} fps {} | {} | player mot {:.2f} seq {:.2f} | sig {:08x} | via {}",
			frame, GetGameVariableFrameRate(), suppress ? "SUPPRESSED" : "ok", motFrame, seqFrame, sig, callers);
	}

	return suppress ? 1 : 0;
}

static void __declspec(naked) SeAlloc_Stub()
{
	__asm
	{
		pushad
		pushfd
		lea eax, [esp + 0x24]
		push eax
		call SeAlloc_Filter
		add esp, 4
		mov byte ptr[SeAlloc_suppress], al
		popfd
		popad
		cmp byte ptr[SeAlloc_suppress], 0
		jne refuse
		jmp dword ptr[SeAlloc_trampoline]
	refuse:
		xor eax, eax
		ret
	}
}

static void SeAlloc_Install()
{
	// test byte ptr [Snd_ctrl_work.flags], 10h / jnz / mov eax, [push_idx] / imul eax, 0B00h
	auto pattern = hook::pattern("F6 05 ? ? ? ? 10 75 26 A1 ? ? ? ? 69 C0 00 0B 00 00");
	if (pattern.count_hint(1).empty())
	{
		spd::log()->info("{} -> pattern not found", __FUNCTION__);
		return;
	}

	uint8_t* func = pattern.get(0).get<uint8_t>(0);
	SeAlloc_trampoline = (uint8_t*)VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	if (!SeAlloc_trampoline)
		return;

	memcpy(SeAlloc_trampoline, func, 7);
	SeAlloc_trampoline[7] = 0xE9;
	*(int32_t*)(SeAlloc_trampoline + 8) = int32_t((func + 7) - (SeAlloc_trampoline + 12));
	injector::MakeJMP(func, SeAlloc_Stub, true);
	spd::log()->info("{} -> sound request queue hook applied", __FUNCTION__);
}

// Animation event repeat fix.
// The animation sequencer (0x65FC30) copies the current key's entry (+0xAC, includes the event id byte that footsteps, door
// kicks, hay pickups, enemy swings etc. consume and clear) into +0xB0 on EVERY tick. At 30 FPS the key changes every tick, so
// each event is seen once. At 60/120 FPS the key stays the same for 2/4 ticks, the event gets re-armed each of those ticks
// and its sound plays 2-4 times. Only copy it again when the key entry has changed since the last copy for that sequencer.
static void AnimEventRepeatFix()
{
	auto pattern = hook::pattern("8B 91 AC 00 00 00 89 91 B0 00 00 00 8B 91 A8 00 00 00");
	if (pattern.count_hint(1).empty())
	{
		spd::log()->info("{} -> pattern not found", __FUNCTION__);
		return;
	}

	struct AnimEventCopy
	{
		void operator()(injector::reg_pack& regs)
		{
			uint8_t* seq = (uint8_t*)regs.ecx;
			const uint32_t entry = *(uint32_t*)(seq + 0xAC);
			regs.edx = entry; // what the original code leaves in edx

			// +0xAC: low word = position inside the animation in 1/64 frame units (changes every tick), high word = event bytes of
			// the current key. Events show up on several ticks of the same key, with gaps, so tick counting can't be used:
			// a given event is re-armed only once the animation has moved a whole frame (64 units) past where it was last
			// armed. This depends on the animation position only, so it holds at any frame rate.
			struct Slot { const uint8_t* seq; uint16_t events; uint16_t pos; uint32_t frame; };
			static Slot slots[64] = {};
			Slot& slot = slots[((uintptr_t)seq >> 4) & 63];

			if (!re4t::cfg->bFixSoundRepeat)
			{
				*(uint32_t*)(seq + 0xB0) = entry; // fix switched off: original behavior
				return;
			}

			const uint16_t events = uint16_t(entry >> 16);
			const uint16_t pos = uint16_t(entry);
			const uint32_t frame = (uint32_t)GlobalPtr()->frameCounter_530C;

			if (events == 0)
			{
				*(uint32_t*)(seq + 0xB0) = entry; // nothing to arm
				return;
			}

			const bool sameEventStillActive = slot.seq == seq && slot.events == events && frame > slot.frame && frame - slot.frame <= 64 &&
				pos >= slot.pos && uint16_t(pos - slot.pos) < 0x40;
			static int s_traced = 0;
			if (re4t::cfg->bVerboseLog && s_traced < 2500)
			{
				s_traced++;
				spd::log()->info("[AnimEvent] frame {} seq {:p} pos {:#06x} events {:#06x} {}", frame, (void*)seq, pos, events, sameEventStillActive ? "SKIPPED" : "armed");
			}

			if (sameEventStillActive)
			{
				// Keep the position updating but don't re-arm the event. The event bits are cleared, not left as they were:
				// some consumers (item pickups, etc.) never clear them, so stale bits would keep playing their sound every tick.
				*(uint32_t*)(seq + 0xB0) = pos;
				return;
			}

			slot.seq = seq;
			slot.events = events;
			slot.pos = pos;
			slot.frame = frame;
			*(uint32_t*)(seq + 0xB0) = entry;
		}
	}; injector::MakeInline<AnimEventCopy>(pattern.get(0).get<uint8_t>(0), pattern.get(0).get<uint8_t>(12));

	spd::log()->info("{} -> animation event repeat fix applied", __FUNCTION__);
}

// Hit sounds that are queued from code that runs on every tick of an attack's active window (door kick, player kick):
// at 120 FPS that window spans 3-4 ticks, so the sound is queued again each tick. Play it once per animation frame instead.
// Only these specific call sites are touched, so no other sound can be affected.
typedef int(__cdecl* SeQueueFn)(int, int, int, int, int, int);
template <int Site>
struct HitSoundOnce
{
	static inline SeQueueFn orig = nullptr;
	static inline uint32_t lastFrame = 0;
	static inline int lastCue = -1;
	static inline int onlyBank = -1; // -1 = guard every sound from this site, otherwise only this bank/cue (for call sites shared with other sounds)
	static inline int onlyCue = -1;

	static int __cdecl Hook(int a1, int a2, int a3, int a4, int a5, int a6)
	{
		if (onlyBank >= 0 && (a1 != onlyBank || a2 != onlyCue))
			return orig(a1, a2, a3, a4, a5, a6);

		const uint32_t frame = (uint32_t)GlobalPtr()->frameCounter_530C;
		const uint32_t window = CurrentFrameRate() / 30;
		if (re4t::cfg->bFixSoundRepeat && window > 1 && lastCue == a2 && frame > lastFrame && frame - lastFrame < window)
			return 0;
		lastFrame = frame;
		lastCue = a2;
		return orig(a1, a2, a3, a4, a5, a6);
	}

	static void Install(const char* name, const char* pat, int bank = -1, int cue = -1)
	{
		onlyBank = bank;
		onlyCue = cue;
		auto pattern = hook::pattern(pat);
		if (pattern.count_hint(1).empty())
		{
			spd::log()->info("HitSoundOnce {} -> pattern not found", name);
			return;
		}
		uint8_t* call = pattern.get(0).get<uint8_t>(0);
		orig = (SeQueueFn)injector::GetBranchDestination(call).as_int();
		injector::MakeCALL(call, Hook, true);
		spd::log()->info("HitSoundOnce {} -> applied", name);
	}
};

// Same idea for sound calls that are found by their pushed arguments (bank + cue) instead of one known call site: the locked
// door rattle and the ladder kick/fall sounds. Each call site gets its own once-per-animation-frame state, keyed by the
// return address. Only call sites that call the sound queue function with exactly six arguments are touched.
struct SiteGuardState { uintptr_t ret; uint32_t lastFrame; int lastCue; };
static SiteGuardState s_siteGuards[64];
static int s_siteGuardCount = 0;
static SeQueueFn s_siteGuardOrig = nullptr;

// Decides whether this request repeats the previous one from the same call site within the same animation frame
static bool __cdecl SiteGuard_ShouldDrop(uintptr_t ret, int cue)
{
	if (!re4t::cfg->bFixSoundRepeat)
		return false;

	SiteGuardState* st = nullptr;
	for (int i = 0; i < s_siteGuardCount; i++)
		if (s_siteGuards[i].ret == ret) { st = &s_siteGuards[i]; break; }
	if (!st)
		return false;

	const uint32_t frame = (uint32_t)GlobalPtr()->frameCounter_530C;
	const uint32_t window = CurrentFrameRate() / 30;
	const bool drop = window > 1 && st->lastCue == cue && frame > st->lastFrame && frame - st->lastFrame < window;
	if (!drop)
	{
		st->lastFrame = frame;
		st->lastCue = cue;
	}
	return drop;
}

// Transparent: some callers pass more than six arguments, so the stack is left exactly as the caller built it. A dropped
// request returns 0 without running the queue function (the caller removes its own arguments).
static volatile uint8_t s_siteGuardDrop = 0;
static void __declspec(naked) SiteGuard_Stub()
{
	__asm
	{
		pushad
		pushfd
		mov eax, [esp + 0x24]     // return address
		mov ecx, [esp + 0x24 + 8] // second argument (the cue)
		push ecx
		push eax
		call SiteGuard_ShouldDrop
		add esp, 8
		mov byte ptr[s_siteGuardDrop], al
		popfd
		popad
		cmp byte ptr[s_siteGuardDrop], 0
		jne dropped
		jmp dword ptr[s_siteGuardOrig]
	dropped:
		xor eax, eax
		ret
	}
}

static void SiteGuard_Install(const char* name, const char* pat, int callOffset)
{
	auto pattern = hook::pattern(pat);
	int applied = 0;
	pattern.for_each_result([&](hook::pattern_match match) {
		uint8_t* call = match.get<uint8_t>(callOffset);
		if (*call != 0xE8 || s_siteGuardCount >= 64)
			return;
		SeQueueFn dest = (SeQueueFn)injector::GetBranchDestination(call).as_int();
		if (!s_siteGuardOrig)
			s_siteGuardOrig = HitSoundOnce<0>::orig; // the queue function's thunk, found through the door kick call
		if (!s_siteGuardOrig || dest != s_siteGuardOrig)
			return;
		s_siteGuards[s_siteGuardCount++] = { (uintptr_t)(call + 5), 0, -1 };
		injector::MakeCALL(call, SiteGuard_Stub, true);
		applied++;
	});
	spd::log()->info("SiteGuard {} -> {} call site(s) guarded", name, applied);
}

static void HitSoundOnce_Install()
{
	HitSoundOnce<0>::Install("door kick", "E8 ? ? ? ? 83 C4 18 80 BF FF 00 00 00 00");
	HitSoundOnce<1>::Install("player kick A", "E8 ? ? ? ? 83 C4 18 0F B6 C3 48");
	HitSoundOnce<2>::Install("player kick B", "E8 ? ? ? ? D9 E8 83 C4 18 D8 9E 90");

	// Locked door rattle (bank 6, cue 0x5D), queued every tick of its animation window
	SiteGuard_Install("locked door", "6A 5D 6A 06 E8 ? ? ? ? 83 C4 18 C7 86 FC 00 00 00 01 05 00 00", 4);
	// The sound just before it in the same door routine (bank 1), also queued every tick
	SiteGuard_Install("locked door knock", "6A 01 E8 ? ? ? ? 83 C4 18 83 BE 34 08 00 00 00", 2);
	// Metal double doors: the door routine's bank 1 sound (kick), queued every tick
	SiteGuard_Install("metal door", "6A 01 E8 ? ? ? ? 83 C4 18 8B 93 3C 08 00 00 C6 82 46 08 00 00 01", 2);
	// Merchant cloak opening (bank 5, cue 5); this call passes more than six arguments
	SiteGuard_Install("merchant cloak", "6A 05 6A 05 E8 ? ? ? ? 83 C4 40 6A 00 57 E8", 4);
	// Bank 8 cue 0x86 (emitter on the object, +0x94), queued on 3 frames in a row at 120 FPS during the merchant cloak scene
	SiteGuard_Install("bank 8 cue 0x86", "68 86 00 00 00 6A 08 E8 ? ? ? ?", 7);
	// Door pushed open slowly (bank 1, cues 0x41/0x42 share this call), queued on consecutive frames at 120 FPS
	SiteGuard_Install("door push open", "6A 01 E8 ? ? ? ? 89 86 40 08 00 00 83 C4 18 88 9E 46 08 00 00", 2);
	// Ladder kick / fall sounds (bank 6, cues 0x40, 0x42, 0x43, 0x44)
	SiteGuard_Install("ladder 0x40", "6A 40 6A 06 E8 ? ? ? ?", 4);
	SiteGuard_Install("ladder 0x42", "6A 42 6A 06 E8 ? ? ? ?", 4);
	SiteGuard_Install("ladder 0x43", "6A 43 6A 06 E8 ? ? ? ?", 4);
	SiteGuard_Install("ladder 0x44", "6A 44 6A 06 E8 ? ? ? ?", 4);
}

// Trace (VerboseLog): who queues sounds, with their bank and cue. Transparent: it saves all registers, logs, and jumps to the
// original function with the stack untouched, so any number of arguments reaches it.
static uint8_t* SeQueueTrace_target = nullptr;

static void __cdecl SeQueueTrace_Log(const uint32_t* stack)
{
	// Only sounds queued again by the same caller within a few ticks of the previous request are logged
	struct Seen { uint32_t key; uint32_t frame; };
	static Seen seen[1024] = {};
	static int s_logged = 0;
	if (!re4t::cfg->bVerboseLog || s_logged >= 3000)
		return;

	const uint32_t ret = stack[0], bank = stack[1], cue = stack[2];
	const uint32_t frame = (uint32_t)GlobalPtr()->frameCounter_530C;
	uint32_t key = (ret * 31u + bank) * 31u + cue;
	Seen& e = seen[key & 1023];
	const bool repeat = e.key == key && frame > e.frame && frame - e.frame < 8;
	const uint32_t prev = e.frame;
	e = { key, frame };
	if (!repeat)
		return;
	s_logged++;

	char callers[120] = "";
	const uint32_t* stackTop = (const uint32_t*)((NT_TIB*)NtCurrentTeb())->StackBase;
	int found = 0;
	for (int i = 1; i < 64 && found < 5 && (stack + i) < stackTop; i++)
	{
		uint32_t v = stack[i];
		if (v < 0x401000 || v > 0xB00000) continue;
		const uint8_t* p = (const uint8_t*)v;
		if (p[-5] == 0xE8 || p[-6] == 0xFF || p[-2] == 0xFF) { char t[12]; sprintf_s(t, "%x ", v); strcat_s(callers, t); found++; }
	}
	spd::log()->info("[SeQueue] frame {} (prev {}) bank {} cue {:#x} | caller {:x} | via {}", frame, prev, bank, cue, ret, callers);
}

static void __declspec(naked) SeQueueTrace_Stub()
{
	__asm
	{
		pushad
		pushfd
		lea eax, [esp + 0x24]
		push eax
		call SeQueueTrace_Log
		add esp, 4
		popfd
		popad
		jmp dword ptr[SeQueueTrace_target]
	}
}

static void SeQueueTrace_Install()
{
	// HitSoundOnce already looked up the queue function's thunk (installed before this) and keeps the original address
	uint8_t* thunk = (uint8_t*)HitSoundOnce<0>::orig;
	if (!thunk || thunk[0] != 0xE9)
	{
		spd::log()->info("{} -> thunk not available", __FUNCTION__);
		return;
	}
	SeQueueTrace_target = (uint8_t*)injector::GetBranchDestination(thunk).as_int();
	injector::MakeJMP(thunk, SeQueueTrace_Stub, true);
	spd::log()->info("{} -> sound queue trace applied", __FUNCTION__);
}

// Debug: animation event test (thunk 0x40848b -> 0x5b9870, 37 callers). Logs every call that returns true.
typedef int(__cdecl* EventTest_t)(uint32_t a1, uint32_t a2);
static EventTest_t EventTest_orig = nullptr;

static int __cdecl EventTest_Hook(uint32_t a1, uint32_t a2)
{
	int r = EventTest_orig(a1, a2);

	static int s_logged = 0;
	if (r && re4t::cfg->bVerboseLog && s_logged < 3000)
	{
		s_logged++;
		float f1; memcpy(&f1, &a1, 4);
		float seq = -1, mot = -1;
		if (cPlayer* player = PlayerPtr())
		{
			mot = player->Motion_1D8.Mot_frame_24;
			seq = player->Motion_1D8.Seq_frame_B8;
		}
		char extra[160] = "";
		if (a1 > 0x10000 && !IsBadReadPtr((void*)(a1 + 0x90), 0x10))
		{
			const uint32_t* q = (const uint32_t*)(a1 + 0x90);
			float f[4]; memcpy(f, q, 16);
			sprintf_s(extra, "obj+0x90: %.3f %.3f %.3f %.3f", f[0], f[1], f[2], f[3]);
		}
		spd::log()->info("[EventTest] frame {} | caller {:x} | a1 {:#x} ({:.3f}) a2 {:#x} -> {} | player mot {:.2f} seq {:.2f} | {}",
			GlobalPtr()->frameCounter_530C, (uint32_t)_ReturnAddress(), a1, f1, a2, r, mot, seq, extra);
	}
	return r;
}

static void EventTest_Install()
{
	auto pattern = hook::pattern("55 8B EC 51 56 8B 75 08 8D 45 08 50 8D 8E 94 00 00 00 51");
	if (pattern.count_hint(1).empty())
	{
		spd::log()->info("{} -> pattern not found", __FUNCTION__);
		return;
	}

	uint8_t* func = pattern.get(0).get<uint8_t>(0);
	uint8_t* tramp = (uint8_t*)VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	if (!tramp)
		return;

	memcpy(tramp, func, 5); // push ebp / mov ebp,esp / push ecx / push esi
	tramp[5] = 0xE9;
	*(int32_t*)(tramp + 6) = int32_t((func + 5) - (tramp + 10));
	EventTest_orig = (EventTest_t)tramp;
	injector::MakeJMP(func, EventTest_Hook, true);
	spd::log()->info("{} -> animation event test logging applied at {:p}", __FUNCTION__, (void*)func);
}

// Door entity (cEmDoor, em id 0x51): kicking or opening a door.
// The door's routines turn it by a fixed step per tick (pi/7 or pi/6 towards the target) and then settle it with a
// per-tick ease (0.3 of the remaining angle) over fixed tick counts (20 ticks, plus short waits of 7, 2 and 1 ticks).
// None of that was scaled for the frame rate, so at 60 FPS the swing and settle took half as long as at 30 FPS, and at 120
// FPS a quarter as long (the door seemed to jump from barely open to fully open).
struct DoorSwingStep_pi7
{
	void operator()(injector::reg_pack&)
	{
		float step = 0.4487989545f; // pi / 7
		if (re4t::cfg->bFixMovingGeometrySpeed)
			step *= GlobalPtr()->deltaTime_70;
		_asm {fld step}
	}
};

struct DoorSwingStep_pi6
{
	void operator()(injector::reg_pack&)
	{
		float step = 0.5235987902f; // pi / 6
		if (re4t::cfg->bFixMovingGeometrySpeed)
			step *= GlobalPtr()->deltaTime_70;
		_asm {fld step}
	}
};

struct DoorEase
{
	void operator()(injector::reg_pack&)
	{
		double factor = 0.3;
		if (re4t::cfg->bFixMovingGeometrySpeed)
			factor = 1.0 - std::pow(1.0 - factor, (double)GlobalPtr()->deltaTime_70);
		_asm {fmul factor}
	}
};

template<uint32_t Offset, int Ticks>
struct DoorTimerInit
{
	void operator()(injector::reg_pack& regs)
	{
		int ticks = Ticks;
		if (re4t::cfg->bFixMovingGeometrySpeed)
		{
			float dt = GlobalPtr()->deltaTime_70;
			if (dt > 0.0f)
				ticks = int(float(Ticks) / dt + 0.5f);
		}
		*(int*)(regs.esi + Offset) = ticks;
	}
};

template<typename Hook>
static int DoorHookAll(const char* pat, size_t len, uintptr_t lo, uintptr_t hi)
{
	int n = 0;
	auto pattern = hook::pattern(pat);
	for (size_t i = 0; i < pattern.size(); i++)
	{
		uintptr_t addr = (uintptr_t)pattern.get(i).get<uint8_t>(0);
		if (addr < lo || addr > hi)
			continue;
		injector::MakeInline<Hook>(addr, addr + len);
		n++;
	}
	return n;
}

static void DoorSpeedFix()
{
	// Anchor: the swing's pi/7 step load. The door routines span about 0x5C4F80 - 0x5CC400, with this at 0x5CAC38
	auto anchorPat = hook::pattern("D9 05 ? ? ? ? D9 1C 24 83 EC 08 D9 45 EC D9 5C 24 04 D9 86 A4 00 00 00");
	if (anchorPat.size() != 1)
	{
		spd::log()->error("{} -> anchor pattern found {} times, not patching", __FUNCTION__, anchorPat.size());
		return;
	}
	const uintptr_t anchor = (uintptr_t)anchorPat.get_first<uint8_t>(0);
	const uintptr_t lo = anchor - 0x5CB8 - 0x10;
	const uintptr_t hi = anchor + 0x17C8 + 0x10;

	int nStep = 0, nEase = 0, nTimer = 0;

	injector::MakeInline<DoorSwingStep_pi7>(anchor, anchor + 6);
	nStep++;

	auto pi6 = hook::pattern("D9 5D EC D9 05 B0 DA B0 00 EB");
	if (pi6.size() == 1)
	{
		injector::MakeInline<DoorSwingStep_pi6>(pi6.get_first<uint8_t>(3), pi6.get_first<uint8_t>(9));
		nStep++;
	}

	nEase += DoorHookAll<DoorEase>("DC 0D 08 E8 B0 00", 6, lo, hi);

	nTimer += DoorHookAll<DoorTimerInit<0x40C, 20>>("C7 86 0C 04 00 00 14 00 00 00", 10, lo, hi);
	nTimer += DoorHookAll<DoorTimerInit<0x40C, 7>>("C7 86 0C 04 00 00 07 00 00 00", 10, lo, hi);
	nTimer += DoorHookAll<DoorTimerInit<0x40C, 2>>("C7 86 0C 04 00 00 02 00 00 00", 10, lo, hi);
	nTimer += DoorHookAll<DoorTimerInit<0x410, 1>>("C7 86 10 04 00 00 01 00 00 00", 10, lo, hi);

	spd::log()->info("{} -> door speed fix applied ({} swing steps, {} eases, {} timers)", __FUNCTION__, nStep, nEase, nTimer);
}

// Sound request queue consumer hook (replaces the allocator hook above, which could not tell sounds apart).
// Each tick the game plays and clears every request queued that tick. At 120 FPS an animation event finds its frame on
// several ticks in a row, so the same sound (same bank and cue) is queued again on the next 1-3 ticks. Drop a request
// only if the same sound from the same emitter (see below) was played less than one animation frame (fps/30 ticks) ago on an EARLIER tick.
// Different sounds, and the same sound queued several times on the same tick, always play.
static void(__cdecl* SeConsume_orig)(uint8_t* entry) = nullptr;

// Recently played requests, as a hash of the whole 0x2C byte queue entry, and which tick they played on
struct SeConsumeRecord
{
	uint32_t hash = 0;
	uint32_t bankCue = 0;
	uint32_t frame = 0;
};
static SeConsumeRecord s_seConsumeRing[256];
static uint32_t s_seConsumeRingPos = 0;

// Trace only (VerboseLog): logs every sound request as it is played, with the sound ids, to see what repeats per tick.
static void __cdecl SeConsume_Hook(uint8_t* entry)
{
	static int s_logged = 0;
	if (re4t::cfg->bVerboseLog && entry && s_logged < 6000)
	{
		s_logged++;
		spd::log()->info("[SePlayed] frame {} bank {} cue {:#x} emitter {:#010x} param {:#x}", (uint32_t)GlobalPtr()->frameCounter_530C,
			*(uint16_t*)(entry + 8), *(uint16_t*)(entry + 0xA), *(uint32_t*)(entry + 16), *(uint32_t*)(entry + 12));
	}
	SeConsume_orig(entry);
}

static void SeConsume_Install()
{
	// push esi / call SePlay / add esp,4 / xor ecx,ecx / mov [esi],cx / inc edi / cmp edi,40h / jl
	auto pattern = hook::pattern("56 E8 ? ? ? ? 83 C4 04 33 C9 66 89 0E 47 83 FF 40 7C");
	if (pattern.size() != 1)
	{
		spd::log()->error("{} -> pattern found {} times, not patching", __FUNCTION__, pattern.size());
		return;
	}

	uint8_t* call = pattern.get_first<uint8_t>(1);
	ReadCall(call, SeConsume_orig);
	InjectHook(call, SeConsume_Hook);
	spd::log()->info("{} -> sound request consume hook applied", __FUNCTION__);
}

static void SePlay_InstallTrace()
{
	auto pattern = hook::pattern("55 8B EC 83 EC 30 A1 ? ? ? ? 33 C5 89 45 FC 56 8B 75 08 8B 46 04");
	if (pattern.count_hint(1).empty())
		return;

	uint8_t* func = pattern.get(0).get<uint8_t>(0);

	// Trampoline: the 6 bytes we overwrite (push ebp / mov ebp,esp / sub esp,30h), then a jump back after them
	SePlay_trampoline = (uint8_t*)VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	if (!SePlay_trampoline)
		return;
	memcpy(SePlay_trampoline, func, 6);
	SePlay_trampoline[6] = 0xE9;
	*(int32_t*)(SePlay_trampoline + 7) = int32_t((func + 6) - (SePlay_trampoline + 11));

	injector::MakeJMP(func, SePlay_Stub, true);

	spd::log()->info("{} -> sound effect trace installed", __FUNCTION__);

	// SeCall: push ebp / mov ebp,esp / push esi / push 58h
	auto pattern2 = hook::pattern("55 8B EC 56 6A 58 68 ? ? ? ? E8 ? ? ? ? 66 8B 45 08 8B 4D 0C");
	if (!pattern2.count_hint(1).empty())
	{
		uint8_t* func2 = pattern2.get(0).get<uint8_t>(0);
		SeCall_trampoline = (uint8_t*)VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
		if (SeCall_trampoline)
		{
			memcpy(SeCall_trampoline, func2, 6);
			SeCall_trampoline[6] = 0xE9;
			*(int32_t*)(SeCall_trampoline + 7) = int32_t((func2 + 6) - (SeCall_trampoline + 11));
			injector::MakeJMP(func2, SeCall_Stub, true);
			spd::log()->info("{} -> sound request trace installed", __FUNCTION__);
		}
	}

}

// Dead enemy dissolve (the sink): every tick the body is moved down by a fixed 6.0 and its fade is lowered by a fixed
// amount, while the timers around them already use deltaTime. The sink then lasts the right time but goes 2x (60) and
// 4x (120) too far, which also shows on slopes. Every enemy type has its own copy of this code. Each "fsubl [constant]"
// is pointed at a copy of the constant that gets multiplied by deltaTime every frame.
struct CorpseConst
{
	uint32_t origAddr;
	double base;
	double scaled;
};
static CorpseConst s_corpseConsts[16];
static int s_corpseConstCount = 0;

void CorpseSinkFix_Update()
{
	const double dt = GlobalPtr()->deltaTime_70;
	for (int i = 0; i < s_corpseConstCount; i++)
		s_corpseConsts[i].scaled = s_corpseConsts[i].base * dt;
}

static int CorpseSinkFix_Patch(const char* name, const char* pattern, int operandOffset)
{
	auto pat = hook::pattern(pattern);
	int patched = 0;
	for (size_t i = 0; i < pat.size(); i++)
	{
		uint8_t* operand = pat.get(i).get<uint8_t>(operandOffset);
		const uint32_t orig = *(uint32_t*)operand;

		CorpseConst* c = nullptr;
		for (int k = 0; k < s_corpseConstCount; k++)
			if (s_corpseConsts[k].origAddr == orig)
				c = &s_corpseConsts[k];
		if (!c)
		{
			if (s_corpseConstCount >= 16)
				continue;
			c = &s_corpseConsts[s_corpseConstCount++];
			c->origAddr = orig;
			c->base = *(const double*)(uintptr_t)orig;
			c->scaled = c->base;
		}

		injector::WriteMemory<uint32_t>(operand, (uint32_t)(uintptr_t)&c->scaled, true);
		patched++;
	}
	spd::log()->info("{} -> {}: {} site(s) scaled by deltaTime", __FUNCTION__, name, patched);
	return patched;
}

static void CorpseSinkFix()
{
	// y -= 6.0 ; (flds 0x98(%esi) ; fsubl [6.0] ; fstps 0x98(%esi))
	CorpseSinkFix_Patch("corpse sink", "D9 86 98 00 00 00 DC 25 18 E5 B0 00 D9 9E 98 00 00 00", 8);
	// fade -= amount ; (fsubl [amount] ; fstps 8(%ebp) ; flds 8(%ebp) ; fsts fade(%esi) ; fcompl [0.1])
	CorpseSinkFix_Patch("corpse fade", "DC 25 ? ? ? ? D9 5D 08 D9 45 08 D9 96 ? ? ? ? DC 1D 18 D7 B0 00", 2);
}

// Enemy slope/ground physics (sub-function of the enemy update, called once per tick for every enemy). It smooths several
// values with fixed per-tick factors (x * 0.9 + y * 0.1 and similar) and adds the result to the body position, so at 60
// and 120 FPS bodies and ragdolls slide down slopes 4x to 16x too far. Run it once per 30 FPS step like the game does at 30.
static void(__fastcall* EmSlopeMove_orig)(void* thisPtr, void* edx) = nullptr;

static void __fastcall EmSlopeMove_Hook(void* thisPtr, void* edx)
{
	const int interval = CurrentFrameRate() / 30;
	if (interval > 1 && (GlobalPtr()->frameCounter_530C % interval) != 0)
		return;

	// The routine counts a timer down by deltaTime_70 on every call (the slide stops when the timer reaches 0). Since it now runs only
	// once per 30 FPS step, give it the whole step as its delta time, or the timer runs 2x/4x too slowly and bodies slide too long.
	const float savedDelta = GlobalPtr()->deltaTime_70;
	if (interval > 1)
		GlobalPtr()->deltaTime_70 = savedDelta * interval;
	EmSlopeMove_orig(thisPtr, edx);
	GlobalPtr()->deltaTime_70 = savedDelta;
}

static void EmSlopeMoveFix()
{
	auto pattern = hook::pattern("E8 ? ? ? ? E8 ? ? ? ? 8B CE E8 ? ? ? ? 8B CE E8 ? ? ? ? 8B CE E8 ? ? ? ? E8");
	if (pattern.size() != 1)
	{
		spd::log()->info("{} -> enemy slope physics fix NOT applied (pattern matches: {})", __FUNCTION__, pattern.size());
		return;
	}

	uint8_t* call = pattern.get(0).get<uint8_t>(12);
	// the call goes straight to the function (not through a jump thunk)
	EmSlopeMove_orig = (void(__fastcall*)(void*, void*))injector::GetBranchDestination(call).as_int();
	InjectHook(call, EmSlopeMove_Hook, HookType::Call);
	spd::log()->info("{} -> enemy slope physics runs once per 30 FPS step", __FUNCTION__);
}

void re4t::init::FrameRateFixes()
{
	// Fix the speed of falling items
	{
		// Treasure (emItem_R1_Drop) (Items from bird nests are handled by another function that already has deltaTime_70 applied to it)
		{
			auto pattern = hook::pattern("DC 25 ? ? ? ? 6A ? 83 EC ? 8D BE ? ? ? ? D9 9E ? ? ? ? B9");
			struct emItem_R1_Drop_hook
			{
				void operator()(injector::reg_pack& regs)
				{
					double vanillaSub = 10.0;
					
					if (re4t::cfg->bFixFallingItemsSpeed)
					{
						double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;

						// How many frames to wait until newSub is subtracted from pEm->Spd_62C.y.
						// On 30 fps, subtract every frame. On 60 fps, subtract every two frames, etc.
						int interval = (int)std::round(CurrentFrameRate() / 30);

						// Interval must be at least 1
						if (interval < 1)
							interval = 1;

						// Only apply the speed changes if the frame interval has passed
						if (GlobalPtr()->frameCounter_530C % interval == 0)
						{
							_asm {fsub newSub}
						}
					}
					else
					{
						_asm {fsub vanillaSub}
					}
				}
			}; injector::MakeInline<emItem_R1_Drop_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));
		}

		// Falling door locks (cObj12::fallMove, might affect a few other falling things too)
		{
			// Ajust the speed of the Y axis
			auto pattern = hook::pattern("DC 25 ? ? ? ? 50 8D 56 ? 52 50 D9 1E E8 ? ? ? ? C7 46");
			struct cObj12__fallMove_hook
			{
				void operator()(injector::reg_pack& regs)
				{
					double vanillaSub = 20.0;

					if (re4t::cfg->bFixFallingItemsSpeed)
					{
						double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;

						int interval = (int)std::round(CurrentFrameRate() / 30);

						// Interval must be at least 1
						if (interval < 1)
							interval = 1;

						// Only apply the speed changes if the frame interval has passed
						if (GlobalPtr()->frameCounter_530C % interval == 0)
						{
							_asm {fsub newSub}
						}
					}
					else
					{
						_asm {fsub vanillaSub}
					}
				}
			}; injector::MakeInline<cObj12__fallMove_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

			// Ajust the speed of all axis. Seems to be indepent from the calculation above.
			struct cObj12__setFall_hook
			{
				void operator()(injector::reg_pack& regs)
				{
					double vanillaMulti = 10.0;

					if (re4t::cfg->bFixFallingItemsSpeed)
					{
						double newMulti = GlobalPtr()->deltaTime_70 * vanillaMulti;
						_asm {fmul newMulti}
					}
					else
					{
						_asm {fmul vanillaMulti}
					}
				}
			}; 
			
			// First 3
			pattern = hook::pattern("DC 0D ? ? ? ? E8 ? ? ? ? 66 89 87");
			pattern.count(3).for_each_result([&](hook::pattern_match match) {
				injector::MakeInline<cObj12__setFall_hook>(match.get<uint32_t>(0), match.get<uint32_t>(6));
			});

			// 4, 5
			pattern = hook::pattern("DC 0D ? ? ? ? E8 ? ? ? ? 8B ? ? 66 89 ? ? E8 ? ? ? ? D8");
			pattern.count(2).for_each_result([&](hook::pattern_match match) {
				injector::MakeInline<cObj12__setFall_hook>(match.get<uint32_t>(0), match.get<uint32_t>(6));
			});

			// Last
			pattern = hook::pattern("DC 0D ? ? ? ? E8 ? ? ? ? 8D 54 76");
			injector::MakeInline<cObj12__setFall_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));
		}
	}

	// Fix the speed of opening drawers/boxes/cabinets/etc
	{
		// r104_openShelf_main, r129_openShelf_main_mb, r12a_openShelf_main_mb
		auto pattern = hook::pattern("DC 35 ? ? ? ? 6A ? 6A ? 6A ? 6A ? 6A ? 6A ? D9 5D ? E8 ? ? ? ? 83 C4 ? BF ? ? ? ? EB");
		struct r104_r129_r12a_openShelf_main_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaDiv = 30.0;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newDiv = vanillaDiv / GlobalPtr()->deltaTime_70;
					_asm {fdiv newDiv}
				}
				else
				{
					_asm {fdiv vanillaDiv}
				}
			}
		};

		pattern.count(3).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r104_r129_r12a_openShelf_main_hook>(match.get<uint32_t>(0), match.get<uint32_t>(6));
		});

		pattern = hook::pattern("E8 ? ? ? ? 83 C4 04 4F 75 DE 5F 5E 8B E5 5D C3");
		struct r104_r129_r12a_openShelf_main_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					// The dec asm instruction later will set up the flag to get out of the loop when regs.edi is decreased to 0.
					// We replace the timer here with our own float, and when the loop should end, we make regs.edi "1", so the dec
					// instruction gets us out of the loop.
					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.edi = 1;
					}
					else
					{
						regs.edi = 30;
					}
				}
			}
		};

		pattern.count(3).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r104_r129_r12a_openShelf_main_hook_new_timer>(match.get<uint32_t>(0), match.get<uint32_t>(5));
		});

		// r106_openShelf_main, r128_openShelf_main_mb, r507_openShelf_main_mb
		pattern = hook::pattern("DD 05 ? ? ? ? 6A ? DC F9 6A ? 6A ? 6A ? 6A ? 6A ? D9 C9 D9");
		struct r106_r128_r507_openShelf_main_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = 30.0;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newNum = vanillaNum / GlobalPtr()->deltaTime_70;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		};

		pattern.count(3).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r106_r128_r507_openShelf_main_hook>(match.get<uint32_t>(0), match.get<uint32_t>(6));
		});

		pattern = hook::pattern("D9 45 ? D8 80 ? ? ? ? D9 98 ? ? ? ? E8 ? ? ? ? 83 C4 ? 4B 75 ? 5B 5F");
		struct r106_r128_r507_openShelf_main_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.ebx = 1;
					}
					else
					{
						regs.ebx = 30;
					}
				}
			}
		};

		pattern.count(3).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r106_r128_r507_openShelf_main_hook_new_timer>(match.get<uint32_t>(15), match.get<uint32_t>(20));
		});

		// r20d_openShelf_main
		pattern = hook::pattern("DC 25 ? ? ? ? D9 98 ? ? ? ? 8B 87");
		struct r20d_openShelf_main_hook_pos
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaSub = 0.07400000095367432;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;
					_asm {fsub newSub}
				}
				else
				{
					_asm {fsub vanillaSub}
				}
			}
		}; injector::MakeInline<r20d_openShelf_main_hook_pos>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		struct r20d_openShelf_main_hook_neg
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaSub = -0.07400000095367432;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;
					_asm {fsub newSub}
				}
				else
				{
					_asm {fsub vanillaSub}
				}
			}
		}; injector::MakeInline<r20d_openShelf_main_hook_neg>(pattern.count(1).get(0).get<uint32_t>(24), pattern.count(1).get(0).get<uint32_t>(30));

		struct r20d_openShelf_main_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.ebx = 1;
					}
					else
					{
						regs.ebx = 30;
					}
				}
			}
		}; injector::MakeInline<r20d_openShelf_main_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(36), pattern.count(1).get(0).get<uint32_t>(41));

		// r20e_openShelf_main
		pattern = hook::pattern("DD 05 ? ? ? ? D9 80 ? ? ? ? 6A 01 D8 C1 D9 98");
		struct r20e_openShelf_main_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = 0.07400000095367432;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newNum = GlobalPtr()->deltaTime_70 * vanillaNum;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		}; injector::MakeInline<r20e_openShelf_main_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		struct r20e_openShelf_main_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.ebx = 1;
					}
					else
					{
						regs.ebx = 30;
					}
				}
			}
		}; injector::MakeInline<r20e_openShelf_main_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(40), pattern.count(1).get(0).get<uint32_t>(45));

		// r104_openBox_main, r129_openBox_main_mb, r12a_openBox_main_mb, r200_openBox_main, r22e_openBox_main_mb
		pattern = hook::pattern("DC 05 ? ? ? ? D9 98 ? ? ? ? E8 ? ? ? ? 83 C4 ? 4F 75 ? 5F 5E 5D C3");
		struct r104_r129_r12a_r200_r22e_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaAdd = 0.05666666850447655;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newAdd = GlobalPtr()->deltaTime_70 * vanillaAdd;
					_asm {fadd newAdd}
				}
				else
				{
					_asm {fadd vanillaAdd}
				}
			}
		};

		struct r104_r129_r12a_r200_r22e_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.edi = 1;
					}
					else
					{
						regs.edi = 30;
					}
				}
			}
		};

		pattern.count(5).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r104_r129_r12a_r200_r22e_hook>(match.get<uint32_t>(0), match.get<uint32_t>(6));
			injector::MakeInline<r104_r129_r12a_r200_r22e_hook_new_timer>(match.get<uint32_t>(12), match.get<uint32_t>(17));
		});

		// r202_openBox_main, r20e_openBox_main
		pattern = hook::pattern("D9 05 ? ? ? ? 57 51 8D 45 ? D9 1C ? 50 8D 4D");
		struct r202_r20e_openBox_main_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = 0.033333335;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newNum = GlobalPtr()->deltaTime_70 * vanillaNum;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		}; injector::MakeInline<r202_r20e_openBox_main_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("D9 05 ? ? ? ? 57 51 8D 55 ? D9 1C ? 52 8D 45"); // r20e_openBox_main
		injector::MakeInline<r202_r20e_openBox_main_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("E8 ? ? ? ? 83 C4 10 4F 75 DD 5F 8B 4D FC 33 CD 5E E8 ? ? ? ? 8B E5 5D C3");
		struct r202_r20e_openBox_main_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.edi = 1;
					}
					else
					{
						regs.edi = 30;
					}
				}
			}
		}; 

		pattern.count(2).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r202_r20e_openBox_main_hook_new_timer>(match.get<uint32_t>(0), match.get<uint32_t>(5));
		});

		// r326_openBox_main, r51b_openBox_main_mb
		pattern = hook::pattern("D9 05 ? ? ? ? 51 8D 45 ? D9 1C ? 50 8D 4D ? 51 E8 ? ? ? ? D9 05 ? ? ? ? 83 C4");
		struct r326_r51b_openBox_main_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = 0.033333335;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newNum = GlobalPtr()->deltaTime_70 * vanillaNum;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		};
		
		pattern.count(2).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r326_r51b_openBox_main_hook>(match.get<uint32_t>(0), match.get<uint32_t>(6));
			injector::MakeInline<r326_r51b_openBox_main_hook>(match.get<uint32_t>(23), match.get<uint32_t>(29));
		});

		pattern = hook::pattern("E8 ? ? ? ? 83 C4 04 FF 4D C8 75 9F 8B 4D FC 5F 5E 33 CD 5B E8 ? ? ? ? 8B E5 5D C3");
		struct r326_r51b_openBox_main_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						*(uint32_t*)(regs.ebp - 0x38) = 1;
					}
					else
					{
						*(uint32_t*)(regs.ebp - 0x38) = 30;
					}
				}
			}
		};

		pattern.count(2).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r326_r51b_openBox_main_hook_new_timer>(match.get<uint32_t>(0), match.get<uint32_t>(5));
		});

		// r20d_openDrawer_main 
		pattern = hook::pattern("D9 05 ? ? ? ? 53 51 8D 45 ? D9 1C ? 50 8D 4D");
		struct r20d_openDrawer_main_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = 0.033333335;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newNum = GlobalPtr()->deltaTime_70 * vanillaNum;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		}; injector::MakeInline<r20d_openDrawer_main_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("E8 ? ? ? ? 83 C4 04 4B 75 CD 5B 8B 4D FC 5F 33 CD 5E E8 ? ? ? ? 8B E5");
		struct r20d_openDrawer_main_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.ebx = 1;
					}
					else
					{
						regs.ebx = 30;
					}
				}
			}
		}; injector::MakeInline<r20d_openDrawer_main_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));

		// r107_openKiln_main
		pattern = hook::pattern("DC 35 ? ? ? ? 6A ? 6A ? 6A ? 6A ? 6A ? 6A ? D9");
		struct r107_openKiln_main_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaDiv = 30.0;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newDiv = vanillaDiv / GlobalPtr()->deltaTime_70;
					_asm {fdiv newDiv}
				}
				else
				{
					_asm {fdiv vanillaDiv}
				}
			}
		}; injector::MakeInline<r107_openKiln_main_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("8B 87 ? ? ? ? D8 80 ? ? ? ? D9 98 ? ? ? ? E8 ? ? ? ? 83 C4 ? 4B 75 ? 5B");
		struct r107_openKiln_main_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.ebx = 1;
					}
					else
					{
						regs.ebx = 30;
					}
				}
			}
		}; injector::MakeInline<r107_openKiln_main_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(18), pattern.count(1).get(0).get<uint32_t>(23));

		// r315_TanaOpen, r515_TanaOpen
		pattern = hook::pattern("D9 05 ? ? ? ? 83 C4 ? D9 5D ? 83 FE ? 75 ? D9 05 ? ? ? ? D9 5D ? BF");
		struct r315_r515_TanaOpen_hook_1_pos
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = 26.666666;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newNum = GlobalPtr()->deltaTime_70 * vanillaNum;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		};

		struct r315_r515_TanaOpen_hook_1_neg
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = -26.666666;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newNum = GlobalPtr()->deltaTime_70 * vanillaNum;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		};

		pattern.count(2).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r315_r515_TanaOpen_hook_1_pos>(match.get<uint32_t>(0), match.get<uint32_t>(6));
			injector::MakeInline<r315_r515_TanaOpen_hook_1_neg>(match.get<uint32_t>(17), match.get<uint32_t>(23));
		});

		pattern = hook::pattern("E8 ? ? ? ? 83 C4 08 4F 75 DE 5F 5E 5D C3");
		struct r315_r515_TanaOpen_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.edi = 1;
					}
					else
					{
						regs.edi = 30;
					}
				}
			}
		};

		pattern.count(2).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r315_r515_TanaOpen_hook_new_timer>(match.get<uint32_t>(0), match.get<uint32_t>(5));
		});

		// sub_7B49E0 (secret compartment in r50f's box)
		pattern = hook::pattern("DC 25 ? ? ? ? D9 9E ? ? ? ? 6A ? E8 ? ? ? ? 83");
		struct sub_7B49E0_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaSub = 0.05166666582226753;

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;
					_asm {fsub newSub}
				}
				else
				{
					_asm {fsub vanillaSub}
				}
			}
		}; injector::MakeInline<sub_7B49E0_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		struct sub_7B49E0_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixCompartmentsOpeningSpeed)
				{
					// Set up new timer
					static float timer = 30.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 30.0f; // Reset timer
						regs.edi = 1;
					}
					else
					{
						regs.edi = 30;
					}
				}
			}
		}; injector::MakeInline<sub_7B49E0_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(14), pattern.count(1).get(0).get<uint32_t>(19));

		// OpenBoxMain
		pattern = hook::pattern("E8 ? ? ? ? 83 C4 18 5D E9 ? ? ? ? 3D ? ? ? ? 75 1A 6A FF 6A 36");
		ReadCall(injector::GetBranchDestination(pattern.count(1).get(0).get<uint32_t>(0)).as_int(), OpenBoxMain_orig);
		InjectHook(injector::GetBranchDestination(pattern.count(1).get(0).get<uint32_t>(0)).as_int(), OpenBoxMain_hook, HookType::Jump);
	}

	// Walls/etc/etc
	{
		// r20d_moveWall
		auto pattern = hook::pattern("DC 35 ? ? ? ? 6A ? D9 5D ? E8 ? ? ? ? 83 C4 ? A3");
		struct r20d_moveWall_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaDiv = 90.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newDiv = vanillaDiv / GlobalPtr()->deltaTime_70;
					_asm {fdiv newDiv}
				}
				else
				{
					_asm {fdiv vanillaDiv}
				}
			}
		}; injector::MakeInline<r20d_moveWall_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("E8 ? ? ? ? 83 C4 04 47 89 7D E8");
		struct r20d_moveWall_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					// Set up new timer
					static float timer = 0.0f;

					if (timer < 90.0f)
					{
						timer += GlobalPtr()->deltaTime_70;
						regs.edi = 1;
					}
					else
					{
						timer = 0.0f; // Reset timer
						regs.edi = 91;
					}
				}
			}
		}; injector::MakeInline<r20d_moveWall_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));

		// r20e_moveCrestDoor
		pattern = hook::pattern("DC 05 ? ? ? ? D9 9E ? ? ? ? E8 ? ? ? ? 83 C4 04 4F 75 E1 A1");
		struct r20e_moveCrestDoor_opening_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaAdd = 40.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newAdd = GlobalPtr()->deltaTime_70 * vanillaAdd;
					_asm {fadd newAdd}
				}
				else
				{
					_asm {fadd vanillaAdd}
				}
			}
		}; injector::MakeInline<r20e_moveCrestDoor_opening_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		struct r20e_moveCrestDoor_opening_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					// Set up new timer
					static float timer = 75.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 75.0f; // Reset timer
						regs.edi = 1;
					}
					else
					{
						regs.edi = 75;
					}
				}
			}
		}; injector::MakeInline<r20e_moveCrestDoor_opening_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(12), pattern.count(1).get(0).get<uint32_t>(17));

		pattern = hook::pattern("DC 05 ? ? ? ? D9 5D ? D9 81 ? ? ? ? DE D9");
		struct r20e_moveCrestDoor_closing_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaAdd = 15.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newAdd = GlobalPtr()->deltaTime_70 * vanillaAdd;

					// Applying deltaTime twice was the only way I managed to make the 240fps speed match the 30fps one. Not sure why.
					newAdd *= GlobalPtr()->deltaTime_70;

					_asm {fadd newAdd}
				}
				else
				{
					_asm {fadd vanillaAdd}
				}
			}
		}; injector::MakeInline<r20e_moveCrestDoor_closing_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("DC 05 ? ? ? ? D9 5D ? D9 86 ? ? ? ? D9 81");
		injector::MakeInline<r20e_moveCrestDoor_closing_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		// r20e_moveArmorStatue
		pattern = hook::pattern("DD 05 ? ? ? ? 09 46 ? D8 F9 09 47");
		struct r20e_moveArmorStatue_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = 90.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newNum = vanillaNum / GlobalPtr()->deltaTime_70;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		}; injector::MakeInline<r20e_moveArmorStatue_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("E8 ? ? ? ? 83 C4 04 4B 75 CA 8B 96 ? ? ? ? D9 05 ? ? ? ? D9 92");
		struct r20e_moveArmorStatue_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					// Set up new timer
					static float timer = 90.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 90.0f; // Reset timer
						regs.ebx = 1;
					}
					else
					{
						regs.ebx = 90;
					}
				}
			}
		}; injector::MakeInline<r20e_moveArmorStatue_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));

		// r21b_DoorOpen
		pattern = hook::pattern("DC 25 ? ? ? ? D9 9E ? ? ? ? E8 ? ? ? ? D9 05 ? ? ? ? 83 C4 ? D8 96");
		struct r21b_DoorOpen_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaSub = 60.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;

					_asm {fsub newSub}
				}
				else
				{
					_asm {fsub vanillaSub}
				}
			}
		}; injector::MakeInline<r21b_DoorOpen_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		// r21b_GetDragonBall
		pattern = hook::pattern("DC 25 ? ? ? ? D9 1E E8 ? ? ? ? D9 05 ? ? ? ? 83 C4");
		struct r21b_GetDragonBall_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaSub = 50.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;

					_asm {fsub newSub}
				}
				else
				{
					_asm {fsub vanillaSub}
				}
			}
		}; injector::MakeInline<r21b_GetDragonBall_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		// R31bExecFallRoom
		pattern = hook::pattern("33 C5 89 45 ? 53 8B 5D ? 8B 04 9D");
		struct R31bExecFallRoom_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				// Code we overwrote
				regs.eax ^= regs.ebp;
				*(uint32_t*)(regs.ebp - 0x4) = regs.eax;

				// The speed of the falling room is passed as an argument to this function, so we just manipulate it at the start.
				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					*(float*)(regs.ebp + 0xC) *= GlobalPtr()->deltaTime_70;
				}
			}
		}; injector::MakeInline<R31bExecFallRoom_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));

		// cR31CDoor::close 
		pattern = hook::pattern("D9 05 ? ? ? ? 80 48 ? ? 8B 46 ? 80 48 ? ? D9 5E");
		struct cR31CDoor__close_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = -60.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newNum = GlobalPtr()->deltaTime_70 * vanillaNum;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		}; injector::MakeInline<cR31CDoor__close_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));	
		
		// r327_DoorOpen
		pattern = hook::pattern("DC 05 ? ? ? ? D9 9E ? ? ? ? E8 ? ? ? ? D9 05 ? ? ? ? 83 C4 ? D8 96");
		struct r327_DoorOpen_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaAdd = 40.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newAdd = GlobalPtr()->deltaTime_70 * vanillaAdd;
					_asm {fadd newAdd}
				}
				else
				{
					_asm {fadd vanillaAdd}
				}
			}
		}; injector::MakeInline<r327_DoorOpen_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		// r501_openCover_mb
		pattern = hook::pattern("DC 35 ? ? ? ? D9 5D ? D9 80 ? ? ? ? D9 C9 DC 0D ? ? ? ? DE E9 D9 98");
		struct r501_openCover_mb_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaDiv = 25.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newDiv = vanillaDiv / GlobalPtr()->deltaTime_70;
					_asm {fdiv newDiv}
				}
				else
				{
					_asm {fdiv vanillaDiv}
				}
			}
		}; injector::MakeInline<r501_openCover_mb_hook>(pattern.count(2).get(0).get<uint32_t>(0), pattern.count(2).get(0).get<uint32_t>(6));

		pattern = hook::pattern("E8 ? ? ? ? 83 C4 04 4F 75 DE 8B 86 ? ? ? ? D9");
		struct r501_openCover_mb_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					// Set up new timer
					static float timer = 25.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 25.0f; // Reset timer
						regs.edi = 1;
					}
					else
					{
						regs.edi = 25;
					}
				}
			}
		}; injector::MakeInline<r501_openCover_mb_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));

		// cR50fDoor::open
		pattern = hook::pattern("DC 05 ? ? ? ? D9 98 ? ? ? ? 8B 4E ? D9 46 ? D8 46 ? D9 81 ? ? ? ? D8 D9 DF E0 F6 C4 ? 75 ? D9 99 ? ? ? ? FE 46 ? 5E");
		struct cR50fDoor__open_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaAdd = 40.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newAdd = GlobalPtr()->deltaTime_70 * vanillaAdd;
					_asm {fadd newAdd}
				}
				else
				{
					_asm {fadd vanillaAdd}
				}
			}
		}; injector::MakeInline<cR50fDoor__open_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		// cR50fDoor::close
		pattern = hook::pattern("D9 05 ? ? ? ? 50 D9 5E 1C 6A 00 6A 00 05 ? ? ? ? 50 6A 26 E8");
		struct cR50fDoor__close_hook_1
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = -40.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newNum = GlobalPtr()->deltaTime_70 * vanillaNum;
					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		}; injector::MakeInline<cR50fDoor__close_hook_1>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("DC 25 ? ? ? ? D9 5D FC D9 45 FC D9 56 1C D8 80 ? ? ? ? D9 98");
		struct cR50fDoor__close_hook_2
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaSub = 10.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;

					int interval = (int)std::round(CurrentFrameRate() / 30);

					// Interval must be at least 1
					if (interval < 1)
						interval = 1;

					// Only apply the speed changes if the frame interval has passed
					if (GlobalPtr()->frameCounter_530C % interval == 0)
					{
						_asm {fsub newSub}
					}
				}
				else
				{
					_asm {fsub vanillaSub}
				}
			}
		}; injector::MakeInline<cR50fDoor__close_hook_2>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));
		
		// R50fExecCageMain_mb
		pattern = hook::pattern("DE CA D9 C9 DC 35 ? ? ? ? DE E9 D9 5D ? D9");
		struct R50fExecCageMain_mb_hook_1
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaDiv = 20.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newDiv = vanillaDiv / GlobalPtr()->deltaTime_70;
					_asm {fdiv newDiv}
				}
				else
				{
					_asm {fdiv vanillaDiv}
				}
			}
		}; 
		
		injector::MakeInline<R50fExecCageMain_mb_hook_1>(pattern.count(6).get(0).get<uint32_t>(4), pattern.count(6).get(0).get<uint32_t>(10));
		injector::MakeInline<R50fExecCageMain_mb_hook_1>(pattern.count(6).get(1).get<uint32_t>(4), pattern.count(6).get(1).get<uint32_t>(10));
		injector::MakeInline<R50fExecCageMain_mb_hook_1>(pattern.count(6).get(2).get<uint32_t>(4), pattern.count(6).get(2).get<uint32_t>(10));

		pattern = hook::pattern("89 75 ? 83 FE ? 0F 8C ? ? ? ? 8B 0D ? ? ? ? 6A");
		struct R50fExecCageMain_mb_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// Code we overwrote
				*(uint32_t*)(regs.ebp - 0x2C) = regs.esi;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					// Set up new timer
					static float timer = 0.0f;

					timer += GlobalPtr()->deltaTime_70;

					if (timer < 20.0f)
					{
						regs.ef |= (1 << regs.sign_flag); // The sign flag prevents the loop from breaking
					}
					else
					{
						timer = 0.0f; // Reset timer
					}
				}
				else if ((int)regs.esi < 20)
				{
					regs.ef |= (1 << regs.sign_flag);
				}
			}
		}; injector::MakeInline<R50fExecCageMain_mb_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		// r405_em_set (Door opening)
		pattern = hook::pattern("DC 05 ? ? ? ? 6A 01 D9 98 ? ? ? ? E8 ? ? ? ? 83 C4 08");
		struct r405_em_set_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaAdd = 120.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newAdd = GlobalPtr()->deltaTime_70 * vanillaAdd;
					_asm {fadd newAdd}
				}
				else
				{
					_asm {fadd vanillaAdd}
				}
			}
		}; injector::MakeInline<r405_em_set_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		struct r405_em_set_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					// Set up new timer
					static float timer = 25.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 25.0f; // Reset timer
						regs.esi = 1;
					}
					else
					{
						regs.esi = 25;
					}
				}
			}
		}; injector::MakeInline<r405_em_set_hook_new_timer>(pattern.count(1).get(0).get<uint32_t>(14), pattern.count(1).get(0).get<uint32_t>(19));

		// r502_OpenCloseCover, r108_openCover
		pattern = hook::pattern("DC 05 ? ? ? ? 8B 15 ? ? ? ? 83 C4 ? D9 5D ? D9 45");
		struct r108_r502_Cover_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaAdd = 10.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newAdd = GlobalPtr()->deltaTime_70 * vanillaAdd;
					_asm {fadd newAdd}
				}
				else
				{
					_asm {fadd vanillaAdd}
				}
			}
		};

		pattern.count(3).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<r108_r502_Cover_hook>(match.get<uint32_t>(0), match.get<uint32_t>(6));
		});

		// sub_7A32B0 (r502's gate)
		pattern = hook::pattern("DC 25 ? ? ? ? 68 ? ? ? ? D9 98 ? ? ? ? E8");
		struct sub_7A32B0_hook_1
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaSub = 132.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;

					_asm {fsub newSub}
				}
				else
				{
					_asm {fsub vanillaSub}
				}
			}
		}; injector::MakeInline<sub_7A32B0_hook_1>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("DC 05 ? ? ? ? 68 ? ? ? ? D9 98 ? ? ? ? E8");
		struct sub_7A32B0_hook_2
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaAdd = 132.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newAdd = GlobalPtr()->deltaTime_70 * vanillaAdd;
					_asm {fadd newAdd}
				}
				else
				{
					_asm {fadd vanillaAdd}
				}
			}
		}; injector::MakeInline<sub_7A32B0_hook_2>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("E8 ? ? ? ? 83 C4 ? 4E 75 ? 8B 0D ? ? ? ? 8B 91 ? ? ? ? 56 52 E8");
		struct sub_7A32B0_hook_new_timer
		{
			void operator()(injector::reg_pack& regs)
			{
				// code we replaced
				bio4::SceSleep(1);

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					// Set up new timer
					static float timer = 25.0f;

					timer -= GlobalPtr()->deltaTime_70;

					if (timer <= 0.0f)
					{
						timer = 25.0f; // Reset timer
						regs.esi = 1;
					}
					else
					{
						regs.esi = 25;
					}
				}
			}
		};

		pattern.count(2).for_each_result([&](hook::pattern_match match) {
			injector::MakeInline<sub_7A32B0_hook_new_timer>(match.get<uint32_t>(0), match.get<uint32_t>(5));
		});

		// r305_ShutterCtrl
		pattern = hook::pattern("B9 ? ? ? ? F7 F9 C7 45 ? ? ? ? ? 81 C2 ? ? ? ? 89");
		struct r305_ShutterCtrl_hook_1
		{
			void operator()(injector::reg_pack& regs)
			{
				int vanillaNum = 30;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					int newNum = CurrentFrameRate();

					regs.ecx = newNum;
				}
				else
				{
					regs.ecx = vanillaNum;
				}
			}
		}; injector::MakeInline<r305_ShutterCtrl_hook_1>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));

		pattern = hook::pattern("81 C2 ? ? ? ? 89 55 DC E9 ? ? ? ? 80 B9 ? ? ? ? ? 74 08 8B 81");
		struct r305_ShutterCtrl_hook_2
		{
			void operator()(injector::reg_pack& regs)
			{
				int vanillaAdd = 180;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					int newAdd = (int)std::round((float)vanillaAdd / GlobalPtr()->deltaTime_70);

					regs.edx += newAdd;
				}
				else
				{
					regs.edx += vanillaAdd;
				}
			}
		}; injector::MakeInline<r305_ShutterCtrl_hook_2>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		// cR305Shutter::open 
		pattern = hook::pattern("DC 05 ? ? ? ? D9 98 ? ? ? ? 8B 4E 04 D9 46 14");
		struct cR305Shutter__open_hook
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaAdd = 200.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newAdd = GlobalPtr()->deltaTime_70 * vanillaAdd;

					_asm {fadd newAdd}
				}
				else
				{
					_asm {fadd vanillaAdd}
				}
			}
		}; injector::MakeInline<cR305Shutter__open_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		// cR305Shutter::close
		pattern = hook::pattern("D9 05 ? ? ? ? 8B 46 30 D9 5E 18 6A 00 50 E8 ? ? ? ? 8B");
		struct cR305Shutter__close_hook_1
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaNum = -40.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newNum = GlobalPtr()->deltaTime_70 * vanillaNum;

					_asm {fld newNum}
				}
				else
				{
					_asm {fld vanillaNum}
				}
			}
		}; injector::MakeInline<cR305Shutter__close_hook_1>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));

		pattern = hook::pattern("DC 25 ? ? ? ? D9 5E ? D9 81 ? ? ? ? D9 46 ? DE D9 DF E0 F6 C4 ? 0F 85 ? ? ? ? D9 46 ? D9 99");
		struct cR305Shutter__close_hook_2
		{
			void operator()(injector::reg_pack& regs)
			{
				double vanillaSub = 40.0;

				if (re4t::cfg->bFixMovingGeometrySpeed)
				{
					double newSub = GlobalPtr()->deltaTime_70 * vanillaSub;

					int interval = (int)std::round(CurrentFrameRate() / 30);

					// Interval must be at least 1
					if (interval < 1)
						interval = 1;

					// Only apply the speed changes if the frame interval has passed
					if (GlobalPtr()->frameCounter_530C % interval == 0)
					{
						_asm {fsub newSub}
					}
				}
				else
				{
					_asm {fsub vanillaSub}
				}
			}
		}; injector::MakeInline<cR305Shutter__close_hook_2>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(6));
	}

	// Fix character backwards turning speed
	// (SmoothAnalogTurning in ControllerTweaks.cpp changes the pattern match counts here)
	// is pl_R1_Crouch even used in the game anywhere? I suspect it's leftover code from RE3.5
	{
		struct TurnSpeedSubtract
		{
			void operator()(injector::reg_pack& regs)
			{
				float cPlayer__SPEED_WALK_TURN = 0.04188790545f; // game calcs this on startup, always seems to be same value
				float newTurnSpeed = GlobalPtr()->deltaTime_70 * cPlayer__SPEED_WALK_TURN;

				if (re4t::cfg->bFixTurningSpeed)
					_asm {fsub newTurnSpeed}
				else
					_asm {fsub cPlayer__SPEED_WALK_TURN}
			}
		};

		auto pattern = hook::pattern("D8 25 ? ? ? ? D9 ? A4 00 00 00");

		// 0x766069 - pl_R1_Crouch
		// 0x7660b6 - pl_R1_Crouch
		// 0x766167 - pl_R1_Crouch
		// 0x7661b4 - pl_R1_Crouch
		for (int i = 0; i < 4; i++)
			injector::MakeInline<TurnSpeedSubtract>(pattern.count(4).get(i).get<uint32_t>(0), pattern.count(4).get(i).get<uint32_t>(6));

		struct TurnSpeedAdd
		{
			void operator()(injector::reg_pack& regs)
			{
				float cPlayer__SPEED_WALK_TURN = 0.04188790545f; // game calcs this on startup, always seems to be same value
				float newTurnSpeed = GlobalPtr()->deltaTime_70 * cPlayer__SPEED_WALK_TURN;

				if (re4t::cfg->bFixTurningSpeed)
					_asm {fadd newTurnSpeed}
				else
					_asm {fadd cPlayer__SPEED_WALK_TURN}
			}
		};

		pattern = hook::pattern("D8 05 ? ? ? ? D9 ? A4 00 00 00");

		// 0x76607b - pl_R1_Crouch
		// 0x7660a4 - pl_R1_Crouch
		// 0x766179 - pl_R1_Crouch
		// 0x7661a2 - pl_R1_Crouch
		for (int i = 0; i < 4; i++)
			injector::MakeInline<TurnSpeedAdd>(pattern.count(4).get(i).get<uint32_t>(0), pattern.count(4).get(i).get<uint32_t>(6));
	}

	// Mercenaries: fix doubling of the village stage's passive difficulty gain in 60fps NTSC mode
	{
		static float fMercsDeltaTimer = 0.0F;

		auto pattern = hook::pattern("A1 ? ? ? ? 80 ? ? 00 74 ? 6A 0E"); // R400Main());
		struct MercsModeFPSFix
		{
			void operator()(injector::reg_pack& regs)
			{
				fMercsDeltaTimer += GlobalPtr()->deltaTime_70;
				if (fMercsDeltaTimer >= 1.0F)
				{
					fMercsDeltaTimer -= 1.0F;
					regs.ef &= ~(1 << regs.zero_flag); // call j_GameAddPoint(LVADD_TIMECOUNT);
				}
				else
					regs.ef |= (1 << regs.zero_flag);
			}
		}; injector::MakeInline<MercsModeFPSFix>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(9));
	}

	// Copy delta-time related code from cSubChar::moveBust to cPlAshley::moveBust
	// Seems to make Ashley bust physics speed match between 30 & 60FPS
	{
		auto pattern = hook::pattern("57 E8 ? ? ? ? 8B 06 8B 50 0C 00 1D");

		// Hook struct
		struct AshleyBustFrametimeFix
		{
			void operator()(injector::reg_pack& regs)
			{
				if (re4t::cfg->bFixAshleyBustPhysics)
				{
					// Update ebx to make use of delta-time from pG+0x70
					// ebx is 18 or 20, so at 120FPS (dt 0.25) 18 would truncate to 4 instead of 4.5: keep the fraction between ticks
					static float carry = 0.0f;
					float ebx = float(regs.ebx) * GlobalPtr()->deltaTime_70 + carry;
					float whole = std::floor(ebx);
					carry = ebx - whole;
					regs.ebx = uint32_t(whole);
				}

				// Code that we overwrote
				regs.eax = *(uint32_t*)regs.esi;
				regs.edx = *(uint32_t*)(regs.eax + 0xC);
			}
		}; injector::MakeInline<AshleyBustFrametimeFix>(pattern.count(1).get(0).get<uint32_t>(6), pattern.count(1).get(0).get<uint32_t>(11));
	}

	// Workaround for lag spike when many models are first shown on screen
	// forces game to treat all models as on-screen for a single tick after loading
	// allowing game to process/cache whatever data was causing lag spike
	auto pattern = hook::pattern("8B 4F 08 50 8D 55 ? 52 89 4D ? E8 ? ? ? ?"); // AddOtModelPosRadius
	auto caller = pattern.count(2).get(1).get<uint8_t>(0xB);
	ReadCall(caller, collision_sphere_hexahedron);
	InjectHook(caller, collision_sphere_hexahedron_Hook, HookType::Call);

	pattern = hook::pattern("39 91 80 84 00 00 0F 85 ? ? ? ? E8 ? ? ? ?"); // gameStageInit
	caller = (uint8_t*)injector::GetBranchDestination(pattern.count(1).get(0).get<uint8_t>(0xC)).as_int();
	ReadCall(caller, NowLoadingOff);
	InjectHook(caller, NowLoadingOff_Hook, HookType::Jump);

	pattern = hook::pattern("D8 D1 DF E0 DD D9 F6 C4 41 75 ? D9 C0 D9 EE DA E9 DF E0 F6 C4 44 7A");

	struct ModelRenderDistHack
	{
		void operator()(injector::reg_pack& regs)
		{
			// original code we patched over...
			__asm
			{
				fcom st(1)
				fnstsw ax
				fstp st(1)
				mov ecx, [regs]
				mov[ecx]regs.eax, eax
			}
			// distance check skip
			if (ModelForceRenderAll_EndTick > GlobalPtr()->frameCounter_530C)
				regs.eax = 0x3125; // passes "test ah, 41h"
		}
	}; injector::MakeInline<ModelRenderDistHack>(pattern.count(2).get(1).get<uint8_t>(0), pattern.count(2).get(1).get<uint8_t>(6));

	// Menu/input hold-to-repeat timing for 120FPS
	{
		// Picks the code path used for repeating directional input: treat 120FPS like 60FPS
		auto pattern = hook::pattern("E8 ? ? ? ? 83 F8 3C 0F 85 ? ? ? ? 8B 95");
		InjectHook(pattern.count(1).get(0).get<uint8_t>(0), InputFrameRate_Hook, HookType::Call);

		// Initial repeat delay (in frames): 10 at 30FPS, 20 at 60FPS -> double it at 120FPS
		pattern = hook::pattern("80 E2 F6 80 C2 14 88 90 ? ? ? ?");
		uint8_t* store1 = pattern.count(1).get(0).get<uint8_t>(6);
		static uint32_t repeatTable1 = *(uint32_t*)(store1 + 2);
		struct RepeatDelay1
		{
			void operator()(injector::reg_pack& regs)
			{
				uint8_t val = regs.edx & 0xFF;
				if (GetGameVariableFrameRate() >= 120)
					val *= 2;
				*(uint8_t*)(repeatTable1 + regs.eax) = val;
			}
		}; injector::MakeInline<RepeatDelay1>(store1, store1 + 6);

		// Secondary repeat delay: 15 at 30FPS, 30 at 60FPS -> double it at 120FPS
		pattern = hook::pattern("24 F1 04 1E 88 81 ? ? ? ?");
		uint8_t* store2 = pattern.count(1).get(0).get<uint8_t>(4);
		static uint32_t repeatTable2 = *(uint32_t*)(store2 + 2);
		struct RepeatDelay2
		{
			void operator()(injector::reg_pack& regs)
			{
				uint8_t val = regs.eax & 0xFF;
				if (GetGameVariableFrameRate() >= 120)
					val *= 2;
				*(uint8_t*)(repeatTable2 + regs.ecx) = val;
			}
		}; injector::MakeInline<RepeatDelay2>(store2, store2 + 6);

		spd::log()->info("{} -> 120FPS menu input repeat timing applied", __FUNCTION__);
	}

	// Options screen: finds the current frame rate in a two entry table (60, 30) by flipping an index until it matches.
	// 120 is not in the table, so it would loop forever and freeze the game. Report 120 as 60 there.
	{
		auto pattern = hook::pattern("E8 ? ? ? ? 39 05 ? ? ? ? 74 ? 4E 83 E6 01 E8 ? ? ? ? 39 04 B5");
		if (pattern.size() == 1)
		{
			InjectHook(pattern.get(0).get<uint8_t>(0), InputFrameRate_Hook, HookType::Call);
			InjectHook(pattern.get(0).get<uint8_t>(17), InputFrameRate_Hook, HookType::Call);
			spd::log()->info("{} -> 120FPS options screen frame rate table lookup fix applied", __FUNCTION__);
		}
		else
			spd::log()->info("{} -> 120FPS options screen frame rate table lookup fix NOT applied (pattern not found)", __FUNCTION__);
	}

	CorpseSinkFix();
	EmSlopeMoveFix();
	HitSoundOnce_Install();
	AnimEventRepeatFix(); // replaces the old SeConsume_Install() sound filter
	DoorSpeedFix();

	if (re4t::cfg->bVerboseLog)
	{
		SePlay_InstallTrace();
		SeConsume_Install();
		SeQueueTrace_Install();
		// SeAlloc_Install(); // logs the call chain of every sound request (suppression stays off unless FixSoundRepeat)
	}

	//  Calling it here since it is related to frame rate..
	re4t::init::MotionFixes();

	spd::log()->info("{} -> FPS fixes applied", __FUNCTION__);
}
