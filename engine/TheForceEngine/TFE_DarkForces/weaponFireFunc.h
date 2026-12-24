#pragma once
//////////////////////////////////////////////////////////////////////
// Dark Forces Weapon Fire Functions
// Logic for player weapons (not enemy weapons)
//////////////////////////////////////////////////////////////////////
#include "weapon.h"
#include <TFE_System/types.h>
#include <TFE_Jedi/InfSystem/message.h>
#include <TFE_ExternalData/weaponExternal.h>

namespace TFE_DarkForces
{
	typedef void(*WeaponFireFunc)(MessageType msg);

	void setupAnimationFrames(WeaponID weaponId, s32 numPrimFrames, TFE_ExternalData::WeaponAnimFrame* extPrimFrames, s32 numSecondaryFrames, TFE_ExternalData::WeaponAnimFrame* extSecFrames);

	void resetWeaponFunc();
	void weaponFire_fist(MessageType msg);
	void weaponFire_pistol(MessageType msg);
	struct CoopWeaponFireState
	{
		s32 selected = -1;
		Tick ready = 0;
		Tick chargeTick = 0;
		bool charging = false;
		bool chargedSecondary = false;
		bool secondaryAnimation = false;
		u8 dryTrigger = 0;
	};
	bool weaponFire_coop(SecObject* body, PlayerInfo& inventory, CoopWeaponFireState& state,
		bool primary, bool secondary, bool supercharged, u16 sequence);
	bool weapon_predictCoopShot(PlayerInfo& known, CoopWeaponFireState& state,
		bool primary, bool secondary, bool supercharged, u16 sequence, s32& reservedAmmo, bool& dryCue);
	bool weapon_playCoopShot(s32 weapon, bool secondary);
	Tick weapon_coopShotDelay(s32 weapon, bool secondary, bool supercharged);
	void weaponFire_rifle(MessageType msg);
	void weaponFire_thermalDetonator(MessageType msg);
	void weaponFire_repeater(MessageType msg);
	void weaponFire_fusion(MessageType msg);
	void weaponFire_mortar(MessageType msg);
	void weaponFire_mine(MessageType msg);
	void weaponFire_concussion(MessageType msg);
	void weaponFire_cannon(MessageType msg);
}  // namespace TFE_DarkForces
