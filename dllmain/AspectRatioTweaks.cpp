#include <iostream>
#include "dllmain.h"
#include "ConsoleWnd.h"
#include "Game.h"
#include "Settings.h"
#include "HUDTweaks.h"

void LowerHUD(bool bLower); // HUDTweaks.cpp

bool bIsUltrawide;
bool bIs16by10;
bool bIs4by3;

float fDefaultEngineWidthScale = 1280.0f;
float fDefaultEngineAspectRatio = 1.777777791f;
float fDefaultAspectRatio = 1.333333373f;
float fDefaultEsp18Height = 0.375f;

double fDefaultMapIconsPos = 320.0;
double fNewMapIconsPos;

double fDefaultIDPlaneWidth = 320.0;
double fNewIDPlaneWidth;
double fDefaultIDPlaneHeight = 240.0;
double fNewIDPlaneHeight;

float fDefaultMenuFOV[2];
float fNewMenuFOV[2];

float fGameWidth;
float fGameHeight;
float fGameDisplayAspectRatio;

// Returns the vertical FOV that shows as much horizontally as the given FOV does in 16:9
float KeepHorizontalFOV(float fFovy)
{
	const float fDegToHalfRad = 3.14159265f / 360.0f;
	return atanf(tanf(fFovy * fDegToHalfRad) * fDefaultEngineAspectRatio / fGameDisplayAspectRatio) / fDegToHalfRad;
}

// On displays narrower than 16:9 the 3D image fills the screen, but cropping the 2D elements to match would cut menus and text off.
// Widening the vertical range instead keeps the whole 16:9 UI visible, centered and with the right proportions.
void FitOrthoToWidth(float& PosY, float& NegY)
{
	float fScale = fDefaultEngineAspectRatio / fGameDisplayAspectRatio;
	float fCenter = (PosY + NegY) / 2.0f;

	PosY = fCenter + (PosY - fCenter) * fScale;
	NegY = fCenter + (NegY - fCenter) * fScale;
}

void __cdecl C_MTXOrtho_messageTrans_hook(Mtx44 mtx, float PosY, float NegY, float NegX, float PosX, float Near, float Far)
{
	if (bIsUltrawide || bIs16by10)
	{
		// I think this should be 1.777777791f, but 1.666667f looks better for some reason?
		float fNewAspectRatio = (fGameDisplayAspectRatio / 1.666667f);

		float fUIPosOffset = (((480.0f * fNewAspectRatio) - 512.0f) / 2.0f);

		PosX += fUIPosOffset;
		NegX -= fUIPosOffset;
	}

	if (bIs4by3)
		FitOrthoToWidth(PosY, NegY);

	return bio4::C_MTXOrtho(mtx, PosY, NegY, NegX, PosX, Near, Far);
}

void __cdecl C_MTXOrtho_sub_1484C50_hook(Mtx44 mtx, float PosY, float NegY, float NegX, float PosX, float Near, float Far)
{
	if (bIsUltrawide || bIs16by10)
	{
		float fUIPosOffset = (fGameWidth - fGameHeight * (16.0f / 9.0f)) / 2.0f;

		PosX += fUIPosOffset;
		NegX -= fUIPosOffset;
	}

	if (bIs4by3)
		FitOrthoToWidth(PosY, NegY);

	return bio4::C_MTXOrtho(mtx, PosY, NegY, NegX, PosX, Near, Far);
}

void __cdecl C_MTXOrtho_DrawTexture_hook(Mtx44 mtx, float PosY, float NegY, float NegX, float PosX, float Near, float Far)
{
	if (bIsUltrawide || bIs16by10)
	{
		// Game's default behavior is stretching, so we simply return
		if (re4t::cfg->bStretchFullscreenImages)
			return bio4::C_MTXOrtho(mtx, PosY, NegY, NegX, PosX, Near, Far);

		float fNewAspectRatio = (fGameDisplayAspectRatio / 1.666667f);

		float fUIPosOffset = (((480.0f * fNewAspectRatio) - 512.0f) / 2.0f);

		PosX += fUIPosOffset;
		NegX -= fUIPosOffset;
	}

	if (bIs4by3 && !re4t::cfg->bStretchFullscreenImages)
		FitOrthoToWidth(PosY, NegY);

	return bio4::C_MTXOrtho(mtx, PosY, NegY, NegX, PosX, Near, Far);
}

void __cdecl C_MTXOrtho_cSofdec_hook(Mtx44 mtx, float PosY, float NegY, float NegX, float PosX, float Near, float Far)
{
	if (bIsUltrawide || bIs16by10)
	{
		// Game's default behavior is stretching, so we simply return
		if (re4t::cfg->bStretchVideos)
			return bio4::C_MTXOrtho(mtx, PosY, NegY, NegX, PosX, Near, Far);

		float fNewAspectRatio = (fGameDisplayAspectRatio / 1.666667f);

		float fUIPosOffset = (((480.0f * fNewAspectRatio) - 512.0f) / 2.0f);

		PosX += fUIPosOffset;
		NegX -= fUIPosOffset;
	}

	if (bIs4by3 && !re4t::cfg->bStretchVideos)
		FitOrthoToWidth(PosY, NegY);

	return bio4::C_MTXOrtho(mtx, PosY, NegY, NegX, PosX, Near, Far);
}

void re4t::init::AspectRatioTweaks()
{
	// messageTrans_messageCamera -> Used in most (all?) text drawn in the user interface
	auto pattern = hook::pattern("E8 ? ? ? ? 8D 4D ? 6A ? 51 E8 ? ? ? ? 8D 55 ? 52 E8 ? ? ? ? 8D 45 ? 6A ? 50 E8 ? ? ? ? 6A ? E8 ? ? ? ? 8B 4D");
	InjectHook(pattern.count(2).get(1).get<uint32_t>(0), C_MTXOrtho_messageTrans_hook);

	// sub_1146150 -> Only used the scale the mouse cursor area, afaik. Same logic as before, so lets just reuse that func
	InjectHook(pattern.count(2).get(0).get<uint32_t>(0), C_MTXOrtho_messageTrans_hook);

	// sub_1484C50 -> Used to scale some textures that are drawn in the user interface (main menu only?)
	pattern = hook::pattern("E8 ? ? ? ? 8D 4D ? 6A ? 51 E8 ? ? ? ? 8D 55 ? 52 8D 45 ? 50 8D 4D ? 51 56 E8 ? ? ? ? 8B 4D ? 83 C4");
	InjectHook(pattern.count(1).get(0).get<uint32_t>(0), C_MTXOrtho_sub_1484C50_hook);

	// DrawTexture -> Used for fullscreen images, such as those that show up when you're reading Files
	pattern = hook::pattern("E8 ? ? ? ? 8D 4D ? 6A ? 51 E8 ? ? ? ? 8D 95 ? ? ? ? 52");
	InjectHook(pattern.count(1).get(0).get<uint32_t>(0), C_MTXOrtho_DrawTexture_hook);
	
	// cSofdec::setCamera -> Used for Sofdec videos
	pattern = hook::pattern("E8 ? ? ? ? 8D 4D ? 6A ? 51 E8 ? ? ? ? 8D 55 ? 52 8D 45 ? 50 8D 4D ? 51 56 E8 ? ? ? ? 8B 4D ? 33 CD");
	InjectHook(pattern.count(1).get(0).get<uint32_t>(0), C_MTXOrtho_cSofdec_hook);

	// Hook function that sets the BG color (bio4_AddBgColor), so we can make sure it is black when playing videos
	pattern = hook::pattern("F6 82 ? ? ? ? ? 75 ? B9 ? ? ? ? E8 ? ? ? ? 8B 48");
	struct AddBgColor_hook
	{
		void operator()(injector::reg_pack& regs)
		{
			// Game was originally checking for this flag
			bool origFlagSet = FlagIsSet(GlobalPtr()->flags_STATUS_0_501C, uint32_t(Flags_STATUS::STA_SET_BG_COLOR));

			bool isPlayingSofdec = (FlagIsSet(GlobalPtr()->flags_STATUS_0_501C, uint32_t(Flags_STATUS::STA_MOVIE_ON)) ||
				FlagIsSet(GlobalPtr()->flags_STATUS_0_501C, uint32_t(Flags_STATUS::STA_MOVIE2_ON)));

			if ((origFlagSet || isPlayingSofdec))
				regs.ef &= ~(1 << regs.zero_flag);
			else
				regs.ef |= (1 << regs.zero_flag);
		}
	}; injector::MakeInline<AddBgColor_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(7));


	pattern = hook::pattern("DC 0D ? ? ? ? DE F9 D9 5D F8 8B 10 8B 92 ? ? ? ? FF D2 EB 22 8B 0D ? ? ? ? 8D 70 04");
	static uint32_t* ptrEngineWidthScale = *pattern.count(1).get(0).get<uint32_t*>(2);

	pattern = hook::pattern("D9 05 ? ? ? ? D9 5C 24 04 D9 80 ? ? ? ? D9 1C 24 E8 ? ? ? ? 8B CE E8 ? ? ? ? 8B 46 04");
	static uint32_t* ptrAspectRatio = *pattern.count(1).get(0).get<uint32_t*>(2);

	pattern = hook::pattern("DC 0D ? ? ? ? D9 9D ? ? ? ? D9 85 ? ? ? ? D9 5C 24 ? D9 5C 24");
	static uint32_t* ptrEsp18Height = *pattern.count(1).get(0).get<uint32_t*>(2);

	static uint32_t* ptrMapIconsPos = hook::pattern("DD 05 ? ? ? ? DC C9 D9 C9 D8 6D ? DC 05 ? ? ? ? D9").count(1).get(0).get<uint32_t>(15);

	// IDSystem::trans -> places the plane most UI elements are drawn on at "240 / tan(fov / 2)" in front of the camera.
	// That constant is shared with unrelated code, so we point this instruction to our own variable instead of changing the value.
	static uint32_t* ptrIDPlaneHeight[4];
	ptrIDPlaneHeight[0] = hook::pattern("DC 3D ? ? ? ? 8D 45 ? 8B C8 D9 5D ? D9 45 ? DC 0D").count(1).get(0).get<uint32_t>(2);

	// Converts the position of 3D models inside menus to a position on that plane, for things like the item counts
	pattern = hook::pattern("DC 3D ? ? ? ? D8 0E D9 1E DC 3D ? ? ? ? D8 4E 04");
	static uint32_t* ptrIDPlaneWidth = pattern.count(1).get(0).get<uint32_t>(2);
	ptrIDPlaneHeight[1] = pattern.count(1).get(0).get<uint32_t>(12);

	// Same, but the other way around
	pattern = hook::pattern("DD 05 ? ? ? ? DC F9 D9 C9 D9 ? D9 43 04 DE CA 5B");
	ptrIDPlaneHeight[2] = pattern.count(2).get(0).get<uint32_t>(2);
	ptrIDPlaneHeight[3] = pattern.count(2).get(1).get<uint32_t>(2);

	// These set up cameras with a fixed FOV, such as the one used for 3D models inside menus (attache case, items...).
	// Same deal with the constants.
	pattern = hook::pattern("D9 05 ? ? ? ? D9 9E C0 00 00 00 E8 ? ? ? ? D9 05 ? ? ? ? 83 EC 0C");
	static uint32_t* ptrMenuFOV[2];
	for (int i = 0; i < 2; i++)
	{
		ptrMenuFOV[i] = pattern.count(2).get(i).get<uint32_t>(2);
		fDefaultMenuFOV[i] = **(float**)ptrMenuFOV[i];
	}

	// The black bars seen at the top and bottom of the screen are UI elements, which would be visible inside the 4:3 image.
	// Menus keep them, since the game leaves unused elements lying around outside of the 16:9 area.
	pattern = hook::pattern("A1 ? ? ? ? F6 80 70 01 00 00 40 57 8B F9 89 7D");
	struct IDSystem__trans_hook
	{
		void operator()(injector::reg_pack& regs)
		{
			static bool bBarsHidden = false;

			IDSystem* idSys = (IDSystem*)regs.ecx;
			bool bMenuOpen = SubScreenWk->open_flag_2C != 0;
			bool bHideBars = bIs4by3 && !bMenuOpen;

			if (bIs4by3 && idSys == IdSysPtr())
				LowerHUD(!bMenuOpen);

			if (bIs4by3 || bBarsHidden)
			{
				const float fScreenHeight = 640.0f / fGameDisplayAspectRatio;

				for (int i = 0; i < idSys->m_maxId_0; i++)
				{
					ID_UNIT& unit = idSys->m_IdUnit_50[i];
					if (unit.be_flag_0 == 0xFF || !(unit.be_flag_0 & 1))
						continue;

					// Enlarge the background of the options screen, as the game would be visible above and below it otherwise
					if (bIs4by3 && unit.classNo_2 == IDC_OPTION_BG && unit.size0_H_E0 > 0.0f && unit.size0_H_E0 < fScreenHeight)
					{
						float fScale = (fScreenHeight + 4.0f) / unit.size0_H_E0;
						unit.size0_W_DC *= fScale;
						unit.size0_H_E0 *= fScale;
					}

					if (unit.classNo_2 != IDC_CINESCO)
						continue;

					if (bHideBars)
						unit.be_flag_0 &= ~ID_BE_FLAG_VISIBLE;
					else
						unit.be_flag_0 |= ID_BE_FLAG_VISIBLE;
				}
				bBarsHidden = bHideBars;
			}

			// Code we overwrote
			regs.eax = (uint32_t)GlobalPtr();
		}
	}; injector::MakeInline<IDSystem__trans_hook>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(5));

	// Hook D3D_SetupPresentationGlobals so we can calculate and write the new aspect ratio values
	pattern = hook::pattern("A3 ? ? ? ? 89 0D ? ? ? ? 5E 5B 8B E5 5D C3");
	static uintptr_t* ptrResMovAddr = *pattern.count(1).get(0).get<uint32_t*>(1);
	struct ResChange
	{
		void operator()(injector::reg_pack& regs)
		{
			spd::log()->info("Changing game resolution to: {0}x{1} {2}Hz", (int)regs.eax, (int)regs.ecx, (int)regs.esi);

			#ifdef VERBOSE
			con.log("ResX = %d", (int)regs.eax);
			con.log("ResY = %d", (int)regs.ecx);
			con.log("Refrash rate = %d", (int)regs.esi);
			#endif

			fGameWidth = (float)regs.eax;
			fGameHeight = (float)regs.ecx;
			fGameDisplayAspectRatio = fGameWidth / fGameHeight;

			float fNewEngineAspectRatio = fGameDisplayAspectRatio / fDefaultEngineAspectRatio;
			float fNewAspectRatio = fGameDisplayAspectRatio / fDefaultAspectRatio;
			float fNewEngineWidthScale = fNewEngineAspectRatio * fDefaultEngineWidthScale;

			// TODO: 18.0f found manually as best fit between 16:9/16:10/32:9.
			// Subtracting aspect ratios seems wrong, but makes sense since we want to shift by the extra space.
			// Likely still a better way we could derive fNewMapIconsPos though.
			double fMapIconsPosOffset = 18.0f * (fGameDisplayAspectRatio - fDefaultEngineAspectRatio);
			fNewMapIconsPos = fDefaultMapIconsPos + fMapIconsPosOffset;

			double fNewEsp18Height = 0.50068 / fNewAspectRatio;

			// Range instead of an exact match, so 5:4 and CRT modes such as 641x480 are covered too
			bool bNarrow = (fGameDisplayAspectRatio < 1.5f) && re4t::cfg->bRemove4by3BlackBars;

			// if ultrawide/super ultrawide, 16:10 or 4:3
			if (((fGameDisplayAspectRatio > 2.2f) && re4t::cfg->bUltraWideAspectSupport) ||
				((fGameDisplayAspectRatio == 1.6f) && re4t::cfg->bRemove16by10BlackBars) ||
				bNarrow)
			{
				bIsUltrawide = fGameDisplayAspectRatio > 2.2f;
				bIs16by10 = fGameDisplayAspectRatio == 1.6f;
				bIs4by3 = bNarrow;

				// The UI is not cropped in this mode, so the map icons stay where they are
				if (bIs4by3)
					fNewMapIconsPos = fDefaultMapIconsPos;

				// Move the UI plane away from the camera until its full width is visible
				fNewIDPlaneWidth = bIs4by3 ? fDefaultIDPlaneWidth / fNewEngineAspectRatio : fDefaultIDPlaneWidth;
				fNewIDPlaneHeight = bIs4by3 ? fDefaultIDPlaneHeight / fNewEngineAspectRatio : fDefaultIDPlaneHeight;
				for (int i = 0; i < 2; i++)
					fNewMenuFOV[i] = bIs4by3 ? KeepHorizontalFOV(fDefaultMenuFOV[i]) : fDefaultMenuFOV[i];

				#ifdef VERBOSE
				con.log("fNewEngineWidthScale = %f", fNewEngineWidthScale);
				con.log("fNewAspectRatio = %f", fNewAspectRatio);
				con.log("fNewEsp18Height = %f", fNewEsp18Height);
				con.log("fMapIconsPosOffset = %f", fMapIconsPosOffset);
				con.log("fNewMapIconsPos = %f", fNewMapIconsPos);
				#endif

				injector::WriteMemory(ptrIDPlaneWidth, &fNewIDPlaneWidth, true);
				for (int i = 0; i < 4; i++)
					injector::WriteMemory(ptrIDPlaneHeight[i], &fNewIDPlaneHeight, true);
				for (int i = 0; i < 2; i++)
					injector::WriteMemory(ptrMenuFOV[i], &fNewMenuFOV[i], true);
				injector::WriteMemory(ptrMapIconsPos, &fNewMapIconsPos, true);
				injector::WriteMemory(ptrEsp18Height, static_cast<double>(-fNewEsp18Height), true);
				injector::WriteMemory(ptrEngineWidthScale, static_cast<double>(fNewEngineWidthScale), true);
				injector::WriteMemory(ptrAspectRatio, static_cast<float>(fNewAspectRatio), true);
			}
			else
			{
				bIsUltrawide = false;
				bIs16by10 = false;
				bIs4by3 = false;

				#ifdef VERBOSE
				con.log("Wrote default aspect ratio values");
				#endif

				injector::WriteMemory(ptrIDPlaneWidth, &fDefaultIDPlaneWidth, true);
				for (int i = 0; i < 4; i++)
					injector::WriteMemory(ptrIDPlaneHeight[i], &fDefaultIDPlaneHeight, true);
				for (int i = 0; i < 2; i++)
					injector::WriteMemory(ptrMenuFOV[i], &fDefaultMenuFOV[i], true);
				injector::WriteMemory(ptrMapIconsPos, &fDefaultMapIconsPos, true);
				injector::WriteMemory(ptrEsp18Height, static_cast<double>(-fDefaultEsp18Height), true);
				injector::WriteMemory(ptrEngineWidthScale, static_cast<double>(fDefaultEngineWidthScale), true);
				injector::WriteMemory(ptrAspectRatio, static_cast<float>(fDefaultAspectRatio), true);
			}

			re4t::HUDTweaks::ResetLifeMeter();

			*(int32_t*)(ptrResMovAddr) = regs.eax;
		}
	}; injector::MakeInline<ResChange>(pattern.count(1).get(0).get<uint32_t>(0), pattern.count(1).get(0).get<uint32_t>(4));

	spd::log()->info("{} -> Aspect ratio tweaks applied", __FUNCTION__);
}