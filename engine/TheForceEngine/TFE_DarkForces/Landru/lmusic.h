#pragma once
//////////////////////////////////////////////////////////////////////
// Dark Forces
// Landru Sound - the Landru system manages sounds differently than
// the main game.
//////////////////////////////////////////////////////////////////////
#include <TFE_System/types.h>
#include <TFE_Asset/vocAsset.h>
#include <TFE_Audio/audioSystem.h>
#include "lsystem.h"

namespace TFE_DarkForces
{
	void lmusic_init();
	void lmusic_destroy();

	s32 lmusic_setSequence(s32 newSeq);
	s32 lmusic_setCuePoint(s32 newCuePoint);
	bool lmusic_startAtCue(s32 sequence, s32 cuePoint);
	void lmusic_stop();
	void lmusic_reset();
	bool lmusic_isPlaying();
}  // namespace TFE_DarkForces