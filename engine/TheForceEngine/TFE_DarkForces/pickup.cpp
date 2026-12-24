#include "pickup.h"
#include "animLogic.h"
#include "../../../session/resources.h"
#include <TFE_Jedi/Level/rwall.h>
#include <algorithm>
#include <chrono>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>
#include "player.h"
#include "projectile.h"
#include "Actor/actor.h"
#include "Actor/actorModule.h"
#include "Coop/coopObjects.h"
#include "hud.h"
#include "weapon.h"
#include "sound.h"
#include "Coop/coopRuntime.h"
#include <TFE_Game/igame.h>
#include <TFE_Jedi/InfSystem/message.h>
#include <TFE_Jedi/InfSystem/infSystem.h>
#include <TFE_Jedi/Level/level.h>
#include <TFE_Jedi/Level/levelData.h>
#include <TFE_Jedi/Task/task.h>
#include <TFE_Jedi/Serialization/serialization.h>
#include <TFE_ExternalData/pickupExternal.h>
#include <TFE_System/system.h>
#include <cstdint>
#include <cstring>

using namespace TFE_Jedi;

namespace TFE_DarkForces
{
	//////////////////////////////////////////////////////////////
	// Structures and Constants
	//////////////////////////////////////////////////////////////

	//////////////////////////////////////////////////////////////
	// Internal State
	//////////////////////////////////////////////////////////////
	u32 s_playerDying = 0;
	// Pointer to memory where player inventory is saved.
	Task* s_pickupTask = nullptr;
	Task* s_superchargeTask = nullptr;
	Task* s_invincibilityTask = nullptr;
	Task* s_gasmaskTask = nullptr;
	Task* s_gasSectorTask = nullptr;

	enum { MAX_PICKUP_FREE_ITEMS = 128 };
	// The native countdown tasks each retain the effect for ten 87-tick intervals.
	static constexpr Tick c_powerupWarningTicks = 10 * 87;
	static Pickup* s_listToFree[MAX_PICKUP_FREE_ITEMS];
	static s32 s_listToFreeCnt = 0;

	namespace
	{
		using namespace TFE_Coop;
		using SupplyClock = std::chrono::steady_clock;
		constexpr auto ReplenishmentDelay = std::chrono::seconds(4);
		constexpr auto UnlimitedDelay = std::chrono::seconds(45);
		constexpr auto MajorCompetitiveDelay = std::chrono::seconds(90);

		struct Placement
		{
			size_t id;
			ItemId item;
			PickupStock stock;
			RSector* sector;
			vec3_fixed position;
			fixed16_16 width, height;
			ObjectType type;
			void* asset;
			u32 flags;
			angle14_16 yaw, pitch, roll;
			bool animated;
			bool onFloor = false;
			SupplyClock::time_point next{};
		};

		struct ObjectiveReward
		{
			ItemId objective, reward;
			RSector* sector;
			vec3_fixed position;
		};
		std::vector<ObjectiveReward> competitiveRewards;
		std::vector<Placement> placements;
		std::unordered_map<const SecObject*, size_t> activeSupply;
		bool traceSupply = false;
		SupplyClock::time_point checkpointSupplyPause{};

		std::optional<PickupSupply> supplyCategory(const Pickup& pickup)
		{
			if ((pickup.type == ITYPE_WEAPON && pickup.id >= ITEM_RIFLE && pickup.id <= ITEM_CANNON) ||
				(pickup.type == ITYPE_USABLE && pickup.id >= ITEM_GOGGLES && pickup.id <= ITEM_MASK))
				return PickupSupply::Individual;
			if (pickup.type != ITYPE_AMMO || pickup.amount <= 0)
				return {};
			if (pickup.id >= ITEM_ENERGY && pickup.id <= ITEM_MISSILES)
				return PickupSupply::Ammo;
			if (pickup.id == ITEM_SHIELD || pickup.id == ITEM_MEDKIT || pickup.id == ITEM_BATTERY)
				return PickupSupply::Consumable;
			return {};
		}

		bool majorCompetitiveItem(ItemId item)
		{
			return item == ITEM_CONCUSSION || item == ITEM_CANNON || item == ITEM_INVINCIBLE ||
				item == ITEM_SUPERCHARGE || item == ITEM_REVIVE;
		}

		bool safeSupplySector(const RSector& sector, bool staticSecondaryFloor = false)
		{
			if ((sector.secHeight && !staticSecondaryFloor) || (sector.flags1 & (SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING |
				SEC_FLAGS1_SLOPEDFLOOR | SEC_FLAGS1_SLOPEDCEILING)))
				return false;
			for (s32 i = 0; i < sector.wallCount; ++i)
			{
				const RWall& wall = sector.walls[i];
				if ((wall.flags1 & WF1_WALL_MORPHS) || (wall.mirrorWall && (wall.mirrorWall->flags1 & WF1_WALL_MORPHS)))
					return false;
			}
			return true;
		}

		void consumeSupply(SecObject* object, TFE_Coop::PlayerMask player)
		{
			const auto active = activeSupply.find(object);
			if (active == activeSupply.end())
			{
				if (traceSupply)
					TFE_System::logWrite(LOG_MSG, "Coop", "Resource single use player=%u", unsigned(player));
				return;
			}
			Placement& placement = placements[active->second];
			activeSupply.erase(active);
			placement.stock.collect(u8(player));
			if (placement.stock.available() && object->sector == placement.sector &&
				object->posWS.x == placement.position.x && object->posWS.z == placement.position.z)
			{
				placement.position.y = object->posWS.y;
				placement.onFloor = object->posWS.y == object->sector->floorHeight;
				const auto delay = !placement.stock.unlimited ? ReplenishmentDelay :
					coopDeathmatch() && majorCompetitiveItem(placement.item) ? MajorCompetitiveDelay : UnlimitedDelay;
				placement.next = SupplyClock::now() + delay;
			}
			if (traceSupply)
				TFE_System::logWrite(LOG_MSG, "Coop", "Resource collected placement=%zu item=%d player=%u stock=%u eligible=%u pending=%d",
					placement.id, placement.item, unsigned(player), unsigned(placement.stock.remaining),
					unsigned(placement.stock.eligible), placement.next != SupplyClock::time_point{});
		}
	}

	void pickup_beginCoopSupply(TFE_Coop::ResourceMode mode, u8 roster, bool trace, bool competitive)
	{
		placements.clear();
		activeSupply.clear();
		traceSupply = trace;
		checkpointSupplyPause = {};
		if (mode == TFE_Coop::ResourceMode::Original && !trace && !competitive)
			return;

		// Only the original .O loader assigns Startup references. Its reference
		// ordering remains stable even when an earlier object has been removed.
		std::map<std::pair<const s32*, s32>, bool> alternate;
		for (size_t index = 0; index < s_objectRefList.size(); ++index)
		{
			const auto& ref = s_objectRefList[index];
			SecObject* obj = ref.object;
			if (ref.type != ObjRefType_Startup || !obj || !(obj->entityFlags & ETFLAG_PICKUP) || !obj->logic)
				continue;

			auto* list = (Allocator*)obj->logic;
			auto** first = (Logic**)allocator_getHead(list);
			if (!first || (*first)->type != LOGIC_PICKUP)
				continue;
			const auto& pickup = *reinterpret_cast<const Pickup*>(*first);
			const auto category = supplyCategory(pickup);
			bool ordinary = true, animated = false;
			for (auto** entry = (Logic**)allocator_getNext(list); entry; entry = (Logic**)allocator_getNext(list))
			{
				ordinary &= (*entry)->type == LOGIC_ANIM && !animated;
				animated = true;
			}
			const bool eligible = category && ordinary && !ref.name[0] && obj->worldWidth > 0 && obj->ptr &&
				(obj->type == OBJ_TYPE_FRAME || obj->type == OBJ_TYPE_SPRITE) && obj->sector && safeSupplySector(*obj->sector);
			bool extra = false;
			if (eligible && *category == PickupSupply::Ammo)
			{
				// Keep each ammo field and pickup size balanced independently.
				auto& even = alternate[{pickup.playerAmmo, pickup.amount}];
				extra = even;
				even = !even;
			}
			PickupStock stock{};
			if (eligible)
			{
				if (competitive)
					stock.unlimited = true;
				else
					stock = pickupStock(mode, *category, roster, extra);
			}
			if (trace)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Resource allocation placement=%zu item=%d amount=%d eligible=%d extra=%d stock=%u parties=%u unlimited=%d",
					index, pickup.id, pickup.amount, eligible, extra, unsigned(stock.remaining),
					unsigned(stock.eligible), stock.unlimited);
			}
			if (!eligible || !stock.available() || (!stock.individual && !stock.unlimited && stock.remaining <= 1))
				continue;
			activeSupply.emplace(obj, placements.size());
			placements.push_back({index, pickup.id, stock, obj->sector, obj->posWS,
				obj->worldWidth, obj->worldHeight, obj->type, obj->ptr, obj->flags, obj->yaw, obj->pitch, obj->roll, animated});
		}
	}

	void pickup_prepareDeathmatchArena(bool replaceCampaignObjectives)
	{
		competitiveRewards.clear();
		constexpr ItemId rewards[]{ITEM_CONCUSSION, ITEM_CANNON, ITEM_SUPERCHARGE, ITEM_FUSION, ITEM_MORTAR};
		static_assert(TFE_ARRAYSIZE(rewards) == ITEM_DATATAPE + 1);
		std::vector<SecObject*> removed;
		for (s32 index = 0; index < s_levelState.sectorCount; ++index)
		{
			const auto& sector = s_levelState.sectors[index];
			for (s32 slot = 0; slot < sector.objectCapacity; ++slot)
			{
				auto* object = sector.objectList[slot];
				if (!object)
					continue;
				if (object->entityFlags & ETFLAG_AI_ACTOR)
					removed.push_back(object);
				else if (object->entityFlags & ETFLAG_PICKUP)
				{
					auto** first = (Logic**)allocator_getHead((Allocator*)object->logic);
					const auto* pickup = first && (*first)->type == LOGIC_PICKUP ? reinterpret_cast<const Pickup*>(*first) : nullptr;
					if (!pickup || !supplyCategory(*pickup) || pickup->type == ITYPE_USABLE)
					{
						if (replaceCampaignObjectives && pickup && pickup->type == ITYPE_OBJECTIVE &&
							pickup->id >= ITEM_PLANS && pickup->id <= ITEM_DATATAPE)
							competitiveRewards.push_back({pickup->id, rewards[pickup->id], object->sector, object->posWS});
						removed.push_back(object);
					}
				}
			}
		}
		for (auto* object : removed)
			freeObject(object);
	}

	bool pickup_addCompetitiveSupply(ItemId item, RSector* sector, const vec3_fixed& position)
	{
		if (!sector || !safeSupplySector(*sector, true) || sector_isDoor(sector) ||
			(sector->flags1 & (SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE)) ||
			!sector_pointInsideDF(sector, position.x, position.z))
			return false;

		fixed16_16 floor, ceiling;
		sector_getObjFloorAndCeilHeight(sector, position.y, &floor, &ceiling);
		if (s64(floor) - ceiling < FIXED(3) || position.y < floor - FIXED(3) || position.y > floor + ONE_16)
			return false;
		const auto& asset = s_itemData[item];
		if (asset.isWax ? !asset.wax : !asset.frame)
			return false;
		for (s32 slot = 0; slot < sector->objectCapacity; ++slot)
		{
			const auto* present = sector->objectList[slot];
			if (present && (present->entityFlags & ETFLAG_PICKUP) &&
				std::abs(s64(position.x) - present->posWS.x) + std::abs(s64(position.z) - present->posWS.z) < FIXED(3))
				return false;
		}

		SecObject* object = item_create(item);
		object->posWS = {position.x, floor, position.z};
		sector_addObjectDirect(sector, object);
		PickupStock stock{};
		stock.unlimited = true;
		activeSupply.emplace(object, placements.size());
		placements.push_back({s_objectRefList.size() - 1, item, stock, sector, object->posWS,
			object->worldWidth, object->worldHeight, object->type, object->ptr, object->flags, 0, 0, 0,
			asset.isWax != 0, true});
		TFE_System::logWrite(LOG_MSG, "Coop", "Competitive supply item=%d sector=%d x=%d y=%d z=%d",
			item, sector->index, position.x, floor, position.z);
		return true;
	}

	u64 pickup_competitiveSupplyMask()
	{
		static_assert(ITEM_COUNT < 64);
		u64 items = 0;
		for (const auto& placement : placements)
			if (placement.stock.unlimited)
				items |= u64(1) << placement.item;
		return items;
	}

	void pickup_placeCompetitiveObjectiveRewards()
	{
		for (const auto& placement : competitiveRewards)
		{
			bool placed = pickup_addCompetitiveSupply(placement.reward, placement.sector, placement.position);
			for (const s32 offset : {-4, 4})
			{
				if (placed)
					break;
				auto nearby = placement.position;
				nearby.x += FIXED(offset);
				placed = pickup_addCompetitiveSupply(placement.reward, placement.sector, nearby);
				if (!placed)
				{
					nearby.x = placement.position.x;
					nearby.z += FIXED(offset);
					placed = pickup_addCompetitiveSupply(placement.reward, placement.sector, nearby);
				}
			}
			TFE_System::logWrite(placed ? LOG_MSG : LOG_WARNING, "Coop",
				"Competitive objective reward objective=%d item=%d sector=%d placed=%d",
				placement.objective, placement.reward, placement.sector->index, placed);
		}
		competitiveRewards.clear();
	}

	void pickup_updateCoopSupply()
	{
		const auto now = SupplyClock::now();
		for (size_t i = 0; i < placements.size(); ++i)
		{
			Placement& placement = placements[i];
			if (placement.next == SupplyClock::time_point{} || placement.next > now)
				continue;
			RSector* sector = placement.sector;
			const auto x = placement.position.x, z = placement.position.z;
			const bool secondary = coopDeathmatch() && sector->secHeight;
			fixed16_16 floor = sector->floorHeight, ceiling = sector->ceilingHeight;
			if (secondary)
				sector_getObjFloorAndCeilHeight(sector, placement.position.y, &floor, &ceiling);
			const fixed16_16 y = placement.onFloor ? floor : placement.position.y;
			if (!safeSupplySector(*sector, secondary && !sector_isDoor(sector)) || !sector_pointInsideDF(sector, x, z))
			{
				placement.next = {};
				continue;
			}
			if (y > floor || s64(y) - placement.height < ceiling)
			{
				// A moving floor can temporarily close the original space.
				placement.next = now + std::chrono::seconds(1);
				continue;
			}

			SecObject* obj = allocateObject();
			if (placement.type == OBJ_TYPE_SPRITE)
				sprite_setData(obj, static_cast<JediWax*>(placement.asset));
			else
				frame_setData(obj, static_cast<WaxFrame*>(placement.asset));
			obj->posWS = {x, y, z};
			obj->yaw = placement.yaw;
			obj->pitch = placement.pitch;
			obj->roll = placement.roll;
			obj->flags = placement.flags;
			if (placement.stock.individual && !(placement.stock.eligible & 1))
				obj->flags |= OBJ_FLAG_COOP_HIDDEN;
			obj_createPickup(obj, placement.item);
			if (placement.animated)
				obj_setSpriteAnim(obj);
			obj->worldWidth = placement.width;
			obj->worldHeight = placement.height;
			// Restoration must not fire sector-entry logic a second time.
			sector_addObjectDirect(sector, obj);
			placement.next = {};
			activeSupply.emplace(obj, i);
			if (traceSupply)
				TFE_System::logWrite(LOG_MSG, "Coop", "Resource replenished placement=%zu item=%d", placement.id, placement.item);
		}
	}

	bool pickup_serializeCoopSupply(Stream* stream, bool writing)
	{
		using namespace TFE_Coop;
		constexpr u32 NoObject = 0xffffffffu;
		constexpr s32 DiskFields = 14;
		u32 count = u32(placements.size());
		const auto now = SupplyClock::now();
		if (writing)
			stream->write(&count);
		else if (stream->readBuffer(&count, sizeof(count)) != sizeof(count) ||
			count > 4096 || size_t(count) * (DiskFields + 2) * sizeof(s32) > stream->getSize() - stream->getLoc())
			return false;

		std::vector<Placement> restored;
		std::unordered_map<const SecObject*, size_t> active;
		std::vector<u32> nativeObjects;
		if (writing)
		{
			nativeObjects.assign(count, NoObject);
			for (const auto& entry : activeSupply)
				nativeObjects[entry.second] = entry.first->serializeIndex;
		}
		else
			restored.reserve(count);

		for (u32 i = 0; i < count; ++i)
		{
			std::array<s32, DiskFields> values{};
			u32 objectId = NoObject;
			void* asset = nullptr;
			if (writing)
			{
				const auto& p = placements[i];
				const auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(p.next - now).count();
				const s32 remaining = p.next == SupplyClock::time_point{} ? 0 : s32(std::clamp<s64>(delay, 1, 45000));
				const s32 flags = p.stock.individual | (p.stock.unlimited << 1) | (p.animated << 2) | (p.onFloor << 3);
				values = {s32(p.id), s32(p.item), p.sector->index, s32(p.stock.remaining | (u32(p.stock.eligible) << 8) |
					(u32(flags) << 16) | (u32(p.type) << 24)), p.position.x, p.position.y, p.position.z, p.width, p.height,
					s32(p.flags), p.yaw, p.pitch, p.roll, remaining};
				objectId = nativeObjects[i];
				asset = p.asset;
				stream->write(values.data(), DiskFields);
				stream->write(&objectId);
			}
			else if (stream->readBuffer(values.data(), sizeof(s32), DiskFields) != sizeof(values) ||
				stream->readBuffer(&objectId, sizeof(objectId)) != sizeof(objectId))
				return false;

			const u32 stock = u32(values[3]);
			const auto type = ObjectType(stock >> 24);
			if (type == OBJ_TYPE_SPRITE)
			{
				auto* wax = static_cast<JediWax*>(asset);
				serialization_serializeWaxPtr(stream, SaveVersionInit, wax);
				asset = wax;
			}
			else if (type == OBJ_TYPE_FRAME)
			{
				auto* frame = static_cast<JediFrame*>(asset);
				serialization_serializeFramePtr(stream, SaveVersionInit, frame);
				asset = frame;
			}
			else
				return false;
			if (writing)
				continue;

			const u8 flags = u8(stock >> 16);
			const s32 sector = values[2], delay = values[13];
			if (!asset || values[0] < 0 || values[1] < ITEM_RIFLE || values[1] > ITEM_MEDKIT ||
				sector < 0 || sector >= s_levelState.sectorCount || (flags & ~15u) || delay < 0 || delay > 45000)
				return false;
			restored.push_back({size_t(values[0]), ItemId(values[1]), {u8(stock), u8(stock >> 8), bool(flags & 1), bool(flags & 2)},
				&s_levelState.sectors[sector], {values[4], values[5], values[6]}, values[7], values[8], type, asset, u32(values[9]),
				angle14_16(values[10]), angle14_16(values[11]), angle14_16(values[12]), bool(flags & 4), bool(flags & 8),
				delay ? now + std::chrono::milliseconds(delay) : SupplyClock::time_point{}});
			if (objectId != NoObject)
			{
				const auto* object = objData_getObjectBySerializationId(objectId);
				if (!object || !(object->entityFlags & ETFLAG_PICKUP) || delay || !active.emplace(object, i).second)
					return false;
			}
		}
		if (!writing)
		{
			placements = std::move(restored);
			activeSupply = std::move(active);
			checkpointSupplyPause = now;
		}
		TFE_System::logWrite(LOG_MSG, "Coop", "World checkpoint supply %s placements=%u active=%u pending=%u",
			writing ? "captured" : "restored", count, unsigned(activeSupply.size()),
			unsigned(std::count_if(placements.begin(), placements.end(), [](const Placement& p)
			{ return p.next != SupplyClock::time_point{}; })));
		return true;
	}

	void pickup_resumeCheckpointSupply()
	{
		if (checkpointSupplyPause == SupplyClock::time_point{})
			return;
		const auto paused = SupplyClock::now() - checkpointSupplyPause;
		for (auto& placement : placements)
			if (placement.next != SupplyClock::time_point{}) placement.next += paused;
		checkpointSupplyPause = {};
	}

	bool pickup_checkpointProbeConsumeSupply(SecObject* player)
	{
		for (const auto& [object, index] : activeSupply)
		{
			if (placements[index].item != ITEM_SHIELD)
				continue;
			const size_t placement = index;
			void* previousEntity = s_msgEntity;
			s_msgEntity = player;
			message_sendToObj(const_cast<SecObject*>(object), MSG_PICKUP, nullptr);
			s_msgEntity = previousEntity;
			return placements[placement].next != SupplyClock::time_point{};
		}
		return false;
	}

	void pickup_removeCoopObject(const SecObject* object)
	{
		activeSupply.erase(object);
	}

	template<typename Value>
	Value* pickupField(Value* original, PlayerInfo* remote);

	void pickup_probeCoopSupply(SecObject* body, s32 placement, int fill, u32 command)
	{
		if (!traceSupply || !body)
			return;
		if (placement == -3 || placement == -4)
		{
			const ItemId wanted = placement == -3 ? ITEM_RIFLE : ITEM_ENERGY;
			for (const auto& ref : s_objectRefList)
			{
				SecObject* enemy = ref.type == ObjRefType_Startup ? ref.object : nullptr;
				if (!enemy || !enemy->sector || !(enemy->entityFlags & ETFLAG_AI_ACTOR) || enemy->sector->secHeight > 0)
					continue;
				auto** first = (Logic**)allocator_getHead((Allocator*)enemy->logic);
				if (!first || (*first)->type != LOGIC_DISPATCH)
					continue;
				auto* dispatch = reinterpret_cast<ActorDispatch*>(*first);
				for (const auto* module : dispatch->modules)
				{
					if (!module || module->type != ACTMOD_DAMAGE)
						continue;
					auto* damage = reinterpret_cast<const DamageModule*>(module);
					if (damage->itemDropId != wanted || damage->hp <= 0)
						continue;
					// Stage a lethal hit on the native actor. The actor's own death
					// animation and drop routine create the resulting pickup.
					ProjectileLogic hit{};
					hit.type = PROJ_PISTOL_BOLT;
					hit.dmg = damage->hp;
					hit.prevObj = body;
					void* previousEntity = s_msgEntity;
					s_msgEntity = &hit;
					message_sendToObj(enemy, MSG_DAMAGE, nullptr);
					s_msgEntity = previousEntity;
					TFE_System::logWrite(LOG_MSG, "Coop", "Resource probe killed command=%u drop=%d nativeActor=%u",
						command, wanted, coopNativeObjectId(enemy));
					return;
				}
			}
			TFE_System::logWrite(LOG_MSG, "Coop", "Resource probe command=%u absent placement=%d", command, placement);
			return;
		}
		SecObject* obj = nullptr;
		if (placement >= 0 && size_t(placement) < s_objectRefList.size())
		{
			const auto& ref = s_objectRefList[placement];
			if (ref.type == ObjRefType_Startup)
				obj = ref.object;
			if (!obj)
				for (auto& [candidate, index] : activeSupply)
					if (placements[index].id == size_t(placement))
						obj = const_cast<SecObject*>(candidate);
		}
		else if (placement == -1 || placement == -2)
		{
			for (const auto& ref : s_objectRefList)
			{
				if (ref.type != ObjRefType_SpawnItem || !ref.object || !ref.object->worldWidth)
					continue;
				auto** first = (Logic**)allocator_getHead((Allocator*)ref.object->logic);
				if (!first || (*first)->type != LOGIC_PICKUP)
					continue;
				const auto& pickup = *reinterpret_cast<const Pickup*>(*first);
				if ((placement == -1 && pickup.id == ITEM_RIFLE) || (placement == -2 && pickup.type == ITYPE_AMMO))
				{
					obj = ref.object;
					break;
				}
			}
		}
		if (!obj || !obj->worldWidth || !(obj->entityFlags & ETFLAG_PICKUP))
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Resource probe command=%u absent placement=%d", command, placement);
			return;
		}
		auto** first = (Logic**)allocator_getHead((Allocator*)obj->logic);
		if (!first || (*first)->type != LOGIC_PICKUP || !obj->sector)
			return;
		auto& pickup = *reinterpret_cast<Pickup*>(*first);
		PlayerInfo* remote = coopRemoteInventory(body);
		CoopEquipment* equipment = remote ? coopRemoteEquipment(body) : nullptr;
		auto* ammo = equipment && pickup.playerAmmo == s_playerBatteryPower ?
			&equipment->battery : pickupField(pickup.playerAmmo, remote);
		auto* owned = pickupField(pickup.playerItem, remote);
		if (ammo && fill >= 0)
			*ammo = fill ? pickup.maxAmount : pickup.id == ITEM_MEDKIT ? 1 : 0;
		const u32 objectId = coopNativeObjectId(obj);
		const auto before = ammo ? *ammo : -1;
		const bool ownedBefore = owned && *owned;
		// Use normal pickup dispatch for this allocation alone. Some native
		// placements overlap and a real collision can validly collect both.
		void* previousEntity = s_msgEntity;
		s_msgEntity = body;
		message_sendToObj(obj, MSG_PICKUP, nullptr);
		s_msgEntity = previousEntity;
		TFE_System::logWrite(LOG_MSG, "Coop", "Resource probe command=%u item=%d taken=%d before=%d after=%d ownedBefore=%d ownedAfter=%d nativeObject=%u",
			command, pickup.id, obj->worldWidth == 0, before, ammo ? *ammo : -1, ownedBefore, bool(owned && *owned), objectId);
	}

	u8 pickup_coopIneligible(const SecObject* object)
	{
		const auto active = activeSupply.find(object);
		if (active == activeSupply.end())
			return 0;
		const auto& stock = placements[active->second].stock;
		return stock.individual ? u8(~stock.eligible) : 0;
	}

	struct PartyObjective
	{
		ItemId item;
		JBool PlayerInfo::*inventory;
	};
	// These are native item-completion indices, not .GOL display row numbers.
	static constexpr PartyObjective c_partyObjectives[] =
	{
		{ ITEM_PLANS, &PlayerInfo::itemPlans },
		{ ITEM_PHRIK, &PlayerInfo::itemPhrik },
		{ ITEM_NAVA, &PlayerInfo::itemNava },
		{ ITEM_UNUSED, &PlayerInfo::itemUnused },
		{ ITEM_DATATAPE, &PlayerInfo::itemDatatape },
		{ ITEM_DT_WEAPON, &PlayerInfo::itemDtWeapon },
		{ ITEM_PILE, nullptr },
	};
	static constexpr JBool PlayerInfo::* c_partyKeys[] =
	{
		&PlayerInfo::itemRedKey, &PlayerInfo::itemYellowKey, &PlayerInfo::itemBlueKey,
		&PlayerInfo::itemCode1, &PlayerInfo::itemCode2, &PlayerInfo::itemCode3,
		&PlayerInfo::itemCode4, &PlayerInfo::itemCode5, &PlayerInfo::itemCode6,
		&PlayerInfo::itemCode7, &PlayerInfo::itemCode8, &PlayerInfo::itemCode9,
	};
	static_assert(2 * NUM_COMPLETE + TFE_ARRAYSIZE(c_partyKeys) == 32,
		"The session party snapshot has one bit for each goal and key");

	static void pickup_presentPartyItem(ItemId item, s32 message, SoundSourceId sound)
	{
		hud_sendTextMessage(message);
		sound_play(sound);
		s_flashEffect = FIXED(15);
		TFE_System::logWrite(LOG_MSG, "Coop", "Party item feedback item=%d message=%d hud=%d",
			int(item), message, hud_getCurrentMessageId());
	}

	u32 pickup_getCoopPartyFlags()
	{
		u32 flags = 0;
		for (s32 group = 0; group < 2; ++group)
		{
			for (s32 index = 0; index < NUM_COMPLETE; ++index)
			{
				if (s_levelState.complete[group][index])
					flags |= 1u << (group * NUM_COMPLETE + index);
			}
		}
		for (s32 index = 0; index < TFE_ARRAYSIZE(c_partyKeys); ++index)
		{
			if (s_playerInfo.*c_partyKeys[index])
				flags |= 1u << (2 * NUM_COMPLETE + index);
		}
		return flags;
	}

	void pickup_applyCoopPartyFlags(u32 flags)
	{
		const u32 newlyCompleted = flags & ~pickup_getCoopPartyFlags();
		const auto* nativePickups = TFE_ExternalData::getExternalPickups();
		for (s32 group = 0; group < 2; ++group)
		{
			for (s32 index = 0; index < NUM_COMPLETE; ++index)
			{
				s_levelState.complete[group][index] =
					(flags & (1u << (group * NUM_COMPLETE + index))) ? JTRUE : JFALSE;
			}
		}
		for (s32 index = 0; index < TFE_ARRAYSIZE(c_partyObjectives); ++index)
		{
			const PartyObjective& objective = c_partyObjectives[index];
			if (objective.inventory)
				s_playerInfo.*objective.inventory = s_levelState.complete[COMPL_ITEM][index];
			if (newlyCompleted & (1u << (COMPL_ITEM * NUM_COMPLETE + index)))
			{
				const s32 message = objective.item == ITEM_PILE ? 312 : nativePickups[objective.item].message1;
				pickup_presentPartyItem(objective.item, message, s_objectivePickupSnd);
			}
		}
		for (s32 index = 0; index < TFE_ARRAYSIZE(c_partyKeys); ++index)
		{
			const u32 bit = 1u << (2 * NUM_COMPLETE + index);
			s_playerInfo.*c_partyKeys[index] = (flags & bit) ? JTRUE : JFALSE;
			if (newlyCompleted & bit)
			{
				const ItemId item = index < 3 ? ItemId(ITEM_RED_KEY + index) : ItemId(ITEM_CODE1 + index - 3);
				const SoundSourceId sound = index < 3 ? s_powerupPickupSnd : s_itemPickupSnd;
				pickup_presentPartyItem(item, nativePickups[item].message1, sound);
			}
		}
	}

	//////////////////////////////////////////////////////////////
	// Forward Declarations
	//////////////////////////////////////////////////////////////
	void pickTaskFunc(MessageType msg);
	void pickupInvincibility();
	void pickupInventory();
	void pickupItem(MessageType msg);

	void gasmaskTaskFunc(MessageType msg);
	void invincibilityTaskFunc(MessageType msg);
	void superchargeTaskFunc(MessageType msg);

	//////////////////////////////////////////////////////////////
	// API Implementation
	//////////////////////////////////////////////////////////////
	void pickup_clearState()
	{
		placements.clear();
		activeSupply.clear();
		traceSupply = false;
		s_playerDying = 0;
		s_listToFreeCnt = 0;
		// Pointer to memory where player inventory is saved.
		s_pickupTask = nullptr;
		s_superchargeTask = nullptr;
		s_invincibilityTask = nullptr;
		s_gasmaskTask = nullptr;
		s_gasSectorTask = nullptr;
	}

	// TODO: Move keyword to pickup mapping to a datafile to avoid hardcoding.
	ItemId getPickupItemId(const char* keyword)
	{
		const KEYWORD kw = getKeywordIndex(keyword);
		ItemId id;
		switch (kw)
		{
			case KW_BATTERY:    id = ITEM_BATTERY;    break;
			case KW_BLUE:       id = ITEM_BLUE_KEY;   break;
			case KW_CANNON:     id = ITEM_CANNON;     break;
			case KW_CLEATS:     id = ITEM_CLEATS;     break;
			case KW_CODE1:      id = ITEM_CODE1;      break;
			case KW_CODE2:      id = ITEM_CODE2;      break;
			case KW_CODE3:      id = ITEM_CODE3;      break;
			case KW_CODE4:      id = ITEM_CODE4;      break;
			case KW_CODE5:      id = ITEM_CODE5;      break;
			case KW_CODE6:      id = ITEM_CODE6;      break;
			case KW_CODE7:      id = ITEM_CODE7;      break;
			case KW_CODE8:      id = ITEM_CODE8;      break;
			case KW_CODE9:      id = ITEM_CODE9;      break;
			case KW_CONCUSSION: id = ITEM_CONCUSSION; break;
			case KW_DETONATOR:  id = ITEM_DETONATOR;  break;
			case KW_DETONATORS: id = ITEM_DETONATORS; break;
			case KW_DT_WEAPON:  id = ITEM_DT_WEAPON;  break;
			case KW_DATATAPE:   id = ITEM_DATATAPE;   break;
			case KW_ENERGY:     id = ITEM_ENERGY;     break;
			case KW_FUSION:     id = ITEM_FUSION;     break;
			case KW_GOGGLES:    id = ITEM_GOGGLES;    break;
			case KW_MASK:       id = ITEM_MASK;       break;
			case KW_MINE:       id = ITEM_MINE;       break;
			case KW_MINES:      id = ITEM_MINES;      break;
			case KW_MISSILE:    id = ITEM_MISSILE;    break;
			case KW_MISSILES:   id = ITEM_MISSILES;   break;
			case KW_MORTAR:     id = ITEM_MORTAR;     break;
			case KW_NAVA:       id = ITEM_NAVA;       break;
			case KW_PHRIK:      id = ITEM_PHRIK;      break;
			case KW_PLANS:      id = ITEM_PLANS;      break;
			case KW_PLASMA:     id = ITEM_PLASMA;     break;
			case KW_POWER:      id = ITEM_POWER;      break;
			case KW_RED:        id = ITEM_RED_KEY;    break;
			case KW_RIFLE:      id = ITEM_RIFLE;      break;
			case KW_SHELL:      id = ITEM_SHELL;      break;
			case KW_SHELLS:     id = ITEM_SHELLS;     break;
			case KW_SHIELD:     id = ITEM_SHIELD;     break;
			case KW_INVINCIBLE: id = ITEM_INVINCIBLE; break;
			case KW_REVIVE:     id = ITEM_REVIVE;     break;
			case KW_SUPERCHARGE:id = ITEM_SUPERCHARGE;break;
			case KW_LIFE:       id = ITEM_LIFE;       break;
			case KW_MEDKIT:     id = ITEM_MEDKIT;     break;
			case KW_PILE:       id = ITEM_PILE;       break;
			case KW_YELLOW:     id = ITEM_YELLOW_KEY; break;
			case KW_AUTOGUN:    id = ITEM_AUTOGUN;    break;
			default:            id = ITEM_PLANS;
		}
		return id;
	}

	void pickup_cleanupFunc(Logic* logic)
	{
		deleteLogicAndObject(logic);
	}

	void pickup_createTask()
	{
		pickup_clearState();
		s_pickupTask = createSubTask("pickups", pickTaskFunc, pickupItem);
	}
		
	template<typename Value>
	Value* pickupField(Value* original, PlayerInfo* remote)
	{
		if (!remote || !original)
			return original;
		const auto address = reinterpret_cast<std::uintptr_t>(original);
		const auto start = reinterpret_cast<std::uintptr_t>(&s_playerInfo);
		if (address < start || address - start > sizeof(PlayerInfo) - sizeof(Value))
			return nullptr;
		// The native pickup table points at the corresponding field in the host
		// PlayerInfo. Preserve the configured field and amount on each player.
		return reinterpret_cast<Value*>(reinterpret_cast<u8*>(remote) + (address - start));
	}

	void pickupItem(MessageType msg)
	{
		Pickup* pickup = (Pickup*)s_msgTarget;
		SecObject* entity = (SecObject*)s_msgEntity;
		if (!pickup || msg == MSG_DAMAGE || msg == MSG_EXPLOSION)
		{
			return;
		}
		PlayerInfo* remote = coopRemoteInventory(entity);
		CoopEquipment* equipment = remote ? coopRemoteEquipment(entity) : nullptr;
		// Only the player can pickup an item.
		if (entity && !(entity->entityFlags & ETFLAG_PLAYER) && !remote)
		{
			return;
		}

		JBool pickedUpItem = (remote ? remote->health <= 0 : s_playerDying != 0) ? JFALSE : JTRUE;
		// Cannot pickup items while dying!
		if (!pickedUpItem)
		{
			return;
		}
		SecObject* pickupObj = pickup->logic.obj;
		if (coopAuthoritative() && (!pickupObj || !pickupObj->worldWidth || s_listToFreeCnt >= MAX_PICKUP_FREE_ITEMS))
		{
			return;
		}

		const auto active = activeSupply.find(pickupObj);
		TFE_Coop::PlayerMask collector = 0;
		if (active != activeSupply.end() || traceSupply)
		{
			const auto slot = coopPlayerSlot(entity);
			collector = TFE_Coop::playerBit(slot);
		}
		if (active != activeSupply.end() && (!collector || !placements[active->second].stock.allows(u8(collector))))
			return;

		JBool* playerItem = pickupField(pickup->playerItem, remote);
		s32* playerAmmo = equipment && pickup->playerAmmo == s_playerBatteryPower
			? &equipment->battery : pickupField(pickup->playerAmmo, remote);
		PlayerInfo& inventory = remote ? *remote : s_playerInfo;
		const bool shared = coopAuthoritative() && (pickup->type == ITYPE_OBJECTIVE ||
			pickup->type == ITYPE_CODEKEY || pickup->id == ITEM_PILE ||
			(pickup->id >= ITEM_RED_KEY && pickup->id <= ITEM_BLUE_KEY));
		s32 privateMessage = -1;
		const auto showPickup = [remote, shared, &privateMessage](s32 message)
		{
			if (shared) { return; }
			if (remote) { privateMessage = message; }
			else
			{
				hud_sendTextMessage(message);
				if (coopTraceWeaponFeedback())
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Individual pickup notice message=%d hud=%d",
						message, hud_getCurrentMessageId());
				}
			}
		};
		const bool timedPowerUp = pickup->id == ITEM_INVINCIBLE || pickup->id == ITEM_SUPERCHARGE;
		if (remote && ((pickup->playerItem && !playerItem) || (pickup->playerAmmo && !playerAmmo) ||
			(pickup->type == ITYPE_SPECIAL && !shared) ||
			(pickup->type == ITYPE_POWERUP && pickup->id != ITEM_REVIVE &&
				!(equipment && (timedPowerUp || pickup->id == ITEM_LIFE)))))
		{
			return;
		}

		// Handle pickup based on type.
		if (pickup->type == ITYPE_WEAPON)
		{
			s32 maxAmount = pickup->maxAmount;
			if (!(*playerItem) || *playerAmmo < maxAmount)
			{
				*playerAmmo = pickup_addToValue(*playerAmmo, pickup->amount, maxAmount);
				if (*playerItem)
				{
					// Player already has the weapon, so show ammo message
					showPickup(pickup->msgId[1]);
				}
				else
				{
					// Add the weapon
					*playerItem = JTRUE;
					showPickup(pickup->msgId[0]);
					inventory.newWeapon = pickup->weaponIndex;
				}
			}
			else
			{
				pickedUpItem = JFALSE;
			}
		}
		else if (pickup->type == ITYPE_AMMO)
		{
			// Shield powerups cannot be picked up while invincibility is enabled even if shields are at less than maximum.
			if (pickup->id == ITEM_SHIELD && (remote ? equipment && equipment->invincible() : s_invincibility != 0))
			{
				pickedUpItem = JFALSE;
			}
			s32 curValue = *playerAmmo;
			if (pickedUpItem && curValue < pickup->maxAmount)
			{
				*playerAmmo = pickup_addToValue(*playerAmmo, pickup->amount, pickup->maxAmount);
				showPickup(pickup->msgId[0]);
			}
			else
			{
				pickedUpItem = JFALSE;
			}
		}
		else if (pickup->type == ITYPE_USABLE)
		{
			*playerItem = JTRUE;
			if (remote && pickup->id >= ITEM_RED_KEY && pickup->id <= ITEM_BLUE_KEY)
				*pickup->playerItem = JTRUE;
			showPickup(pickup->msgId[0]);
			if (playerAmmo)
			{
				*playerAmmo = pickup_addToValue(*playerAmmo, pickup->amount, pickup->maxAmount);
			}
			
			// Newly collected cleats are equipped immediately.
			if (pickup->id == ITEM_CLEATS)
			{
				if (equipment)
				{
					equipment->wearingCleats = true;
				}
				else if (!remote)
				{
					s_wearingCleats = JTRUE;
				}
			}
		}
		else if (pickup->type == ITYPE_OBJECTIVE)
		{
			*pickup->playerItem = JTRUE;
			*playerItem = JTRUE;
			showPickup(pickup->msgId[0]);
			
			// Keep native solo dispatch order. In co-op, the committed item and
			// objective must already be visible to a native extraction callback.
			if (!shared && s_levelState.completeSector)
			{
				message_sendToSector(s_levelState.completeSector, nullptr, 0, MSG_TRIGGER);
			}

			for (s32 index = 0; index < TFE_ARRAYSIZE(c_partyObjectives); ++index)
			{
				if (c_partyObjectives[index].item == pickup->id)
				{
					s_levelState.complete[COMPL_ITEM][index] = JTRUE;
					break;
				}
			}
			if (shared && s_levelState.completeSector)
			{
				pickupObj->worldWidth = 0;
				message_sendToSector(s_levelState.completeSector, nullptr, 0, MSG_TRIGGER);
			}
		}
		else if (pickup->type == ITYPE_CODEKEY)
		{
			*pickup->playerItem = JTRUE;
			*playerItem = JTRUE;
			showPickup(pickup->msgId[0]);
		}
		else if (pickup->type == ITYPE_POWERUP)
		{
			switch (pickup->id)
			{
				case ITEM_INVINCIBLE:
				{
					if (equipment)
					{
						equipment->invincibleUntil = s_curTick + max(0, s_shieldSuperchargeDuration) + c_powerupWarningTicks;
						inventory.shields = s_shieldsMax;
					}
					else
					{
						pickupInvincibility();
					}
				} break;
				case ITEM_SUPERCHARGE:
				{
					if (equipment)
					{
						equipment->superchargeUntil = s_curTick + max(0, s_weaponSuperchargeDuration) + c_powerupWarningTicks;
					}
					else
					{
						pickupSupercharge();
					}
				} break;
				case ITEM_REVIVE:
				{
					if (inventory.health < s_healthMax || inventory.shields < s_shieldsMax)
					{
						if (remote)
						{
							inventory.health = s_healthMax;
							inventory.healthFract = 0;
						}
						else
						{
							player_revive();
						}
						// The function sets shields to 100, so set it to the proper value here.
						inventory.shields = s_shieldsMax;
					}
					else
					{
						pickedUpItem = JFALSE;
					}
				} break;
				case ITEM_LIFE:
				{
					s32& lives = equipment ? equipment->lives : s_lifeCount;
					if (lives < 9)
					{
						++lives;
					}
					else
					{
						pickedUpItem = 0;
					}
				} break;
			}
			if (pickedUpItem)
			{
				showPickup(pickup->msgId[0]);
			}
		}
		else if (pickup->type == ITYPE_SPECIAL)
		{
			if (!shared) { hud_sendTextMessage(312); }
			pickupInventory();
			if (shared) { coopRestorePartyInventory(); }
			s_levelState.complete[COMPL_ITEM][6] = JTRUE;

			if (s_levelState.completeSector)
			{
				message_sendToSector(s_levelState.completeSector, nullptr, 0, MSG_TRIGGER);
			}
		}

		// Finish
		if (!pickedUpItem)
		{
			return;
		}
		if (coopAuthoritative())
			consumeSupply(pickupObj, collector);

		// Set the world width to 0 so the object cannot be picked up even if it isn't fully deleted.
		pickupObj->worldWidth = 0;

		// Play pickup sound.
		SoundSourceId sound = s_itemPickupSnd;
		if (pickup->type == ITYPE_USABLE || pickup->type == ITYPE_POWERUP)
		{
			sound = s_powerupPickupSnd;
		}
		else if (pickup->type == ITYPE_OBJECTIVE || pickup->type == ITYPE_SPECIAL)
		{
			sound = s_objectivePickupSnd;
		}
		if (shared)
		{
			// Each peer plays this cue locally when the party first gets the
			// item. Sending a positional duplicate would play it twice.
			pickup_presentPartyItem(pickup->id, pickup->id == ITEM_PILE ? 312 : pickup->msgId[0], sound);
		}
		else if (remote)
		{
			coopNotifyPickup(entity, privateMessage);
			sound_playPickup(sound, pickupObj->posWS, coopPlayerSlot(entity));
		}
		else
		{
			sound_playPickup(sound, pickupObj->posWS);
			s_flashEffect = FIXED(15);
		}
		if (remote)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Native pickup slot=%d item=%d type=%u",
				coopPlayerSlot(entity), int(pickup->id), unsigned(pickup->type));
		}

		task_makeActive(s_pickupTask);

		// Instead of setting up a task, I just add it to a free list that will run next time the pickup task runs - which will be next frame since it is made active.
		{
			s_listToFree[s_listToFreeCnt++] = pickup;
		}
	}

	void freeItems()
	{
		for (s32 i = s_listToFreeCnt - 1; i >= 0; i--)
		{
			pickup_cleanupFunc((Logic*)s_listToFree[i]);
		}
		s_listToFreeCnt = 0;
	}
					
	// The current pickup being processed is stored in Message::s_msgTarget
	// The object "picking up" the item is stored in Message::s_msgEntity
	void pickTaskFunc(MessageType msg)
	{
		struct LocalContext
		{
			SecObject* pickupObj;
			SecObject* entity;
			Pickup* pickup;
			JBool pickedUpItem;
		};
		task_begin_ctx;
		while (msg != MSG_FREE_TASK)
		{
			// Sleep until called.
			task_yield(TASK_SLEEP);
			if (msg == MSG_RUN_TASK)
			{
				freeItems();
			}

			if (msg == MSG_FREE)
			{
				pickup_cleanupFunc((Logic*)s_msgTarget);
			}
			else if (msg == MSG_PICKUP)
			{
				pickupItem(msg);
			}  // if (id == PICKUP_ACQUIRE)
		}  // while (id != -1)
		task_end;
	}

	// TFE: Pickups are set from external data instead of hardcoded as in vanilla DF
	void setPickup(Pickup*& pickup, SecObject* obj, ItemId itemId, TFE_ExternalData::ExternalPickup* externalPickups)
	{
		// itemId will correspond to position in externalPickups array
		pickup->type = ItemType(externalPickups[itemId].type);
		pickup->weaponIndex = externalPickups[itemId].weaponIndex;
		pickup->playerItem = externalPickups[itemId].playerItem;
		pickup->playerAmmo = externalPickups[itemId].playerAmmo;
		pickup->amount = pickup->playerAmmo == s_playerBatteryPower
			? s32(externalPickups[itemId].amount / 100.0 * 2 * ONE_16)	// convert battery from a percentage
			: externalPickups[itemId].amount;
		
		pickup->msgId[0] = externalPickups[itemId].message1;
		pickup->msgId[1] = externalPickups[itemId].message2;

		if (externalPickups[itemId].fullBright)
		{
			obj->flags |= OBJ_FLAG_FULLBRIGHT;
		}

		if (externalPickups[itemId].noRemove)
		{
			obj->flags |= OBJ_FLAG_NO_REMOVE;
		}

		// Set max amounts based on ammo type
		TFE_ExternalData::MaxAmounts* maxAmounts = TFE_ExternalData::getMaxAmounts();
		if (externalPickups[itemId].playerAmmo == s_playerAmmoEnergy)
		{
			pickup->maxAmount = maxAmounts->ammoEnergyMax;
		}
		else if (externalPickups[itemId].playerAmmo == s_playerAmmoPower)
		{
			pickup->maxAmount = maxAmounts->ammoPowerMax;
		}
		else if (externalPickups[itemId].playerAmmo == s_playerAmmoPlasma)
		{
			pickup->maxAmount = maxAmounts->ammoPlasmaMax;
		}
		else if (externalPickups[itemId].playerAmmo == s_playerAmmoShell)
		{
			pickup->maxAmount = maxAmounts->ammoShellMax;
		}
		else if (externalPickups[itemId].playerAmmo == s_playerAmmoDetonators)
		{
			pickup->maxAmount = maxAmounts->ammoDetonatorMax;
		}
		else if (externalPickups[itemId].playerAmmo == s_playerAmmoMines)
		{
			pickup->maxAmount = maxAmounts->ammoMineMax;
		}
		else if (externalPickups[itemId].playerAmmo == s_playerAmmoMissiles)
		{
			pickup->maxAmount = maxAmounts->ammoMissileMax;
		}
		else if (externalPickups[itemId].playerAmmo == s_playerShields)
		{
			pickup->maxAmount = maxAmounts->shieldsMax;
		}
		else if (externalPickups[itemId].playerAmmo == s_playerHealth)
		{
			pickup->maxAmount = maxAmounts->healthMax;
		}
		else if (externalPickups[itemId].playerAmmo == s_playerBatteryPower)
		{
			pickup->maxAmount = maxAmounts->batteryPowerMax;
		}
	}

	Logic* obj_createPickup(SecObject* obj, ItemId id)
	{
		Pickup* pickup = (Pickup*)level_alloc(sizeof(Pickup));
		obj_addLogic(obj, (Logic*)pickup, LOGIC_PICKUP, s_pickupTask, pickup_cleanupFunc);

		obj->entityFlags |= ETFLAG_PICKUP;
		obj->worldHeight = 16384;	// 0.25

		// Setup the pickup based on the ItemId.
		pickup->id = id;
		pickup->weaponIndex = -1;
		pickup->playerItem = nullptr;
		pickup->playerAmmo = nullptr;
		pickup->amount = 0;
		pickup->msgId[0] = -1;
		pickup->msgId[1] = -1;
		pickup->maxAmount = 999;

		setPickup(pickup, obj, id, TFE_ExternalData::getExternalPickups());
		return (Logic*)pickup;
	}

	s32 pickup_addToValue(s32 curValue, s32 amountToAdd, s32 maxAmount)
	{
		s32 newValue = curValue + amountToAdd;
		if (newValue < 0)
		{
			newValue = 0;
		}
		else if (newValue > maxAmount)
		{
			newValue = maxAmount;
		}
		return newValue;
	}
		
	// Serialization
	void pickupLogic_setItemValue(Pickup* pickup)
	{
		pickup->playerItem = nullptr;
		pickup->playerAmmo = nullptr;

		// So long as the JSON hasn't been changed since the game was saved, this will work
		TFE_ExternalData::ExternalPickup* extPickups = TFE_ExternalData::getExternalPickups();
		pickup->playerItem = extPickups[pickup->id].playerItem;
		pickup->playerAmmo = extPickups[pickup->id].playerAmmo;
	}

	void pickupLogic_serializeTasks(Stream* stream)
	{
		enum PickupTasks
		{
			PT_GASMASK = FLAG_BIT(0),
			PT_INV = FLAG_BIT(1),
			PT_SUPERCHARGE = FLAG_BIT(2),
		};

		u8 pickupTasks = 0;
		if (serialization_getMode() == SMODE_WRITE)
		{
			pickupTasks |= s_gasmaskTask ? PT_GASMASK : 0;
			pickupTasks |= s_invincibilityTask ? PT_INV : 0;
			pickupTasks |= s_superCharge ? PT_SUPERCHARGE : 0;
		}
		SERIALIZE(SaveVersionInit, pickupTasks, 0);
		if (pickupTasks & PT_GASMASK)
		{
			if (serialization_getMode() == SMODE_READ)
			{
				s_gasmaskTask = createSubTask("gasmask", gasmaskTaskFunc);
			}
			task_serializeState(stream, s_gasmaskTask);
		}
		if (pickupTasks & PT_INV)
		{
			if (serialization_getMode() == SMODE_READ)
			{
				s_invincibilityTask = createSubTask("invincibility", invincibilityTaskFunc);
			}
			task_serializeState(stream, s_invincibilityTask);
		}
		if (pickupTasks & PT_SUPERCHARGE)
		{
			if (serialization_getMode() == SMODE_READ)
			{
				s_superchargeTask = createSubTask("supercharge", superchargeTaskFunc);
			}
			task_serializeState(stream, s_superchargeTask);
		}
	}

	void pickupLogic_serialize(Logic*& logic, SecObject* obj, Stream* stream)
	{
		Pickup* pickup;
		if (serialization_getMode() == SMODE_WRITE)
		{
			pickup = (Pickup*)logic;
		}
		else
		{
			pickup = (Pickup*)level_alloc(sizeof(Pickup));
			logic = (Logic*)pickup;
		}
		SERIALIZE(ObjState_InitVersion, pickup->id, ITEM_NONE);
		SERIALIZE(ObjState_InitVersion, pickup->weaponIndex, 0);
		SERIALIZE(ObjState_InitVersion, pickup->type, ITYPE_NONE);
		// item and value need to be setup based on type.
		SERIALIZE(ObjState_InitVersion, pickup->amount, 0);
		SERIALIZE_BUF(ObjState_InitVersion, pickup->msgId, sizeof(pickup->msgId[0]) * 2);
		SERIALIZE(ObjState_InitVersion, pickup->maxAmount, 0);

		if (serialization_getMode() == SMODE_READ)
		{
			pickup->logic.task = s_pickupTask;
			pickup->logic.cleanupFunc = pickup_cleanupFunc;
			pickupLogic_setItemValue(pickup);
		}
	}

	//////////////////////////////////////////////////////////////
	// Internal Implementation
	//////////////////////////////////////////////////////////////
	void gasmaskTaskFunc(MessageType msg)
	{
		struct LocalContext
		{
			SoundEffectId soundId;
		};
		task_begin_ctx;

		while (1)
		{
			task_yield(291);	// ~2 seconds.

			taskCtx->soundId = sound_play(s_maskSoundSource1);
			sound_pitchShift(taskCtx->soundId, -16);

			task_yield(291);	// ~2 seconds.

			taskCtx->soundId = sound_play(s_maskSoundSource2);
			sound_pitchShift(taskCtx->soundId, 16);
		}

		task_end;
	}
		
	void invincibilityTaskFunc(MessageType msg)
	{
		struct LocalContext
		{
			s32 i;
		};
		task_begin_ctx;
		task_waitWhileIdNotZero(s_shieldSuperchargeDuration);

		for (taskCtx->i = 4; taskCtx->i >= 0; taskCtx->i--)
		{
			sound_play(s_invCountdownSound);
			s_playerInfo.shields = s_shieldsMax;
			task_waitWhileIdNotZero(87);	// 0.6 seconds.

			s_playerInfo.shields = 0xffffffff;
			task_waitWhileIdNotZero(87);	// 0.6 seconds.
		}
		s_playerInfo.shields = s_shieldsMax;
		s_invincibility = 0;
		s_invincibilityTask = nullptr;

		task_end;
	}

	void superchargeTaskFunc(MessageType msg)
	{
		struct LocalContext
		{
			s32 i;
		};
		task_begin_ctx;

		s_superChargeHud = JTRUE;
		s_superCharge = JTRUE;

		// This causes the task to be suspended for 45 seconds - which is the time the supercharge is active
		// without the running out warning.
		task_waitWhileIdNotZero(s_weaponSuperchargeDuration);

		for (taskCtx->i = 4; taskCtx->i >= 0; taskCtx->i--)
		{
			sound_play(s_superchargeCountdownSound);
			s_superChargeHud = JFALSE;
			task_waitWhileIdNotZero(87);	// 0.6 seconds.

			s_superChargeHud = JTRUE;
			task_waitWhileIdNotZero(87);	// 0.6 seconds.
		}
		s_superCharge = JFALSE;
		s_superChargeHud = JFALSE;
		s_superchargeTask = nullptr;

		task_end;
	}
		
	void pickupInvincibility()
	{
		s_invincibility = -1;
		s_playerInfo.shields = -1;		// When set to -1 the HUD will display shields as a special colour (eg. bright yellow)
		// Free old invincibility task and create a new invincibility task.
		if (s_invincibilityTask)
		{
			task_free(s_invincibilityTask);
		}
		s_invincibilityTask = createSubTask("invincibility", invincibilityTaskFunc);
	}

	void pickupSupercharge()
	{
		// Free old supercharge task and create a new supercharge task.
		if (s_superchargeTask)
		{
			task_free(s_superchargeTask);
		}
		s_superchargeTask = createSubTask("supercharge", superchargeTaskFunc);
	}

	void pickup_mergeSavedInventory(PlayerInfo& inventory, const void* savedInventory)
	{
		static_assert(offsetof(PlayerInfo, pileSaveMarker) == 140);
		auto* target = reinterpret_cast<u8*>(&inventory);
		const auto* saved = static_cast<const u8*>(savedInventory);
		for (size_t offset = 0; offset < offsetof(PlayerInfo, pileSaveMarker); offset += sizeof(u32))
		{
			u32 activeValue, savedValue;
			memcpy(&activeValue, target + offset, sizeof(activeValue));
			memcpy(&savedValue, saved + offset, sizeof(savedValue));
			activeValue += savedValue;
			memcpy(target + offset, &activeValue, sizeof(activeValue));
		}
		inventory.ammoEnergy    = pickup_addToValue(inventory.ammoEnergy,    0, s_ammoEnergyMax);
		inventory.ammoPower     = pickup_addToValue(inventory.ammoPower,     0, s_ammoPowerMax);
		inventory.ammoPlasma    = pickup_addToValue(inventory.ammoPlasma,    0, s_ammoPlasmaMax);
		inventory.ammoDetonator = pickup_addToValue(inventory.ammoDetonator, 0, s_ammoDetonatorMax);
		inventory.ammoShell     = pickup_addToValue(inventory.ammoShell,     0, s_ammoShellMax);
		inventory.ammoMine      = pickup_addToValue(inventory.ammoMine,      0, s_ammoMineMax);
		inventory.ammoMissile   = pickup_addToValue(inventory.ammoMissile,   0, s_ammoMissileMax);
	}

	void pickupInventory()
	{
		if (s_playerInvSaved)
		{
			const JBool currentNava = s_playerInfo.itemNava;
			pickup_mergeSavedInventory(s_playerInfo, s_playerInvSaved);
			s_playerInfo.itemNava = coopAuthoritative() ? currentNava : JFALSE;
			if (s_playerInfo.maxWeapon != s_playerInfo.curWeapon)
			{
				if (s_playerWeaponTask)
				{
					weapon_queueWeaponSwitch(s_playerInfo.maxWeapon);
					s_playerInfo.maxWeapon = max(s_playerInfo.curWeapon, s_playerInfo.maxWeapon);
				}
				else
				{
					s_playerInfo.saveWeapon = s_playerInfo.maxWeapon;
				}
			}

			// Free saved inventory.
			level_free(s_playerInvSaved);
			s_playerInvSaved = nullptr;
		}
	}
}  // TFE_DarkForces
