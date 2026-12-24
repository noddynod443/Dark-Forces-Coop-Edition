#pragma once

#include "spriteAsset_Jedi.h"

struct SecObject;

namespace TFE_Sprite_Jedi
{
	// Extension slots are private to cooperative avatar artwork. Zero uses native art.
	enum CoopVisualAnimation : u8
	{
		COOP_VISUAL_NATIVE = 0,
		COOP_VISUAL_CORPSE = 4,
		COOP_VISUAL_CROUCH_IDLE = 24,
		COOP_VISUAL_CRAWL,
		COOP_VISUAL_CROUCH_AIM,
		COOP_VISUAL_CROUCH_SHOT,
		COOP_VISUAL_RECOVERY,
	};

	struct DirectionalDrawFrame
	{
		WaxFrame* frame = nullptr;
		void* base = nullptr;
		bool avatarPose = false;
	};

	// Only visual resources are prepared. The original SecObject retains its WAX.
	void prepareEnemyDirections(const u8* levelPalette, const u8* colormap);
	void clearEnemyDirections();
	const char* enemyDirectionsStatus();
	const char* directionalPackWarning();
	// The lobby checks availability once per installed-pack selection.
	bool hasCoopUniformColors();
	bool hasCoopJanUniformColors();
	bool hasCoopJanPack();
	bool coopJanPrepared();
	bool readCoopAvatarPreview(const char* name, std::vector<u32>& rgba, s32& width, s32& height, u8 uniformColor = 0);

	void registerDirectionalWax(JediWax* wax, const char* name);
	bool hasCoopAvatarMappings();
	bool prepareCoopAvatarDirections(JediWax* wax, bool uniformColors = false);
	s32 coopAvatarFrameCount(const SecObject& avatar, s32 anim, s32 nativeCount);
	const std::vector<DirectionalDrawFrame>& enemyDirectionTextures();
	const HdWax* getDirectionalHdWaxData(const void* base);
	DirectionalDrawFrame resolveEnemyDrawFrame(const SecObject& object, s32 view, bool gpu = false);
}
