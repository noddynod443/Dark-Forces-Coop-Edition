#include "coopObjects.h"
#include "../pickup.h"

#ifdef _WIN32

#include "coopRuntime.h"
#include "../Actor/actor.h"
#include "../Actor/actorModule.h"
#include "../player.h"
#include "../../../../session/session.h"
#include "../../../../session/wire.h"
#include <TFE_Jedi/Collision/collision.h>
#include <TFE_Jedi/Level/levelData.h>
#include <TFE_Jedi/Level/rwall.h>
#include <TFE_Jedi/Memory/allocator.h>
#include <TFE_Jedi/Renderer/jediRenderer.h>
#include <TFE_System/system.h>
#include <TFE_Settings/settings.h>
#include <TFE_FileSystem/paths.h>
#include <TFE_RenderBackend/renderBackend.h>
#include <cstdio>
#include <set>
#include <tuple>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace TFE_DarkForces
{
	namespace
	{
		using namespace TFE_Coop;
		using namespace TFE_Jedi;
		using Clock = std::chrono::steady_clock;

		constexpr size_t MaxNativeObjects = 4096;
		constexpr size_t PacketsPerUpdate = 24;
		constexpr u16 ProbeFlags = ObjectActor | ObjectProjectile | ObjectPickup | ObjectCorpse;

		enum class ObjectMode { Inactive, Host, Joiner };

		struct HostObject
		{
			const SecObject* body;
			bool startup = false;
			ObjectState sent{};
		};

		struct PendingRemoval
		{
			u32 id;
			u16 flags;
		};

		struct RenderResource
		{
			ObjectKind kind = ObjectKind::Hidden;
			std::array<char, 16> name{};
			AssetPool pool = POOL_LEVEL;
		};

		struct Replica
		{
			SecObject* body = nullptr;
			ObjectState state{};
			CoopActorCollider collider{};
			vec3_fixed motionStart{};
			Clock::time_point sampleTime{};
			std::chrono::microseconds blendDuration{};
			bool blending = false;
		};

		struct WaxSample
		{
			s32 index;
			s32 cellOffset;
			s32 mirrored;
			bool enhanced;
			bool hd;
		};

		ObjectMode mode = ObjectMode::Inactive;
		CoopActorProbe actorProbe = CoopActorProbe::None;
		u32 probeActorId = 0;
		s32 directionProbeMission = 1;
		std::string directionProbeTarget;
		bool directionProbeDiagonal = false;
		std::unordered_map<const SecObject*, WaxSample> waxSamples;
		std::map<u32, u32> observedWaxTicks;
		using CaptureKey = std::tuple<u32, u8, u8, s32, bool>;
		std::set<CaptureKey> directionCaptures;
		std::unordered_map<u32, CaptureKey> previousDirectionalDraw;
		std::unordered_set<u32> capturedDirectionMovement;
		std::map<u32, u32> observedMouseDraw;
		u32 nextId = 1;
		u32 objectTick = 0;
		u32 lastScannedId = 0;
		std::unordered_map<const SecObject*, u32> hostIds;
		std::unordered_map<const void*, RenderResource> hostResources;
		std::map<u32, HostObject> hostObjects;
		std::set<u32> combatVisuals;
		std::deque<PendingRemoval> removed;
		std::map<u32, ObjectState> received;
		std::map<u32, ObjectState> projectileRetirements;
		std::map<u32, Replica> replicas;
		std::unordered_map<const SecObject*, const CoopActorCollider*> actorColliders;
		std::unordered_set<const SecObject*> directionalReplicas;
		std::vector<u32> blendingReplicas;
		bool reportedLimit = false;
		bool reportedDraw = false;

		void reportLimit()
		{
			if (!reportedLimit)
			{
				TFE_System::logWrite(LOG_WARNING, "Coop", "Native object replication capacity reached");
				reportedLimit = true;
			}
		}

		bool isPlayerBody(const SecObject* object)
		{
			return object == s_playerObject || (object->entityFlags & ETFLAG_PLAYER) || coopRemoteInventory(object);
		}

		const Logic* findLogic(const SecObject& object, LogicType type)
		{
			auto* logics = static_cast<Allocator*>(object.logic);
			for (auto entry = (Logic**)allocator_getHead_noIterUpdate(logics); entry;
				entry = (Logic**)allocator_getNext_noIterUpdate(entry))
			{
				if (*entry && (*entry)->type == type)
				{
					return *entry;
				}
			}
			return nullptr;
		}

		const char* specialProbeActor(const SecObject& object, s32 mission)
		{
			switch (mission)
			{
				case 3:
				{
					AssetPool pool = POOL_LEVEL;
					const char* name = object.type == OBJ_TYPE_SPRITE ? TFE_Sprite_Jedi::getWaxName(object.wax, pool) : nullptr;
					return name && !strcasecmp(name, "SEWERBUG.WAX") && findLogic(object, LOGIC_DISPATCH) ? "dianoga" : nullptr;
				}
				case 4: return findLogic(object, LOGIC_TURRET) ? "turret" : nullptr;
				case 5: return findLogic(object, LOGIC_PHASE_ONE) ? "phase-one" : nullptr;
				case 8: return findLogic(object, LOGIC_PHASE_TWO) ? "phase-two" : nullptr;
				case 10: return findLogic(object, LOGIC_DRAGON) ? "kell-dragon" : nullptr;
				case 11: return findLogic(object, LOGIC_BOBA_FETT) ? "boba-fett" : nullptr;
				case 14: return findLogic(object, LOGIC_PHASE_THREE) ? "phase-three" : nullptr;
				default: return nullptr;
			}
		}

		bool clearActorProbePose(const SecObject& player, RSector* sector, const vec3_fixed& point)
		{
			if (!sector_pointInsideDF(sector, point.x, point.z))
			{
				return false;
			}
			for (s32 index = 0; index < sector->wallCount; ++index)
			{
				const RWall& wall = sector->walls[index];
				const fixed16_16 x = point.x - wall.w0->x;
				const fixed16_16 z = point.z - wall.w0->z;
				const fixed16_16 along = std::clamp(mul16(x, wall.wallDir.x) + mul16(z, wall.wallDir.z),
					fixed16_16(0), wall.length);
				if (vec2Length(x - mul16(along, wall.wallDir.x), z - mul16(along, wall.wallDir.z)) < player.worldWidth)
				{
					return false;
				}
			}
			for (s32 index = 0; index < sector->objectCapacity; ++index)
			{
				const SecObject* object = sector->objectList[index];
				if (object && object != &player && object->worldWidth > 0 && !(object->entityFlags & ETFLAG_PICKUP))
				{
					const s64 clearance = s64(object->worldWidth) + player.worldWidth;
					if (std::abs(s64(object->posWS.x) - point.x) < clearance &&
						std::abs(s64(object->posWS.z) - point.z) < clearance)
					{
						return false;
					}
				}
			}
			return true;
		}

		struct ActorProbePose
		{
			vec3_fixed position;
			s32 bearing;
			angle14_16 pitch;
		};

		std::vector<ActorProbePose> actorProbePoses(const SecObject& player, const SecObject& actor, s32 near, s32 far)
		{
			std::vector<ActorProbePose> poses;
			RSector* sector = actor.sector;
			fixed16_16 floor, ceiling;
			sector_getObjFloorAndCeilHeight(sector, actor.posWS.y, &floor, &ceiling);
			if (floor - ceiling < player.worldHeight + ONE_16)
			{
				return poses;
			}
			const vec3_fixed aim{actor.posWS.x, actor.posWS.y - actor.worldHeight / 2, actor.posWS.z};
			for (s32 distance = near; distance <= far; ++distance)
			{
				for (s32 bearing = 0; bearing < 16384; bearing += 1024)
				{
					fixed16_16 sine, cosine;
					sinCosFixed(bearing, &sine, &cosine);
					const vec3_fixed point{aim.x + sine * distance, floor, aim.z + cosine * distance};
					const vec3_fixed eye{point.x, point.y - player.worldHeight, point.z};
					if (clearActorProbePose(player, sector, point) &&
						collision_canHitObject(sector, sector, eye, aim, WF3_CANNOT_FIRE_THROUGH))
					{
						const s32 angle = vec2ToAngle(eye.y - aim.y, FIXED(distance));
						const s32 pitch = std::clamp(((angle + 8192) & 16383) - 8192, -2047, 2047);
						poses.push_back({point, bearing, angle14_16(pitch)});
					}
				}
			}
			return poses;
		}

		void applyActorProbePose(SecObject* player, RSector* sector, const ActorProbePose& pose)
		{
			if (player->sector != sector)
			{
				sector_removeObjectDirect(player);
				sector_addObjectDirect(sector, player);
			}
			player->posWS = pose.position;
			player->yaw = angle14_16((pose.bearing + 8192) & 16383);
			player->pitch = pose.pitch;
			player->roll = 0;
			if (player == s_playerObject)
			{
				s_playerYPos = pose.position.y;
				s_playerYaw = player->yaw;
				s_playerVelX = s_playerVelZ = s_playerUpVel = s_playerUpVel2 = 0;
			}
			else
			{
				obj3d_computeTransform(player);
			}
		}

		u32 registerObject(const SecObject* object)
		{
			if (const auto previous = hostIds.find(object); previous != hostIds.end())
			{
				return previous->second;
			}
			if (!nextId || hostObjects.size() + removed.size() >= MaxNativeObjects)
			{
				reportLimit();
				return 0;
			}
			const u32 id = nextId++;
			hostIds.emplace(object, id);
			hostObjects.emplace(id, HostObject{object});
			if (object->entityFlags & ETFLAG_PROJECTILE)
				combatVisuals.insert(id);
			return id;
		}

		const RenderResource& renderResource(const SecObject& object)
		{
			const auto previous = hostResources.find(object.ptr);
			if (previous != hostResources.end())
			{
				return previous->second;
			}
			RenderResource resource{};
			const char* name = nullptr;
			switch (object.type)
			{
				case OBJ_TYPE_SPRITE:
					name = TFE_Sprite_Jedi::getWaxName(object.wax, resource.pool);
					resource.kind = ObjectKind::Sprite;
					break;
				case OBJ_TYPE_FRAME:
					name = TFE_Sprite_Jedi::getFrameName(object.fme, resource.pool);
					resource.kind = ObjectKind::Frame;
					break;
				case OBJ_TYPE_3D:
					name = TFE_Model_Jedi::getModelName(object.model, resource.pool);
					resource.kind = ObjectKind::Model;
					break;
				default:
					break;
			}
			if (!name || std::char_traits<char>::length(name) >= resource.name.size())
			{
				resource.kind = ObjectKind::Hidden;
			}
			else
			{
				std::copy_n(name, std::char_traits<char>::length(name), resource.name.begin());
				ObjectState identity{};
				identity.id = 1;
				identity.kind = resource.kind;
				identity.sector = 0;
				identity.resource = resource.name;
				if (!Wire::validObject(identity))
				{
					TFE_System::logWrite(LOG_WARNING, "Coop", "Native render resource has no portable basename");
					resource.kind = ObjectKind::Hidden;
				}
			}
			return hostResources.emplace(object.ptr, resource).first->second;
		}

		void captureActorState(const SecObject& object, ObjectState& state)
		{
			const auto* logic = findLogic(object, LOGIC_DISPATCH);
			if (!logic)
			{
				return;
			}
			const auto& actor = *reinterpret_cast<const ActorDispatch*>(logic);
			for (const ActorModule* module : actor.modules)
			{
				if (module && module->type == ACTMOD_DAMAGE)
				{
					const auto& damage = *reinterpret_cast<const DamageModule*>(module);
					state.health = s16(std::max(0, floor16(damage.hp)));
					if (state.health > 0 && !(damage.attackMod.anim.flags & AFLAG_READY) &&
						object.anim == damage.attackMod.anim.animId)
					{
						state.flags |= ObjectPain;
					}
				}
				else if (module && module->type == ACTMOD_ATTACK)
				{
					const auto value = reinterpret_cast<const AttackModule*>(module)->anim.state;
					if (value >= STATE_ATTACK1 && value <= STATE_ANIMATE2)
					{
						state.flags |= ObjectAttack;
					}
				}
			}
		}

		ObjectState capture(u32 id, const HostObject& source, u32 tick)
		{
			ObjectState state{};
			state.id = id;
			state.tick = tick;
			state.kind = ObjectKind::Hidden;
			const SecObject& object = *source.body;
			if (!object.ptr || !object.sector || !(object.flags & OBJ_FLAG_NEEDS_TRANSFORM))
			{
				return state;
			}
			const RenderResource& resource = renderResource(object);
			if (resource.kind == ObjectKind::Hidden)
			{
				return state;
			}
			state.kind = resource.kind;
			state.resource = resource.name;
			state.assetPool = u8(resource.pool);
			state.sector = u16(object.sector->index);
			state.x = object.posWS.x;
			state.y = object.posWS.y;
			state.z = object.posWS.z;
			state.flags = (source.startup ? ObjectStartup : 0) |
				(object.flags & OBJ_FLAG_FULLBRIGHT ? ObjectFullbright : 0) |
				(object.entityFlags & ETFLAG_AI_ACTOR ? ObjectActor : 0) |
				(object.entityFlags & ETFLAG_PROJECTILE ? ObjectProjectile : 0) |
				(object.entityFlags & ETFLAG_PICKUP ? ObjectPickup : 0) |
				(object.entityFlags & ETFLAG_CORPSE ? ObjectCorpse : 0);
			if (state.kind == ObjectKind::Model)
			{
				for (size_t i = 0; i < state.modelTransform.size(); ++i)
				{
					state.modelTransform[i] = s16(std::clamp(object.transform[i] / 4, -32768, 32767));
				}
			}
			else
			{
				state.yaw = object.yaw;
				state.pitch = object.pitch;
				state.roll = object.roll;
				state.animation = u8(object.anim & 31);
				state.frame = u8(object.frame & 31);
			}
			if (state.flags & ObjectPickup)
				state.flags |= u16(pickup_coopIneligible(&object)) << 8;
			if (state.flags & ObjectActor)
			{
				captureActorState(object, state);
				if (!(state.flags & ObjectPickup) && object.worldWidth > 0 && object.worldHeight > 0)
				{
					state.collisionWidth = object.worldWidth;
					state.collisionHeight = object.worldHeight;
				}
			}
			return state;
		}

		bool sameAsset(const ObjectState& a, const ObjectState& b)
		{
			return a.kind == b.kind && a.assetPool == b.assetPool && a.resource == b.resource;
		}

		bool sameState(const ObjectState& a, const ObjectState& b)
		{
			return a.id == b.id && a.x == b.x && a.y == b.y && a.z == b.z && a.sector == b.sector &&
				a.yaw == b.yaw && a.pitch == b.pitch && a.roll == b.roll && a.flags == b.flags && a.health == b.health &&
				a.collisionWidth == b.collisionWidth && a.collisionHeight == b.collisionHeight &&
				a.animation == b.animation && a.frame == b.frame && sameAsset(a, b) && a.modelTransform == b.modelTransform;
		}

		void describeObject(const char* role, const ObjectState& state)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "%s object id=%u tick=%u kind=%u flags=%u sector=%u x=%d y=%d z=%d anim=%u frame=%u hp=%d yaw=%d resource=%s",
				role, state.id, state.tick, unsigned(state.kind), unsigned(state.flags), unsigned(state.sector),
				state.x, state.y, state.z, unsigned(state.animation), unsigned(state.frame), int(state.health),
				int(state.yaw), state.resource.data());
		}

		void scanNativeObjects(bool startup)
		{
			for (u32 i = 0; i < s_levelState.sectorCount; ++i)
			{
				RSector& sector = s_levelState.sectors[i];
				for (s32 slot = 0; slot < sector.objectCapacity; ++slot)
				{
					SecObject* object = sector.objectList[slot];
					if (!object || isPlayerBody(object) || !object->ptr)
					{
						continue;
					}
					if (mode == ObjectMode::Joiner)
					{
						if ((object->flags & OBJ_FLAG_NEEDS_TRANSFORM) && (object->entityFlags & ETFLAG_AI_ACTOR))
							object->flags |= OBJ_FLAG_COOP_SOURCE_ACTOR;
						object->flags &= ~OBJ_FLAG_NEEDS_TRANSFORM;
					}
					else if (const u32 id = registerObject(object); id && startup)
					{
						hostObjects.at(id).startup = true;
					}
				}
			}
		}

		void removeReplica(Replica& replica)
		{
			if (replica.body)
			{
				actorColliders.erase(replica.body);
				directionalReplicas.erase(replica.body);
				sector_removeObjectDirect(replica.body);
				freeObject(replica.body);
				replica.body = nullptr;
			}
		}

		void* resolveResource(const ObjectState& state, bool& added)
		{
			const char* name = state.resource.data();
			const AssetPool pool = AssetPool(state.assetPool);
			switch (state.kind)
			{
				case ObjectKind::Sprite:
				{
					const auto count = TFE_Sprite_Jedi::getWaxList(pool).size();
					JediWax* asset = TFE_Sprite_Jedi::getWax(name, pool);
					added |= count != TFE_Sprite_Jedi::getWaxList(pool).size();
					return asset;
				}
				case ObjectKind::Model:
				{
					const auto count = TFE_Model_Jedi::getModelList(pool).size();
					JediModel* asset = TFE_Model_Jedi::get(name, pool);
					added |= count != TFE_Model_Jedi::getModelList(pool).size();
					return asset;
				}
				case ObjectKind::Frame:
				{
					const auto count = TFE_Sprite_Jedi::getFrameList(pool).size();
					JediFrame* asset = TFE_Sprite_Jedi::getFrame(name, pool);
					added |= count != TFE_Sprite_Jedi::getFrameList(pool).size();
					return asset;
				}
				default:
					return nullptr;
			}
		}

		void advanceReplicaMotion(Clock::time_point now)
		{
			size_t activeCount = 0;
			for (u32 id : blendingReplicas)
			{
				const auto entry = replicas.find(id);
				if (entry == replicas.end() || !entry->second.body || !entry->second.blending)
				{
					continue;
				}
				Replica& replica = entry->second;
				const ObjectState& target = replica.state;
				const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - replica.sampleTime);
				if (elapsed >= replica.blendDuration)
				{
					replica.body->posWS = {target.x, target.y, target.z};
					replica.blending = false;
					continue;
				}
				const auto blend = [&](s32 from, s32 to) {
					return s32(from + (s64(to) - from) * elapsed.count() / replica.blendDuration.count());
				};
				replica.body->posWS = {
					blend(replica.motionStart.x, target.x), blend(replica.motionStart.y, target.y),
					blend(replica.motionStart.z, target.z)
				};
				blendingReplicas[activeCount++] = id;
			}
			blendingReplicas.resize(activeCount);
		}

		bool applyObject(Replica& replica, const ObjectState& state, bool& newResource, Clock::time_point now)
		{
			const bool assetChanged = !sameAsset(replica.state, state);
			if (!replica.body && replica.state.id && !assetChanged)
			{
				return false;
			}
			if (!replica.body || assetChanged)
			{
				void* asset = resolveResource(state, newResource);
				if (!asset)
				{
					removeReplica(replica);
					replica.state = state;
					TFE_System::logWrite(LOG_WARNING, "Coop", "Cannot resolve native object resource %s", state.resource.data());
					return false;
				}
				if (!replica.body)
				{
					replica.body = allocateObject();
				}
				SecObject* body = replica.body;
				body->worldHeight = -1;
				switch (state.kind)
				{
					case ObjectKind::Sprite: sprite_setData(body, static_cast<JediWax*>(asset)); break;
					case ObjectKind::Model: obj3d_setData(body, static_cast<JediModel*>(asset)); break;
					case ObjectKind::Frame: frame_setData(body, static_cast<JediFrame*>(asset)); break;
					default: return false;
				}
			}
			SecObject& body = *replica.body;
			const bool directional = state.kind == ObjectKind::Sprite &&
				(state.flags & (ObjectActor | ObjectCorpse)) == ObjectActor;
			if (directional)
				directionalReplicas.insert(&body);
			else
				directionalReplicas.erase(&body);
			RSector* sector = &s_levelState.sectors[state.sector];
			const bool blendPosition = !assetChanged && replica.sampleTime != Clock::time_point{} && body.sector == sector &&
				(state.flags & (ObjectActor | ObjectCorpse)) == ObjectActor && state.health != 0 &&
				(body.posWS.x != state.x || body.posWS.y != state.y || body.posWS.z != state.z) &&
				std::abs(s64(body.posWS.x) - state.x) <= FIXED(6) && std::abs(s64(body.posWS.y) - state.y) <= FIXED(6) &&
				std::abs(s64(body.posWS.z) - state.z) <= FIXED(6);
			if (blendPosition)
			{
				const auto interval = std::chrono::duration_cast<std::chrono::microseconds>(now - replica.sampleTime);
				replica.blendDuration = std::clamp(interval, std::chrono::microseconds(16000), std::chrono::microseconds(55000));
				replica.motionStart = body.posWS;
				// A rider sampled on the authoritative floor remains planted on
				// that floor while horizontal presentation is smoothed.
				fixed16_16 floor, ceiling;
				sector_getObjFloorAndCeilHeight(sector, state.y, &floor, &ceiling);
				if (state.y == floor)
				{
					replica.motionStart.y = body.posWS.y = state.y;
				}
				if (!replica.blending)
				{
					blendingReplicas.push_back(state.id);
				}
			}
			else
			{
				body.posWS = {state.x, state.y, state.z};
			}
			replica.blending = blendPosition;
			replica.sampleTime = now;
			body.yaw = state.yaw;
			body.pitch = state.pitch;
			body.roll = state.roll;
			body.anim = state.animation;
			body.frame = state.frame;
			body.worldWidth = 0;
			body.flags = OBJ_FLAG_NEEDS_TRANSFORM | OBJ_FLAG_NO_REMOVE |
				(state.flags & ObjectFullbright ? OBJ_FLAG_FULLBRIGHT : 0);
			if (state.kind == ObjectKind::Model)
			{
				for (size_t i = 0; i < state.modelTransform.size(); ++i)
				{
					body.transform[i] = s32(state.modelTransform[i]) * 4;
				}
			}

			if (body.sector != sector)
			{
				sector_removeObjectDirect(&body);
				sector_addObjectDirect(sector, &body);
			}
			// Prediction uses the latest native pose, independent of the draw interpolation.
			if (state.collisionWidth && state.collisionHeight)
			{
				replica.collider = {{state.x, state.y, state.z}, state.collisionWidth, state.collisionHeight, state.id, state.tick};
				actorColliders[&body] = &replica.collider;
			}
			else
			{
				actorColliders.erase(&body);
			}
			replica.state = state;
			return true;
		}

		bool objectDrawn(const SecObject* body)
		{
			return std::find(s_drawnObj, s_drawnObj + s_drawnObjCount, body) != s_drawnObj + s_drawnObjCount;
		}

		size_t waxArtVariants(const SecObject& body)
		{
			const JediWax* wax = body.wax;
			const WaxAnim* anim = WAX_AnimPtr(wax, body.anim & 31);
			if (!anim)
			{
				return 0;
			}
			std::array<std::pair<s32, s32>, WAX_MAX_VIEWS> variants;
			size_t count = 0;
			for (s32 i = 0; i < WAX_MAX_VIEWS; ++i)
			{
				const WaxView* view = WAX_ViewPtr(wax, anim, i);
				const WaxFrame* frame = view ? WAX_FramePtr(wax, view, body.frame & 31) : nullptr;
				if (frame)
				{
					const std::pair<s32, s32> art{frame->cellOffset, frame->flip};
					if (std::find(variants.begin(), variants.begin() + count, art) == variants.begin() + count)
					{
						variants[count++] = art;
					}
				}
			}
			return count;
		}

		const char* directionProbeActor(s32 mission)
		{
			return directionProbeTarget.empty() ? (mission == 1 ? "STORMFIN.WAX" : "OFFCFIN.WAX") : directionProbeTarget.c_str();
		}

		void captureDirectionFrame(const ObjectState& state, const WaxSample& sample)
		{
			const bool attack = (state.flags & ObjectAttack) && (state.animation == 1 || state.animation == 6);
			// Let the native swap path finish its pending frame before saving.
			// The same selected image must be drawn twice, including across a pose-packet tick.
			if (directionCaptures.size() >= 32 || (!attack && (state.animation != 0 || capturedDirectionMovement.count(state.id))))
				return;
			const CaptureKey key{state.id, state.animation, state.frame, sample.index, sample.enhanced};
			auto previous = previousDirectionalDraw.find(state.id);
			if (previous == previousDirectionalDraw.end() || previous->second != key)
			{
				previousDirectionalDraw.insert_or_assign(state.id, key);
				return;
			}
			if (!directionCaptures.insert(key).second)
				return;
			if (!attack)
				capturedDirectionMovement.insert(state.id);
			char filename[128];
			std::snprintf(filename, sizeof(filename), "direction-id%u-t%u-y%u-a%u-f%u-v%02d-m%d-e%d.png",
				state.id, state.tick, unsigned(state.yaw), unsigned(state.animation), unsigned(state.frame),
				sample.index, sample.mirrored, int(sample.enhanced));
			char path[TFE_MAX_PATH];
			TFE_Paths::appendPath(TFE_PathType::PATH_USER_DOCUMENTS, filename, path);
			TFE_RenderBackend::queueScreenshot(path);
			TFE_System::logWrite(LOG_MSG, "Coop", "Directional capture name=%s resource=%s attack=%d",
				filename, state.resource.data(), attack);
		}

		void logWaxSample(const SecObject* body, const ObjectState& state)
		{
			const auto sample = waxSamples.find(body);
			if (sample == waxSamples.end() || !(state.flags & ObjectActor) || state.kind != ObjectKind::Sprite ||
				body->yaw != state.yaw || body->anim != state.animation || body->frame != state.frame ||
				!objectDrawn(body))
			{
				return;
			}
			if (actorProbe == CoopActorProbe::EnhancedDirection)
				captureDirectionFrame(state, sample->second);
			if (observedWaxTicks[state.id] == state.tick)
				return;
			observedWaxTicks[state.id] = state.tick;
			TFE_System::logWrite(LOG_MSG, "Coop", "Native actor view role=%s id=%u tick=%u yaw=%d anim=%u frame=%u view=%d cell=%d mirror=%d attack=%d variants=%u supplemental=%d hd=%d",
				mode == ObjectMode::Host ? "host" : "join", state.id, state.tick, int(body->yaw),
				unsigned(state.animation), unsigned(state.frame), sample->second.index,
				sample->second.cellOffset, sample->second.mirrored, (state.flags & ObjectAttack) != 0,
				unsigned(waxArtVariants(*body)), sample->second.enhanced, sample->second.hd);
		}
	}

	void coopObjectsBegin(bool host)
	{
		mode = host ? ObjectMode::Host : ObjectMode::Joiner;
		scanNativeObjects(true);
	}

	u32 coopNativeObjectId(const SecObject* object)
	{
		return mode == ObjectMode::Host && object && !isPlayerBody(object) ? registerObject(object) : 0;
	}

	void coopTrackCombatVisual(const SecObject* object)
	{
		if (mode == ObjectMode::Host && object->ptr)
		{
			if (const u32 id = registerObject(object))
				combatVisuals.insert(id);
		}
	}

	void coopNativeObjectRemoved(const SecObject* object)
	{
		pickup_removeCoopObject(object);
		if (mode != ObjectMode::Host)
		{
			return;
		}
		const auto id = hostIds.find(object);
		if (id == hostIds.end())
		{
			return;
		}
		const auto record = hostObjects.find(id->second);
		if (record->second.sent.id)
		{
			removed.push_back({id->second, record->second.sent.flags});
		}
		combatVisuals.erase(id->second);
		hostObjects.erase(record);
		hostIds.erase(id);
	}

	std::vector<ObjectState> coopObjectsRestoreSnapshot()
	{
		std::vector<ObjectState> objects;
		for (auto& [id, record] : hostObjects)
		{
			const auto state = capture(id, record, 0);
			if (state.kind != ObjectKind::Hidden)
			{
				record.sent = state;
				objects.push_back(state);
			}
		}
		return objects;
	}

	void coopPublishObjects(Session& session, bool probe, bool worldUpdate)
	{
		const u32 tick = ++objectTick;
		size_t budget = PacketsPerUpdate;
		while (!removed.empty() && budget)
		{
			const auto& retirement = removed.front();
			ObjectState state{};
			state.id = retirement.id;
			state.tick = tick;
			if (!session.publishObject(state))
			{
				return;
			}
			if (probe && (retirement.flags & ProbeFlags))
			{
				state.flags = retirement.flags;
				describeObject("Authoritative", state);
			}
			removed.pop_front();
			--budget;
		}
		const auto publish = [&](u32 id, HostObject& object)
		{
			const ObjectState state = capture(id, object, tick);
			if ((state.kind == ObjectKind::Hidden && !object.sent.id) || sameState(object.sent, state) ||
				!Wire::validObject(state))
				return true;
			if (!session.publishObject(state))
				return false;
			object.sent = state;
			if (probe && (state.flags & ProbeFlags))
				describeObject("Authoritative", state);
			--budget;
			return true;
		};

		// Visible combat objects can spawn and retire between general world polls.
		// Sample their native poses each frame without changing player snapshots.
		for (const u32 id : combatVisuals)
		{
			if (!budget || !publish(id, hostObjects.at(id)))
				return;
		}
		if (!worldUpdate)
			return;

		scanNativeObjects(false);
		auto record = hostObjects.upper_bound(lastScannedId);
		for (size_t i = 0; i < hostObjects.size() && budget; ++i)
		{
			if (record == hostObjects.end())
			{
				record = hostObjects.begin();
			}
			lastScannedId = record->first;
			auto current = record++;
			if (!combatVisuals.count(current->first) && !publish(current->first, current->second))
				break;
		}
	}

	void coopQueueObject(const ObjectState& state)
	{
		if (state.kind == ObjectKind::Removed && !replicas.count(state.id))
		{
			const auto pending = received.find(state.id);
			if (pending != received.end() && (pending->second.flags & ObjectProjectile))
			{
				// One received native pose can render even when the final remove
				// arrived in the same poll. The replica still has no game logic.
				projectileRetirements.insert_or_assign(state.id, state);
				return;
			}
		}
		if (received.size() < MaxNativeObjects || received.find(state.id) != received.end())
		{
			received[state.id] = state;
		}
		else
		{
			reportLimit();
		}
	}

	void coopApplyObjects(u8 localSlot, bool probe)
	{
		const auto now = Clock::now();
		advanceReplicaMotion(now);
		bool newResource = false;
		for (const auto& entry : received)
		{
			const ObjectState& state = entry.second;
			const bool hiddenPickup = localSlot < MaxCampaignPlayers && (state.flags & ObjectPickup) &&
				((state.flags >> 8) & playerBit(localSlot));
			if (state.kind == ObjectKind::Removed || state.kind == ObjectKind::Hidden || hiddenPickup)
			{
				if (const auto prior = replicas.find(entry.first); prior != replicas.end())
				{
					if (probe && (prior->second.state.flags & ProbeFlags))
					{
						ObjectState reported = state;
						reported.flags = prior->second.state.flags;
						describeObject("Replica", reported);
					}
					removeReplica(prior->second);
					replicas.erase(prior);
				}
				continue;
			}
			if (state.sector >= s_levelState.sectorCount)
			{
				continue;
			}
			auto prior = replicas.find(entry.first);
			if (prior == replicas.end())
			{
				if (replicas.size() >= MaxNativeObjects)
				{
					reportLimit();
					continue;
				}
				prior = replicas.emplace(entry.first, Replica{}).first;
			}
			if (applyObject(prior->second, state, newResource, now) && probe && (state.flags & ProbeFlags))
			{
				describeObject("Replica", state);
			}
		}
		received.clear();
		received.swap(projectileRetirements);
		if (newResource && renderer_getType() == RENDERER_HARDWARE)
		{
			render_setResolution(true);
		}
	}

	void coopObserveObjectsDrawn(bool probe)
	{
		if (actorProbe == CoopActorProbe::Direction || actorProbe == CoopActorProbe::EnhancedDirection)
		{
			if (mode == ObjectMode::Host)
			{
				const auto actor = hostObjects.find(probeActorId);
				if (actor != hostObjects.end())
				{
					logWaxSample(actor->second.body, actor->second.sent);
				}
			}
			else
			{
				for (const auto& entry : replicas)
				{
					if (entry.second.body && (actorProbe != CoopActorProbe::EnhancedDirection || !strcasecmp(
						entry.second.state.resource.data(), directionProbeActor(directionProbeMission))))
					{
						logWaxSample(entry.second.body, entry.second.state);
					}
				}
			}
		}
		waxSamples.clear();
		if (probe && mode == ObjectMode::Host)
		{
			for (const u32 id : combatVisuals)
			{
				const auto& object = hostObjects.at(id);
				if (object.sent.id && (object.sent.flags & ObjectProjectile) &&
					observedWaxTicks.find(id) == observedWaxTicks.end() && objectDrawn(object.body))
				{
					observedWaxTicks[id] = object.sent.tick;
					describeObject("Drawn", object.sent);
				}
			}
		}
		if (!probe || mode != ObjectMode::Joiner)
		{
			return;
		}
		if (actorProbe == CoopActorProbe::Mouse)
		{
			for (const auto& entry : replicas)
			{
				const Replica& replica = entry.second;
				if (replica.body && replica.state.kind == ObjectKind::Model &&
					!strcasecmp(replica.state.resource.data(), "MOUSEBOT.3DO") &&
					observedMouseDraw[entry.first] != replica.state.tick && objectDrawn(replica.body))
				{
					observedMouseDraw[entry.first] = replica.state.tick;
					TFE_System::logWrite(LOG_MSG, "Coop", "Native mousebot model drawn id=%u tick=%u x=%d z=%d",
						entry.first, replica.state.tick, replica.body->posWS.x, replica.body->posWS.z);
				}
			}
		}
		if (actorProbe == CoopActorProbe::Special)
		{
			for (const auto& entry : replicas)
			{
				const Replica& replica = entry.second;
				if (replica.body && (replica.state.flags & ObjectActor) &&
					observedWaxTicks.find(entry.first) == observedWaxTicks.end() && objectDrawn(replica.body))
				{
					observedWaxTicks[entry.first] = replica.state.tick;
					TFE_System::logWrite(LOG_MSG, "Coop", "Native special actor drawn id=%u tick=%u", entry.first, replica.state.tick);
				}
			}
		}
		for (const auto& [id, replica] : replicas)
		{
			if (replica.body && (replica.state.flags & ObjectProjectile) &&
				observedWaxTicks.find(id) == observedWaxTicks.end() && objectDrawn(replica.body))
			{
				observedWaxTicks[id] = replica.state.tick;
				describeObject("Drawn", replica.state);
			}
		}
		if (reportedDraw)
		{
			return;
		}
		for (const auto& entry : replicas)
		{
			const Replica& replica = entry.second;
			if (replica.body && (replica.state.flags & ObjectActor) &&
				objectDrawn(replica.body))
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Drew authoritative native actor id=%u", entry.first);
				reportedDraw = true;
				break;
			}
		}
	}

	void coopConfigureActorProbe(CoopActorProbe probe, s32 mission, const char* target, bool diagonal)
	{
		actorProbe = probe;
		directionProbeMission = mission;
		directionProbeTarget = target ? target : "";
		directionProbeDiagonal = diagonal;
	}

	bool coopPlaceActorProbe(SecObject* host, SecObject* joiner, s32 mission)
	{
		if (!host || !joiner || actorProbe == CoopActorProbe::None)
		{
			return false;
		}
		for (const auto& entry : hostObjects)
		{
			const SecObject& actor = *entry.second.body;
			if (!entry.second.startup || !actor.sector || !(actor.entityFlags & ETFLAG_AI_ACTOR))
			{
				continue;
			}
			const bool mouse = actorProbe == CoopActorProbe::Mouse;
			if (actorProbe == CoopActorProbe::Special)
			{
				const char* name = specialProbeActor(actor, mission);
				if (name)
				{
					const auto joinPoses = actorProbePoses(*joiner, actor, 7, 18);
					if (!joinPoses.empty())
					{
						applyActorProbePose(joiner, actor.sector, joinPoses.front());
						probeActorId = entry.first;
						TFE_System::logWrite(LOG_MSG, "Coop", "Native actor probe staged special id=%u sector=%d kind=%s",
							probeActorId, actor.sector->index, name);
						return true;
					}
				}
				continue;
			}
			if (mouse ? !findLogic(actor, LOGIC_MOUSEBOT) :
				(actor.type != OBJ_TYPE_SPRITE || actor.sector->index != 166 || !findLogic(actor, LOGIC_DISPATCH)))
			{
				continue;
			}
			const auto joinPoses = actorProbePoses(*joiner, actor, mouse ? 10 : 7, mouse ? 15 : 9);
			if (joinPoses.empty())
			{
				continue;
			}
			if (mouse)
			{
				applyActorProbePose(joiner, actor.sector, joinPoses.front());
				probeActorId = entry.first;
				TFE_System::logWrite(LOG_MSG, "Coop", "Native actor probe staged mouse id=%u sector=%d",
					probeActorId, actor.sector->index);
				return true;
			}
			const auto hostPoses = actorProbePoses(*host, actor, 11, 16);
			for (const ActorProbePose& joinPose : joinPoses)
			{
				for (const ActorProbePose& hostPose : hostPoses)
				{
					const s32 separation = std::abs(((hostPose.bearing - joinPose.bearing + 8192) & 16383) - 8192);
					if (separation < 4096)
					{
						continue;
					}
					if (actorProbe == CoopActorProbe::Avatar)
					{
						const vec3_fixed hostEye{hostPose.position.x, hostPose.position.y - host->worldHeight, hostPose.position.z};
						const vec3_fixed joinEye{joinPose.position.x, joinPose.position.y - joiner->worldHeight, joinPose.position.z};
						if (!collision_canHitObject(actor.sector, actor.sector, hostEye, joinEye, WF3_CANNOT_FIRE_THROUGH))
						{
							continue;
						}
						const s32 towardJoining = vec2ToAngle(joinEye.x - hostEye.x, joinEye.z - hostEye.z);
						const ActorProbePose hosting{hostPose.position, (towardJoining + 8192) & 16383, 0};
						const ActorProbePose joining{joinPose.position, towardJoining & 16383, 0};
						applyActorProbePose(joiner, actor.sector, joining);
						applyActorProbePose(host, actor.sector, hosting);
						TFE_System::logWrite(LOG_MSG, "Coop", "Native avatar observation staged sector=%d", actor.sector->index);
						return true;
					}
					applyActorProbePose(joiner, actor.sector, joinPose);
					applyActorProbePose(host, actor.sector, hostPose);
					probeActorId = entry.first;
					TFE_System::logWrite(LOG_MSG, "Coop", "Native actor probe staged direction id=%u separation=%d",
						probeActorId, separation);
					return true;
				}
			}
		}
		TFE_System::logWrite(LOG_ERROR, "Coop", "Native actor probe found no clear observation position");
		return false;
	}

	bool coopPlaceEnhancedDirectionProbe(SecObject* front, SecObject* side, SecObject* rear, s32 mission)
	{
		if (!front || !side)
			return false;
		for (const auto& entry : hostObjects)
		{
			const SecObject& actor = *entry.second.body;
			if (!entry.second.startup || !actor.sector || actor.type != OBJ_TYPE_SPRITE ||
				!(actor.entityFlags & ETFLAG_AI_ACTOR) || !findLogic(actor, LOGIC_DISPATCH))
				continue;
			AssetPool pool = POOL_LEVEL;
			const char* name = TFE_Sprite_Jedi::getWaxName(actor.wax, pool);
			if (!name || strcasecmp(name, directionProbeActor(mission)))
				continue;

			const auto fronts = actorProbePoses(*front, actor, 8, 10);
			const auto sides = actorProbePoses(*side, actor, 12, 16);
			const auto rears = rear ? actorProbePoses(*rear, actor, 12, 16) : std::vector<ActorProbePose>{};
			for (const auto& center : fronts)
			{
				// The native actor acquires the closest visible target. Begin inside
				// its normal front arc and leave AI, projectile, and damage untouched.
				const auto difference = std::abs(((center.bearing - actor.yaw + 8192) & 16383) - 8192);
				if (difference > 2048)
					continue;
				const auto sideAngle = (center.bearing + (directionProbeDiagonal ? 2048 : 4096)) & 16383;
				const auto backAngle = (center.bearing + 8192) & 16383;
				const auto distance = [&](const ActorProbePose& pose) {
					return distApprox(pose.position.x, pose.position.z, actor.posWS.x, actor.posWS.z);
				};
				const auto otherDistance = distance(center) + FIXED(5);
				const auto right = std::find_if(sides.begin(), sides.end(), [&](const ActorProbePose& pose) {
					return pose.bearing == sideAngle && distance(pose) >= otherDistance;
				});
				const auto behind = std::find_if(rears.begin(), rears.end(), [&](const ActorProbePose& pose) {
					return pose.bearing == backAngle && distance(pose) >= otherDistance;
				});
				if (right == sides.end() || (rear && behind == rears.end()))
					continue;
				applyActorProbePose(front, actor.sector, center);
				applyActorProbePose(side, actor.sector, *right);
				if (rear)
					applyActorProbePose(rear, actor.sector, *behind);
				probeActorId = entry.first;
				TFE_System::logWrite(LOG_MSG, "Coop",
					"Directional actors staged id=%u resource=%s sector=%d front=%d side=%d rear=%d width=%d height=%d",
					probeActorId, name, actor.sector->index, center.bearing, sideAngle, rear ? backAngle : -1,
					actor.worldWidth, actor.worldHeight);
				return true;
			}
		}
		return false;
	}

	void coopObserveWaxView(const SecObject* object, s32 index, const WaxFrame* frame, const void* frameBase, bool gpu, bool avatarPose)
	{
		if (!frame || (actorProbe != CoopActorProbe::Avatar && actorProbe != CoopActorProbe::Direction &&
			actorProbe != CoopActorProbe::EnhancedDirection))
			return;
		const bool hd = gpu && frameBase && TFE_Settings::getEnhancementsSettings()->enableHdSprites &&
			TFE_Settings::getGraphicsSettings()->colorMode == COLORMODE_TRUE_COLOR &&
			TFE_Sprite_Jedi::getHdWaxData(frameBase);
		if (actorProbe == CoopActorProbe::Avatar)
			coopObserveAvatarView(object, index, frameBase && frameBase != object->wax, hd, avatarPose);
		else
		{
			waxSamples.insert_or_assign(object, WaxSample{index, frame->cellOffset, frame->flip,
				frameBase && frameBase != object->wax, hd});
		}
	}

	void coopObserveMouseWake(const SecObject* mouse, const SecObject* player)
	{
		if (actorProbe == CoopActorProbe::Mouse && mode == ObjectMode::Host)
		{
			const auto id = hostIds.find(mouse);
			if (id != hostIds.end() && id->second == probeActorId)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Native mousebot woke id=%u seeing slot=%d", probeActorId,
					coopPlayerSlot(player));
			}
		}
	}

	void coopObserveAttackFacing(const SecObject* actor, const SecObject* player)
	{
		if ((actorProbe == CoopActorProbe::Direction || actorProbe == CoopActorProbe::Special ||
			actorProbe == CoopActorProbe::EnhancedDirection) &&
			mode == ObjectMode::Host && probeActorId &&
			coopNativeObjectId(actor) == probeActorId)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Native attack facing id=%u target=%d yaw=%d",
				probeActorId, coopPlayerSlot(player), int(actor->yaw));
		}
	}

	void coopObserveActorProjectile(const SecObject* actor, const SecObject* target, const vec3_fixed& velocity)
	{
		if (actorProbe != CoopActorProbe::EnhancedDirection || mode != ObjectMode::Host || !target || !probeActorId ||
			coopNativeObjectId(actor) != probeActorId)
			return;
		const s32 toward = vec2ToAngle(target->posWS.x - actor->posWS.x, target->posWS.z - actor->posWS.z);
		const s32 trajectory = vec2ToAngle(velocity.x, velocity.z);
		const s32 difference = std::abs(((toward - trajectory + 8192) & 16383) - 8192);
		TFE_System::logWrite(LOG_MSG, "Coop", "Directional projectile actor=%u target=%d bearing=%d trajectory=%d error=%d",
			probeActorId, coopPlayerSlot(target), toward, trajectory, difference);
	}

	bool coopReplicaIsDirectionalActor(const SecObject* object)
	{
		return directionalReplicas.find(object) != directionalReplicas.end();
	}

	const CoopActorCollider* coopActorCollider(const SecObject* body)
	{
		const auto found = actorColliders.find(body);
		return found != actorColliders.end() ? found->second : nullptr;
	}

	const SecObject* coopReplicaForId(u32 id)
	{
		const auto replica = replicas.find(id);
		return replica != replicas.end() ? replica->second.body : nullptr;
	}

	const SecObject* coopProbeNearestReplicaActor(const SecObject* viewer)
	{
		if (mode != ObjectMode::Joiner || !viewer || !viewer->sector)
		{
			return nullptr;
		}
		const SecObject* nearest = nullptr;
		s64 nearestDistance = INT64_MAX;
		for (const auto& entry : replicas)
		{
			const Replica& replica = entry.second;
			if (!replica.body || replica.body->sector != viewer->sector || replica.state.health <= 0 ||
				(replica.state.flags & (ObjectActor | ObjectCorpse)) != ObjectActor)
			{
				continue;
			}
			const s64 dx = (s64(replica.body->posWS.x) - viewer->posWS.x) / 256;
			const s64 dz = (s64(replica.body->posWS.z) - viewer->posWS.z) / 256;
			const s64 distance = dx * dx + dz * dz;
			if (distance < nearestDistance)
			{
				nearest = replica.body;
				nearestDistance = distance;
			}
		}
		return nearest;
	}

	void coopObjectsEnd()
	{
		mode = ObjectMode::Inactive;
		for (auto& entry : replicas)
		{
			removeReplica(entry.second);
		}
		replicas.clear();
		directionalReplicas.clear();
		blendingReplicas.clear();
		received.clear();
		projectileRetirements.clear();
		removed.clear();
		hostObjects.clear();
		combatVisuals.clear();
		hostIds.clear();
		hostResources.clear();
		waxSamples.clear();
		observedWaxTicks.clear();
		observedMouseDraw.clear();
		probeActorId = 0;
		directionCaptures.clear();
		previousDirectionalDraw.clear();
		capturedDirectionMovement.clear();
		lastScannedId = 0;
		nextId = 1;
		objectTick = 0;
		reportedLimit = reportedDraw = false;
	}
}
#else
namespace TFE_DarkForces
{
	void coopObjectsBegin(bool) {}
	void coopObjectsEnd() {}
	void coopQueueObject(const TFE_Coop::ObjectState&) {}
	void coopApplyObjects(u8, bool) {}
	void coopPublishObjects(TFE_Coop::Session&, bool, bool) {}
	void coopTrackCombatVisual(const SecObject*) {}
	void coopObserveObjectsDrawn(bool) {}
	void coopConfigureActorProbe(CoopActorProbe, s32, const char*, bool) {}
	bool coopPlaceActorProbe(SecObject*, SecObject*, s32) { return false; }
	bool coopPlaceEnhancedDirectionProbe(SecObject*, SecObject*, SecObject*, s32) { return false; }
	void coopObserveWaxView(const SecObject*, s32, const WaxFrame*, const void*, bool, bool) {}
	void coopObserveAttackFacing(const SecObject*, const SecObject*) {}
	void coopObserveActorProjectile(const SecObject*, const SecObject*, const TFE_Jedi::vec3_fixed&) {}
	void coopObserveMouseWake(const SecObject*, const SecObject*) {}
	const CoopActorCollider* coopActorCollider(const SecObject*) { return nullptr; }
	const SecObject* coopReplicaForId(u32) { return nullptr; }
	bool coopReplicaIsDirectionalActor(const SecObject*) { return false; }
	const SecObject* coopProbeNearestReplicaActor(const SecObject*) { return nullptr; }
	u32 coopNativeObjectId(const SecObject*) { return 0; }
	void coopNativeObjectRemoved(const SecObject*) {}
}
#endif
