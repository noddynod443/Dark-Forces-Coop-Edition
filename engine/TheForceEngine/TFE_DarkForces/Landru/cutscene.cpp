#include "cutscene.h"
#include "cutscene_player.h"
#include "lsystem.h"
#include "lcanvas.h"
#include "lmusic.h"
#include <TFE_Game/igame.h>
#include <TFE_System/system.h>
#include <TFE_Audio/audioSystem.h>
#include <TFE_Audio/midiPlayer.h>
#include <TFE_Jedi/Math/core_math.h>
#include <TFE_Jedi/Renderer/virtualFramebuffer.h>
#include <TFE_FileSystem/filestream.h>
#include <TFE_Settings/settings.h>
#include <TFE_System/parser.h>
#include <TFE_DarkForces/Coop/coopDedicated.h>
#include <TFE_FileSystem/fileutil.h>
#include <string>

#ifdef TFE_ENABLE_REMASTER_MOVIES
#include "remasterMovie.h"
#endif

using namespace TFE_Jedi;

namespace TFE_DarkForces
{
	static JBool s_playing = JFALSE;
	static bool s_musicCarried = false;
	static bool s_playedRemasterMovie = false;
	static s32 s_fallbackScene = 0;

	struct RemasterMovieGroup
	{
		s32 first;
		s32 last;
		const char* name;
	};

	// The official Remaster groups the native cutscene chains into local OGVs.
	static constexpr RemasterMovieGroup remasterMovieGroups[] = {
		{10, 41, "logo"}, {200, 240, "kflyby"}, {500, 500, "gromas1"}, {550, 550, "gromasx"},
		{600, 610, "arcfly"}, {800, 800, "rob1"}, {850, 850, "robotx"}, {1000, 1030, "jabba1"},
		{1050, 1050, "jabescp"}, {1400, 1410, "cargo1"}, {1450, 1480, "exp1xx"}, {1500, 1500, "fullcred"}
	};

	const RemasterMovieGroup* movieGroup(s32 scene)
	{
		for (const auto& group : remasterMovieGroups)
			if (scene >= group.first && scene <= group.last)
				return &group;
		return nullptr;
	}

	s32 cutscene_remasterGroup(s32 scene)
	{
		const auto* group = movieGroup(scene);
		return group ? group->first : 0;
	}

	static std::string moviePath(const char* source, const char* name)
	{
		if (!source || !*source)
			return {};
		auto path = std::string(source);
		if (path.back() != '/' && path.back() != char(92))
			path += '/';
		return path + "movies/" + name + ".ogv";
	}

	bool cutscene_remasterMoviesAvailable(const char* source)
	{
#ifdef TFE_ENABLE_REMASTER_MOVIES
		for (const auto& group : remasterMovieGroups)
		{
			const auto path = moviePath(source, group.name);
			if (!path.empty() && FileUtil::exists(path.c_str()))
				return true;
		}
#endif
		return false;
	}

	bool cutscene_usesRemasterMovie() { return s_playedRemasterMovie; }

	void cutscene_continueRemasterMovie(s32 scene)
	{
		s_fallbackScene = scene;
	}

	CutsceneState* s_playSeq = nullptr;
	s32 s_soundVolume = 0;
	s32 s_musicVolume = 0;
	s32 s_enabled = 1;

	void cutscene_init(CutsceneState* cutsceneList)
	{
		cutscene_abort();
		s_playSeq = cutsceneList;
		s_playing = JFALSE;
		s_musicCarried = false;
	}

	JBool cutscene_isListed(s32 sceneId)
	{
		for (s32 i = 0; s_playSeq && s_playSeq[i].id != SCENE_EXIT; ++i)
		{
			if (s_playSeq[i].id == sceneId)
				return JTRUE;
		}
		return JFALSE;
	}

	JBool cutscene_play(s32 sceneId)
	{
		if (!s_enabled || !s_playSeq) { return JFALSE; }
		TFE_Settings_Sound* soundSettings = TFE_Settings::getSoundSettings();
		TFE_Audio::setVolume(soundSettings->cutsceneSoundFxVolume * soundSettings->masterVolume);
		TFE_MidiPlayer::setVolume(soundSettings->cutsceneMusicVolume * soundSettings->masterVolume);

		if (!cutscene_isListed(sceneId)) return JFALSE;
		// Re-initialize the canvas, so cutscenes run at the correct resolution even if it was changed for gameplay
		// (i.e. high resolution support).
		lcanvas_init(320, 200);
		
		// The original code then starts the cutscene loop here, and then returns when done.
		// Instead we set a bool and then the calling code will call 'update' until it returns false.
		s_playing = JTRUE;
		s_playedRemasterMovie = false;
#ifdef TFE_ENABLE_REMASTER_MOVIES
		if (!coopDedicated && TFE_Settings::getEnhancementsSettings()->enableRemasterMovies)
		{
			if (const auto* group = movieGroup(sceneId); group && group->first == sceneId)
			{
				const auto path = moviePath(TFE_Paths::getPath(PATH_SOURCE_DATA), group->name);
				if (!path.empty() && FileUtil::exists(path.c_str()) && startRemasterMovie(group->name, path))
				{
					s_playedRemasterMovie = true;
					s_fallbackScene = sceneId;
					lmusic_stop();
					vfb_forceToBlack();
					return JTRUE;
				}
			}
		}
#endif
		cutscenePlayer_start(sceneId);
		return JTRUE;
	}

	JBool cutscene_update(bool allowInput, bool followChain, bool preserveMusic)
	{
		if (!s_playing) { return JFALSE; }

#ifdef TFE_ENABLE_REMASTER_MOVIES
		if (s_remasterMovie.decoder)
		{
			const auto progress = updateRemasterMovie(allowInput);
			if (progress == RemasterProgress::Running)
				return JTRUE;
			stopRemasterMovie();
			if (progress == RemasterProgress::Finished)
			{
				s_playing = JFALSE;
				return JFALSE;
			}
			s_playedRemasterMovie = false;
			TFE_System::logWrite(LOG_WARNING, "Remaster movie", "Falling back to Classic scene %d", s_fallbackScene);
			cutscenePlayer_start(s_fallbackScene);
		}
#endif
		s_playing = cutscenePlayer_update(allowInput, followChain, preserveMusic);
		s_musicCarried = !s_playing && preserveMusic;
		return s_playing;
	}

	JBool cutscene_hasPlayback()
	{
		return s_playing && (s_playedRemasterMovie || cutscenePlayer_hasPlayback());
	}

	void cutscene_abort(bool preserveMusic)
	{
		if (s_playing)
		{
#ifdef TFE_ENABLE_REMASTER_MOVIES
			if (s_remasterMovie.decoder)
				stopRemasterMovie();
			else
#endif
				cutscenePlayer_abort(preserveMusic);
			s_musicCarried = preserveMusic && !s_playedRemasterMovie;
			s_playing = JFALSE;
		}
		else if (s_musicCarried && !preserveMusic)
		{
			lmusic_stop();
			s_musicCarried = false;
		}
		s_playedRemasterMovie = false;
	}

	void cutscene_enable(s32 enable)
	{
		s_enabled = enable;
	}

	s32 cutscene_isEnabled()
	{
		return s_enabled;
	}

	void cutscene_setSoundVolume(s32 volume)
	{
		s_soundVolume = clamp(volume, 0, 127);
	}

	void cutscene_setMusicVolume(s32 volume)
	{
		s_musicVolume = clamp(volume, 0, 127);
	}

	s32 cutscene_getSoundVolume()
	{
		return s_soundVolume;
	}

	s32 cutscene_getMusicVolume()
	{
		return s_musicVolume;
	}
}  // TFE_DarkForces
