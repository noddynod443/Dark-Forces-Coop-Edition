#include <chrono>
#include <cstring>

#include "darkForcesMain.h"
#include "agent.h"
#include "automap.h"
#include "config.h"
#include "briefingList.h"
#include "gameMessage.h"
#include "gameMusic.h"
#include "hud.h"
#include "item.h"
#include "mission.h"
#include "player.h"
#include "Coop/coopRuntime.h"
#include "Coop/coopDedicated.h"
#ifdef _WIN32
#include "Coop/coopCheckpoint.h"
#include <TFE_FileSystem/memorystream.h>
#include <TFE_Jedi/Level/levelData.h>
#endif
#include "../../../session/session.h"
#include "pickup.h"
#include "projectile.h"
#include "random.h"
#include "time.h"
#include "weapon.h"
#include "vueLogic.h"
#include "GameUI/menu.h"
#include "GameUI/agentMenu.h"
#include "GameUI/escapeMenu.h"
#include "GameUI/missionBriefing.h"
#include "GameUI/pda.h"
#include "Landru/lsystem.h"
#include "Landru/lmusic.h"
#include "Landru/lpalette.h"
#include <TFE_Jedi/Renderer/virtualFramebuffer.h>
#include "Landru/cutscene_film.h"
#include <TFE_DarkForces/Landru/cutscene.h>
#include <TFE_DarkForces/Landru/cutsceneList.h>
#include <TFE_DarkForces/Actor/actor.h>
#include <TFE_Game/reticle.h>
#include <TFE_Input/inputMapping.h>
#include <TFE_Memory/memoryRegion.h>
#include <TFE_Settings/settings.h>
#include <TFE_Ui/ui.h>
#include <cstdio>
#include <TFE_System/system.h>
#include <TFE_System/tfeMessage.h>
#include <TFE_FileSystem/paths.h>
#include <TFE_FileSystem/fileutil.h>
#include <TFE_FileSystem/filestream.h>
#include <TFE_ForceScript/scriptInterface.h>
#include <TFE_A11y/accessibility.h>
#include <TFE_Audio/midiPlayer.h>
#include <TFE_Audio/audioSystem.h>
#include <TFE_Asset/modelAsset_jedi.h>
#include <TFE_Asset/spriteAsset_Jedi.h>
#include <TFE_Archive/archive.h>
#include <TFE_Archive/zipArchive.h>
#include <TFE_Archive/gobMemoryArchive.h>
#include <TFE_Jedi/Level/rfont.h>
#include <TFE_Jedi/Level/level.h>
#include <TFE_Jedi/InfSystem/infSystem.h>
#include <TFE_Jedi/Task/task.h>
#include <TFE_Jedi/Renderer/jediRenderer.h>
#include <TFE_Jedi/Task/task.h>
#include <TFE_Jedi/IMuse/imuse.h>
#include <TFE_Jedi/Serialization/serialization.h>
#include <TFE_ExternalData/weaponExternal.h>
#include <TFE_ExternalData/pickupExternal.h>
#include <assert.h>

// Add texture callbacks.
#include <TFE_Jedi/Level/levelTextures.h>

using namespace TFE_Memory;
using namespace TFE_Input;

namespace TFE_DarkForces
{
	/////////////////////////////////////////////
	// Constants
	/////////////////////////////////////////////
	static const char* c_gobFileNames[] =
	{
		"DARK.GOB",
		"SOUNDS.GOB",
		"TEXTURES.GOB",
		"SPRITES.GOB",
	};

	static const char* c_optionalGobFileNames[] =
	{
		"enhanced.gob",
	};

	enum GameConstants
	{
		MAX_MOD_LFD = 16,
	};

	enum GameState
	{
		GSTATE_STARTUP_CUTSCENES = 0,
		GSTATE_AGENT_MENU,
		GSTATE_CUTSCENE,
		GSTATE_BRIEFING,
		GSTATE_MISSION,
		GSTATE_COOP_PRESENTATION,
		GSTATE_COUNT
	};

	enum GameMode
	{
		GMODE_END = -1,
		GMODE_CUTSCENE = 0,
		GMODE_BRIEFING = 1,
		GMODE_MISSION = 2,
	};

	struct CutsceneData
	{
		s32 levelIndex;
		GameMode nextGameMode;
		s32 cutscene;
	};

	static CutsceneData s_cutsceneData[] =
	{
		{ 1,  GMODE_CUTSCENE, 100 },
		{ 1,  GMODE_BRIEFING,   0 },
		{ 1,  GMODE_MISSION,	0 },
		{ 1,  GMODE_CUTSCENE, 150 },

		{ 2,  GMODE_CUTSCENE, 200 },
		{ 2,  GMODE_BRIEFING,   0 },
		{ 2,  GMODE_MISSION,    0 },
		{ 2,  GMODE_CUTSCENE, 250 },

		{ 3,  GMODE_CUTSCENE, 300 },
		{ 3,  GMODE_BRIEFING,   0 },
		{ 3,  GMODE_MISSION,	0 },
		{ 3,  GMODE_CUTSCENE, 350 },

		{ 4,  GMODE_CUTSCENE, 400 },
		{ 4,  GMODE_BRIEFING,   0 },
		{ 4,  GMODE_MISSION,    0 },
		{ 4,  GMODE_CUTSCENE, 450 },

		{ 5,  GMODE_CUTSCENE, 500 },
		{ 5,  GMODE_BRIEFING,	0 },
		{ 5,  GMODE_MISSION,	0 },
		{ 5,  GMODE_CUTSCENE, 550 },

		{ 6,  GMODE_CUTSCENE, 600 },
		{ 6,  GMODE_BRIEFING,	0 },
		{ 6,  GMODE_MISSION,	0 },
		{ 6,  GMODE_CUTSCENE, 650 },

		{ 7,  GMODE_CUTSCENE, 700 },
		{ 7,  GMODE_BRIEFING,	0 },
		{ 7,  GMODE_MISSION,	0 },
		{ 7,  GMODE_CUTSCENE, 750 },

		{ 8,  GMODE_CUTSCENE, 800 },
		{ 8,  GMODE_BRIEFING,	0 },
		{ 8,  GMODE_MISSION, 	0 },
		{ 8,  GMODE_CUTSCENE, 850 },

		{ 9,  GMODE_CUTSCENE, 900 },
		{ 9,  GMODE_BRIEFING,	0 },
		{ 9,  GMODE_MISSION,	0 },
		{ 9,  GMODE_CUTSCENE, 950 },

		{ 10, GMODE_CUTSCENE,1000 },
		{ 10, GMODE_BRIEFING,   0 },
		{ 10, GMODE_MISSION,	0 },
		{ 10, GMODE_CUTSCENE,1050 },

		{ 11, GMODE_CUTSCENE,1100 },
		{ 11, GMODE_BRIEFING,	0 },
		{ 11, GMODE_MISSION,	0 },
		{ 11, GMODE_CUTSCENE,1150 },

		{ 12, GMODE_CUTSCENE,1200 },
		{ 12, GMODE_BRIEFING,	0 },
		{ 12, GMODE_MISSION,	0 },
		{ 12, GMODE_CUTSCENE,1250 },

		{ 13, GMODE_CUTSCENE,1300 },
		{ 13, GMODE_BRIEFING,	0 },
		{ 13, GMODE_MISSION,	0 },
		{ 13, GMODE_CUTSCENE,1350 },

		{ 14, GMODE_CUTSCENE,1400 },
		{ 14, GMODE_BRIEFING,   0 },
		{ 14, GMODE_MISSION,	0 },
		{ 14, GMODE_CUTSCENE,1450 },
		{ 14, GMODE_CUTSCENE,1500 },	//	game ending.
		// Game flow end (restart).
		{ -1, GMODE_END, -1 }
	};

	/////////////////////////////////////////////
	// Internal State
	/////////////////////////////////////////////
	struct RunGameState
	{
		s32 argCount = 0;
		char* args[64] = { 0 };

		JBool cutscenesEnabled = JTRUE;
		JBool localMsgLoaded   = JFALSE;
		s32   startLevel       = 0;
		GameState state        = GSTATE_STARTUP_CUTSCENES;
		s32   levelIndex       = 0;
		s32   cutsceneIndex    = 0;
		JBool abortLevel       = JFALSE;
	};
	struct SharedGameState
	{
		GameMessages localMessages = {};
		GameMessages hotKeyMessages = {};
		TextureData* diskErrorImg = nullptr;
		Font* swFont1 = nullptr;
		Font* mapNumFont = nullptr;
		SoundSourceId screenShotSndSrc = NULL_SOUND;
		BriefingList  briefingList = { 0 };
		JBool gameStarted = JFALSE;

		Task* loadMissionTask = nullptr;
		CutsceneState* cutsceneList = nullptr;
		char customGobName[256] = "";
		LangHotkeys langKeys;
	};
	static RunGameState   s_runGameState = {};
	static SharedGameState s_sharedState = {};
	using TFE_Coop::Presentation;
	using TFE_Coop::PresentationAdvance;
	using PresentationClock = std::chrono::steady_clock;
	struct CoopPresentation
	{
		Presentation step = Presentation::None;
		PresentationClock::time_point opened{};
		s32 skill = 1;
		bool active = false;
		bool reported = false;
		bool forceSkip = false;
		u8 sequence = 0;
		u16 film = 0;
		s32 lastVoted = -1;
		s32 lastConnected = -1;
	};
	static CoopPresentation s_coopPresentation;
	static bool s_coopPresentationRelativeMode = false;

	/////////////////////////////////////////////
	// Forward Declarations
	/////////////////////////////////////////////
	void printGameInfo();
	void processCommandLineArgs(s32 argCount, const char* argv[], char* startLevel);
	void enableCutscenes(JBool enable);
	void loadCustomGob(const char* gobName);
	void setInitialLevel(const char* levelName);
	s32  loadLocalMessages();
	void buildSearchPaths();
	bool openGobFiles();
	void gameStartup();
	void loadAgentAndLevelData();
	void startNextMode();
	void closeCoopPresentation(bool preserveMusic = false);
	void freeAllMidi();
	void pauseLevelSound();
	void resumeLevelSound();

	/////////////////////////////////////////////
	// API
	/////////////////////////////////////////////

	// This is the equivalent of the initial part of main() in Dark Forces DOS.
	// This part loads and sets up the game.
	bool DarkForces::runGame(s32 argCount, const char* argv[], Stream* stream)
	{
		// TFE: Initially disable the reticle.
		reticle_enable(false);

		if (!stream)
		{
			// Normal start.
			s_runGameState.argCount = min(64, argCount);
			for (s32 i = 0; i < s_runGameState.argCount; i++)
			{
				if (i == 0)
				{
					// No need to store the executable path, just put in a dummy value so everything else works as-is.
					s_runGameState.args[i] = (char*)game_alloc(strlen("ExeName") + 1);
					strcpy(s_runGameState.args[i], "ExeName");
				}
				else
				{
					s_runGameState.args[i] = (char*)game_alloc(strlen(argv[i]) + 1);
					strcpy(s_runGameState.args[i], argv[i]);
				}
			}
		}
		else
		{
			// Start from save game.
			SERIALIZE(SaveVersionInit, s_runGameState.argCount, 0);
			for (s32 i = 0; i < s_runGameState.argCount; i++)
			{
				u32 length;
				SERIALIZE(SaveVersionInit, length, 0);

				s_runGameState.args[i] = (char*)game_alloc(length + 1);
				SERIALIZE_BUF(SaveVersionInit, s_runGameState.args[i], length);
				s_runGameState.args[i][length] = 0;
			}

			argCount = s_runGameState.argCount;
			argv = (const char**)s_runGameState.args;
		}

		char startLevel[TFE_MAX_PATH] = "";
		bitmap_setAllocator(s_gameRegion);

		bitmap_setCoreArchives(c_gobFileNames, TFE_ARRAYSIZE(c_gobFileNames));

		printGameInfo();
		buildSearchPaths();
		processCommandLineArgs(argCount, argv, startLevel);
		loadLocalMessages();
		if (!openGobFiles())
			return false;
		if (!coopConfigure(argCount, argv, stream != nullptr))
			return false;
		if (coopEnabled())
		{
			enableCutscenes(JFALSE);
			startLevel[0] = 0;
		}

		// Sound is initialized before the task system.
		sound_open(s_gameRegion);

		TFE_Jedi::task_setDefaults();
		TFE_Jedi::task_setMinStepInterval(1.0f / f32(TICKS_PER_SECOND));
		if (!coopDedicated)
			TFE_Jedi::setupInitCameraAndLights();
		config_startup();
		gameStartup();
		loadAgentAndLevelData();
		if (!coopDedicated)
			lsystem_init();

		setInitialLevel(startLevel);
		if (!coopDedicated)
		{
			renderer_init();
			agentMenu_load(&s_sharedState.langKeys);
			escapeMenu_load(&s_sharedState.langKeys);
			renderer_addHudTextureCallback(TFE_Jedi::level_getLevelTextures);
			renderer_addHudTextureCallback(TFE_Jedi::level_getObjectTextures);
		}

		// Deserialize.
		if (stream)
		{
			SERIALIZE(SaveVersionInit, s_runGameState.cutscenesEnabled, JTRUE);
			SERIALIZE(SaveVersionInit, s_runGameState.localMsgLoaded, JFALSE);
			SERIALIZE(SaveVersionInit, s_runGameState.startLevel, 0);
			SERIALIZE(SaveVersionInit, s_runGameState.state, GSTATE_STARTUP_CUTSCENES);
			SERIALIZE(SaveVersionInit, s_runGameState.levelIndex, 0);
			SERIALIZE(SaveVersionInit, s_runGameState.cutsceneIndex, 0);
			SERIALIZE(SaveVersionInit, s_runGameState.abortLevel, 0);
		}

		s_sharedState.gameStarted = JTRUE;
		sound_setLevelStart();

		// TFE
		TFE_ScriptInterface::registerScriptInterface(API_GAME);
		TFE_ScriptInterface::setAPI(API_GAME, nullptr);

		return true;
	}

	void DarkForces::exitGame()
	{
		closeCoopPresentation();
		cutscene_abort();
		if (!coopKeepLobbyOnGameExit())
			coopEnd();
		if (s_sharedState.gameStarted)
		{
			saveLevelStatus();
		}
		freeAllMidi();

		gameMessage_freeBuffer();
		briefingList_freeBuffer();
		cutsceneList_freeBuffer();
		cutsceneFilm_reset();
		if (!coopDedicated)
			lsystem_destroy();
		bitmap_clearAll();

		// Clear paths and archives.
		TFE_Paths::clearSearchPaths();
		TFE_Paths::clearLocalArchives();
		task_shutdown();

		// Sound is destroyed after the task system.
		sound_close();
		config_shutdown();

		// TFE Specific
		// Reset state
		actor_exitState();
		weapon_resetState();
		renderer_resetState();
		agentMenu_resetState();
		menu_resetState();
		pda_resetState();
		escapeMenu_resetState();
		vue_resetState();
		if (!coopDedicated)
			lsystem_destroy();
		hud_reset();

		// TFE
		TFE_Sprite_Jedi::freeAll();
		TFE_Model_Jedi::freeAll();
		reticle_enable(false);
		texturepacker_reset();
		freeLevelScript();

		TFE_MidiPlayer::resume();
		TFE_Audio::resume();

		TFE_Jedi::renderer_destroy();

		// Reset state.
		s_sharedState = SharedGameState{};
		s_runGameState = {};

		// TFE - Script system.
		TFE_ScriptInterface::reset();
	}

	void DarkForces::pauseGame(bool pause)
	{
		mission_pause(pause ? JTRUE : JFALSE);
	}

	bool DarkForces::isPaused()
	{
		return s_gamePaused;
	}

	void DarkForces::pauseSound(bool pause)
	{
		if (pause) { pauseLevelSound(); }
		else { resumeLevelSound(); }
	}

	void DarkForces::restartMusic()
	{
		gameMusic_setState(MUS_STATE_NULLSTATE);
		ImReintializeMidi();
		gameMusic_setState(MUS_STATE_STALK);
	}

	void handleLevelComplete()
	{
		s32 completedLevelIndex = agent_getLevelIndex();
		u8 diff = s_agentData[s_agentId].difficulty;

		// Save the level completion, inventory and other stats into the agent data and then save to disk.
		agent_saveLevelCompletion(diff, completedLevelIndex);
		agent_updateAgentSavedData();
		agent_saveInventory(s_agentId, completedLevelIndex + 1);
		agent_setNextLevelByIndex(completedLevelIndex + 1);
	}

	void saveLevelStatus()
	{
		if (s_levelComplete)
		{
			handleLevelComplete();
		}
		else
		{
			agent_updateAgentSavedData();
		}
	}

	bool DarkForces::canSave()
	{
		return !coopEnabled() && s_runGameState.state == GSTATE_MISSION;
	}

	void DarkForces::getLevelName(char* name)
	{
		const char* levelName = agent_getLevelDisplayName();
		if (levelName)
		{
			strcpy(name, levelName);
		}
		else
		{
			name[0] = 0;
		}
	}

	void DarkForces::getLevelId(char* name)
	{
		const char* levelName = agent_getLevelName();
		if (levelName)
		{
			strcpy(name, levelName);
		}
		else
		{
			name[0] = 0;
		}
	}

	void skipToLevelNextScene(s32 index)
	{
		if (!index) { return; }

		s_invalidLevelIndex = JTRUE;
		for (s32 i = 0; i < TFE_ARRAYSIZE(s_cutsceneData); i++)
		{
			if (s_cutsceneData[i].levelIndex >= 0 && s_cutsceneData[i].levelIndex == index && s_cutsceneData[i].nextGameMode == GMODE_BRIEFING)
			{
				s_runGameState.cutsceneIndex = i - 1;
				s_invalidLevelIndex = JFALSE;
				break;
			}
		}
	}

	static s32 nativeCampaignScene(s32 mission, GameMode mode, bool afterMission = false, s32 occurrence = 0)
	{
		bool completed = false;
		for (s32 index = 0; index < TFE_ARRAYSIZE(s_cutsceneData); ++index)
		{
			const CutsceneData& scene = s_cutsceneData[index];
			if (scene.levelIndex != mission)
				continue;
			if (scene.nextGameMode == mode && completed == afterMission && occurrence-- == 0)
				return index;
			if (scene.nextGameMode == GMODE_MISSION)
				completed = true;
		}
		return -1;
	}

	static BriefingInfo* nativeBriefing(const char* levelName)
	{
		for (s32 i = 0; levelName && i < s_sharedState.briefingList.count; ++i)
		{
			auto& briefing = s_sharedState.briefingList.briefing[i];
			if (strcasecmp(levelName, briefing.mission) == 0)
				return &briefing;
		}
		return nullptr;
	}

	void closeCoopPresentation(bool preserveMusic)
	{
		switch (s_coopPresentation.step)
		{
			case Presentation::Briefing:
				if (escapeMenu_isOpen())
					escapeMenu_close();
				missionBriefing_cleanup();
				break;
			case Presentation::Prologue:
			case Presentation::Debrief:
			case Presentation::Arrival:
			case Presentation::Ending:
				cutscene_abort(preserveMusic);
				break;
			default:
				return;
		}
		TFE_Input::clearAccumulatedMouseMove();
		TFE_A11Y::clearActiveCaptions();
	}

	static void beginCoopPresentation(Presentation first)
	{
		s_coopPresentation = {};
		s_coopPresentationRelativeMode = TFE_Input::relativeModeEnabled();
		TFE_Input::enableRelativeMode(false);
		s_runGameState.state = GSTATE_COOP_PRESENTATION;
		if (!coopClient())
		{
			const auto step = coopDedicated ? (coopCampaignEnding() ? Presentation::Done : Presentation::Briefing) : first;
			coopSetPresentation(step, coopDifficulty());
		}
	}

	static Presentation followingPresentation(Presentation step)
	{
		switch (step)
		{
			case Presentation::Prologue: return Presentation::Arrival;
			case Presentation::Debrief: return coopCampaignEnding() ? Presentation::Ending : Presentation::Arrival;
			case Presentation::Arrival: return Presentation::Briefing;
			case Presentation::Briefing: return Presentation::Launch;
			case Presentation::Ending: return Presentation::Done;
			default: return Presentation::None;
		}
	}

	static const char* presentationName(Presentation step)
	{
		switch (step)
		{
			case Presentation::Prologue: return "prologue";
			case Presentation::Debrief: return "debrief";
			case Presentation::Arrival: return "arrival";
			case Presentation::Briefing: return "briefing";
			case Presentation::Launch: return "launch";
			case Presentation::Ending: return "ending";
			case Presentation::Done: return "done";
			default: return "none";
		}
	}

	static void playCoopPresentation(Presentation step, bool continuingMovie)
	{
		const s32 mission = s_runGameState.levelIndex;
		s_coopPresentation = {};
		s_coopPresentation.step = step;
		s_coopPresentation.sequence = coopPresentationSequence();
		s_coopPresentation.opened = PresentationClock::now();
		s_coopPresentation.skill = coopDifficulty();
		s_coopPresentation.reported = false;
		s_coopPresentation.active = false;
		if (step == Presentation::Briefing)
		{
			const char* level = agent_getLevelName();
			lmusic_reset();
			if (const BriefingInfo* brief = nativeBriefing(level))
			{
				missionBriefing_start(brief->archive, brief->bgAnim, level, brief->palette, coopDifficulty(), &s_sharedState.langKeys);
				s_coopPresentation.active = missionBriefing_isOpen();
			}
			TFE_System::logWrite(s_coopPresentation.active ? LOG_MSG : LOG_WARNING, "Coop",
				"Campaign presentation stage=briefing mission=%d level=%s loaded=%d", mission, level, s_coopPresentation.active);
		}
		else
		{
			const bool debrief = step == Presentation::Debrief;
			const bool afterMission = debrief || step == Presentation::Ending;
			const s32 sceneMission = debrief && !coopCampaignEnding() ? mission - 1 : mission;
			const s32 index = nativeCampaignScene(sceneMission, GMODE_CUTSCENE, afterMission, step == Presentation::Ending ? 1 : 0);
			const u16 film = coopPresentationFilm();
			const s32 scene = film ? film : step == Presentation::Prologue ? 10 : index < 0 ? 0 : s_cutsceneData[index].cutscene;
			s_coopPresentation.film = u16(scene);
			const bool listed = cutscene_isListed(scene);
			if (continuingMovie)
				cutscene_continueRemasterMovie(scene);
			if (continuingMovie || (listed && cutscene_play(scene)))
				s_coopPresentation.active = cutscene_hasPlayback();
			TFE_System::logWrite(!listed || s_coopPresentation.active ? LOG_MSG : LOG_WARNING, "Coop",
				"Campaign presentation stage=%s mission=%d native=%d loaded=%d listed=%d",
				presentationName(step), mission, scene, s_coopPresentation.active, listed);
		}
		if (coopClient())
		{
			coopPresentationSeen();
		}
	}

	static u16 nextCoopFilm(u16 film)
	{
		for (const CutsceneState* scene = s_sharedState.cutsceneList; scene && scene->id != SCENE_EXIT; ++scene)
		{
			if (scene->id != film)
				continue;
			const auto next = cutscenePlaybackNext(film, scene->nextId);
			return next > 0 && next != film && cutscene_isListed(next) ? u16(next) : 0;
		}
		return 0;
	}

	static u16 nextPresentationFilm(u16 film, PresentationAdvance advance)
	{
		u16 next = nextCoopFilm(film);
		const auto group = cutscene_remasterGroup(film);
		if (advance >= PresentationAdvance::VoteSkip && group)
		{
			// A native chain can have at most one entry for each scene.
			for (s32 guard = 0; next && cutscene_remasterGroup(next) == group; ++guard)
			{
				if (guard >= 32)
					return 0;
				next = nextCoopFilm(next);
			}
		}
		return next;
	}

	static void consumePresentationInput()
	{
		TFE_Input::clearMouseButtonPressed(MBUTTON_LEFT);
		for (const KeyboardCode key : {KEY_RETURN, KEY_ESCAPE, KEY_F10})
		{
			TFE_Input::consumeKeyUntilRelease(key);
			inputMapping_clearKeyBinding(key);
		}
	}

	static void drawSkipTally(Presentation step, s32 voted, s32 connected)
	{
		if (!TFE_Ui::isGuiFrameActive())
			return;
		char label[72];
		if (step == Presentation::Briefing)
			std::snprintf(label, sizeof(label), "Ready: %d/%d needed (%d players)%s", voted, connected / 2 + 1,
				connected, coopLocalPresentationVote() ? " - You are ready" : "");
		else
			std::snprintf(label, sizeof(label), "Skip cinematic: %d/%d", voted, connected);
		const ImVec2 size = ImGui::CalcTextSize(label);
		const ImVec2 pos(ImGui::GetIO().DisplaySize.x - size.x - 18.0f, 12.0f);
		ImDrawList* draw = ImGui::GetForegroundDrawList();
		draw->AddRectFilled(ImVec2(pos.x - 6.0f, pos.y - 4.0f),
			ImVec2(pos.x + size.x + 6.0f, pos.y + size.y + 4.0f), IM_COL32(0, 0, 0, 185), 3.0f);
		draw->AddText(pos, IM_COL32(240, 240, 240, 255), label);
	}

	static void drawBriefingDifficultyTally(s32 connected)
	{
		const auto* session = coopMissionNetworkSession();
		if (!session || !TFE_Ui::isGuiFrameActive())
			return;
		const auto counts = session->briefingDifficultyCounts();
		const auto agreed = session->agreedBriefingDifficulty();
		char label[120];
		std::snprintf(label, sizeof(label), "Easy: %u/%d | Medium: %u/%d | Hard: %u/%d%s",
			unsigned(counts[0]), connected, unsigned(counts[1]), connected, unsigned(counts[2]), connected,
			agreed ? "  -  Agreed" : "");
		const ImVec2 size = ImGui::CalcTextSize(label);
		ImDrawList* draw = ImGui::GetForegroundDrawList();
		draw->AddRectFilled(ImVec2(12.0f, 8.0f), ImVec2(size.x + 24.0f, size.y + 16.0f),
			IM_COL32(0, 0, 0, 185), 3.0f);
		draw->AddText(ImVec2(18.0f, 12.0f), IM_COL32(240, 240, 240, 255), label);
	}

	static void openBriefingEscapeMenu()
	{
		const auto* screenPalette = vfb_getPalette();
		u8 palette[256 * 3];
		for (s32 index = 0; index < 256; ++index)
		{
			const u32 color = screenPalette[index];
			palette[index * 3] = u8(color & 255) >> 2;
			palette[index * 3 + 1] = u8((color >> 8) & 255) >> 2;
			palette[index * 3 + 2] = u8((color >> 16) & 255) >> 2;
		}
		consumePresentationInput();
		escapeMenu_open(vfb_getCpuBuffer(), palette, true);
		TFE_System::logWrite(LOG_MSG, "Coop", "Native escape menu opened from briefing");
	}

	static bool updateBriefingEscapeMenu(bool host)
	{
		const auto action = escapeMenu_update();
		vfb_swap();
		if (action == ESC_CONTINUE)
			return true;

		consumePresentationInput();
		if (action == ESC_RETURN || action == ESC_CONFIG)
		{
			lpalette_putScreenPal();
			if (action == ESC_CONFIG)
				TFE_System::postSystemUiRequest();
			TFE_System::logWrite(LOG_MSG, "Coop", "Native escape menu returned to briefing");
			return true;
		}

		TFE_System::logWrite(LOG_MSG, "Coop", "Native briefing exit confirmed action=%d host=%d", s32(action), host);
		if (action == ESC_ABORT_OR_NEXT && coopAbortActiveMission())
		{
			lpalette_putScreenPal();
			return true;
		}
		const bool returnToMenu = action != ESC_QUIT || TFE_Settings::getSystemSettings()->gameQuitExitsToMenu;
		const bool frontEnd = returnToMenu && coopRequestFrontEnd(host ?
			"The host ended the cooperative session." : "You left the cooperative session.");
		closeCoopPresentation();
		s_coopPresentation = {};
		coopEnd();
		if (!frontEnd)
			TFE_System::postQuitMessage();
		return false;
	}

	static void updateCoopPresentation()
	{
		Presentation step = Presentation::None;
		if (!coopPollPresentation(step))
		{
			closeCoopPresentation();
			s_coopPresentation = {};
			TFE_Input::enableRelativeMode(s_coopPresentationRelativeMode);
			if (!coopRequestFrontEnd("The multiplayer connection ended during presentation."))
				TFE_System::postQuitMessage();
			return;
		}
		if (step == Presentation::None)
		{
			if (coopReturnLobbyFromPresentation())
			{
				closeCoopPresentation();
				s_coopPresentation = {};
				if (coopRetainedInGameLobby())
					s_runGameState.state = GSTATE_AGENT_MENU;
			}
			return;
		}
		if (coopPresentationSequence() != s_coopPresentation.sequence)
		{
			if (s_coopPresentation.step != Presentation::None)
				consumePresentationInput();
			const auto advance = coopPresentationAdvance();
			const u16 nextFilm = coopPresentationFilm();
			const auto group = cutscene_remasterGroup(s_coopPresentation.film);
			const bool continuingMovie = advance == PresentationAdvance::Continued &&
				step == s_coopPresentation.step && group && cutscene_remasterGroup(nextFilm) == group &&
				cutscene_usesRemasterMovie();
			const bool carryOpeningMusic = !continuingMovie && advance == PresentationAdvance::Continued &&
				s_coopPresentation.step == Presentation::Prologue && step == Presentation::Prologue &&
				nextFilm != 0 && nextFilm == nextCoopFilm(s_coopPresentation.film);
			if (!continuingMovie)
				closeCoopPresentation(carryOpeningMusic);
			else
				TFE_System::logWrite(LOG_MSG, "Remaster movie", "Continuing grouped playback film=%u to=%u",
					unsigned(s_coopPresentation.film), unsigned(nextFilm));
			if (carryOpeningMusic)
				TFE_System::logWrite(LOG_MSG, "Coop", "Opening score continues film=%u to=%u midiPlaying=%d",
					unsigned(s_coopPresentation.film), unsigned(nextFilm), lmusic_isPlaying());
			if (step == Presentation::Done || step == Presentation::Launch)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Campaign presentation stage=%s mission=%d difficulty=%d",
					presentationName(step), s_runGameState.levelIndex, coopDifficulty());
				s_coopPresentation = {};
				TFE_Input::enableRelativeMode(s_coopPresentationRelativeMode);
				if (step == Presentation::Done)
				{
					const bool returnToMenu = coopRequestFrontEnd("The cooperative campaign is complete.");
					coopEnd();
					if (!returnToMenu)
						TFE_System::postQuitMessage();
					return;
				}
				s_runGameState.cutsceneIndex = nativeCampaignScene(s_runGameState.levelIndex, GMODE_MISSION);
				s_invalidLevelIndex = s_runGameState.cutsceneIndex < 0;
				startNextMode();
				return;
			}
			if (coopDedicated)
			{
				s_coopPresentation = {};
				s_coopPresentation.sequence = coopPresentationSequence();
				TFE_System::logWrite(LOG_MSG, "Dedicated", "Waiting for native briefing confirmation mission=%d",
					s_runGameState.levelIndex);
			}
			else
				playCoopPresentation(step, continuingMovie);
		}
		if (coopDedicated)
		{
			s32 voted, connected;
			coopSkipTally(voted, connected);
			if (voted != s_coopPresentation.lastVoted || connected != s_coopPresentation.lastConnected)
			{
				TFE_System::logWrite(LOG_MSG, "Dedicated", "Briefing readiness mission=%d voted=%d players=%d",
					s_runGameState.levelIndex, voted, connected);
				s_coopPresentation.lastVoted = voted;
				s_coopPresentation.lastConnected = connected;
			}
			if (step == Presentation::Briefing && voted > connected / 2 &&
				coopSetPresentation(Presentation::Launch, coopDifficulty()))
				TFE_System::logWrite(LOG_MSG, "Dedicated", "Briefing approved mission=%d", s_runGameState.levelIndex);
			return;
		}
		const bool host = !coopClient();
		const bool alt = TFE_Input::keyDown(KEY_LALT) || TFE_Input::keyDown(KEY_RALT);
		if (host && step != Presentation::Briefing && !alt && TFE_Input::keyPressed(KEY_F10))
		{
			s_coopPresentation.forceSkip = true;
			TFE_Input::consumeKeyUntilRelease(KEY_F10);
		}
		JBool vote = JFALSE;
		if (s_coopPresentation.active)
		{
			if (step == Presentation::Briefing)
			{
				if (escapeMenu_isOpen())
				{
					if (!updateBriefingEscapeMenu(host))
						return;
				}
				else
				{
					JBool abort = JFALSE;
					s32 difficultyVote = -1;
					auto* session = coopMissionNetworkSession();
					const auto agreed = session ? session->agreedBriefingDifficulty() : std::nullopt;
					missionBriefing_setDifficulty(agreed.value_or(u8(coopDifficulty())));
					s_coopPresentation.active = missionBriefing_update(&s_coopPresentation.skill, &abort, false, &vote,
						&difficultyVote, !coopLocalAppearanceOpen());
					if (difficultyVote >= 0 && session)
						session->voteBriefingDifficulty(u8(difficultyVote));
					if (abort)
						openBriefingEscapeMenu();
				}
			}
			else
			{
				// The following opening films have no new MIDI sequence and
				// use the score started by the first title card.
				const bool carryOpeningMusic = step == Presentation::Prologue && nextCoopFilm(s_coopPresentation.film);
				s_coopPresentation.active = cutscene_update(false, false, carryOpeningMusic);
				if (!cutscene_usesRemasterMovie() && TFE_A11Y::cutsceneCaptionsEnabled())
					TFE_A11Y::drawCaptions();
			}
			if (s_coopPresentation.active && !s_coopPresentation.reported)
			{
				s_coopPresentation.reported = true;
				TFE_System::logWrite(LOG_MSG, "Coop", "Campaign presentation shown stage=%s mission=%d",
					presentationName(step), s_runGameState.levelIndex);
			}
		}
		if (step != Presentation::Briefing)
		{
			vote = TFE_Input::mousePressed(MBUTTON_LEFT) || TFE_Input::keyPressed(KEY_ESCAPE) ||
				(TFE_Input::keyPressed(KEY_RETURN) && !alt);
		}
		if (vote)
		{
			coopVoteToSkip(step == Presentation::Briefing);
			consumePresentationInput();
		}

		s32 voted, connected;
		coopSkipTally(voted, connected);
		if (s_coopPresentation.reported)
		{
			drawSkipTally(step, voted, connected);
			if (step == Presentation::Briefing)
				drawBriefingDifficultyTally(connected);
			if (voted != s_coopPresentation.lastVoted || connected != s_coopPresentation.lastConnected)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Skip tally sequence=%u voted=%d connected=%d",
					s_coopPresentation.sequence, voted, connected);
				s_coopPresentation.lastVoted = voted;
				s_coopPresentation.lastConnected = connected;
			}
		}
		const auto dwell = step == Presentation::Prologue ? std::chrono::milliseconds(11200) : std::chrono::milliseconds(900);
		const bool probeAdvance = coopPresentationProbe() && PresentationClock::now() - s_coopPresentation.opened >= dwell;
		const bool unanimous = connected > 0 && voted == connected;
		const bool briefing = step == Presentation::Briefing;
		if (briefing && probeAdvance)
			coopVoteToSkip(true);
		if (!briefing)
		{
			const auto film = s_coopPresentation.film;
			const auto next = nextCoopFilm(film);
			// HD presentation stays active across intermediate Classic cuts. Only
			// the final shared cut waits for the HD participant's movie to finish.
			const bool intermediate = cutscene_usesRemasterMovie() && next &&
				cutscene_remasterGroup(film) == cutscene_remasterGroup(next);
			if (!s_coopPresentation.active || intermediate)
				coopPresentationFinished();
		}
		const bool advance = briefing ? voted > connected / 2 :
			coopAllPresentationFinished() || unanimous || s_coopPresentation.forceSkip || probeAdvance;
		if (host && advance)
		{
			auto reason = !briefing && s_coopPresentation.forceSkip ? PresentationAdvance::HostSkip :
				!briefing && unanimous ? PresentationAdvance::VoteSkip : PresentationAdvance::Playback;
			const u16 film = probeAdvance ? 0 : nextPresentationFilm(s_coopPresentation.film, reason);
			if (reason == PresentationAdvance::Playback && film && cutscene_remasterGroup(film) &&
				cutscene_remasterGroup(s_coopPresentation.film) == cutscene_remasterGroup(film))
				reason = PresentationAdvance::Continued;
			if (coopSetPresentation(film ? step : followingPresentation(step), s_coopPresentation.skill, film, reason))
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Presentation advance sequence=%u reason=%s next-film=%u",
					s_coopPresentation.sequence, reason == PresentationAdvance::HostSkip ? "host" :
						reason == PresentationAdvance::VoteSkip ? "vote" : "playback", film);
			}
		}
	}

	void DarkForces::getModList(char* modList)
	{
		strcpy(modList, s_sharedState.customGobName);
	}

	/**********The basic structure of the Dark Forces main loop is as follows:***************
	while (1)  // <- This will be replaced by the function call from the main TFE loop.
	{
		// TFE: This becomes a game state in TFE - where runAgentMenu() gets an update function - it can't loop forever.
		s32 levelIndex = runAgentMenu();  <- this loops internally until complete and returns the level to load.
		updateAgentSavedData();	// handle any agent changes.

		// Invalid level index just maps back to the runAgentMenu().
		if (levelIndex <= 0) { continue; }  // <- This becomes a return in TFE, back off and try again.

		// Then we go through the list of cutscenes, looking for the first instance that matches our desired level.
		s32 levelDataIndex;	// <- this is the index into the cutscene list.
		for (s32 i = 0; ; i++)
		{
			if (cutsceneData[i].levelIndex >= 0 && s_agentLevelData[n].levelIndex == levelIndex)
			{
				levelDataIndex = i;
				break;
			}
		}
		// Then do some init setup for the next level ahead of time; the actual loading will happen after the cutscenes and mission briefing.
		setLevelByIndex(levelIndex);

		// The inner most loop - this cycles through the cutscene entries, each of which lists the game mode.
		// TFE: Again this becomes a game state, where each iteration through this loop is from a single function call into loopGame().
		while (!s_invalidLevelIndex && !s_abortLevel)
		{
			GameMode mode = s_agentLevelData[levelDataIndex].nextGameMode;
			switch (mode)
			{
				case GMODE_ERROR:
					// Error out.
				break;
				case GMODE_CUTSCENE:
					// TFE: Cutscene playback becomes a state.
					// Play the cutscene
					levelDataIndex++;	// <- next loop, this goes to the next cutscene or instruction.
				break;
				case GMODE_BRIEFING:
					// TFE: Briefing becomes a state.
					// Handle the mission briefing.
					levelDataIndex++;	// <- next loop, this goes to the next cutscene or instruction.
				break;
				case GMODE_MISSION:
					// TFE: In Mission becomes a state, but here the Task System will take up the slack (which will act very similarly to the original game).
					// Create the loadMission task, which will then create the main task, etc.
					// Start the level music.
					// Read saved game data for this agent and this level.
					// Launch the level load task.
					// After returning from the level load task, stop the music.
					// If not complete set abortLevel to true (which breaks out of this inner loop) otherwise

					// Save the game state and level completion info to disk.
					levelDataIndex++;	// <- next loop, this goes to the next cutscene or instruction.
					levelIndex++;
					setNextLevelByIndex(levelIndex);	// <- prepares the next level for when we get to it after the cutscenes and briefing.
				break;
			}
		}  // Inner Loop
	}  // Outer Loop
	****************************************************/
#ifdef _WIN32
	static void describeCheckpointProbe(const char* action)
	{
		if (agent_getLevelIndex() == 4)
			infResearchProbeCommand(action, s_playerObject);
		unsigned goals = 0, pickups = 0, actors = 0;
		u32 planes = 2166136261u;
		for (const auto& kind : s_levelState.complete)
			for (const auto complete : kind)
				goals += complete != 0;
		for (u32 i = 0; i < s_levelState.sectorCount; ++i)
		{
			const auto& sector = s_levelState.sectors[i];
			planes = (planes ^ u32(sector.floorHeight)) * 16777619u;
			planes = (planes ^ u32(sector.ceilingHeight)) * 16777619u;
			for (s32 slot = 0; slot < sector.objectCapacity; ++slot)
			{
				const auto* object = sector.objectList[slot];
				if (!object)
					continue;
				pickups += (object->entityFlags & ETFLAG_PICKUP) && object->worldWidth;
				actors += (object->entityFlags & ETFLAG_AI_ACTOR) != 0;
			}
		}
		TFE_System::logWrite(LOG_MSG, "Coop", "World checkpoint %s mission=%d sector=%d pos=%d,%d,%d "
			"health=%d shields=%d plans=%d goals=%u pickups=%u actors=%u planes=%u",
			action, agent_getLevelIndex(), s_playerObject && s_playerObject->sector ? s_playerObject->sector->index : -1,
			s_playerObject ? s_playerObject->posWS.x : 0, s_playerObject ? s_playerObject->posWS.y : 0,
			s_playerObject ? s_playerObject->posWS.z : 0, s_playerInfo.health, s_playerInfo.shields,
			int(s_playerInfo.itemPlans != 0), goals, pickups, actors, planes);
	}
#endif

	void DarkForces::loopGame()
	{
#ifdef _WIN32
		if (const auto* checkpoint = coopTakeWorldCheckpointRestoreProbe())
		{
			MemoryStream stream;
			const u8 mission = checkpoint->mission;
			// The authored level was loaded only to obtain the shared geometry baseline.
			// Drop its tasks and coroutine stacks before replacing the native level arena.
			task_freeAll();
			if (!stream.load(checkpoint->native.size(), checkpoint->native.data()) || !stream.open(Stream::MODE_READ) ||
				!serializeGameState(&stream, nullptr, false) || !pickup_serializeCoopSupply(&stream, false) ||
				!inf_serializeCheckpointResearch(&stream, false, mission == 4) || stream.getLoc() != checkpoint->native.size() ||
				agent_getLevelIndex() != mission || !coopLoadMission(mission))
			{
				TFE_System::logWrite(LOG_ERROR, "Coop", "World checkpoint restore could not initialize the native session.");
				if (!coopRequestFrontEnd("World checkpoint restore failed. The saved file was retained."))
					TFE_System::postQuitMessage();
				mission_exitLevel();
			}
			else
				describeCheckpointProbe("restored");
			return;
		}
		if (coopTakeWorldCheckpointInspectProbe())
		{
			CoopWorldCheckpoint checkpoint;
			MemoryStream stream;
			std::string error;
			const bool loaded = coopReadWorldCheckpointProbe(checkpoint, error) &&
				stream.load(checkpoint.native.size(), checkpoint.native.data()) && stream.open(Stream::MODE_READ) &&
				serializeGameState(&stream, nullptr, false) && pickup_serializeCoopSupply(&stream, false) &&
				inf_serializeCheckpointResearch(&stream, false, checkpoint.mission == 4);
			if (loaded && stream.getLoc() == checkpoint.native.size() && agent_getLevelIndex() == checkpoint.mission &&
				s_playerObject && s_playerObject->sector)
			{
				bool mapped = true;
				for (const auto& player : checkpoint.party.players)
				{
					if (!player)
						continue;
					const auto* body = objData_getObjectBySerializationId(player->nativeObject);
					const auto& pose = player->state;
					if (!body || !body->sector || body->sector->index != pose.sector ||
						body->posWS.x != pose.x || body->posWS.y != pose.y || body->posWS.z != pose.z ||
						(pose.slot == 0 && body != s_playerObject))
					{
						mapped = false;
						break;
					}
					coopDescribeWorldCheckpointPlayer("inspected", *player);
				}
				if (mapped)
					describeCheckpointProbe("inspected");
				else
					TFE_System::logWrite(LOG_ERROR, "Coop", "World checkpoint rejected: Saved player bodies did not match the native world.");
			}
			else
				TFE_System::logWrite(LOG_ERROR, "Coop", "World checkpoint rejected: %s",
					error.empty() ? "The native save did not restore the expected mission and payload." : error.c_str());
			return;
		}
		if (coopTakeWorldCheckpointCaptureProbe() || coopTakeWorldCheckpointSave())
		{
			MemoryStream stream;
			std::string error;
			if (stream.open(Stream::MODE_WRITE) && serializeGameState(&stream, nullptr, true) &&
				pickup_serializeCoopSupply(&stream, true) && inf_serializeCheckpointResearch(&stream, true, agent_getLevelIndex() == 4) &&
				coopWriteWorldCheckpointProbe(stream.data(), stream.getSize(), error))
			{
				describeCheckpointProbe("captured");
				coopSetWorldCheckpointNotice("World checkpoint saved in this host profile.");
			}
			else
			{
				if (error.empty())
					error = "Native checkpoint serialization failed.";
				TFE_System::logWrite(LOG_ERROR, "Coop", "World checkpoint capture failed: %s", error.c_str());
				coopSetWorldCheckpointNotice(std::move(error));
			}
		}
#endif
		updateTime();

		switch (s_runGameState.state)
		{
		case GSTATE_STARTUP_CUTSCENES:
		{
			s_runGameState.state = GSTATE_CUTSCENE;
			s_invalidLevelIndex = JTRUE;

			// Always force cutscenes off for demo playbac for cutscenes. 
			if (isDemoPlayback())
			{
				s_runGameState.cutscenesEnabled = JFALSE;
			}

			if (s_runGameState.cutscenesEnabled && !s_runGameState.startLevel)
			{
				cutscene_play(10);
			}
			else
			{
				startNextMode();
			}
		} break;
		case GSTATE_AGENT_MENU:
		{
			bool levelSelected = false;
			if (coopEnabled())
			{
				s32 chosenLevel = 0;
				if (!coopPollLobby(chosenLevel))
				{
					break;
				}
				if (chosenLevel < 1 || chosenLevel > s_maxLevelIndex)
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Mission index %d unavailable in native level list", chosenLevel);
					coopEnd();
					break;
				}
				s_runGameState.levelIndex = chosenLevel;
				levelSelected = true;
			}
			else if (s_runGameState.startLevel)
			{
				s_runGameState.abortLevel = JFALSE;
				s_runGameState.levelIndex = s_runGameState.startLevel;
				s_runGameState.startLevel = 0;
				levelSelected = true;
			}
			else if (!agentMenu_update(&s_runGameState.levelIndex))
			{
				agent_updateAgentSavedData();
				levelSelected = true;
			}

			if (levelSelected)
			{
				s_invalidLevelIndex = JTRUE;
				for (s32 i = 0; i < TFE_ARRAYSIZE(s_cutsceneData); i++)
				{
					if (s_cutsceneData[i].levelIndex >= 0 && s_cutsceneData[i].levelIndex == s_runGameState.levelIndex)
					{
						s_runGameState.cutsceneIndex = i;
						s_invalidLevelIndex = JFALSE;
						break;
					}
				}

				lmusic_reset();
				s_runGameState.abortLevel = JFALSE;
				agent_setNextLevelByIndex(s_runGameState.levelIndex);
				if (coopShowsPresentation())
				{
					beginCoopPresentation(s_runGameState.levelIndex == 1 ? Presentation::Prologue : Presentation::Arrival);
				}
				else
				{
					startNextMode();
				}
			}
		} break;
		case GSTATE_COOP_PRESENTATION:
			updateCoopPresentation();
			break;
		case GSTATE_CUTSCENE:
		{
			if (cutscene_update())
			{
				if (!cutscene_usesRemasterMovie() && TFE_A11Y::cutsceneCaptionsEnabled()) { TFE_A11Y::drawCaptions(); }
			}
			else
			{
				s_runGameState.cutsceneIndex++;
				if (s_cutsceneData[s_runGameState.cutsceneIndex].nextGameMode == GMODE_END)
				{
					s_runGameState.state = GSTATE_AGENT_MENU;
					s_invalidLevelIndex = JTRUE;
				}
				else
				{
					startNextMode();
				}
				TFE_A11Y::clearActiveCaptions();
			}
		} break;
		case GSTATE_BRIEFING:
		{
			s32 skill;
			JBool abort;
			lmusic_reset();	// Fix a Dark Forces bug where music won't play when entering a cutscene again without restarting.
			if (!missionBriefing_update(&skill, &abort))
			{
				missionBriefing_cleanup();
				TFE_Input::clearAccumulatedMouseMove();

				if (abort)
				{
					s_invalidLevelIndex = JTRUE;
					s_runGameState.cutsceneIndex--;
				}
				else
				{
					s_agentData[s_agentId].difficulty = skill;
					s_runGameState.cutsceneIndex++;
				}
				startNextMode();
			}
		} break;
		case GSTATE_MISSION:
		{
			// At this point the mission has already been launched.
			// The task system will take over. Basically every frame we just check to see if there are any tasks running.
			if (task_getCount())
			{
				if (!coopDedicated && !s_gamePaused && TFE_A11Y::gameplayCaptionsEnabled()) { TFE_A11Y::drawCaptions(); }
			}
			else
			{
				// We have returned from the mission tasks.
				renderer_reset();
				gameMusic_stop();
				sound_levelStop();
				agent_levelEndTask();
				lmusic_reset();	// Fix a Dark Forces bug where music won't play when entering a cutscene again without restarting.
				pda_cleanup();

				// Reset
				if (!coopDedicated)
				{
					TFE_Jedi::renderer_setType(RENDERER_SOFTWARE);
					TFE_Jedi::render_setResolution();
					TFE_Jedi::renderer_setLimits();
				}

				// TFE
				reticle_enable(false);
				// TFE - Script system.
				TFE_ScriptInterface::reset();

				const bool retainedLobby = coopRetainedInGameLobby();
				const bool continuingCoop = coopEnabled() && !retainedLobby;
				if (retainedLobby)
				{
					s_runGameState.abortLevel = JFALSE;
				}
				else if (continuingCoop)
				{
					const bool retrying = coopRetryingMission();
					const s32 competitiveMission = coopCompetitiveTransitionMission();
					const s32 next = competitiveMission ? competitiveMission :
						agent_getLevelIndex() + (coopCampaignEnding() || retrying ? 0 : 1);
					s_runGameState.levelIndex = next;
					s_runGameState.abortLevel = JFALSE;
					agent_setNextLevelByIndex(next);
					if (retrying || competitiveMission)
					{
						const s32 scene = nativeCampaignScene(next, GMODE_MISSION);
						s_invalidLevelIndex = scene < 0;
						if (scene >= 0)
							s_runGameState.cutsceneIndex = scene;
					}
					else if (!coopShowsPresentation())
						skipToLevelNextScene(next);
				}
				else if (!s_levelComplete)
				{
					s_runGameState.abortLevel = JTRUE;
					s_runGameState.cutsceneIndex--;
				}
				else
				{
					s_runGameState.cutsceneIndex++;
					handleLevelComplete();
				}

				if (!continuingCoop && !retainedLobby)
					startNextMode();

				region_clear(s_levelRegion);
				bitmap_clearLevelData();
				bitmap_setAllocator(s_gameRegion);
				level_freeAllAssets();
				TFE_A11Y::clearActiveCaptions();
				if (retainedLobby)
					s_runGameState.state = GSTATE_AGENT_MENU;
				else if (continuingCoop)
				{
					if (!coopRetryingMission() && coopShowsPresentation())
						beginCoopPresentation(Presentation::Debrief);
					else
						startNextMode();
				}
			}
		} break;
		}
	}

	void loadCutsceneList()
	{
		s_sharedState.cutsceneList = cutsceneList_load("cutscene.lst");
		cutscene_init(s_sharedState.cutsceneList);
	}

	void freeAllMidi()
	{
		gameMusic_stop();
	}

	void pauseLevelSound()
	{
		TFE_MidiPlayer::pause();
		TFE_Audio::pause();
	}

	void resumeLevelSound()
	{
		TFE_MidiPlayer::resume();
		TFE_Audio::resume();
	}

	void clearBufferedSound()
	{
		TFE_Audio::bufferedAudioClear();
	}

	void startNextMode()
	{
		if (s_invalidLevelIndex || s_runGameState.abortLevel)
		{
			s_runGameState.state = GSTATE_AGENT_MENU;
			return;
		}

		GameMode mode = s_cutsceneData[s_runGameState.cutsceneIndex].nextGameMode;
		switch (mode)
		{
		case GMODE_END:
		{
			s_runGameState.cutsceneIndex = 0;
			s_invalidLevelIndex = JTRUE;
			startNextMode();
		} break;
		case GMODE_CUTSCENE:
		{
			if (s_runGameState.cutscenesEnabled && cutscene_play(s_cutsceneData[s_runGameState.cutsceneIndex].cutscene))
			{
				s_runGameState.state = GSTATE_CUTSCENE;
			}
			else
			{
				s_runGameState.cutsceneIndex++;
				startNextMode();
			}
		} break;
		case GMODE_BRIEFING:
		{
			BriefingInfo* brief = nullptr;
			if (s_runGameState.cutscenesEnabled)
			{
				const char* levelName = agent_getLevelName();
				s32 briefingIndex = 0;
				for (s32 i = 0; i < s_sharedState.briefingList.count; i++)
				{
					if (strcasecmp(levelName, s_sharedState.briefingList.briefing[i].mission) == 0)
					{
						briefingIndex = i;
						break;
					}
				}

				s32 skill = (s32)s_agentData[s_agentId].difficulty;
				brief = &s_sharedState.briefingList.briefing[briefingIndex];
				if (brief)
				{
					missionBriefing_start(brief->archive, brief->bgAnim, levelName, brief->palette, skill, &s_sharedState.langKeys);
					s_runGameState.state = GSTATE_BRIEFING;
				}
			}

			if (!brief)
			{
				s_runGameState.cutsceneIndex++;
				startNextMode();
			}
		}  break;
		case GMODE_MISSION:
		{
			if (coopEnabled())
				s_agentData[s_agentId].difficulty = coopDifficulty();
			sound_levelStart();

			bitmap_setAllocator(s_levelRegion);
			actor_clearState();

			task_reset();
			inf_clearState();

			TFE_Settings_Game* gameSettings = TFE_Settings::getGameSettings();

			// Entry point to replay a demo
			if (!coopDedicated && gameSettings->df_enableReplay && !isDemoPlayback())
			{
				loadReplay();
			}

			// Entry point to recording a demo
			if (!coopDedicated && gameSettings->df_enableRecording && !isRecording())
			{
				startRecording();
			}

			s_sharedState.loadMissionTask = createTask("start mission", mission_startTaskFunc, JTRUE);
			mission_setLoadMissionTask(s_sharedState.loadMissionTask);

			s32 levelIndex = agent_getLevelIndex();
			if (!coopDedicated)
				gameMusic_start(levelIndex);

			agent_setLevelComplete(JFALSE);
			if (!coopRestoreHostInventory())
			{
				agent_readSavedDataForLevel(s_agentId, levelIndex);
			}

			// The load mission task should begin immediately once the Task System updates,
			// so launchCurrentTask() is not required here.
			// In the original, the task system would simply loop here.
			s_runGameState.state = GSTATE_MISSION;
		}
		}
	}

	/////////////////////////////////////////////
	// Internal Implementation
	/////////////////////////////////////////////
	void printGameInfo()
	{
		TFE_System::logWrite(LOG_MSG, "Game", "Dark Forces Version: %d.%d (Build %d)", 1, 0, 1);
	}

	// Note: not all command line arguments have been brought over from the DOS version.
	// Many no longer make sense and in some cases will always be available (such as screenshots).
	void processCommandLineArgs(s32 argCount, const char* argv[], char* startLevel)
	{
		s_sharedState.customGobName[0] = 0;
		TFE_Settings::clearModSettings();

		for (s32 i = 0; i < argCount; i++)
		{
			const char* arg = argv[i];
			char c = arg[0];

			if (c == '-' || c == '/' || c == '+')
			{
				c = arg[1];
				if (c == 'c' || c == 'C')
				{
					enableCutscenes(arg[2] == '1' ? JTRUE : JFALSE);
				}
				else if ((c == 'l' || c == 'L') && arg[2])
				{
					strcpy(startLevel, arg + 2);
				}
				else if (c == 'u' || c == 'U')
				{
					loadCustomGob(arg + 2);
				}
			}
		}

		// TFE: Support drag and drop.
		if (argCount == 2)
		{
			const char* arg = argv[1];
			if (arg && arg[0] && arg[0] != '-')
			{
				const size_t len = strlen(arg);
				const char* ext = len > 3 ? &arg[len - 3] : nullptr;
				if (ext && strcasecmp(ext, "zip") == 0)
				{
					// Next check to see if the path is already in the local paths.
					char path[TFE_MAX_PATH];
					char fileName[TFE_MAX_PATH];
					size_t len = strlen(arg);
					size_t lastSlash = 0;
					for (size_t i = 0; i < len; i++)
					{
						if (arg[i] == '\\' || arg[i] == '/')
						{
							lastSlash = i;
						}
					}
					memcpy(path, arg, lastSlash + 1);
					memcpy(fileName, &arg[lastSlash + 1], len - lastSlash - 1);

					TFE_Paths::fixupPathAsDirectory(path);
					TFE_Paths::addAbsoluteSearchPath(path);
					TFE_System::logWrite(LOG_MSG, "DarkForces", "Drag and Drop Mod File: '%s'; Path: '%s'", fileName, path);

					loadCustomGob(fileName);
				}
			}
		}
	}

	void enableCutscenes(JBool enable)
	{
		s_runGameState.cutscenesEnabled = enable;
	}

	bool getCutscenesEnabled()
	{
		return s_runGameState.cutscenesEnabled;
	}

	void setInitialLevel(const char* levelName)
	{
		s_runGameState.startLevel = 0;

		if (!levelName || levelName[0] == 0) { return; }
		s_runGameState.startLevel = agent_getLevelIndexFromName(levelName);
	}

	char* extractTextFileFromZip(ZipArchive& zip, u32 fileIndex)
	{
		u32 bufferLen = (u32)zip.getFileLength(fileIndex);
		char* buffer = (char*)malloc(bufferLen);
		zip.openFile(fileIndex);
		zip.readFile(buffer, bufferLen);
		zip.closeFile();

		return buffer;
	}

	void loadCustomGob(const char* gobName)
	{
		FilePath archivePath;
		s32 lfdIndex[MAX_MOD_LFD];
		char lfdName[MAX_MOD_LFD][TFE_MAX_PATH];
		char briefingName[TFE_MAX_PATH];
		s32 lfdCount = 0;
		s32 briefingIndex = -1;

		strcpy(s_sharedState.customGobName, gobName);

		if (TFE_Paths::getFilePath(gobName, &archivePath))
		{
			// Is this really a gob?
			const size_t len = strlen(gobName);
			const char* ext = &gobName[len - 3];
			const char* ext4 = &gobName[len - 4];
			if (strcasecmp(ext, "zip") == 0 || strcasecmp(ext, "pk3") == 0 || strcasecmp(ext4, "gobx") == 0)
			{
				// In the case of a zip file, we want to extract the GOB into an in-memory format and use that directly.
				// Note that the archive will be deleted on exit, so we can safely allocate here and pass it along.
				ZipArchive* zipArchive = new ZipArchive();
				if (zipArchive->open(archivePath.path))
				{
					s32 gobIndex = -1;
					const u32 count = zipArchive->getFileCount();
					for (u32 i = 0; i < count; i++)
					{
						const char* name = zipArchive->getFileName(i);
						const size_t nameLen = strlen(name);
						const char* zext = &name[nameLen - 3];
						const char* zext4 = &name[nameLen - 4];
						if (strcasecmp(zext, "gob") == 0)
						{
							// Avoid MacOS references, they aren't real files.
							char gobFileName[TFE_MAX_PATH];
							FileUtil::getFileNameFromPath(name, gobFileName, true);
							if (gobFileName[0] != '.' || gobFileName[1] != '_')
							{
								gobIndex = i;
							}
						}
						else if (strcasecmp(zext, "lfd") == 0 && lfdCount < MAX_MOD_LFD)
						{
							if (strstr(name, "brief") || strstr(name, "BRIEF"))
							{
								briefingIndex = i;
							}
							else
							{
								lfdIndex[lfdCount++] = i;
							}
						}
						else if (strcasecmp(zext4, "json") == 0)
						{
							// Load external data overrides
							char fname[TFE_MAX_PATH];
							FileUtil::getFileNameFromPath(name, fname, true);

							if (strcasecmp(fname, "projectiles.json") == 0)
							{
								char* buffer = extractTextFileFromZip(*zipArchive, i);
								TFE_ExternalData::parseExternalProjectiles(buffer, true);
								free(buffer);
							}
							else if (strcasecmp(fname, "effects.json") == 0)
							{
								char* buffer = extractTextFileFromZip(*zipArchive, i);
								TFE_ExternalData::parseExternalEffects(buffer, true);
								free(buffer);
							}
							else if (strcasecmp(fname, "pickups.json") == 0)
							{
								char* buffer = extractTextFileFromZip(*zipArchive, i);
								TFE_ExternalData::parseExternalPickups(buffer, true);
								free(buffer);
							}
							else if (strcasecmp(fname, "weapons.json") == 0)
							{
								char* buffer = extractTextFileFromZip(*zipArchive, i);
								TFE_ExternalData::parseExternalWeapons(buffer, true);
								free(buffer);
							}
							else
							{
								char name2[TFE_MAX_PATH];
								strcpy(name2, name);
								const char* subdir = strtok(name2, "/");

								// If in logics subdirectory, attempt to load logics from JSON
								if (strcasecmp(subdir, "logics") == 0)
								{
									char* buffer = extractTextFileFromZip(*zipArchive, i);
									TFE_ExternalData::ExternalLogics* logics = TFE_ExternalData::getExternalLogics();
									TFE_ExternalData::parseLogicData(buffer, name, logics->actorLogics);
									free(buffer);
								}
							}
						}

						else if (strcasecmp(zext, "txt") == 0)
						{
							char fname[TFE_MAX_PATH];
							FileUtil::getFileNameFromPath(name, fname, true);

							if (strcasecmp(fname, "tfemessages.txt") == 0)
							{
								char* buffer = extractTextFileFromZip(*zipArchive, i);
								int bufferLen = zipArchive->getFileLength(i);

								// Load Mod TFE Messages
								if (!TFE_System::loadMessagesBuffer(buffer, bufferLen, true))
								{
									TFE_System::logWrite(LOG_ERROR, "Main", "Cannot load mod TFE messages.");
								}

								free(buffer);
							}
						}
					}

					// If there is only 1 LFD, assume it is mission briefings.
					if (lfdCount == 1 && briefingIndex < 0)
					{
						briefingIndex = lfdIndex[0];
						lfdCount = 0;
					}

					if (gobIndex >= 0)
					{
						u32 bufferLen = (u32)zipArchive->getFileLength(gobIndex);
						u8* buffer = (u8*)malloc(bufferLen);
						zipArchive->openFile(gobIndex);
						zipArchive->readFile(buffer, bufferLen);
						zipArchive->closeFile();

						GobMemoryArchive* gobArchive = new GobMemoryArchive();
						gobArchive->setName(zipArchive->getFileName(gobIndex));
						gobArchive->open(buffer, bufferLen);
						TFE_Paths::addLocalArchive(gobArchive);
					}

					char tempPath[TFE_MAX_PATH];
					sprintf(tempPath, "%sTemp/", TFE_Paths::getPath(PATH_PROGRAM_DATA));
					// Extract and copy the briefing.
					if (briefingIndex >= 0)
					{
						u32 bufferLen = (u32)zipArchive->getFileLength(briefingIndex);
						u8* buffer = (u8*)malloc(bufferLen);
						zipArchive->openFile(briefingIndex);
						zipArchive->readFile(buffer, bufferLen);
						zipArchive->closeFile();

						char lfdPath[TFE_MAX_PATH];
						sprintf(lfdPath, "%sdfbrief.lfd", tempPath);
						FileStream file;
						if (file.open(lfdPath, Stream::MODE_WRITE))
						{
							file.writeBuffer(buffer, bufferLen);
							file.close();
						}
						free(buffer);

						TFE_Paths::addSingleFilePath("dfbrief.lfd", lfdPath);
					}
					// Extract and copy the LFD.
					for (s32 i = 0; i < lfdCount; i++)
					{
						u32 bufferLen = (u32)zipArchive->getFileLength(lfdIndex[i]);
						u8* buffer = (u8*)malloc(bufferLen);
						zipArchive->openFile(lfdIndex[i]);
						zipArchive->readFile(buffer, bufferLen);
						zipArchive->closeFile();

						char lfdPath[TFE_MAX_PATH];
						sprintf(lfdPath, "%scutscenes%d.lfd", tempPath, i);
						FileStream file;
						if (file.open(lfdPath, Stream::MODE_WRITE))
						{
							file.writeBuffer(buffer, bufferLen);
							file.close();
						}
						free(buffer);

						TFE_Paths::addSingleFilePath(zipArchive->getFileName(lfdIndex[i]), lfdPath);
					}

					// Add the ZIP archive itself.
					TFE_Paths::addLocalArchive(zipArchive);
				}
				else
				{
					// Delete on read failure since the allocation is not added to TFE_Paths in this case.
					delete zipArchive;
				}
			}
			else
			{
				Archive* archive = Archive::getArchive(ARCHIVE_GOB, gobName, archivePath.path);
				if (archive)
				{
					TFE_Paths::addLocalArchive(archive);

					char modPath[TFE_MAX_PATH];
					FileUtil::getFilePath(archivePath.path, modPath);

					// Add the Mod directory to head of search paths - so that assets here will be loaded preferentially
					TFE_Paths::addAbsoluteSearchPathToHead(modPath);

					// Handle LFD files.
					// Look for LFD files.
					lfdCount = 0;
					briefingIndex = -1;

					FileList fileList;
					FileUtil::readDirectory(modPath, "lfd", fileList);
					const size_t count = fileList.size();
					const std::string* file = fileList.data();

					for (size_t i = 0; i < count; i++, file++)
					{
						const size_t len = file->length();
						const char* name = file->c_str();

						if (lfdCount < 16)
						{
							if (strstr(name, "brief") || strstr(name, "BRIEF"))
							{
								briefingIndex = s32(i);
								strcpy(briefingName, name);
							}
							else if (lfdCount < MAX_MOD_LFD)
							{
								strcpy(lfdName[lfdCount], name);
								lfdCount++;
							}
						}
					}

					// If there is only 1 LFD, assume it is mission briefings.
					if (lfdCount == 1 && briefingIndex < 0)
					{
						strcpy(briefingName, lfdName[0]);
						briefingIndex = 0;
						lfdCount = 0;
					}

					// Extract and copy the briefing.
					char lfdPath[TFE_MAX_PATH];
					if (briefingIndex >= 0)
					{
						sprintf(lfdPath, "%s%s", modPath, briefingName);
						TFE_Paths::addSingleFilePath("dfbrief.lfd", lfdPath);
					}

					// Extract and copy the LFD.
					for (s32 i = 0; i < lfdCount; i++)
					{
						sprintf(lfdPath, "%s%s", modPath, lfdName[i]);
						TFE_Paths::addSingleFilePath(lfdName[i], lfdPath);
					}

					// Load external data overrides
					char jsonPath[TFE_MAX_PATH];

					sprintf(jsonPath, "%s%s", modPath, "projectiles.json");
					if (FileUtil::exists(jsonPath))
					{
						FileStream file;
						if (!file.open(jsonPath, FileStream::MODE_READ)) { return; }
						const size_t size = file.getSize();
						char* data = (char*)malloc(size + 1);

						if (size > 0 && data)
						{
							file.readBuffer(data, (u32)size);
							data[size] = 0;
							file.close();
							TFE_ExternalData::parseExternalProjectiles(data, true);
							free(data);
						}
					}

					sprintf(jsonPath, "%s%s", modPath, "effects.json");
					if (FileUtil::exists(jsonPath))
					{
						FileStream file;
						if (!file.open(jsonPath, FileStream::MODE_READ)) { return; }
						const size_t size = file.getSize();
						char* data = (char*)malloc(size + 1);

						if (size > 0 && data)
						{
							file.readBuffer(data, (u32)size);
							data[size] = 0;
							file.close();
							TFE_ExternalData::parseExternalEffects(data, true);
							free(data);
						}
					}

					sprintf(jsonPath, "%s%s", modPath, "pickups.json");
					if (FileUtil::exists(jsonPath))
					{
						FileStream file;
						if (!file.open(jsonPath, FileStream::MODE_READ)) { return; }
						const size_t size = file.getSize();
						char* data = (char*)malloc(size + 1);

						if (size > 0 && data)
						{
							file.readBuffer(data, (u32)size);
							data[size] = 0;
							file.close();
							TFE_ExternalData::parseExternalPickups(data, true);
							free(data);
						}
					}

					sprintf(jsonPath, "%s%s", modPath, "weapons.json");
					if (FileUtil::exists(jsonPath))
					{
						FileStream file;
						if (!file.open(jsonPath, FileStream::MODE_READ)) { return; }
						const size_t size = file.getSize();
						char* data = (char*)malloc(size + 1);

						if (size > 0 && data)
						{
							file.readBuffer(data, (u32)size);
							data[size] = 0;
							file.close();
							TFE_ExternalData::parseExternalWeapons(data, true);
							free(data);
						}
					}
				}
			}
		}

		TFE_Settings::loadCustomModSettings();
	}

	s32 loadLocalMessages()
	{
		if (s_runGameState.localMsgLoaded)
		{
			return 1;
		}

		FilePath path;
		TFE_Paths::getFilePath("local.msg", &path);
		return parseMessageFile(&s_sharedState.localMessages, &path, 0);
	}

	void buildSearchPaths()
	{
		TFE_Paths::addLocalSearchPath("");
		TFE_Paths::addLocalSearchPath("LFD/");
		// Dark Forces also adds C:/ and C:/LFD but TFE won't be doing that for obvious reasons...

		// Add some extra directories, if they exist.
		// Obviously these were not in the original code.
		TFE_Paths::addLocalSearchPath("Mods/");

		// Add Mods/ paths to the program data directory and local executable directory.
		// Note only directories that exist are actually added.
		const char* programData = TFE_Paths::getPath(PATH_PROGRAM_DATA);
		const char* programDir = TFE_Paths::getPath(PATH_PROGRAM);
		char path[TFE_MAX_PATH];

		sprintf(path, "%sMods/", programData);
		TFE_Paths::addAbsoluteSearchPath(path);

		sprintf(path, "%s", "Mods/");
		if (!TFE_Paths::mapSystemPath(path))
			sprintf(path, "%sMods/", programDir);
		TFE_Paths::addAbsoluteSearchPath(path);

		// Add the adjustable HUD.
		sprintf(path, "%s", "Mods/TFE/AdjustableHud");
		if (!TFE_Paths::mapSystemPath(path))
			sprintf(path, "%sMods/TFE/AdjustableHud", programDir);
		TFE_Paths::addAbsoluteSearchPath(path);
	}

	bool openGobFiles()
	{
		for (s32 i = 0; i < TFE_ARRAYSIZE(c_gobFileNames); i++)
		{
			FilePath archivePath;
			if (TFE_Paths::getFilePath(c_gobFileNames[i], &archivePath))
			{
				assert(archivePath.path[0] != 0);
				Archive* archive = Archive::getArchive(ARCHIVE_GOB, c_gobFileNames[i], archivePath.path);
				if (archive)
				{
					TFE_Paths::addLocalArchive(archive);
				}
			}
			else
			{
				TFE_System::logWrite(LOG_ERROR, "Dark Forces Main", "Cannot find required game data - '%s'.", c_gobFileNames[i]);
				return false;
			}
		}
		// Optional gobs
		for (s32 i = 0; i < TFE_ARRAYSIZE(c_optionalGobFileNames); i++)
		{
			FilePath archivePath;
			if (TFE_Paths::getFilePath(c_optionalGobFileNames[i], &archivePath))
			{
				assert(archivePath.path[0] != 0);
				Archive* archive = Archive::getArchive(ARCHIVE_GOB, c_optionalGobFileNames[i], archivePath.path);
				if (archive)
				{
					TFE_Paths::addLocalArchive(archive);
				}
			}
		}
		return true;
	}

	void loadMapNumFont()
	{
		FilePath filePath;
		s_sharedState.mapNumFont = nullptr;
		if (TFE_Paths::getFilePath("map-nums.fnt", &filePath))
		{
			s_sharedState.mapNumFont = font_load(&filePath);
		}
	}

	Font* getMapNumFont()
	{
		return s_sharedState.mapNumFont;
	}

	static void parseKey(GameMessages* msgs, u32 keyId, KeyboardCode* dest, KeyboardCode dflt)
	{
		GameMessage* m = getGameMessage(msgs, keyId);
		unsigned char c;

		*dest = dflt;
		if (m)
		{
			c = toupper(m->text[0]);
			if ((c >= 'A') && (c <= 'Z'))
			{
				*dest = (KeyboardCode)((u32)(KEY_A) + (c - 'A'));
			}
		}
	}

	static void loadLangHotkeys(void)
	{
		GameMessages msgs;
		FilePath fp;

		TFE_Paths::getFilePath("HOTKEYS.MSG", &fp);
		parseMessageFile(&msgs, &fp, 1);
		parseKey(&msgs, 160, &s_sharedState.langKeys.k_yes,   KEY_Y);
		parseKey(&msgs, 350, &s_sharedState.langKeys.k_quit,  KEY_Q);
		parseKey(&msgs, 330, &s_sharedState.langKeys.k_cont,  KEY_R);
		parseKey(&msgs, 340, &s_sharedState.langKeys.k_conf,  KEY_C);
		parseKey(&msgs, 110, &s_sharedState.langKeys.k_agdel, KEY_R);
		parseKey(&msgs, 130, &s_sharedState.langKeys.k_begin, KEY_B);
		parseKey(&msgs, 240, &s_sharedState.langKeys.k_easy,  KEY_E);
		parseKey(&msgs, 250, &s_sharedState.langKeys.k_med,   KEY_M);
		parseKey(&msgs, 260, &s_sharedState.langKeys.k_hard,  KEY_H);
		parseKey(&msgs, 230, &s_sharedState.langKeys.k_canc,  KEY_C);
	}

	void gameStartup()
	{
		if (!coopDedicated)
			hud_loadGraphics();
		hud_loadGameMessages();
		loadMapNumFont();
		inf_loadSounds();
		actor_loadSounds();
		actor_allocatePhysicsActorList();
		loadCutsceneList();
		loadLangHotkeys();

		TFE_ExternalData::loadCustomLogics();

		TFE_ExternalData::loadExternalPickups();
		if (!TFE_ExternalData::validateExternalPickups())
		{
			TFE_System::logWrite(LOG_ERROR, "EXTERNAL_DATA", "Warning: Pickup data is incomplete. PICKUPS.JSON may have been altered. Pickups may not behave as expected.");
		}

		TFE_ExternalData::loadExternalProjectiles();
		if (!TFE_ExternalData::validateExternalProjectiles())
		{
			TFE_System::logWrite(LOG_ERROR, "EXTERNAL_DATA", "Warning: Projectile data is incomplete. PROJECTILES.JSON may have been altered. Projectiles may not behave as expected.");
		}

		TFE_ExternalData::loadExternalEffects();
		if (!TFE_ExternalData::validateExternalEffects())
		{
			TFE_System::logWrite(LOG_ERROR, "EXTERNAL_DATA", "Warning: Effect data is incomplete. EFFECTS.JSON may have been altered. Effects may not behave as expected.");
		}

		TFE_ExternalData::loadExternalWeapons();
		if (!TFE_ExternalData::validateExternalWeapons())
		{
			TFE_System::logWrite(LOG_ERROR, "EXTERNAL_DATA", "Warning: Weapon data is incomplete. WEAPONS.JSON may have been altered. Weapons may not behave as expected.");
		}

		projectile_startup();
		hitEffect_startup();
		weapon_startup();
		item_loadData();
		player_init();

		FilePath filePath;
		TFE_Paths::getFilePath("swfont1.fnt", &filePath);
		s_sharedState.swFont1 = font_load(&filePath);

		renderer_setVisionEffect(0);
		renderer_setupCameraLight(JFALSE, JFALSE);

		s_loadScreen = bitmap_load("wait.bm", 1, POOL_GAME);
		if (TFE_Paths::getFilePath("wait.pal", &filePath))
		{
			FileStream::readContents(&filePath, s_loadingScreenPal, 768);
		}

		weapon_enableAutomount(s_config.wpnAutoMount);
		s_sharedState.screenShotSndSrc = sound_load("scrshot.voc", SOUND_PRIORITY_HIGH0);
		sound_setBaseVolume(s_sharedState.screenShotSndSrc, 127);
	}

	void loadAgentAndLevelData()
	{
		agent_loadData();
		if (!agent_loadLevelList("jedi.lvl"))
		{
			TFE_System::logWrite(LOG_ERROR, "DarkForcesMain", "Failed to load level list.");
		}
		if (!parseBriefingList(&s_sharedState.briefingList, "briefing.lst"))
		{
			TFE_System::logWrite(LOG_ERROR, "DarkForcesMain", "Failed to load briefing list.");
		}

		FilePath filePath;
		if (TFE_Paths::getFilePath("hotkeys.msg", &filePath))
		{
			parseMessageFile(&s_sharedState.hotKeyMessages, &filePath, 1);
		}
		s_sharedState.diskErrorImg = bitmap_load("diskerr.bm", 0, POOL_GAME);
		if (!s_sharedState.diskErrorImg)
		{
			TFE_System::logWrite(LOG_ERROR, "DarkForcesMain", "Failed to load diskerr image.");
		}
	}

	void startMissionFromSave(s32 levelIndex)
	{
		// We have returned from the mission tasks.
		renderer_reset();
		gameMusic_stop();
		sound_levelStop();
		agent_levelEndTask();
		lmusic_reset();	// Fix a Dark Forces bug where music won't play when entering a cutscene again without restarting.
		pda_cleanup();
		reticle_enable(true);

		region_clear(s_levelRegion);
		bitmap_clearLevelData();
		level_freeAllAssets();

		// Next
		sound_levelStart();
		bitmap_setAllocator(s_levelRegion);
		actor_clearState();

		task_reset();
		inf_clearState();
		mission_setLoadingFromSave();	// This tells the mission system that this is loading from a save.
		s_sharedState.loadMissionTask = createTask("start mission", mission_startTaskFunc, JTRUE);
		mission_setLoadMissionTask(s_sharedState.loadMissionTask);
		gameMusic_start(levelIndex);

		s_runGameState.state = GSTATE_MISSION;
		mission_setupTasks();
	}

	void serializeLoopState(Stream* stream, DarkForces* game)
	{
		if (s_sharedState.gameStarted)
		{
			SERIALIZE(SaveVersionInit, s_runGameState.argCount, 0);
			for (s32 i = 0; i < s_runGameState.argCount; i++)
			{
				SERIALIZE_CSTRING_GAME_ALLOC(SaveVersionInit, s_runGameState.args[i]);
			}

			SERIALIZE(SaveVersionInit, s_runGameState.cutscenesEnabled, JTRUE);
			SERIALIZE(SaveVersionInit, s_runGameState.localMsgLoaded, JFALSE);
			SERIALIZE(SaveVersionInit, s_runGameState.startLevel, 0);
			SERIALIZE(SaveVersionInit, s_runGameState.state, GSTATE_STARTUP_CUTSCENES);
			SERIALIZE(SaveVersionInit, s_runGameState.levelIndex, 0);
			SERIALIZE(SaveVersionInit, s_runGameState.cutsceneIndex, 0);
			SERIALIZE(SaveVersionInit, s_runGameState.abortLevel, 0);
		}
		else if (serialization_getMode() == SMODE_READ)  // We need to start the game.
		{
			game->runGame(0, nullptr, stream);
		}
	}

	void serializeVersion(Stream* stream)
	{
		SERIALIZE_VERSION(SaveVersionCur);
	}

	bool DarkForces::serializeGameState(Stream* stream, const char* filename, bool writeState)
	{
		if (!stream) { return false; }
		if (writeState && filename)
		{
			// Write the save message.
			const char* msg = TFE_System::getMessage(TFE_MSG_SAVE);
			if (msg)
			{
				char fullMsg[TFE_MAX_PATH];
				sprintf(fullMsg, "%s [%s]", msg, filename);
				hud_sendTextMessage(fullMsg, 0);
			}
		}

		time_pause(JTRUE);
		if (writeState)
		{
			serialization_setMode(SMODE_WRITE);
		}
		else
		{
			serialization_setMode(SMODE_READ);
		}

		serializeVersion(stream);
		const u32 curVersion = serialization_getVersion();

		serializeLoopState(stream, this);
		agent_serialize(stream);
		time_serialize(stream);
		if (!writeState)
		{
			startMissionFromSave(agent_getLevelIndex());
		}
		sound_serializeLevelSounds(stream);
		random_serialize(stream);
		automap_serialize(stream);
		hitEffect_serializeTasks(stream);
		weapon_serialize(stream);
		mission_serializeColorMap(stream);
		level_serialize(stream);
		inf_serialize(stream);
		pickupLogic_serializeTasks(stream);
		mission_serialize(stream);

		// TFE - Scripting.
		serialization_setVersion(curVersion);
		TFE_ForceScript::serialize(stream);

		TFE_System::messages_serialize(stream);

		if (!writeState)
		{
			agent_restartEndLevelTask();
		}

		time_pause(JFALSE);
		if (!writeState)
		{
			task_updateTime();
			mission_pause(JFALSE);
		}
		return true;
	}
}
