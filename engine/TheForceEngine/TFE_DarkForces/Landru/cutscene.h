#pragma once
//////////////////////////////////////////////////////////////////////
// Dark Forces Cutscene
// This manages loading assets and playback.
//////////////////////////////////////////////////////////////////////
#include <TFE_System/types.h>
#include "cutsceneList.h"

namespace TFE_DarkForces
{
	enum CutsceneConstants
	{
		SCENE_ENTER = -10,
		SCENE_EXIT  =   0,
	};

	// Scene 41 is the standalone credits reel on the original opening chain.
	// Campaign finale entries have their own scene IDs and remain native.
	constexpr s32 cutscenePlaybackNext(s32 current, s32 next)
	{
		return current == 40 && next == 41 ? SCENE_EXIT : next;
	}

	void cutscene_init(CutsceneState* cutsceneList);

	JBool cutscene_play(s32 sceneId);
	JBool cutscene_update(bool allowInput = true, bool followChain = true, bool preserveMusic = false);
	JBool cutscene_isListed(s32 sceneId);
	JBool cutscene_hasPlayback();
	bool cutscene_remasterMoviesAvailable(const char* source);
	s32 cutscene_remasterGroup(s32 scene);
	bool cutscene_usesRemasterMovie();
	void cutscene_continueRemasterMovie(s32 scene);
	void cutscene_abort(bool preserveMusic = false);
	void  cutscene_enable(s32 enable);
	s32   cutscene_isEnabled();

	void cutscene_setSoundVolume(s32 volume);
	void cutscene_setMusicVolume(s32 volume);

	s32  cutscene_getSoundVolume();
	s32  cutscene_getMusicVolume();
}  // TFE_DarkForces
