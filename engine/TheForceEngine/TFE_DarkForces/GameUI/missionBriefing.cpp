#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "missionBriefing.h"
#include "menu.h"
#include <TFE_DarkForces/Landru/lactorDelt.h>
#include <TFE_DarkForces/Landru/lactorAnim.h>
#include <TFE_DarkForces/Landru/lpalette.h>
#include <TFE_DarkForces/Landru/lcanvas.h>
#include <TFE_DarkForces/Landru/ldraw.h>
#include <TFE_Archive/lfdArchive.h>
#include <TFE_DarkForces/agent.h>
#include <TFE_DarkForces/util.h>
#include <TFE_Archive/archive.h>
#include <TFE_Asset/imageAsset.h>
#include <TFE_FileSystem/filestream.h>
#include <TFE_Ui/ui.h>
#include <TFE_Settings/settings.h>
#include <TFE_Input/input.h>
#include <TFE_RenderBackend/renderBackend.h>
#include <TFE_Jedi/Math/core_math.h>
#include <TFE_Jedi/Level/rtexture.h>
#include <TFE_System/system.h>
#include <TFE_Jedi/Renderer/virtualFramebuffer.h>

using namespace TFE_Jedi;

namespace TFE_DarkForces
{
	///////////////////////////////////////////
	// Constants
	///////////////////////////////////////////
	enum BriefingButton
	{
		BRIEF_BTN_OK = 0,
		BRIEF_BTN_UP,
		BRIEF_BTN_DOWN,
		BRIEF_BTN_CANCEL,
		BRIEF_BTN_EASY,
		BRIEF_BTN_MEDIUM,
		BRIEF_BTN_HARD,
		BRIEF_BTN_COUNT,
	};
	static s32 s_keyPressed = -1;
	static JBool s_briefingOpen = JFALSE;
	static s32 s_skill = 0;
	static LRect s_briefRect = { 25, 15, 155, 305 };
	static LRect s_missionTextRect;
	static LRect s_viewBounds;
	static LActor* s_briefActor = nullptr;
	static LActor* s_menuActor = nullptr;
	static LPalette* s_palette = nullptr;
	static u8* s_framebuffer = nullptr;
	static LangHotkeys* s_langKeys;

	s16 s_briefY;
	s32 s_briefingMaxY;
	LRect s_overlayRect;

	enum
	{
		MENU_TYPE_BACK = 200,
		MENU_TYPE_OVERLAY = 201,
	};

	static const s16 c_frameTypes[] =
	{
		MENU_TYPE_BACK,
		MENU_TYPE_OVERLAY,
		-1, //		MENU_TYPE_BUTTON,
		-1, //		MENU_TYPE_BUTTON_UP,
		-1, //		MENU_TYPE_REPEAT_BUTTON,
		-1, //		MENU_TYPE_BUTTON_UP,
		-1, //		MENU_TYPE_REPEAT_BUTTON,
		-1, //		MENU_TYPE_BUTTON_UP,
		-1, //		MENU_TYPE_BUTTON,
		-1, //		MENU_TYPE_BUTTON_UP,
		-1, //		MENU_TYPE_BUTTON,
		-1, //		MENU_TYPE_BUTTON_UP,
		-1, //		MENU_TYPE_BUTTON,
		-1, //		MENU_TYPE_BUTTON_UP,
		-1, //		MENU_TYPE_BUTTON,
		-1, //		MENU_TYPE_BUTTON_UP,
	};


	static constexpr s32 c_briefingWidth = 320;
	static constexpr s32 c_briefingHeight = 200;
	static constexpr s32 c_briefingStates = 2 + BRIEF_BTN_COUNT * 2;

	struct BriefingImage
	{
		TextureGpu* texture = nullptr;
		LRect bounds = {};
	};

	static BriefingImage s_remasterMenu[c_briefingStates];
	static BriefingImage s_remasterText;
	static BriefingImage s_remasterCursor;

	static void clearRemasterBriefing()
	{
		for (BriefingImage& image : s_remasterMenu)
		{
			TFE_RenderBackend::freeTexture(image.texture);
			image = {};
		}
		TFE_RenderBackend::freeTexture(s_remasterText.texture);
		TFE_RenderBackend::freeTexture(s_remasterCursor.texture);
		s_remasterText = {};
		s_remasterCursor = {};
	}

	static bool nativeRemasterBriefingResource(const char* name, const char* extension)
	{
		char member[32], archivePath[TFE_MAX_PATH];
		const int count = std::snprintf(member, sizeof(member), "%s.%s", name, extension);
		if (!count || count < 0 || count >= sizeof(member))
			return false;

		// Localized and custom LFDs own their own text and button art.
		FilePath resource;
		TFE_Paths::appendPath(PATH_SOURCE_DATA, "lfd/dfbrief.lfd", archivePath);
		if (!TFE_Paths::getFilePath(member, &resource) || !resource.archive)
			return false;
		char actual[TFE_MAX_PATH];
		std::snprintf(actual, sizeof(actual), "%s", resource.archive->getPath());
		FileUtil::fixupPath(actual);
		return strcasecmp(actual, archivePath) == 0;
	}

	static bool loadRemasterBriefingImage(BriefingImage& result, const char* filename, const LRect& bounds)
	{
		char relative[TFE_MAX_PATH], path[TFE_MAX_PATH];
		const int count = std::snprintf(relative, sizeof(relative), "lfd/enhanced/dfbrief/%s", filename);
		if (count < 0 || count >= sizeof(relative))
			return false;
		TFE_Paths::appendPath(PATH_SOURCE_DATA, relative, path);

		FileStream file;
		if (!file.open(path, Stream::MODE_READ))
			return false;
		const size_t size = file.getSize();
		if (size < 24 || size > 4 * 1024 * 1024)
			return false;
		std::vector<u8> bytes(size);
		if (file.readBuffer(bytes.data(), u32(size)) != size || std::memcmp(bytes.data(), "\x89PNG\r\n\x1a\n", 8) != 0 ||
			std::memcmp(bytes.data() + 12, "IHDR", 4) != 0)
		{
			return false;
		}

		const auto readDimension = [&bytes](size_t offset)
		{
			return (u32(bytes[offset]) << 24) | (u32(bytes[offset + 1]) << 16) |
				   (u32(bytes[offset + 2]) << 8) | u32(bytes[offset + 3]);
		};
		const u32 width = readDimension(16);
		const u32 height = readDimension(20);
		if (!width || !height || width > 2048 || height > 4096)
			return false;

		// Installed artwork is nominally double resolution. Some frame edges are cropped by a pixel.
		if (std::abs(s32(width) - 2 * (bounds.right - bounds.left)) > 2 ||
			std::abs(s32(height) - 2 * (bounds.bottom - bounds.top)) > 2)
		{
			return false;
		}

		SDL_Surface* source = TFE_Image::loadFromMemory(bytes.data(), size);
		if (!source)
			return false;
		SDL_Surface* rgba = SDL_ConvertSurfaceFormat(source, SDL_PIXELFORMAT_RGBA32, 0);
		SDL_FreeSurface(source);
		if (!rgba)
			return false;
		std::vector<u32> pixels(size_t(width) * height);
		const size_t rowBytes = size_t(width) * sizeof(u32);
		for (u32 y = 0; y < height; y++)
			std::memcpy(pixels.data() + y * width, static_cast<const u8*>(rgba->pixels) + y * rgba->pitch, rowBytes);
		SDL_FreeSurface(rgba);

		result = { TFE_RenderBackend::createTexture(width, height, pixels.data()), bounds };
		return TFE_RenderBackend::getGpuPtr(result.texture) != nullptr;
	}

	static bool loadRemasterBriefingCursor()
	{
		std::vector<u8> cursor(c_briefingWidth * c_briefingHeight, 0);
		menu_blitCursor(0, 0, cursor.data());
		s16 width = 0, height = 0;
		for (s16 y = 0; y < c_briefingHeight; y++)
		{
			for (s16 x = 0; x < c_briefingWidth; x++)
			{
				if (cursor[y * c_briefingWidth + x])
				{
					width = max(width, s16(x + 1));
					height = max(height, s16(y + 1));
				}
			}
		}
		if (!width || !height)
			return false;
		const u32* palette = vfb_getPalette();
		std::vector<u32> rgba(size_t(width) * height, 0);
		for (s16 y = 0; y < height; y++)
		{
			for (s16 x = 0; x < width; x++)
			{
				const u8 index = cursor[y * c_briefingWidth + x];
				if (index)
					rgba[y * width + x] = palette[index];
			}
		}
		s_remasterCursor = { TFE_RenderBackend::createTexture(width, height, rgba.data()), { 0, 0, height, width } };
		return TFE_RenderBackend::getGpuPtr(s_remasterCursor.texture) != nullptr;
	}

	static bool loadRemasterBriefing(const char* bgAnim, const char* mission)
	{
		if (s_menuActor->arraySize != c_briefingStates || !nativeRemasterBriefingResource(bgAnim, "ANIM") ||
			!nativeRemasterBriefingResource(mission, "DELT"))
		{
			return false;
		}

		char filename[48];
		for (s16 state = 0; state < c_briefingStates; state++)
		{
			lactor_setState(s_menuActor, state, 0);
			LRect bounds;
			lactorAnim_getFrame(s_menuActor, &bounds);
			std::snprintf(filename, sizeof(filename), "ANIM%s_%d.png", bgAnim, state);
			if (!loadRemasterBriefingImage(s_remasterMenu[state], filename, bounds))
				return false;
		}
		LRect bounds;
		lactorDelt_getFrame(s_briefActor, &bounds);
		// DELT bounds report inclusive right and bottom, unlike ANIM's frame accessor.
		bounds.right++;
		bounds.bottom++;
		std::snprintf(filename, sizeof(filename), "DELT%s.png", mission);
		return loadRemasterBriefingImage(s_remasterText, filename, bounds) && loadRemasterBriefingCursor();
	}

	///////////////////////////////////////////
	// API Implementation
	///////////////////////////////////////////
	void missionBriefing_start(const char* archive, const char* bgAnim, const char* mission, const char* palette, s32 skill, LangHotkeys* langKeys)
	{
		clearRemasterBriefing();
		s_langKeys = langKeys;

		menu_init();
		menu_startupDisplay();

		s_briefingOpen = JFALSE;
		s_skill = skill;

		if (!menu_openResourceArchive(archive))
		{
			// Try the dfbrief.lfd file.
			if (!menu_openResourceArchive("dfbrief.lfd"))
			{
				return;
			}
		}

		// Mission specific text and images.
		s_briefActor = lactorDelt_load(mission, &s_briefRect, 0, 0, 0);
		if (!s_briefActor)
		{
			menu_closeResourceArchive();
			return;
		}

		// Menu Items
		LRect bounds;
		lcanvas_getBounds(&bounds);
		s_menuActor = lactorAnim_load(bgAnim, &bounds, 0, 0, 0);
		lactor_setTime(s_menuActor, -1, -1);
		s_palette = lpalette_load(palette);
		lpalette_setScreenPal(s_palette);

		if (!s_menuActor)
		{
			menu_closeResourceArchive();
			s_briefingOpen = JFALSE;
			s_skill = 1;
			vfb_forceToBlack();
			lcanvas_clear();
			return;
		}

		s16 state_btn_index = 600;
		s16 button_index = 0;
		s16 slider_index = 0;
		s16 back_state = -1;
		s16 overlay_state = -1;
			   
		// Buttons
		const s32 count = s_menuActor ? s_menuActor->arraySize : 0;
		for (s32 i = 0; i < count; i++)
		{
			LRect rect;
			lactor_setState(s_menuActor, i, 0);
			lactor_getFrame(s_menuActor, &rect);

			if (c_frameTypes[i] == MENU_TYPE_BACK)
			{
				back_state = i;
			}
			else if (c_frameTypes[i] == MENU_TYPE_OVERLAY)
			{
				overlay_state = i;
				lactorAnim_getFrame(s_menuActor, &s_missionTextRect);
			}
		}
		const char* remasterBriefings = SDL_getenv("TFE_REMASTER_BRIEFINGS");
		if (remasterBriefings && std::strcmp(remasterBriefings, "1") == 0 && TFE_Ui::isGuiFrameActive())
		{
			const bool loaded = loadRemasterBriefing(bgAnim, mission);
			if (!loaded)
				clearRemasterBriefing();
			TFE_System::logWrite(LOG_MSG, "Briefing", "Presentation art=%s mission=%s",
								 loaded ? "remaster" : "classic", mission);
		}
		menu_closeResourceArchive();
		
		LRect rect;
		lactor_setTime(s_briefActor, -1, -1);
		lactorDelt_getFrame(s_briefActor, &rect);

		s_briefingMaxY = (rect.bottom - rect.top) - (s_briefRect.bottom - s_briefRect.top) + BRIEF_VERT_MARGIN;
		// Round to a factor of the line scrolling value.
		s_briefingMaxY = s_briefingMaxY + BRIEF_LINE_SCROLL - (s_briefingMaxY % BRIEF_LINE_SCROLL);

		if (s_briefingMaxY < -BRIEF_VERT_MARGIN)
		{
			s_briefingMaxY = -BRIEF_VERT_MARGIN;
		}
		s_overlayRect = s_briefRect;
		s_briefY = -BRIEF_VERT_MARGIN;

		s_briefingOpen = JTRUE;

		s_framebuffer = ldraw_getBitmap();
		lcanvas_getBounds(&s_viewBounds);

		ltime_setFrameDelay(20);
	}

	void missionBriefing_cleanup()
	{
		s_briefingOpen = JFALSE;
		clearRemasterBriefing();
		lactor_removeActor(s_briefActor);
		lactor_removeActor(s_menuActor);

		lactor_free(s_briefActor);
		lactor_free(s_menuActor);
		lpalette_free(s_palette);

		s_briefActor = nullptr;
		s_menuActor = nullptr;
		s_palette = nullptr;
	}
		
	static s32 briefingButtonState(BriefingButton id)
	{
		s32 pressed = 0;
		if ((s_buttonHover && id == s_buttonPressed) || (id == s_keyPressed))
		{
			pressed = 1;
		}
		else if (id >= BRIEF_BTN_EASY && s_skill == id - BRIEF_BTN_EASY)
		{
			pressed = 1;
		}

		return 2 * (1 + id) + (pressed ? 0 : 1);
	}

	static void drawRemasterBriefing(s16 textX, s16 textY)
	{
		if (!s_remasterCursor.texture || !TFE_Ui::isGuiFrameActive())
			return;

		// The underlying 320x200 Landru display occupies the renderer's 4:3 area.
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		const s32 width = s32(viewport->Size.x);
		const s32 height = s32(viewport->Size.y);
		if (width <= 0 || height <= 0)
			return;
		const bool pillarbox = f32(width) / f32(height) > 1.32f;
		const s32 drawWidth = pillarbox ? 4 * height / 3 : width;
		const s32 drawHeight = pillarbox ? height : 3 * width / 4;
		const ImVec2 origin(viewport->Pos.x + max(0, (width - drawWidth) / 2),
							viewport->Pos.y + max(0, (height - drawHeight) / 2));
		const auto point = [&](s32 x, s32 y)
		{
			return ImVec2(origin.x + f32(x) * drawWidth / c_briefingWidth,
						  origin.y + f32(y) * drawHeight / c_briefingHeight);
		};

		ImDrawList* draw = ImGui::GetBackgroundDrawList();
		const auto drawImage = [&](const BriefingImage& image, s32 x = 0, s32 y = 0)
		{
			const LRect& bounds = image.bounds;
			draw->AddImage(TFE_RenderBackend::getGpuPtr(image.texture), point(bounds.left + x, bounds.top + y),
						   point(bounds.right + x, bounds.bottom + y));
		};
		const ImVec2 end = point(c_briefingWidth, c_briefingHeight);
		draw->PushClipRect(origin, end, true);
		draw->AddRectFilled(origin, end, IM_COL32_BLACK);
		drawImage(s_remasterMenu[0]);
		for (s32 i = 0; i < BRIEF_BTN_COUNT; i++)
			drawImage(s_remasterMenu[briefingButtonState(BriefingButton(i))]);

		draw->PushClipRect(point(s_missionTextRect.left, s_missionTextRect.top),
						   point(s_missionTextRect.right, s_missionTextRect.bottom), true);
		drawImage(s_remasterText, textX, textY);
		draw->PopClipRect();
		drawImage(s_remasterCursor, s_cursorPos.x, s_cursorPos.z);
		draw->PopClipRect();
	}


	void missionBriefing_scroll(s32 amt)
	{
		if (amt < 0 && s_briefY > -BRIEF_VERT_MARGIN)
		{
			s_briefY += amt;
			if (s_briefY < -BRIEF_VERT_MARGIN) { s_briefY = -BRIEF_VERT_MARGIN; }
		}
		else if (amt > 0 && s_briefY != s_briefingMaxY)
		{
			s_briefY += amt;
			if (s_briefY > s_briefingMaxY) { s_briefY = s_briefingMaxY; }
		}
	}
		
	JBool missionBriefing_isOpen()
	{
		return s_briefingOpen;
	}

	JBool missionBriefing_handleInput(JBool* abort, bool allowProgress, JBool* skipVote, s32* difficultyVote)
	{
		JBool exitBriefing = JFALSE;

		// Add support for mouse wheel scrolling.
		s32 wdx, wdy;
		TFE_Input::getMouseWheel(&wdx, &wdy);
		
		// Mouse interactions.
		menu_handleMousePosition();
		if (TFE_Input::mousePressed(MBUTTON_LEFT))
		{
			s_buttonPressed = -1;
			for (s32 i = 0; i < BRIEF_BTN_COUNT; i++)
			{
				lactor_setState(s_menuActor, 2 * (1 + i), 0);
				LRect buttonRect;
				lactorAnim_getFrame(s_menuActor, &buttonRect);

				if (s_cursorPos.x >= buttonRect.left && s_cursorPos.x < buttonRect.right &&
					s_cursorPos.z >= buttonRect.top && s_cursorPos.z < buttonRect.bottom)
				{
					s_buttonPressed = s32(i);
					s_buttonHover = JTRUE;
					break;
				}
			}
		}
		else if (TFE_Input::mouseDown(MBUTTON_LEFT) && s_buttonPressed >= 0)
		{
			lactor_setState(s_menuActor, 2 * (1 + s_buttonPressed), 0);
			LRect buttonRect;
			lactorAnim_getFrame(s_menuActor, &buttonRect);

			// Verify that the mouse is still over the button.
			if (s_cursorPos.x >= buttonRect.left && s_cursorPos.x < buttonRect.right &&
				s_cursorPos.z >= buttonRect.top && s_cursorPos.z < buttonRect.bottom)
			{
				s_buttonHover = JTRUE;
				if (ltime_isFrameReady())
				{
					if (s_buttonPressed == BRIEF_BTN_UP)
					{
						missionBriefing_scroll(-BRIEF_LINE_SCROLL);
					}
					else if (s_buttonPressed == BRIEF_BTN_DOWN)
					{
						missionBriefing_scroll(BRIEF_LINE_SCROLL);
					}
				}
			}
			else
			{
				s_buttonHover = JFALSE;
			}
		}
		else
		{
			// Mouse wheel support.
			if (wdy > 0) // up
			{
				missionBriefing_scroll(-BRIEF_LINE_SCROLL * wdy);
			}
			else if (wdy < 0) // down
			{
				missionBriefing_scroll(-BRIEF_LINE_SCROLL * wdy);
			}

			if (s_buttonPressed >= 0 && s_buttonHover)
			{
				switch (s_buttonPressed)
				{
					case BRIEF_BTN_OK:
					{
						if (skipVote) { *skipVote = JTRUE; }
						*abort = JFALSE;
						exitBriefing = allowProgress && !skipVote ? JTRUE : JFALSE;
					} break;
					case BRIEF_BTN_UP:
					{
						missionBriefing_scroll(-BRIEF_LINE_SCROLL);
					} break;
					case BRIEF_BTN_DOWN:
					{
						missionBriefing_scroll(BRIEF_LINE_SCROLL);
					} break;
					case BRIEF_BTN_CANCEL:
					{
						*abort = JTRUE;
						exitBriefing = allowProgress && !skipVote ? JTRUE : JFALSE;
					} break;
					case BRIEF_BTN_EASY:
					{
						if (difficultyVote) { *difficultyVote = 0; }
						else if (allowProgress) { s_skill = 0; }
					} break;
					case BRIEF_BTN_MEDIUM:
					{
						if (difficultyVote) { *difficultyVote = 1; }
						else if (allowProgress) { s_skill = 1; }
					} break;
					case BRIEF_BTN_HARD:
					{
						if (difficultyVote) { *difficultyVote = 2; }
						else if (allowProgress) { s_skill = 2; }
					} break;
				}
			}
			// Reset.
			s_buttonPressed = -1;
			s_buttonHover = JFALSE;
		}

		// Keyboard shortcuts.

		// These need to be timer limited so that the scrolling works correctly.
		if (ltime_isFrameReady())
		{
			s_keyPressed = -1;
			if (TFE_Input::keyDown(KEY_UP))
			{
				s_keyPressed = BRIEF_BTN_UP;
				missionBriefing_scroll(-BRIEF_LINE_SCROLL);
			}
			else if (TFE_Input::keyDown(KEY_DOWN))
			{
				s_keyPressed = BRIEF_BTN_DOWN;
				missionBriefing_scroll(BRIEF_LINE_SCROLL);
			}
			
			if (TFE_Input::keyDown(KEY_PAGEUP))
			{
				missionBriefing_scroll(-BRIEF_PAGE_SCROLL);
			}
			else if (TFE_Input::keyDown(KEY_PAGEDOWN))
			{
				missionBriefing_scroll(BRIEF_PAGE_SCROLL);
			}
		}

		if ((allowProgress || difficultyVote) && TFE_Input::keyPressed(s_langKeys->k_easy))
		{
			s_keyPressed = BRIEF_BTN_EASY;
			if (difficultyVote) { *difficultyVote = 0; }
			else { s_skill = 0; }
		}
		else if ((allowProgress || difficultyVote) && TFE_Input::keyPressed(s_langKeys->k_med))
		{
			s_keyPressed = BRIEF_BTN_MEDIUM;
			if (difficultyVote) { *difficultyVote = 1; }
			else { s_skill = 1; }
		}
		else if ((allowProgress || difficultyVote) && TFE_Input::keyPressed(s_langKeys->k_hard))
		{
			s_keyPressed = BRIEF_BTN_HARD;
			if (difficultyVote) { *difficultyVote = 2; }
			else { s_skill = 2; }
		}

		const bool cancel = TFE_Input::keyPressed(s_langKeys->k_canc) || TFE_Input::keyPressed(KEY_ESCAPE);
		const bool alt = TFE_Input::keyDown(KEY_LALT) || TFE_Input::keyDown(KEY_RALT);
		const bool confirm = TFE_Input::keyPressed(KEY_O) || (TFE_Input::keyPressed(KEY_RETURN) && (!skipVote || !alt));
		if (cancel && (skipVote || allowProgress))
		{
			*abort = JTRUE;
			exitBriefing = skipVote ? JFALSE : JTRUE;
		}
		else if (!skipVote && allowProgress && confirm)
		{
			*abort = JFALSE;
			exitBriefing = JTRUE;
		}
		if (skipVote && *abort)
			*skipVote = JFALSE;

		return exitBriefing;
	}

	void missionBriefing_setDifficulty(s32 skill)
	{
		s_skill = skill;
	}

	JBool missionBriefing_update(s32* skill, JBool* abort, bool allowProgress, JBool* skipVote,
		s32* difficultyVote, bool acceptInput)
	{
		if (!s_briefingOpen)
		{
			*skill = s_skill;
			*abort = JFALSE;
			return JFALSE;
		}
		tfe_updateLTime();

		// Input
		*abort = JFALSE;
		if (acceptInput && missionBriefing_handleInput(abort, allowProgress, skipVote, difficultyVote))
		{
			s_briefingOpen = JFALSE;
			*skill = s_skill;
			vfb_forceToBlack();
			lcanvas_clear();
			return JFALSE;
		}

		*skill = s_skill;

		// Background
		lcanvas_eraseRect(&s_viewBounds);
		lactor_setState(s_menuActor, 0, 0);
		lactorAnim_draw(s_menuActor, &s_viewBounds, &s_viewBounds, 0, 0, JTRUE);

		// Buttons
		for (s32 i = 0; i < BRIEF_BTN_COUNT; i++)
		{
			lactor_setState(s_menuActor, briefingButtonState(BriefingButton(i)), 0);
			lactorAnim_draw(s_menuActor, &s_viewBounds, &s_viewBounds, 0, 0, JTRUE);
		}

		// Briefing Text.
		LRect rect = s_missionTextRect;
		s16 diff = ((rect.right - rect.left) - s_briefActor->w) >> 1;
		s16 x = diff + rect.left - s_briefActor->x;
		s16 y = (rect.top - s_briefActor->y) - s_briefY;

		lcanvas_setClip(&s_missionTextRect);
		lactorDelt_draw(s_briefActor, &rect, &s_missionTextRect, x, y, JTRUE);
		lcanvas_clearClipRect();

		menu_blitCursor(s_cursorPos.x, s_cursorPos.z, s_framebuffer);
		menu_blitToScreen();
		drawRemasterBriefing(x, y);
		return JTRUE;
	}
	
	///////////////////////////////////////////
	// Internal Implementation
	///////////////////////////////////////////
}
