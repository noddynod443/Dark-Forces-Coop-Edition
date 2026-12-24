#include "coopInteractionProbe.h"
#ifdef _WIN32
#include "coopPickupProbe.h"

#include "../player.h"
#include <TFE_Input/input.h>
#include <TFE_Jedi/Collision/collision.h>
#include <TFE_Jedi/InfSystem/infTypesInternal.h>
#include <TFE_Jedi/InfSystem/message.h>
#include <TFE_Jedi/Level/levelData.h>
#include <TFE_Jedi/Level/rtexture.h>
#include <TFE_Jedi/Level/rwall.h>
#include <TFE_Jedi/Memory/allocator.h>
#include <TFE_Settings/settings.h>
#include <TFE_System/system.h>
#include "../../../../session/session.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <vector>

using namespace TFE_Jedi;

namespace TFE_DarkForces
{
	extern u8 s_levelPalette[768];
	extern u8* s_levelColorMap;

	namespace
	{
		enum class Stage { Initialize, JoinOpening, JoinClosing, HostOpening, HostClosing, Finished };

		struct Pose
		{
			RSector* sector = nullptr;
			vec3_fixed position{};
			angle14_16 yaw = 0;
			bool crouch = false;
		};

		struct MovingLeaf
		{
			RSector* sector = nullptr;
			std::vector<vec2_fixed> initialVertices;
		};

		struct Probe
		{
			CoopInteractionKind kind = CoopInteractionKind::None;
			Stage stage = Stage::Initialize;
			bool host = false;
			bool keyDown = false;
			bool joinedThrough = false;
			bool replicaThrough = false;
			bool replicaOpen = false;
			bool replicaClosed = false;
			bool replicaReopened = false;
			bool replicaReclosed = false;
			bool liftDoorMoved = false;
			s64 since = 0;
			s64 clientUseStart = -1;
			u32 lastTick = 0;
			std::array<MovingLeaf, 2> leaves;
			Pose hostPose, joinPose;
			RSector* lift = nullptr;
			fixed16_16 liftStart = 0;
			fixed16_16 liftDestination = 0;
		};

		Probe s_probe;
		enum class TalayStage { Spawn, UnpoweredDoor, Generator, PoweredDoor, Bridge, Evidence, WaitForEvacuation, Extraction, Finished };

		struct TalayProbe
		{
			TalayStage stage = TalayStage::Spawn;
			TalayStage inputStage = TalayStage::Spawn;
			Pose doorPose, powerPose, bridgePose;
			MovingLeaf blade, bridge;
			std::array<RSector*, 6> doors{};
			RSector* sampleDoor = nullptr;
			RSector* extraction = nullptr;
			InfElevator* completion = nullptr;
			InfElevator* evacuation = nullptr;
			fixed16_16 initialHold = 0;
			fixed16_16 poweredHold = 0;
			fixed16_16 evacuationHold = 0;
			fixed16_16 closedHeight = 0;
			fixed16_16 lastDoorHeight = 0;
			u64 lastLightSignature = 0;
			u64 lastWallSignature = 0;
			s64 inputSince = 0;
			bool initialLogged = false;
			bool powerObserved = false;
			bool bladeMoved = false;
			bool bridgeMoved = false;
			bool hostCrouched = false;
		};

		TalayProbe s_talay;
		struct PlatformProbe
		{
			MovingLeaf bridge;
			Pose rider;
			Pose controls;
		};
		PlatformProbe s_platform;

		constexpr const char* TalayExit = "m_duchamp";

		RSector* namedSector(const char* name)
		{
			const MessageAddress* address = message_getAddress(name);
			return address ? address->sector : nullptr;
		}

		vec2_fixed midpoint(const RWall& wall)
		{
			return {fixed16_16((s64(wall.w0->x) + wall.w1->x) / 2),
				fixed16_16((s64(wall.w0->z) + wall.w1->z) / 2)};
		}

		Pose switchPose(const char* name)
		{
			const RSector* recess = namedSector(name);
			if (!recess || recess->wallCount <= 2 || !recess->walls[0].nextSector ||
				!recess->walls[2].infLink)
			{
				return {};
			}
			RSector* adjacent = recess->walls[0].nextSector;
			const vec2_fixed edge = midpoint(recess->walls[0]);
			const vec2_fixed target = midpoint(recess->walls[2]);
			const vec2_fixed delta{target.x - edge.x, target.z - edge.z};
			const fixed16_16 depth = vec2Length(delta.x, delta.z);
			if (!depth || depth + FIXED(2) + ONE_16 / 4 >= FIXED(4))
			{
				return {};
			}
			const fixed16_16 backoff = div16(FIXED(2) + ONE_16 / 4, depth);
			const fixed16_16 x = edge.x - mul16(delta.x, backoff);
			const fixed16_16 z = edge.z - mul16(delta.z, backoff);
			if (!sector_pointInsideDF(adjacent, x, z))
			{
				return {};
			}
			fixed16_16 floor, ceiling;
			sector_getObjFloorAndCeilHeight(adjacent, adjacent->floorHeight, &floor, &ceiling);
			return {adjacent, {x, floor, z}, angle14_16(vec2ToAngle(delta.x, delta.z))};
		}

		void applyPose(SecObject* body, const Pose& pose, bool local)
		{
			if (body->sector != pose.sector)
			{
				sector_removeObjectDirect(body);
				sector_addObjectDirect(pose.sector, body);
			}
			body->posWS = pose.position;
			body->yaw = pose.yaw;
			body->pitch = body->roll = 0;
			if (local)
			{
				s_playerYPos = pose.position.y;
				s_playerYaw = pose.yaw;
				s_playerVelX = s_playerVelZ = s_playerUpVel = s_playerUpVel2 = 0;
			}
			else
			{
				obj3d_computeTransform(body);
			}
		}

		fixed16_16 displacement(const MovingLeaf& leaf)
		{
			fixed16_16 farthest = 0;
			for (size_t i = 0; i < leaf.initialVertices.size(); ++i)
			{
				const auto& before = leaf.initialVertices[i];
				const auto& after = leaf.sector->verticesWS[i];
				farthest = std::max({farthest, std::abs(after.x - before.x), std::abs(after.z - before.z)});
			}
			return farthest;
		}

		bool slideOpen()
		{
			return std::all_of(s_probe.leaves.begin(), s_probe.leaves.end(),
				[](const MovingLeaf& leaf) { return displacement(leaf) >= FIXED(6); });
		}

		bool slideClosed()
		{
			return std::all_of(s_probe.leaves.begin(), s_probe.leaves.end(),
				[](const MovingLeaf& leaf) { return displacement(leaf) <= ONE_16 / 32; });
		}

		vec2_fixed sectorCenter(const RSector& sector)
		{
			s64 x = 0, z = 0;
			for (s32 i = 0; i < sector.vertexCount; ++i)
			{
				x += sector.verticesWS[i].x;
				z += sector.verticesWS[i].z;
			}
			return {fixed16_16(x / sector.vertexCount), fixed16_16(z / sector.vertexCount)};
		}

		bool platformSetup()
		{
			const bool research = coopIsResearchProbe(s_probe.kind);
			auto* bridge = namedSector(research ? "corecat" : "shuttle");
			auto* control = namedSector(research ? "controlroom" : "landing");
			const s32 panelIndex = research ? 0 : 6;
			if (!bridge || bridge->vertexCount < 3 || !control || panelIndex >= control->wallCount ||
				!control->walls[panelIndex].infLink)
				return false;
			s_platform.bridge.sector = bridge;
			s_platform.bridge.initialVertices.assign(bridge->verticesWS, bridge->verticesWS + bridge->vertexCount);
			const auto center = sectorCenter(*bridge);
			if (!sector_pointInsideDF(bridge, center.x, center.z))
				return false;
			s_platform.rider = {bridge, {center.x, bridge->floorHeight + bridge->secHeight, center.z}};

			const auto panel = midpoint(control->walls[panelIndex]);
			const auto& dir = control->walls[panelIndex].wallDir;
			const fixed16_16 distance = FIXED(2) + ONE_16 / 4;
			const vec2_fixed inward{-mul16(dir.z, distance), mul16(dir.x, distance)};
			for (const s32 sign : {1, -1})
			{
				const fixed16_16 x = panel.x + sign * inward.x;
				const fixed16_16 z = panel.z + sign * inward.z;
				if (sector_pointInsideDF(control, x, z))
				{
					s_platform.controls = {control, {x, control->floorHeight, z}, angle14_16(vec2ToAngle(panel.x - x, panel.z - z))};
					return true;
				}
			}
			return false;
		}

		bool platformHostControls()
		{
			return s_probe.kind == CoopInteractionKind::ResearchRotateHost || s_probe.kind == CoopInteractionKind::ShuttleMoveHost;
		}

		void observePlatform(const char* role, const SecObject* rider, u32 tick)
		{
			if (!rider || !tick || tick == s_probe.lastTick)
				return;
			s_probe.lastTick = tick;
			const auto& bridge = *s_platform.bridge.sector;
			const fixed16_16 moved = displacement(s_platform.bridge);
			if (moved < ONE_16)
				return;
			const auto center = sectorCenter(bridge);
			const fixed16_16 dx = rider->posWS.x - center.x;
			const fixed16_16 dz = rider->posWS.z - center.z;
			TFE_System::logWrite(LOG_MSG, "Coop",
				"%s rider role=%s tick=%u moved=%d sector=%d bridge=%d floorError=%d centerX=%d centerZ=%d inside=%d",
				coopIsResearchProbe(s_probe.kind) ? "Research" : "Shuttle", role, tick, moved, rider->sector ? rider->sector->index : -1, bridge.index,
				rider->posWS.y - bridge.floorHeight - bridge.secHeight, dx, dz,
				sector_pointInsideDF(s_platform.bridge.sector, rider->posWS.x, rider->posWS.z) != 0);
		}

		void holdUse(bool use)
		{
			if (use == s_probe.keyDown)
			{
				return;
			}
			s_probe.keyDown = use;
			if (use)
			{
				TFE_Input::setKeyDown(KEY_E, false);
			}
			else
			{
				TFE_Input::setKeyUp(KEY_E);
			}
		}

		void logStage(const char* phase)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "InteractionStage route=slide phase=%s", phase);
		}

		void finish(const char* route, bool passed)
		{
			s_probe.stage = Stage::Finished;
			holdUse(false);
			TFE_System::logWrite(LOG_MSG, "Coop", "InteractionProbe route=%s result=%s", route, passed ? "passed" : "failed");
		}

		Pose wallUsePose(RWall& wall)
		{
			vec2_fixed target = midpoint(wall);
			fixed16_16 signBase = wall.sector->floorHeight;
			if (wall.signTex && *wall.signTex)
			{
				const vec2_fixed offset = wall.drawFlags == WDF_MIDDLE ? wall.midOffset :
					wall.drawFlags == WDF_TOP ? wall.topOffset : wall.botOffset;
				const fixed16_16 center = ((wall.signOffset.x - offset.x) >> 3) + ((*wall.signTex)->width << 12);
				const fixed16_16 along = std::clamp(center, ONE_16 / 8, wall.length - ONE_16 / 8);
				target = {wall.w0->x + mul16(along, wall.wallDir.x), wall.w0->z + mul16(along, wall.wallDir.z)};
				if (wall.drawFlags == WDF_TOP && wall.nextSector)
					signBase = wall.nextSector->ceilingHeight;
				signBase += wall.signOffset.z >> 3;
			}
			for (s32 side : {-1, 1})
			{
				for (fixed16_16 distance : {FIXED(3), FIXED(2) + HALF_16, FIXED(2), FIXED(3) + HALF_16})
				{
					const fixed16_16 dx = mul16(wall.wallDir.z, distance) * side;
					const fixed16_16 dz = -mul16(wall.wallDir.x, distance) * side;
					const fixed16_16 x = target.x + dx;
					const fixed16_16 z = target.z + dz;
					if (!sector_pointInsideDF(wall.sector, x, z) ||
						!coopProbeClearOfWalls(*wall.sector, {x, 0, z}, s_playerObject->worldWidth) ||
						collision_wallCollisionFromPath(wall.sector, x, z, target.x - dx / 8, target.z - dz / 8) != &wall)
						continue;
					fixed16_16 floor, ceiling;
					sector_getObjFloorAndCeilHeight(wall.sector, wall.sector->floorHeight, &floor, &ceiling);
					if (floor - ceiling < FIXED(7))
						continue;
					bool crouch = false;
					if (wall.signTex && *wall.signTex)
					{
						const fixed16_16 top = signBase - ((*wall.signTex)->height << 13) - HALF_16;
						const fixed16_16 bottom = signBase + HALF_16;
						const fixed16_16 eye = floor - s_playerObject->worldHeight;
						if (eye < top || eye > bottom)
						{
							const fixed16_16 crouchEye = floor - FIXED(3);
							if (crouchEye < top || crouchEye > bottom)
								continue;
							crouch = true;
						}
					}
					return {wall.sector, {x, floor, z}, angle14_16(vec2ToAngle(-dx, -dz)), crouch};
				}
			}
			return {};
		}

		InfElevator* talayFloorElevator(RSector* sector)
		{
			if (!sector || !sector->infLink)
				return nullptr;
			Allocator* links = sector->infLink;
			void* saved = allocator_getIter(links);
			InfElevator* result = nullptr;
			for (auto* link = static_cast<InfLink*>(allocator_getHead(links)); link;
				link = static_cast<InfLink*>(allocator_getNext(links)))
			{
				if (link->type == LTYPE_SECTOR && link->elev && link->elev->type == IELEV_MOVE_FLOOR)
				{
					result = link->elev;
					break;
				}
			}
			allocator_setIter(links, saved);
			return result;
		}

		bool talayCompletionStops()
		{
			s_talay.completion = talayFloorElevator(namedSector("complete"));
			s_talay.evacuation = talayFloorElevator(namedSector("stupid"));
			if (!s_talay.completion || !s_talay.evacuation || !s_talay.completion->stops)
				return false;
			fixed16_16* holds[] = {&s_talay.initialHold, &s_talay.poweredHold, &s_talay.evacuationHold};
			Allocator* stops = s_talay.completion->stops;
			void* saved = allocator_getIter(stops);
			size_t count = 0;
			for (auto* stop = static_cast<Stop*>(allocator_getHead(stops)); stop && count < TFE_ARRAYSIZE(holds);
				stop = static_cast<Stop*>(allocator_getNext(stops)))
			{
				if (stop->delay == IDELAY_HOLD)
					*holds[count++] = stop->value;
			}
			allocator_setIter(stops, saved);
			return count == TFE_ARRAYSIZE(holds);
		}

		bool talayCompletionHolding(fixed16_16 stop)
		{
			return !(s_talay.completion->updateFlags & ELEV_MOVING) && *s_talay.completion->value == stop;
		}

		bool talayStageSetup()
		{
			const char* doorNames[] = {"powerdoor01", "powerdoor02", "powerdoor03", "powerdoor04", "powerdoor05", "powerdoor06"};
			for (size_t i = 0; i < s_talay.doors.size(); ++i)
			{
				s_talay.doors[i] = namedSector(doorNames[i]);
				if (!s_talay.doors[i])
					return false;
			}
			for (RSector* door : s_talay.doors)
			{
				for (s32 i = 0; i < door->wallCount && !s_talay.doorPose.sector; ++i)
				{
					if (RWall* mirror = door->walls[i].mirrorWall)
						s_talay.doorPose = wallUsePose(*mirror);
				}
				if (s_talay.doorPose.sector)
				{
					s_talay.sampleDoor = door;
					break;
				}
			}
			RSector* power = namedSector("power");
			RSector* tower = namedSector("b01tower");
			if (!power || !power->wallCount || !tower || tower->wallCount <= 5)
				return false;
			s_talay.powerPose = wallUsePose(power->walls[0]);
			s_talay.bridgePose = wallUsePose(tower->walls[5]);
			s_talay.extraction = namedSector(TalayExit);
			if (s_talay.sampleDoor)
				s_talay.closedHeight = s_talay.lastDoorHeight = s_talay.sampleDoor->ceilingHeight;
			for (MovingLeaf* leaf : {&s_talay.blade, &s_talay.bridge})
			{
				leaf->sector = namedSector(leaf == &s_talay.blade ? "blade00" : "bridge01");
				if (!leaf->sector || leaf->sector->vertexCount < 1)
					return false;
				leaf->initialVertices.assign(leaf->sector->verticesWS, leaf->sector->verticesWS + leaf->sector->vertexCount);
			}
			TFE_System::logWrite(LOG_MSG, "Coop", "Talay targets door=%d blade=%d bridge=%d extraction=%d",
				s_talay.sampleDoor ? s_talay.sampleDoor->index : -1, s_talay.blade.sector->index, s_talay.bridge.sector->index,
				s_talay.extraction ? s_talay.extraction->index : -1);
			if (!s_talay.doorPose.sector || !s_talay.powerPose.sector || !s_talay.bridgePose.sector || !s_talay.extraction)
			{
				TFE_System::logWrite(LOG_ERROR, "Coop", "Talay staging positions unavailable door=%d power=%d bridge=%d exit=%d",
					s_talay.doorPose.sector != nullptr, s_talay.powerPose.sector != nullptr,
					s_talay.bridgePose.sector != nullptr, s_talay.extraction != nullptr);
				return false;
			}
			return talayCompletionStops() && coopPickupProbeBegin(ITEM_DT_WEAPON, 5);
		}

		u32 activeTalayDoors()
		{
			u32 count = 0;
			for (const RSector* door : s_talay.doors)
			{
				Allocator* links = door->infLink;
				if (!links)
					continue;
				void* saved = allocator_getIter(links);
				for (auto* link = static_cast<InfLink*>(allocator_getHead(links)); link;
					link = static_cast<InfLink*>(allocator_getNext(links)))
				{
					if (link->type == LTYPE_SECTOR && link->elev && (link->elev->updateFlags & ELEV_MASTER_ON))
					{
						++count;
						break;
					}
				}
				allocator_setIter(links, saved);
			}
			return count;
		}

		std::array<u64, 2> talayLightSignatures()
		{
			// Compare actual native ambient and wall light data without recording the level.
			u64 ambient = 14695981039346656037ull, walls = ambient;
			for (u32 i = 0; i < s_levelState.sectorCount; ++i)
			{
				const RSector& sector = s_levelState.sectors[i];
				ambient = (ambient ^ u32(sector.ambient)) * 1099511628211ull;
				for (s32 j = 0; j < sector.wallCount; ++j)
					walls = (walls ^ u32(sector.walls[j].wallLight)) * 1099511628211ull;
			}
			return {ambient, walls};
		}

		void observeTalayWorld(const char* role, const SecObject* body)
		{
			const auto [ambient, walls] = talayLightSignatures();
			if (!s_talay.initialLogged)
			{
				coopReportTalayInitialLight(role, body);
			}
			else if ((!s_talay.powerObserved || ambient != s_talay.lastLightSignature || walls != s_talay.lastWallSignature) &&
				s_levelState.complete[COMPL_TRIG][0])
			{
				s_talay.powerObserved = true;
				TFE_System::logWrite(LOG_MSG, "Coop", "Talay restored role=%s city=%llu walls=%llu",
					role, static_cast<unsigned long long>(ambient), static_cast<unsigned long long>(walls));
			}
			s_talay.lastLightSignature = ambient;
			s_talay.lastWallSignature = walls;
			if (!s_talay.bladeMoved && displacement(s_talay.blade) >= ONE_16 / 4)
			{
				s_talay.bladeMoved = true;
				TFE_System::logWrite(LOG_MSG, "Coop", "Talay generator rotated role=%s", role);
			}
			if (!s_talay.bridgeMoved && displacement(s_talay.bridge) >= FIXED(2))
			{
				s_talay.bridgeMoved = true;
				TFE_System::logWrite(LOG_MSG, "Coop", "Talay bridge rotated role=%s", role);
			}
			const fixed16_16 height = s_talay.sampleDoor->ceilingHeight;
			if (height != s_talay.lastDoorHeight && std::abs(s64(height) - s_talay.closedHeight) >= ONE_16)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Talay powered door role=%s open=%d",
					role, std::abs(s64(height) - s_talay.closedHeight) >= FIXED(2));
			}
			s_talay.lastDoorHeight = height;
		}

		void talayStage(TalayStage stage, s64 elapsedMs, SecObject* body, const Pose& pose)
		{
			applyPose(body, pose, body == s_playerObject);
			s_talay.stage = stage;
			s_probe.since = elapsedMs;
			TFE_System::logWrite(LOG_MSG, "Coop", "Talay staged phase=%d slot=%d sector=%d",
				int(stage), body == s_playerObject ? 0 : 1, pose.sector->index);
		}

		void holdTalayCrouch(bool crouch)
		{
			if (crouch == s_talay.hostCrouched)
				return;
			s_talay.hostCrouched = crouch;
			if (crouch)
				TFE_Input::setKeyDown(KEY_LCTRL, false);
			else
				TFE_Input::setKeyUp(KEY_LCTRL);
		}

		void talayHostFrame(SecObject* hostBody, SecObject* joinBody, s64 elapsedMs, u32 tick)
		{
			const bool hostGenerator = s_probe.kind == CoopInteractionKind::TalayPowerHost;
			if (tick)
				observeTalayWorld("host", hostBody);
			const s64 duration = elapsedMs - s_probe.since;
			switch (s_talay.stage)
			{
				case TalayStage::Spawn:
					if (elapsedMs >= 1700)
						talayStage(TalayStage::UnpoweredDoor, elapsedMs, joinBody, s_talay.doorPose);
					break;
				case TalayStage::UnpoweredDoor:
					if (duration >= 1400 && talayCompletionHolding(s_talay.initialHold))
					{
						const bool closed = s_talay.sampleDoor->ceilingHeight == s_talay.closedHeight && !activeTalayDoors();
						TFE_System::logWrite(LOG_MSG, "Coop", "Talay unpowered door blocked=%d", closed);
						if (!closed)
						{
							finish("talay", false);
							s_talay.stage = TalayStage::Finished;
							break;
						}
						talayStage(TalayStage::Generator, elapsedMs, hostGenerator ? hostBody : joinBody, s_talay.powerPose);
					}
					break;
				case TalayStage::Generator:
					if (hostGenerator)
					{
						holdTalayCrouch(s_talay.powerPose.crouch && duration < 600);
						const bool use = duration >= 250 && duration < 600;
						if (use && !s_probe.keyDown)
							TFE_System::logWrite(LOG_MSG, "Coop", "Talay input role=host target=generator");
						holdUse(use);
					}
					if (s_levelState.complete[COMPL_TRIG][0] && s_talay.bladeMoved)
					{
						const u32 enabled = activeTalayDoors();
						TFE_System::logWrite(LOG_MSG, "Coop", "Talay power restored enabled_doors=%u", enabled);
						holdUse(false);
						holdTalayCrouch(false);
						talayStage(TalayStage::PoweredDoor, elapsedMs, joinBody, s_talay.doorPose);
					}
					break;
				case TalayStage::PoweredDoor:
					if (std::abs(s64(s_talay.sampleDoor->ceilingHeight) - s_talay.closedHeight) >= FIXED(2))
						talayStage(TalayStage::Bridge, elapsedMs, joinBody, s_talay.bridgePose);
					break;
				case TalayStage::Bridge:
					if (s_talay.bridgeMoved && duration >= 1500 && talayCompletionHolding(s_talay.poweredHold))
					{
						if (coopPickupProbePlace(joinBody))
						{
							s_talay.stage = TalayStage::Evidence;
							s_probe.since = elapsedMs;
						}
						else
						{
							finish("talay", false);
							s_talay.stage = TalayStage::Finished;
						}
					}
					break;
				case TalayStage::Evidence:
					// Wait for the radio sequence away from the enemies guarding the
					// evidence. Neither pose staging nor waiting fires the exit trigger.
					if (joinBody->worldWidth && coopCampaignProbeStageExit(joinBody, TalayExit))
						s_talay.stage = TalayStage::WaitForEvacuation;
					break;
				case TalayStage::WaitForEvacuation:
					// The original comm sequence must reach its final hold before
					// entering the extraction trigger advances the elevator again.
					if (joinBody->worldWidth && (s_talay.evacuation->updateFlags & ELEV_MASTER_ON) &&
						talayCompletionHolding(s_talay.evacuationHold))
					{
						TFE_System::logWrite(LOG_MSG, "Coop", "Talay native evacuation armed");
						s_talay.stage = TalayStage::Extraction;
					}
					break;
				case TalayStage::Extraction:
					if (joinBody->sector == s_talay.extraction)
					{
						TFE_System::logWrite(LOG_MSG, "Coop", "Talay entered native extraction slot=1 sector=%d", joinBody->sector->index);
						s_talay.stage = TalayStage::Finished;
					}
					break;
				default:
					break;
			}
		}

		bool nearTalayPose(const SecObject* body, const Pose& pose)
		{
			return body->sector == pose.sector && std::abs(s64(body->posWS.x) - pose.position.x) < ONE_16 &&
				std::abs(s64(body->posWS.z) - pose.position.z) < ONE_16;
		}

		void talayClientInput(TFE_Coop::PlayerInput& input, const SecObject* body, s64 elapsedMs)
		{
			TalayStage target = TalayStage::Spawn;
			const Pose* pose = nullptr;
			const char* control = nullptr;
			const bool powered = s_levelState.complete[COMPL_TRIG][0];
			if (nearTalayPose(body, s_talay.doorPose))
			{
				target = powered ? TalayStage::PoweredDoor : TalayStage::UnpoweredDoor;
				pose = &s_talay.doorPose;
				control = powered ? "powered_door" : "unpowered_door";
			}
			else if (!powered && s_probe.kind == CoopInteractionKind::TalayPowerJoin && nearTalayPose(body, s_talay.powerPose))
			{
				target = TalayStage::Generator;
				pose = &s_talay.powerPose;
				control = "generator";
			}
			else if (powered && nearTalayPose(body, s_talay.bridgePose))
			{
				target = TalayStage::Bridge;
				pose = &s_talay.bridgePose;
				control = "bridge";
			}
			if (pose)
			{
				if (target > s_talay.inputStage)
				{
					s_talay.inputStage = target;
					s_talay.inputSince = elapsedMs;
					TFE_System::logWrite(LOG_MSG, "Coop", "Talay input role=join target=%s", control);
				}
				const s64 duration = elapsedMs - s_talay.inputSince;
				if (target == s_talay.inputStage && duration < 400)
				{
					if (pose->crouch)
						input.buttons |= TFE_Coop::Crouch;
					if (duration >= 120)
						input.buttons |= TFE_Coop::Use;
				}
			}
			else if (powered && s_talay.bridgeMoved)
			{
				if (!s_levelState.complete[COMPL_ITEM][5])
					coopPickupProbeInput(input, body);
				else if (*s_talay.completion->value == s_talay.evacuationHold)
					coopCampaignProbeInput(input, body, TalayExit);
			}
		}

		void slideHostFrame(const SecObject* joinBody, s64 elapsedMs)
		{
			switch (s_probe.stage)
			{
				case Stage::JoinOpening:
					if (slideOpen())
					{
						logStage("join_open");
						s_probe.stage = Stage::JoinClosing;
					}
					break;
				case Stage::JoinClosing:
					if (!s_probe.joinedThrough && joinBody->sector == s_probe.hostPose.sector)
					{
						s_probe.joinedThrough = true;
						logStage("join_traversed");
					}
					if (slideClosed())
					{
						if (!s_probe.joinedThrough)
						{
							finish("slide", false);
							break;
						}
						logStage("join_closed");
						s_probe.stage = Stage::HostOpening;
						s_probe.since = elapsedMs;
					}
					break;
				case Stage::HostOpening:
					if (!s_probe.keyDown && elapsedMs >= s_probe.since + 450 && elapsedMs < s_probe.since + 900)
					{
						TFE_System::logWrite(LOG_MSG, "Coop", "InteractionInput role=host action=use");
					}
					holdUse(elapsedMs >= s_probe.since + 450 && elapsedMs < s_probe.since + 900);
					if (slideOpen())
					{
						holdUse(false);
						logStage("host_open");
						s_probe.stage = Stage::HostClosing;
					}
					break;
				case Stage::HostClosing:
					if (slideClosed())
					{
						logStage("host_closed");
						finish("slide", true);
					}
					break;
				default:
					break;
			}
		}

		void logLift(const char* role, const SecObject* hostBody, const SecObject* joinBody, u32 tick)
		{
			if (!tick || !hostBody || hostBody->sector != s_probe.lift || joinBody->sector != s_probe.lift ||
				tick == s_probe.lastTick)
			{
				return;
			}
			s_probe.lastTick = tick;
			TFE_System::logWrite(LOG_MSG, "Coop", "InteractionLift role=%s tick=%u sector=%d floor=%d slot0=%d slot1=%d",
				role, tick, s_probe.lift->index, s_probe.lift->floorHeight, hostBody->posWS.y, joinBody->posWS.y);
		}

		void observeLinkedLiftDoor(const char* role)
		{
			const MovingLeaf& leaf = s_probe.leaves[0];
			if (s_probe.liftDoorMoved || !leaf.sector || s_probe.lift->floorHeight != s_probe.liftDestination)
			{
				return;
			}
			const fixed16_16 travel = displacement(leaf);
			if (travel >= ONE_16)
			{
				s_probe.liftDoorMoved = true;
				TFE_System::logWrite(LOG_MSG, "Coop", "InteractionLiftDoor role=%s sector=%d vertex_travel=%d",
					role, leaf.sector->index, travel);
			}
		}

		void liftHostFrame(const SecObject* hostBody, const SecObject* joinBody, u32 tick)
		{
			logLift("host", hostBody, joinBody, tick);
			const fixed16_16 floor = s_probe.lift->floorHeight;
			if (std::abs(floor - s_probe.liftStart) < ONE_16)
			{
				return;
			}
			// Both players must remain aboard and ride the platform. Native
			// collisions and enemy impacts can shift them within the lift.
			if (hostBody->sector != s_probe.lift || joinBody->sector != s_probe.lift ||
				std::abs(hostBody->posWS.y - floor) > ONE_16 / 4 || std::abs(joinBody->posWS.y - floor) > ONE_16 / 4)
			{
				finish("lift", false);
				return;
			}
			if (tick && floor == s_probe.liftDestination)
			{
				finish("lift", true);
			}
		}

		fixed16_16 otherLiftStop(RSector* lift, fixed16_16 start)
		{
			if (!lift->infLink)
			{
				return start;
			}
			fixed16_16 destination = start;
			void* linkIter = allocator_getIter(lift->infLink);
			for (auto* link = static_cast<InfLink*>(allocator_getHead(lift->infLink)); link;
				link = static_cast<InfLink*>(allocator_getNext(lift->infLink)))
			{
				if (link->type != LTYPE_SECTOR || !link->elev || !link->elev->stops || link->elev->type != IELEV_MOVE_FLOOR)
				{
					continue;
				}
				void* stopIter = allocator_getIter(link->elev->stops);
				for (auto* stop = static_cast<Stop*>(allocator_getHead(link->elev->stops)); stop;
					stop = static_cast<Stop*>(allocator_getNext(link->elev->stops)))
				{
					if (std::abs(s64(stop->value) - start) > std::abs(s64(destination) - start))
					{
						destination = stop->value;
					}
				}
				allocator_setIter(link->elev->stops, stopIter);
			}
			allocator_setIter(lift->infLink, linkIter);
			return destination;
		}
	}

	bool coopInteractionProbeBegin(CoopInteractionKind kind, bool host)
	{
		coopInteractionProbeEnd();
		s_probe.kind = kind;
		s_probe.host = host;
		if (kind == CoopInteractionKind::None)
		{
			return true;
		}
		if (coopIsTalayProbe(kind))
			return talayStageSetup();
		if (coopIsPlatformProbe(kind))
			return platformSetup();
		if (kind == CoopInteractionKind::SlidingDoor)
		{
			s_probe.joinPose = switchPose("b_switch1");
			s_probe.hostPose = switchPose("b_switch2");
			s_probe.leaves[0].sector = namedSector("slider_ne");
			s_probe.leaves[1].sector = namedSector("slider_sw");
			for (auto& leaf : s_probe.leaves)
			{
				if (!leaf.sector || leaf.sector->vertexCount < 1)
				{
					return false;
				}
				leaf.initialVertices.assign(leaf.sector->verticesWS, leaf.sector->verticesWS + leaf.sector->vertexCount);
			}
			TFE_System::logWrite(LOG_MSG, "Coop", "InteractionTargets route=slide leaves=%d,%d",
				s_probe.leaves[0].sector->index, s_probe.leaves[1].sector->index);
		}
		else
		{
			s_probe.lift = namedSector("elev3-1");
			s_probe.joinPose = switchPose("elev3-1_panel1");
			if (!s_probe.lift || s_probe.joinPose.sector != s_probe.lift)
			{
				return false;
			}
			s_probe.liftStart = s_probe.lift->floorHeight;
			s_probe.liftDestination = otherLiftStop(s_probe.lift, s_probe.liftStart);
			if (s_probe.liftDestination == s_probe.liftStart)
			{
				return false;
			}
			TFE_System::logWrite(LOG_MSG, "Coop", "InteractionLiftDestination floor=%d", s_probe.liftDestination);
			MovingLeaf& linkedDoor = s_probe.leaves[0];
			linkedDoor.sector = namedSector("floor1edoor");
			if (linkedDoor.sector && linkedDoor.sector->vertexCount > 0)
			{
				const auto* vertices = linkedDoor.sector->verticesWS;
				linkedDoor.initialVertices.assign(vertices, vertices + linkedDoor.sector->vertexCount);
			}
			s_probe.hostPose = s_probe.joinPose;
			s_probe.hostPose.position.x = fixed16_16((s64(s_probe.lift->boundsMin.x) + s_probe.lift->boundsMax.x) / 2);
			s_probe.hostPose.position.z = fixed16_16((s64(s_probe.lift->boundsMin.z) + s_probe.lift->boundsMax.z) / 2);
			s_probe.hostPose.yaw = angle14_16(vec2ToAngle(s_probe.joinPose.position.x - s_probe.hostPose.position.x,
				s_probe.joinPose.position.z - s_probe.hostPose.position.z));
			if (!sector_pointInsideDF(s_probe.lift, s_probe.hostPose.position.x, s_probe.hostPose.position.z))
			{
				return false;
			}
		}
		return s_probe.joinPose.sector && s_probe.hostPose.sector;
	}

	void coopInteractionProbeHostFrame(SecObject* hostBody, SecObject* joinBody, s64 elapsedMs, u32 publishTick)
	{
		if (!s_probe.host || s_probe.kind == CoopInteractionKind::None || !hostBody || !joinBody)
		{
			return;
		}
		if (coopIsTalayProbe(s_probe.kind))
		{
			talayHostFrame(hostBody, joinBody, elapsedMs, publishTick);
			return;
		}
		if (coopIsPlatformProbe(s_probe.kind))
		{
			const bool hostControls = platformHostControls();
			if (s_probe.stage == Stage::Initialize)
			{
				applyPose(hostBody, hostControls ? s_platform.controls : s_platform.rider, true);
				player_syncCoopPlacement();
				applyPose(joinBody, hostControls ? s_platform.rider : s_platform.controls, false);
				s_probe.stage = Stage::JoinOpening;
				s_probe.since = elapsedMs;
			}
			if (hostControls)
				holdUse(elapsedMs >= s_probe.since + 250 && elapsedMs < s_probe.since + 650);
			observePlatform("host", hostControls ? joinBody : hostBody, publishTick);
			return;
		}
		if (s_probe.stage == Stage::Finished)
		{
			if (s_probe.kind == CoopInteractionKind::OccupiedLift)
			{
				observeLinkedLiftDoor("host");
			}
			return;
		}
		if (s_probe.stage == Stage::Initialize)
		{
			applyPose(hostBody, s_probe.hostPose, true);
			applyPose(joinBody, s_probe.joinPose, false);
			s_probe.stage = Stage::JoinOpening;
			s_probe.since = elapsedMs;
			TFE_System::logWrite(LOG_MSG, "Coop", "InteractionPose route=%s host_sector=%d join_sector=%d",
				s_probe.kind == CoopInteractionKind::SlidingDoor ? "slide" : "lift",
				hostBody->sector->index, joinBody->sector->index);
		}
		if (s_probe.kind == CoopInteractionKind::SlidingDoor)
		{
			slideHostFrame(joinBody, elapsedMs);
		}
		else
		{
			liftHostFrame(hostBody, joinBody, publishTick);
		}
	}

	void coopInteractionProbeClientInput(TFE_Coop::PlayerInput& input, const SecObject* localBody, s64 elapsedMs)
	{
		if (s_probe.host || s_probe.kind == CoopInteractionKind::None || !localBody)
		{
			return;
		}
		// In this diagnostic the host operates the shuttle. Leave the guest
		// rider's ordinary keys available for jump and reboarding tests.
		if (s_probe.kind == CoopInteractionKind::ShuttleMoveHost)
			return;
		input = {};
		if (coopIsTalayProbe(s_probe.kind))
		{
			talayClientInput(input, localBody, elapsedMs);
			return;
		}
		if (coopIsPlatformProbe(s_probe.kind))
		{
			if (!platformHostControls() && localBody->sector == s_platform.controls.sector)
			{
				if (s_probe.clientUseStart < 0)
					s_probe.clientUseStart = elapsedMs;
				if (elapsedMs < s_probe.clientUseStart + 300)
					input.buttons = TFE_Coop::Use;
			}
			return;
		}
		if (s_probe.clientUseStart < 0 && localBody->sector == s_probe.joinPose.sector &&
			std::abs(localBody->posWS.x - s_probe.joinPose.position.x) < ONE_16 &&
			std::abs(localBody->posWS.z - s_probe.joinPose.position.z) < ONE_16)
		{
			s_probe.clientUseStart = elapsedMs;
			TFE_System::logWrite(LOG_MSG, "Coop", "InteractionInput role=join action=use");
		}
		if (s_probe.clientUseStart < 0)
		{
			return;
		}
		if (elapsedMs < s_probe.clientUseStart + 275)
		{
			input.buttons = TFE_Coop::Use;
		}
		else if (s_probe.kind == CoopInteractionKind::SlidingDoor && s_probe.replicaOpen && !s_probe.replicaThrough)
		{
			const auto& position = localBody->posWS;
			const auto& target = s_probe.hostPose.position;
			const s32 heading = vec2ToAngle(target.x - position.x, target.z - position.z);
			const s32 turn = ((heading - localBody->yaw + 8192) & 16383) - 8192;
			input.turn = s16(std::clamp(turn, -55, 55));
			if (std::abs(turn) <= 110)
			{
				input.forward = 32767;
			}
		}
	}

	void coopInteractionProbeClientFrame(const SecObject* localBody, const SecObject* hostReplica, u32 authorityTick)
	{
		if (s_probe.host || s_probe.kind == CoopInteractionKind::None || !localBody)
		{
			return;
		}
		if (coopIsTalayProbe(s_probe.kind))
		{
			if (authorityTick && authorityTick != s_probe.lastTick)
			{
				s_probe.lastTick = authorityTick;
				observeTalayWorld("join", localBody);
			}
			return;
		}
		if (coopIsPlatformProbe(s_probe.kind))
		{
			observePlatform("join", platformHostControls() ? localBody : hostReplica, authorityTick);
			return;
		}
		if (s_probe.kind == CoopInteractionKind::OccupiedLift)
		{
			logLift("join", hostReplica, localBody, authorityTick);
			observeLinkedLiftDoor("join");
			return;
		}
		if (!s_probe.replicaOpen && slideOpen())
		{
			s_probe.replicaOpen = true;
			logStage("replica_open");
		}
		if (s_probe.replicaOpen && !s_probe.replicaThrough && localBody->sector == s_probe.hostPose.sector)
		{
			s_probe.replicaThrough = true;
			logStage("replica_traversed");
		}
		if (s_probe.replicaOpen && !s_probe.replicaClosed && slideClosed())
		{
			s_probe.replicaClosed = true;
			logStage("replica_closed");
		}
		if (s_probe.replicaClosed && !s_probe.replicaReopened && slideOpen())
		{
			s_probe.replicaReopened = true;
			logStage("replica_reopened");
		}
		if (s_probe.replicaReopened && !s_probe.replicaReclosed && slideClosed())
		{
			s_probe.replicaReclosed = true;
			logStage("replica_reclosed");
		}
	}

	void coopReportTalayInitialLight(const char* role, const SecObject* body)
	{
		if (s_talay.initialLogged || !body || !body->sector || !s_levelColorMap)
			return;
		const auto [ambient, walls] = talayLightSignatures();
		u64 palette = 14695981039346656037ull, colormap = palette;
		for (u32 i = 0; i < TFE_ARRAYSIZE(s_levelPalette); ++i)
		{
			// hud_drawAndUpdate rewrites native HUD palette indices 24 through 31.
			const u32 colorIndex = i / 3;
			if (colorIndex < 24 || colorIndex >= 32)
				palette = (palette ^ s_levelPalette[i]) * 1099511628211ull;
		}
		for (u32 i = 0; i < 8192; ++i)
			colormap = (colormap ^ s_levelColorMap[i]) * 1099511628211ull;
		TFE_System::logWrite(LOG_MSG, "Coop", "Talay initial role=%s palette=%s sector=%d ambient=%d city=%llu walls=%llu",
			role, s_levelState.levelPaletteName, body->sector->index, floor16(body->sector->ambient),
			static_cast<unsigned long long>(ambient), static_cast<unsigned long long>(walls));
		const auto* graphics = TFE_Settings::getGraphicsSettings();
		TFE_System::logWrite(LOG_MSG, "Coop",
			"Talay initial rendering role=%s palette_data=%llu colormap=%llu brightness=%.3f gamma=%.3f override=%d x=%d y=%d z=%d yaw=%d",
			role, static_cast<unsigned long long>(palette), static_cast<unsigned long long>(colormap),
			double(graphics->brightness), double(graphics->gamma), graphics->overrideLighting,
			body->posWS.x, body->posWS.y, body->posWS.z, body->yaw);
		s_talay.initialLogged = true;
	}

	void coopInteractionProbeEnd()
	{
		holdUse(false);
		holdTalayCrouch(false);
		s_probe = {};
		s_talay = {};
		s_platform = {};
	}
}
#endif
