#include "coopPickupProbe.h"

#ifdef _WIN32
#include "coopObjects.h"
#include "../pickup.h"
#include "../GameUI/pda.h"
#include "../agent.h"
#include "../time.h"
#include <TFE_Jedi/Collision/collision.h>
#include <TFE_Jedi/InfSystem/message.h>
#include <TFE_Jedi/Level/levelData.h>
#include <TFE_Jedi/Level/rwall.h>
#include <TFE_Jedi/Memory/allocator.h>
#include <TFE_System/system.h>
#include "../../../../session/session.h"
#include <algorithm>
#include <cstdlib>
#include <vector>

namespace TFE_DarkForces
{
	using namespace TFE_Jedi;

	namespace
	{
		const SecObject* probePickup = nullptr;
		RSector* pickupSector = nullptr;
		vec3_fixed pickupPosition{};
		fixed16_16 pickupWidth = 0;
		ItemId pickupItem = ITEM_PLANS;
		s32 pickupGoal = 0;
		std::vector<RSector*> walkSectors;
		bool loggedWalk = false;
		bool openedPda = false;
		bool extractionStagingAttempted = false;
		bool loggedExtractionWalk = false;
		Tick extractionStagingTick = 0;

		const char* pickupProbeLabel()
		{
			return pickupItem == ITEM_PLANS ? "Plans pickup" : pickupItem == ITEM_PILE ? "Inventory" :
				pickupItem == ITEM_RIFLE ? "Rifle pickup" : pickupItem == ITEM_LIFE ? "Life pickup" :
				pickupItem == ITEM_REVIVE ? "Revive pickup" : pickupItem == ITEM_MEDKIT ? "Medkit pickup" : "Talay evidence";
		}

		bool isProbePickup(const SecObject* object, ItemId item)
		{
			if (!object || !(object->entityFlags & ETFLAG_PICKUP) || !object->logic || !object->worldWidth)
				return false;
			auto* logic = static_cast<Allocator*>(object->logic);
			for (auto* entry = static_cast<Logic**>(allocator_getHead(logic)); entry;
				entry = static_cast<Logic**>(allocator_getNext(logic)))
			{
				if (*entry && (*entry)->type == LOGIC_PICKUP &&
					reinterpret_cast<const Pickup*>(*entry)->id == item)
					return true;
			}
			return false;
		}

		bool clearOfBodies(const SecObject* player, const RSector& sector, const vec3_fixed& spot)
		{
			for (s32 i = 0; i < sector.objectCapacity; ++i)
			{
				const SecObject* object = sector.objectList[i];
				if (!object || object == player || !object->worldWidth || (object->entityFlags & ETFLAG_PICKUP))
					continue;
				const fixed16_16 radius = object->worldWidth + player->worldWidth;
				if (std::abs(s64(object->posWS.x) - spot.x) < radius && std::abs(s64(object->posWS.z) - spot.z) < radius &&
					object->posWS.y - object->worldHeight < spot.y && spot.y - player->worldHeight < object->posWS.y)
					return false;
			}
			return true;
		}
	}

	bool coopProbeClearOfWalls(const RSector& sector, const vec3_fixed& spot, fixed16_16 radius)
	{
		for (s32 i = 0; i < sector.wallCount; ++i)
		{
			const RWall& wall = sector.walls[i];
			const fixed16_16 dx = spot.x - wall.w0->x;
			const fixed16_16 dz = spot.z - wall.w0->z;
			const fixed16_16 along = std::clamp(mul16(dx, wall.wallDir.x) + mul16(dz, wall.wallDir.z),
				fixed16_16(0), wall.length);
			const fixed16_16 distance = vec2Length(dx - mul16(along, wall.wallDir.x), dz - mul16(along, wall.wallDir.z));
			if (distance < radius)
				return false;
		}
		return true;
	}

	bool coopPickupProbeBegin(ItemId item, s32 objective, u32 skip)
	{
		if (objective < -1 || objective >= NUM_COMPLETE)
			return false;
		pickupItem = item;
		pickupGoal = objective;
		for (u32 index = 0; index < s_levelState.sectorCount; ++index)
		{
			RSector& sector = s_levelState.sectors[index];
			for (s32 i = 0; i < sector.objectCapacity; ++i)
			{
				const SecObject* object = sector.objectList[i];
				if (isProbePickup(object, item))
				{
					if (skip)
					{
						--skip;
						continue;
					}
					probePickup = object;
					pickupPosition = object->posWS;
					pickupWidth = object->worldWidth;
					pickupSector = &sector;
					walkSectors.push_back(pickupSector);
					for (s32 wallIndex = 0; wallIndex < sector.wallCount; ++wallIndex)
					{
						const RWall& wall = sector.walls[wallIndex];
						if (wall.nextSector && !(wall.flags3 & WF3_SOLID_WALL) &&
							std::find(walkSectors.begin(), walkSectors.end(), wall.nextSector) == walkSectors.end())
							walkSectors.push_back(wall.nextSector);
					}
					return true;
				}
			}
		}
		TFE_System::logWrite(LOG_ERROR, "Coop", "%s probe could not identify the native item", pickupProbeLabel());
		return false;
	}

	bool coopPickupProbePlace(SecObject* body)
	{
		if (!probePickup || !pickupSector || !body)
			return false;
		const vec3_fixed itemPosition = probePickup->posWS;
		const fixed16_16 reach = body->worldWidth + probePickup->worldWidth + ONE_16 + HALF_16;
		for (RSector* sector : walkSectors)
		{
			// The standing medkit fixture needs a walk through the pickup room.
			// A sightline at the item's height can instead point into a low shelf.
			if (pickupItem == ITEM_MEDKIT && sector != pickupSector)
				continue;
			fixed16_16 floor, ceiling;
			sector_getObjFloorAndCeilHeight(sector, itemPosition.y, &floor, &ceiling);
			const fixed16_16 neededRise = floor - body->worldHeight - itemPosition.y;
			// The native inventory pile sits above the room floor. Use a regular
			// jump from the floor to bring the player's pickup cylinder in reach.
			const bool canJumpToItem = pickupItem == ITEM_PILE && neededRise < 0x5c000;
			if (floor - ceiling < body->worldHeight + ONE_16 ||
				itemPosition.y - probePickup->worldHeight >= floor || (neededRise >= 0 && !canJumpToItem))
				continue;
			const fixed16_16 step = pickupItem == ITEM_PILE ? ONE_16 / 8 : ONE_16;
			const fixed16_16 firstGap = pickupItem == ITEM_PILE ? step : FIXED(2);
			for (fixed16_16 gap = firstGap; gap <= FIXED(5); gap += step)
			{
				const fixed16_16 distance = reach + gap;
				for (s32 angle = 0; angle < 16384; angle += pickupItem == ITEM_PILE ? 128 : 512)
				{
					fixed16_16 sine, cosine;
					sinCosFixed(angle, &sine, &cosine);
					const vec3_fixed candidate = { itemPosition.x + mul16(sine, distance), floor,
						itemPosition.z + mul16(cosine, distance) };
					if (std::max(std::abs(s64(candidate.x) - itemPosition.x), std::abs(s64(candidate.z) - itemPosition.z)) <= reach ||
						!sector_pointInsideDF(sector, candidate.x, candidate.z) ||
						!coopProbeClearOfWalls(*sector, candidate, body->worldWidth) || !clearOfBodies(body, *sector, candidate))
						continue;
					// Shelf items may be collected from an adjoining room. Test the
					// path at the item's elevation, within its vertical pickup reach.
					const vec3_fixed start{candidate.x, itemPosition.y, candidate.z};
					if (!collision_canHitObject(sector, pickupSector, start, itemPosition, WF3_SOLID_WALL))
						continue;
					sector_removeObjectDirect(body);
					sector_addObjectDirect(sector, body);
					body->posWS = candidate;
					body->yaw = angle14_16((angle + 8192) & 16383);
					body->pitch = body->roll = 0;
					obj3d_computeTransform(body);
					TFE_System::logWrite(LOG_MSG, "Coop", "%s probe staged slot=1 sector=%d object=%u gap=%d",
						pickupProbeLabel(), sector->index, coopNativeObjectId(probePickup), floor16(gap + ONE_16 - 1));
					return true;
				}
			}
		}
		TFE_System::logWrite(LOG_ERROR, "Coop", "%s probe could not stage a legal walk toward the native item (sector=%d itemY=%d height=%d reach=%d)",
			pickupProbeLabel(), pickupSector->index, itemPosition.y, probePickup->worldHeight, reach);
		return false;
	}

	void coopPickupProbeInput(TFE_Coop::PlayerInput& input, const SecObject* viewer)
	{
		if (viewer && (pickupGoal < 0 || !s_levelState.complete[COMPL_ITEM][pickupGoal]) &&
			std::find(walkSectors.begin(), walkSectors.end(), viewer->sector) != walkSectors.end())
		{
			input.forward = 32767;
			if (pickupItem == ITEM_PILE && pickupSector)
			{
				fixed16_16 floor, ceiling;
				sector_getObjFloorAndCeilHeight(viewer->sector, viewer->posWS.y, &floor, &ceiling);
				const fixed16_16 reach = viewer->worldWidth + pickupWidth + ONE_16 + HALF_16;
				const s64 distance = std::max(std::abs(s64(viewer->posWS.x) - pickupPosition.x),
					std::abs(s64(viewer->posWS.z) - pickupPosition.z));
				if (floor - viewer->worldHeight >= pickupPosition.y && distance < reach - ONE_16 / 2)
				{
					input.forward = 0;
					input.buttons |= TFE_Coop::Jump;
				}
			}
			if (!loggedWalk)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "%s probe join input forward", pickupProbeLabel());
				loggedWalk = true;
			}
		}
	}

	void coopPickupProbeEnd()
	{
		probePickup = nullptr;
		pickupSector = nullptr;
		walkSectors.clear();
		loggedWalk = false;
		openedPda = false;
		extractionStagingAttempted = false;
		loggedExtractionWalk = false;
		extractionStagingTick = 0;
	}

	void coopPickupProbeOpenPda()
	{
		if (!openedPda && s_levelState.complete[COMPL_ITEM][0])
		{
			openedPda = true;
			pda_openPlansProbe(agent_getLevelName());
		}
	}

	bool coopCampaignProbeStageExit(SecObject* body, const char* extractionSector)
	{
		if (!body || extractionStagingAttempted || !s_levelState.complete[COMPL_ITEM][pickupGoal])
			return false;
		if (!extractionStagingTick)
			extractionStagingTick = s_curTick + TICKS_PER_SECOND;
		if (s_curTick < extractionStagingTick)
			return false;
		extractionStagingAttempted = true;

		// Stage outside the original entry trigger and let ordinary movement enter it.
		const MessageAddress* address = message_getAddress(extractionSector);
		RSector* extraction = address ? address->sector : nullptr;
		if (!extraction)
			return false;
		fixed16_16 finishFloor, finishCeiling;
		sector_getObjFloorAndCeilHeight(extraction, extraction->floorHeight, &finishFloor, &finishCeiling);
		const fixed16_16 clearance = body->worldHeight + ONE_16;
		// Choose a point just outside one body radius. Some original approach
		// sectors are shallow at the center of the shared portal.
		const fixed16_16 distance = body->worldWidth + ONE_16 / 8;
		for (s32 index = 0; index < extraction->wallCount; ++index)
		{
			const RWall& wall = extraction->walls[index];
			RSector* neighbor = wall.nextSector;
			if (!neighbor || !wall.mirrorWall || wall.length < 2 * body->worldWidth ||
				(wall.mirrorWall->flags3 & WF3_SOLID_WALL))
				continue;
			fixed16_16 startFloor, startCeiling;
			sector_getObjFloorAndCeilHeight(neighbor, neighbor->floorHeight, &startFloor, &startCeiling);
			if (std::min(startFloor, finishFloor) - std::max(startCeiling, finishCeiling) < clearance ||
				std::abs(startFloor - finishFloor) > FIXED(3))
				continue;
			const fixed16_16 x = fixed16_16((s64(wall.w0->x) + wall.w1->x) / 2);
			const fixed16_16 z = fixed16_16((s64(wall.w0->z) + wall.w1->z) / 2);
			for (s32 sign : {-1, 1})
			{
				const fixed16_16 dx = mul16(wall.wallDir.z, distance) * sign;
				const fixed16_16 dz = -mul16(wall.wallDir.x, distance) * sign;
				const vec3_fixed start{x - dx, startFloor, z - dz};
				const vec3_fixed finish{x + dx, finishFloor, z + dz};
				if (!sector_pointInsideDF(neighbor, start.x, start.z) ||
					!sector_pointInsideDF(extraction, finish.x, finish.z) ||
					!coopProbeClearOfWalls(*neighbor, start, body->worldWidth) || !clearOfBodies(body, *neighbor, start))
					continue;
				const vec3_fixed eyeStart{start.x, start.y - body->worldHeight, start.z};
				const vec3_fixed eyeFinish{finish.x, finish.y - body->worldHeight, finish.z};
				if (!collision_canHitObject(neighbor, extraction, eyeStart, eyeFinish, WF3_SOLID_WALL))
					continue;
				sector_removeObjectDirect(body);
				sector_addObjectDirect(neighbor, body);
				body->posWS = start;
				body->yaw = angle14_16(vec2ToAngle(dx, dz));
				body->pitch = body->roll = 0;
				obj3d_computeTransform(body);
				TFE_System::logWrite(LOG_MSG, "Coop", "Campaign probe staged extraction approach slot=1 from=%d target=%d",
					neighbor->index, extraction->index);
				return true;
			}
		}
		TFE_System::logWrite(LOG_ERROR, "Coop", "Campaign probe found no clear native extraction approach");
		return false;
	}

	void coopCampaignProbeInput(TFE_Coop::PlayerInput& input, const SecObject* viewer, const char* extractionSector)
	{
		if (!s_levelState.complete[COMPL_ITEM][pickupGoal])
		{
			coopPickupProbeInput(input, viewer);
			return;
		}
		if (!viewer || !viewer->sector)
			return;
		const MessageAddress* address = message_getAddress(extractionSector);
		RSector* extraction = address ? address->sector : nullptr;
		if (!extraction || viewer->sector == extraction)
			return;
		for (s32 index = 0; index < viewer->sector->wallCount; ++index)
		{
			const RWall& wall = viewer->sector->walls[index];
			if (wall.nextSector != extraction || (wall.flags3 & WF3_SOLID_WALL))
				continue;
			input.forward = 32767;
			if (!loggedExtractionWalk)
			{
				loggedExtractionWalk = true;
				TFE_System::logWrite(LOG_MSG, "Coop", "Campaign probe join input forward into native extraction");
			}
			return;
		}
	}
}
#endif
