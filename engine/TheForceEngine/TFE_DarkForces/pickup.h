#pragma once
//////////////////////////////////////////////////////////////////////
// Dark Forces Pickup - 
// Items that can be picked up such as ammo, keys, extra lives,
// and weapons.
//////////////////////////////////////////////////////////////////////

#include <TFE_System/types.h>
#include <TFE_Asset/dfKeywords.h>
#include <TFE_Jedi/Level/rsector.h>
#include <TFE_Jedi/Level/robject.h>
#include "logic.h"
#include "item.h"
#include "time.h"
#include <cstdint>

namespace TFE_Coop { enum class ResourceMode : std::uint8_t; }

namespace TFE_DarkForces
{
	struct PlayerInfo;
	struct CoopEquipment
	{
		fixed16_16 battery = 0;
		s32 lives = 3;
		Tick invincibleUntil = 0;
		Tick superchargeUntil = 0;
		bool wearingCleats = false;
		bool headlamp = false;
		bool goggles = false;
		bool mask = false;

		bool invincible() const { return invincibleUntil && TickSigned(invincibleUntil - s_curTick) > 0; }
		bool supercharged() const { return superchargeUntil && TickSigned(superchargeUntil - s_curTick) > 0; }
	};
	CoopEquipment* coopRemoteEquipment(const SecObject* body);
	void pickup_mergeSavedInventory(PlayerInfo& inventory, const void* savedInventory);

	// This is a type of "Logic" and can be safety cast to Logic {}.
	struct Pickup
	{
		Logic logic;		// Logic header.
		ItemId id;
		s32 weaponIndex;
		ItemType type;
		JBool* playerItem;	// Points to s_playerInfo inventory item
		s32* playerAmmo;	// Points to s_playerInfo ammo type, shields, or health 
		s32 amount;
		s32 msgId[2];
		s32 maxAmount;
	};

	ItemId getPickupItemId(const char* keyword);
	Logic* obj_createPickup(SecObject* obj, ItemId id);
	s32 pickup_addToValue(s32 curValue, s32 amountToAdd, s32 maxAmount);
	void gasmaskTaskFunc(MessageType msg);

	// Logic update function, called when pickups are handled.
	void pickup_createTask();
	void pickup_beginCoopSupply(TFE_Coop::ResourceMode mode, u8 roster, bool trace, bool competitive = false);
	void pickup_prepareDeathmatchArena(bool replaceCampaignObjectives);
	bool pickup_addCompetitiveSupply(ItemId item, RSector* sector, const TFE_Jedi::vec3_fixed& position);
	void pickup_placeCompetitiveObjectiveRewards();
	u64 pickup_competitiveSupplyMask();
	void pickup_updateCoopSupply();
	void pickup_probeCoopSupply(SecObject* body, s32 placement, int fill, u32 command);
	void pickup_removeCoopObject(const SecObject* obj);
	u8 pickup_coopIneligible(const SecObject* obj);
	u32 pickup_getCoopPartyFlags();
	void pickup_applyCoopPartyFlags(u32 flags);
	// Called when the player respawns.
	void pickupSupercharge();

	// Serialization
	void pickupLogic_serializeTasks(Stream* stream);
	bool pickup_serializeCoopSupply(Stream* stream, bool writing);
	void pickup_resumeCheckpointSupply();
	bool pickup_checkpointProbeConsumeSupply(SecObject* player);
	void pickupLogic_serialize(Logic*& logic, SecObject* obj, Stream* stream);
	
	extern u32 s_playerDying;
	extern Task* s_superchargeTask;
	extern Task* s_invincibilityTask;
	extern Task* s_gasmaskTask;
	extern Task* s_gasSectorTask;
}  // namespace TFE_DarkForces
