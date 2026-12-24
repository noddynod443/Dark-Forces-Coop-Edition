#include "coopWorld.h"

#ifdef _WIN32
#include "../../../../session/session.h"

#include <TFE_Game/igame.h>
#include <TFE_Jedi/InfSystem/infTypesInternal.h>
#include <TFE_Jedi/Memory/allocator.h>
#include <TFE_Jedi/Level/levelData.h>
#include <TFE_Jedi/Level/rtexture.h>
#include <TFE_Jedi/Level/rwall.h>
#include <TFE_System/system.h>

#include <algorithm>
#include <chrono>
#include <limits>
#include <unordered_map>

namespace TFE_DarkForces
{
	using namespace TFE_Coop;
	using namespace TFE_Jedi;

	namespace
	{
		constexpr size_t UpdatesPerSnapshot = 48;
		constexpr size_t MaxPendingUpdates = 4096;

		bool worldReady = false;
		bool traceWorld = false;
		bool measureWorld = false;
		struct WorldMetrics
		{
			std::array<size_t, size_t(WorldKind::SectorSurface) + 1> kinds{};
			size_t publications = 0, inspected = 0, wallLights = 0, linkStructure = 0;
			size_t offsets = 0, textures = 0, invisibleOffsets = 0;
			long long microseconds = 0, maxMicroseconds = 0;
		} worldMetrics;
		size_t sendCursor = 0;
		std::vector<WorldState> priorWorld;
		std::vector<size_t> flatStateIndices;
		std::unordered_map<u64, WorldState> pendingWorld;
		struct FloorAnchors
		{
			s32 mid = 0;
			s32 bottom = 0;
			s32 sign = 0;
		};
		std::unordered_map<const RWall*, FloorAnchors> floorAnchors;

		FloorAnchors anchorsFor(const RWall& wall)
		{
			const auto found = floorAnchors.find(&wall);
			return found != floorAnchors.end() ? found->second : FloorAnchors{};
		}
		std::unordered_map<const TextureData*, u16> textureIndices;
		std::unordered_map<TextureData* const*, u16> textureSlots;

		struct ClientSector
		{
			bool verticesChanged = false;
			bool wallLinksChanged = false;
			std::unordered_map<u16, TextureData**> animatedSigns;
		};
		std::vector<ClientSector> clientSectors;

		struct MotionSample
		{
			vec2_fixed position{};
			vec2_fixed velocity{};
			u32 tick = 0;
			u32 simulationTime = 0;
			s64 sampleTime = 0;
			bool ready = false;
			bool preview = false;
		};
		std::unordered_map<u32, MotionSample> vertexSamples;
		struct FlatMotion { MotionSample floor, ceiling; };
		std::unordered_map<u16, FlatMotion> flatMotion;
		std::vector<u8> riderFlags;
		s64 worldTime = 0;
		constexpr s32 SampleInterval = ONE_16 * 33 / 1000;
		constexpr s32 MaximumPreview = ONE_16 * 55 / 1000;

		fixed16_16 sampleRate(fixed16_16 last, s64 offset, s32 duration)
		{
			if (std::abs(offset) > FIXED(8))
				return 0;
			const fixed16_16 measured = div16(s32(offset), duration);
			// Smooth tick quantization only while the direction and rate agree.
			if (last && ((last > 0) == (measured > 0)) &&
				std::abs(s64(measured) - last) < std::abs(s64(last)) / 3)
				return s32((s64(last) * 3 + measured) / 4);
			return measured;
		}

		u32 vertexKey(s32 sector, s32 vertex)
		{
			return (u32(sector) << 16) | u16(vertex);
		}

		struct RiderFrame
		{
			vec2_fixed origin{};
			s32 angle = 0;
		};

		const RWall* riderAnchor(const RSector& sector, fixed16_16 feet)
		{
			const u8 flags = riderFlags[sector.index];
			if (!((flags & INF_EFLAG_MOVE_FLOOR && feet == sector.floorHeight) ||
				(flags & INF_EFLAG_MOVE_SECHT && feet == sector.floorHeight + sector.secHeight)))
				return nullptr;
			for (s32 i = 0; i < sector.wallCount; ++i)
			{
				const auto& wall = sector.walls[i];
				if (wall.flags1 & WF1_WALL_MORPHS)
					return &wall;
			}
			return nullptr;
		}

		RiderFrame riderFrame(const vec2_fixed& first, const vec2_fixed& second)
		{
			return {first, vec2ToAngle(second.x - first.x, second.z - first.z)};
		}

		void transformRider(const RiderFrame& from, const RiderFrame& to, vec3_fixed& pos, s32& yaw)
		{
			const s32 turn = to.angle - from.angle;
			if (!turn)
			{
				pos.x += to.origin.x - from.origin.x;
				pos.z += to.origin.z - from.origin.z;
				return;
			}
			s32 sinAngle, cosAngle;
			sinCosFixed(-turn, &sinAngle, &cosAngle);
			const auto x = pos.x - from.origin.x;
			const auto z = pos.z - from.origin.z;
			pos.x = to.origin.x + mul16(x, cosAngle) - mul16(z, sinAngle);
			pos.z = to.origin.z + mul16(x, sinAngle) + mul16(z, cosAngle);
			yaw = (yaw + turn) & 16383;
		}

		void trackRiderFlags()
		{
			riderFlags.resize(s_levelState.sectorCount);
			for (u32 i = 0; i < s_levelState.sectorCount; ++i)
			{
				const auto* sector = &s_levelState.sectors[i];
				for (void* it = allocator_getHead_noIterUpdate(sector->infLink); it; it = allocator_getNext_noIterUpdate(it))
				{
					const auto* link = static_cast<const InfLink*>(it);
					if (link->type != LTYPE_SECTOR || !link->elev ||
						(link->elev->type != IELEV_MOVE_WALL && link->elev->type != IELEV_ROTATE_WALL))
						continue;
					const auto* elev = link->elev;
					riderFlags[i] |= u8(elev->flags);
					for (void* child = allocator_getHead_noIterUpdate(elev->slaves); child; child = allocator_getNext_noIterUpdate(child))
						riderFlags[static_cast<const Slave*>(child)->sector->index] |= u8(elev->flags);
				}
			}
		}

		WorldTexture textureRef(const TextureData* texture)
		{
			if (!texture)
				return {};
			if (texture->animIndex >= 0 && texture->animIndex < s_levelState.textureCount && texture->animIndex < UnmappedWorldTexture &&
				texture->frameIdx >= -1 && texture->frameIdx < NoWorldIndex)
			{
				const auto* animation = static_cast<const AnimatedTexture*>(texture->animPtr);
				const bool cosmetic = animation && animation->nextTick != 0xffffffff && animation->delay;
				return { u16(texture->animIndex), texture->frameIdx < 0 || cosmetic ? NoWorldIndex : u16(texture->frameIdx) };
			}
			const auto found = textureIndices.find(texture);
			return { found != textureIndices.end() ? found->second : UnmappedWorldTexture, NoWorldIndex };
		}

		WorldTexture slotRef(TextureData* const* slot, bool useFrame)
		{
			if (!slot || !*slot)
				return {};
			const auto found = textureSlots.find(slot);
			if (found != textureSlots.end())
				return { found->second, NoWorldIndex };
			return useFrame ? textureRef(*slot) : WorldTexture{ UnmappedWorldTexture, NoWorldIndex };
		}

		void setSurface(WorldState& state, size_t surface, WorldTexture texture, const vec2_fixed& offset)
		{
			state.textures[surface] = texture;
			state.offsets[surface * 2] = offset.x;
			state.offsets[surface * 2 + 1] = offset.z;
		}

		WorldState captureWorld(WorldKind kind, u16 sectorIndex, u16 index, u32 tick)
		{
			WorldState state;
			state.kind = kind;
			state.sector = sectorIndex;
			state.index = index;
			state.tick = tick;
			const RSector& sector = s_levelState.sectors[sectorIndex];

			switch (kind)
			{
				case WorldKind::Vertex:
					state.x = sector.verticesWS[index].x;
					state.z = sector.verticesWS[index].z;
					break;

				case WorldKind::WallLink:
				{
					const RWall& wall = sector.walls[index];
					if (wall.nextSector && wall.mirrorWall && wall.mirrorWall->sector == wall.nextSector)
					{
						state.adjacentSector = u16(wall.nextSector->index);
						state.mirrorWall = u16(wall.mirrorWall->id);
					}
					state.wallFlags = { wall.flags1, wall.flags2, wall.flags3 };
					state.wallLight = wall.wallLight;
					break;
				}

				case WorldKind::WallSurface:
				{
					const RWall& wall = sector.walls[index];
					const auto anchors = anchorsFor(wall);
					setSurface(state, 0, textureRef(wall.topTex), wall.topOffset);
					// Plane snapshots carry floor anchoring. Surface packets carry the
					// texture and its independent offsets, including native scrolling.
					setSurface(state, 1, textureRef(wall.midTex), {wall.midOffset.x, wall.midOffset.z - anchors.mid});
					setSurface(state, 2, textureRef(wall.botTex), {wall.botOffset.x, wall.botOffset.z - anchors.bottom});
					setSurface(state, 3, slotRef(wall.signTex, true), {wall.signOffset.x, wall.signOffset.z - anchors.sign});
					break;
				}

				case WorldKind::SectorSurface:
					setSurface(state, 0, slotRef(sector.floorTex, false), sector.floorOffset);
					setSurface(state, 1, slotRef(sector.ceilTex, false), sector.ceilOffset);
					break;
			}
			return state;
		}

		bool sameWorld(const WorldState& before, const WorldState& current)
		{
			switch (current.kind)
			{
				case WorldKind::Vertex:
					return before.x == current.x && before.z == current.z;
				case WorldKind::WallLink:
					return before.adjacentSector == current.adjacentSector && before.mirrorWall == current.mirrorWall &&
						before.wallFlags == current.wallFlags && before.wallLight == current.wallLight;
				case WorldKind::WallSurface:
				case WorldKind::SectorSurface:
					return before.textures == current.textures && before.offsets == current.offsets;
			}
			return true;
		}

		void traceVertex(const char* side, const WorldState& state, s32 x, s32 z)
		{
			if (traceWorld)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "World vertex %s tick=%u sector=%u vertex=%u x=%d z=%d",
					side, state.tick, unsigned(state.sector), unsigned(state.index), x, z);
			}
		}

		void traceWallChange(const char* side, const WorldState& state)
		{
			if (!traceWorld)
				return;
			if (state.kind == WorldKind::WallLink)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "World wall link %s tick=%u sector=%u wall=%u adjacent=%u mirror=%u",
					side, state.tick, unsigned(state.sector), unsigned(state.index), unsigned(state.adjacentSector),
					unsigned(state.mirrorWall));
			}
			else if (state.kind == WorldKind::WallSurface)
			{
				const WorldTexture& sign = state.textures[3];
				TFE_System::logWrite(LOG_MSG, "Coop", "World wall surface %s tick=%u sector=%u wall=%u sign=%u frame=%u offsets=%d,%d,%d,%d,%d,%d,%d,%d",
					side, state.tick, unsigned(state.sector), unsigned(state.index), unsigned(sign.index), unsigned(sign.frame),
					state.offsets[0], state.offsets[1], state.offsets[2], state.offsets[3], state.offsets[4], state.offsets[5],
					state.offsets[6], state.offsets[7]);
			}
		}

		bool updateTexture(const WorldTexture& ref, TextureData*& destination)
		{
			if (ref.index == NoWorldIndex)
			{
				destination = nullptr;
				return true;
			}
			if (ref.index >= UnmappedWorldTexture || ref.index >= s_levelState.textureCount)
				return false;
			TextureData* texture = s_levelState.textures[ref.index];
			if (ref.frame != NoWorldIndex)
			{
				if (!texture)
					return false;
				auto* animation = static_cast<AnimatedTexture*>(texture->animPtr);
				if (!animation && texture->uvWidth == BM_ANIMATED_TEXTURE && texture->frameIdx == -1)
					animation = reinterpret_cast<AnimatedTexture*>(texture->image);
				if (!animation || ref.frame >= animation->count)
					return false;
				texture = animation->frameList[ref.frame];
			}
			destination = texture;
			return true;
		}

		void updateTextureSlot(const WorldTexture& ref, TextureData**& slot)
		{
			if (ref.index == NoWorldIndex)
				slot = nullptr;
			else if (ref.index < UnmappedWorldTexture && ref.index < s_levelState.textureCount)
				slot = &s_levelState.textures[ref.index];
		}

		void applyWallSurface(RWall& wall, const WorldState& state)
		{
			const auto anchors = anchorsFor(wall);
			wall.topOffset = {state.offsets[0], state.offsets[1]};
			wall.midOffset = {state.offsets[2], state.offsets[3] + anchors.mid};
			wall.botOffset = {state.offsets[4], state.offsets[5] + anchors.bottom};
			wall.signOffset = {state.offsets[6], state.offsets[7] + anchors.sign};
			const bool topChanged = updateTexture(state.textures[0], wall.topTex);
			const bool midChanged = updateTexture(state.textures[1], wall.midTex);
			const bool botChanged = updateTexture(state.textures[2], wall.botTex);
			const WorldTexture& sign = state.textures[3];
			if (sign.frame == NoWorldIndex)
			{
				updateTextureSlot(sign, wall.signTex);
			}
			else
			{
				TextureData* texture = nullptr;
				if (updateTexture(sign, texture))
				{
					TextureData**& slot = clientSectors[state.sector].animatedSigns[state.index];
					if (!slot)
						slot = static_cast<TextureData**>(level_alloc(sizeof(TextureData*)));
					if (slot)
					{
						*slot = texture;
						wall.signTex = slot;
					}
				}
			}
			wall.sector->dirtyFlags |= SDF_WALL_OFFSETS;
			if (topChanged || midChanged || botChanged)
				wall_computeTexelHeights(&wall);
		}

		void applyWallLink(RWall& wall, const WorldState& state)
		{
			RSector* adjacent = nullptr;
			RWall* mirror = nullptr;
			if (state.adjacentSector != NoWorldIndex)
			{
				if (state.adjacentSector >= s_levelState.sectorCount)
					return;
				adjacent = &s_levelState.sectors[state.adjacentSector];
				if (state.mirrorWall >= adjacent->wallCount)
					return;
				mirror = &adjacent->walls[state.mirrorWall];
				if (mirror == &wall)
					return;
			}
			if (wall.nextSector != adjacent || wall.mirrorWall != mirror)
			{
				clientSectors[state.sector].wallLinksChanged = true;
				if (wall.nextSector)
					clientSectors[wall.nextSector->index].wallLinksChanged = true;
				if (adjacent)
					clientSectors[state.adjacentSector].wallLinksChanged = true;
				wall.nextSector = adjacent;
				wall.mirrorWall = mirror;
				wall.mirror = mirror ? mirror->id : -1;
			}
			wall.flags1 = state.wallFlags[0];
			wall.flags2 = state.wallFlags[1];
			wall.flags3 = state.wallFlags[2];
			wall.wallLight = state.wallLight;
			wall.sector->dirtyFlags |= SDF_AMBIENT | SDF_WALL_OFFSETS;
		}

		void receiveMotionSample(MotionSample& sample, const WorldState& state, const vec2_fixed& position)
		{
			const s32 frames = s32(state.tick - sample.tick);
			const s32 elapsed = state.kind == WorldKind::SectorSurface ?
				s32(state.simulationTime - sample.simulationTime) : (frames > 0 && frames <= 2 ? frames * SampleInterval : 0);
			if (sample.ready && frames > 0 && frames <= 2 && elapsed > SampleInterval / 2 && elapsed <= 3 * SampleInterval)
			{
				sample.velocity = {
					sampleRate(sample.velocity.x, s64(position.x) - sample.position.x, s32(elapsed)),
					sampleRate(sample.velocity.z, s64(position.z) - sample.position.z, s32(elapsed))};
			}
			else
				sample.velocity = {};
			sample.position = position;
			sample.tick = state.tick;
			sample.simulationTime = state.simulationTime;
			sample.sampleTime = worldTime;
			sample.ready = true;
			sample.preview = true;
		}

		vec2_fixed advanceMotionSample(MotionSample& sample, const vec2_fixed& applied, s32 delta, u32 authorityTick, bool distributePhase)
		{
			if (!sample.preview)
				return applied;
			vec2_fixed position = sample.position;
			const bool current = s32(authorityTick - sample.tick) <= 0;
			if (current)
			{
				const auto age = s32(std::min<s64>(worldTime - sample.sampleTime, MaximumPreview));
				const auto advance = [age, delta, distributePhase](fixed16_16 applied, fixed16_16 authoritative, fixed16_16 velocity)
				{
					const s64 previewLimit = s64(authoritative) + mul16(velocity, MaximumPreview);
					if (previewLimit < std::numeric_limits<s32>::min() || previewLimit > std::numeric_limits<s32>::max())
						return authoritative;
					const fixed16_16 target = s32(s64(authoritative) + mul16(velocity, age));
					const auto step = mul16(velocity, delta);
					const s64 error = s64(target) - applied - step;
					// Advance collision at the measured rate. Nudge the
					// phase toward the incoming geometry over successive frames.
					// A teleport, missing motion sample or a stopped axis uses
					// the authoritative point directly.
					if (!step || std::abs(error) > std::abs(s64(mul16(velocity, MaximumPreview))))
						return target;
					const s32 adjust = s32(std::abs(s64(step)) / 4);
					// A fresh sample can shift phase by a fraction of a native tick.
					// Distribute that error over two snapshot intervals instead of
					// adding the entire residual to the next collision frame.
					constexpr s32 phasePeriod = 2 * SampleInterval;
					const s64 phaseStep = distributePhase ? error * std::min(delta, phasePeriod) / phasePeriod : error;
					const s64 position = s64(applied) + step + std::clamp<s64>(phaseStep, -adjust, adjust);
					return s32(std::clamp(position,
						std::max<s64>(std::min<s64>(authoritative, previewLimit) - adjust, std::numeric_limits<s32>::min()),
						std::min<s64>(std::max<s64>(authoritative, previewLimit) + adjust, std::numeric_limits<s32>::max())));
				};
				position.x = advance(applied.x, sample.position.x, sample.velocity.x);
				position.z = advance(applied.z, sample.position.z, sample.velocity.z);
			}
			else
			{
				sample.preview = false;
			}
			return position;
		}

		void applyWorld(const WorldState& state)
		{
			if (state.sector >= s_levelState.sectorCount)
				return;
			RSector& sector = s_levelState.sectors[state.sector];
			switch (state.kind)
			{
				case WorldKind::Vertex:
					if (state.index < sector.vertexCount)
					{
						auto& sample = vertexSamples[vertexKey(state.sector, state.index)];
						const vec2_fixed position{state.x, state.z};
						receiveMotionSample(sample, state, position);
						traceVertex("join", state, position.x, position.z);
					}
					break;
				case WorldKind::WallLink:
					if (state.index < sector.wallCount)
					{
						applyWallLink(sector.walls[state.index], state);
						if (traceWorld)
							traceWallChange("join", captureWorld(state.kind, state.sector, state.index, state.tick));
					}
					break;
				case WorldKind::WallSurface:
					if (state.index < sector.wallCount)
					{
						applyWallSurface(sector.walls[state.index], state);
						if (traceWorld)
							traceWallChange("join", captureWorld(state.kind, state.sector, state.index, state.tick));
					}
					break;
				case WorldKind::SectorSurface:
				{
					updateTextureSlot(state.textures[0], sector.floorTex);
					updateTextureSlot(state.textures[1], sector.ceilTex);
					auto& motion = flatMotion[state.sector];
					receiveMotionSample(motion.floor, state, {state.offsets[0], state.offsets[1]});
					receiveMotionSample(motion.ceiling, state, {state.offsets[2], state.offsets[3]});
					sector.dirtyFlags |= SDF_FLAT_OFFSETS;
					break;
				}
			}
		}

		void rebuildSector(RSector& sector, ClientSector& changes)
		{
			if (changes.verticesChanged)
			{
				// Several walls share each point. Rebuild every affected edge using the
				// same direction calculation used by sector_moveWallVertex and rotation.
				for (s32 i = 0; i < sector.wallCount; ++i)
				{
					RWall& wall = sector.walls[i];
					const fixed16_16 dx = wall.w1->x - wall.w0->x;
					const fixed16_16 dz = wall.w1->z - wall.w0->z;
					wall.length = computeDirAndLength(dx, dz, &wall.wallDir.x, &wall.wallDir.z);
					wall.angle = vec2ToAngle(dx, dz);
				}
				if (sector.wallCount)
					sector_computeBounds(&sector);
				sector.dirtyFlags |= SDF_VERTICES | SDF_WALL_SHAPE;
				changes.verticesChanged = false;
			}
			if (changes.wallLinksChanged)
			{
				sector_setupWallDrawFlags(&sector);
				sector.dirtyFlags |= SDF_WALL_SHAPE | SDF_WALL_OFFSETS;
				changes.wallLinksChanged = false;
			}
		}
	}

	void coopWorldLoad(bool host, bool trace, bool metrics)
	{
		worldReady = true;
		traceWorld = trace;
		measureWorld = metrics;
		for (s32 i = 0; (host || trace) && i < s_levelState.textureCount && i < UnmappedWorldTexture; ++i)
		{
			textureSlots.emplace(&s_levelState.textures[i], u16(i));
			if (s_levelState.textures[i])
				textureIndices.emplace(s_levelState.textures[i], u16(i));
		}
		if (!host)
		{
			clientSectors.resize(s_levelState.sectorCount);
			trackRiderFlags();
			return;
		}

		for (u32 i = 0; i < s_levelState.sectorCount && i < NoWorldIndex; ++i)
		{
			const RSector& sector = s_levelState.sectors[i];
			for (s32 v = 0; v < sector.vertexCount && v < NoWorldIndex; ++v)
				priorWorld.push_back(captureWorld(WorldKind::Vertex, u16(i), u16(v), 0));
			for (s32 w = 0; w < sector.wallCount && w < NoWorldIndex; ++w)
			{
				priorWorld.push_back(captureWorld(WorldKind::WallLink, u16(i), u16(w), 0));
				priorWorld.push_back(captureWorld(WorldKind::WallSurface, u16(i), u16(w), 0));
			}
			flatStateIndices.push_back(priorWorld.size());
			priorWorld.push_back(captureWorld(WorldKind::SectorSurface, u16(i), 0, 0));
		}
	}

	std::vector<WorldState> coopWorldSnapshot()
	{
		return priorWorld;
	}

	bool coopWorldRestoreDelta(const std::vector<WorldState>& baseline, std::vector<WorldState>& delta)
	{
		if (baseline.size() != priorWorld.size())
			return false;
		for (size_t i = 0; i < baseline.size(); ++i)
		{
			const auto& before = baseline[i];
			const auto& after = priorWorld[i];
			if (before.kind != after.kind || before.sector != after.sector || before.index != after.index)
				return false;
			if (!sameWorld(before, after))
				delta.push_back(after);
		}
		return true;
	}

	void coopWorldClear()
	{
		worldReady = false;
		traceWorld = measureWorld = false;
		worldMetrics = {};
		sendCursor = 0;
		priorWorld.clear();
		flatStateIndices.clear();
		pendingWorld.clear();
		floorAnchors.clear();
		textureIndices.clear();
		textureSlots.clear();
		clientSectors.clear();
		vertexSamples.clear();
		flatMotion.clear();
		riderFlags.clear();
		worldTime = 0;
	}

	void coopWorldTrackFloorAnchors(const RWall& wall, s32 mid, s32 bottom, s32 sign)
	{
		if (!worldReady || !(mid || bottom || sign))
			return;
		auto& anchors = floorAnchors[&wall];
		anchors.mid += mid;
		anchors.bottom += bottom;
		anchors.sign += sign;
	}

	void coopWorldPublish(Session& session, u32 tick, u32 simulationTime, const u16* occupied, size_t occupiedCount)
	{
		using Clock = std::chrono::steady_clock;
		const auto start = measureWorld ? Clock::now() : Clock::time_point{};
		size_t sent = 0;
		const auto publish = [&](WorldState& previous)
		{
			if (measureWorld)
				++worldMetrics.inspected;
			WorldState current = captureWorld(previous.kind, previous.sector, previous.index, tick);
			current.simulationTime = simulationTime;
			if (!sameWorld(previous, current) && session.publishWorld(current))
			{
				if (measureWorld)
				{
					++worldMetrics.kinds[static_cast<size_t>(current.kind)];
					if (current.kind == WorldKind::WallLink)
					{
						worldMetrics.wallLights += previous.wallLight != current.wallLight;
						worldMetrics.linkStructure += previous.adjacentSector != current.adjacentSector ||
							previous.mirrorWall != current.mirrorWall || previous.wallFlags != current.wallFlags;
					}
					if (current.kind == WorldKind::WallSurface || current.kind == WorldKind::SectorSurface)
					{
						worldMetrics.textures += previous.textures != current.textures;
						worldMetrics.offsets += previous.offsets != current.offsets;
						bool onlyInvisible = previous.textures == current.textures;
						for (size_t i = 0; i < current.textures.size(); ++i)
							if (current.textures[i].index != NoWorldIndex &&
								(previous.offsets[i*2] != current.offsets[i*2] || previous.offsets[i*2+1] != current.offsets[i*2+1]))
								onlyInvisible = false;
						worldMetrics.invisibleOffsets += onlyInvisible;
					}
				}
				previous = current;
				++sent;
				if (current.kind == WorldKind::Vertex)
					traceVertex("host", current, current.x, current.z);
				else
					traceWallChange("host", current);
			}
		};
		// A busy map can rotate past an occupied flat for several publications.
		// Send the floors players see first within the existing world update budget.
		for (size_t i = 0; i < occupiedCount && sent < UpdatesPerSnapshot; ++i)
		{
			if (occupied[i] < flatStateIndices.size())
				publish(priorWorld[flatStateIndices[occupied[i]]]);
		}
		for (size_t scanned = 0; scanned < priorWorld.size() && sent < UpdatesPerSnapshot; ++scanned)
		{
			WorldState& previous = priorWorld[sendCursor];
			sendCursor = (sendCursor + 1) % priorWorld.size();
			publish(previous);
		}
		if (measureWorld)
		{
			const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
			worldMetrics.microseconds += elapsed;
			worldMetrics.maxMicroseconds = std::max(worldMetrics.maxMicroseconds, static_cast<long long>(elapsed));
			if (++worldMetrics.publications == 30)
			{
				const auto& m = worldMetrics;
				TFE_System::logWrite(LOG_MSG, "Coop",
					"World bandwidth tick=%u scanned=%zu vertices=%zu links=%zu walls=%zu flats=%zu wall_lights=%zu link_structure=%zu textures=%zu offsets=%zu invisible_offsets=%zu mean_us=%lld max_us=%lld",
					tick, m.inspected, m.kinds[size_t(WorldKind::Vertex)], m.kinds[size_t(WorldKind::WallLink)],
					m.kinds[size_t(WorldKind::WallSurface)], m.kinds[size_t(WorldKind::SectorSurface)],
					m.wallLights, m.linkStructure, m.textures, m.offsets, m.invisibleOffsets, m.microseconds / 30, m.maxMicroseconds);
				worldMetrics = {};
			}
		}
	}

	void coopWorldReceive(const WorldState& update)
	{
		const u64 key = (u64(update.kind) << 32) | (u64(update.sector) << 16) | update.index;
		const auto old = pendingWorld.find(key);
		if (old != pendingWorld.end())
			old->second = update;
		else if (pendingWorld.size() < MaxPendingUpdates)
			pendingWorld.emplace(key, update);
	}

	u32 coopWorldVertexSampleTick(const RWall& wall, bool second)
	{
		const auto* point = second ? wall.w1 : wall.w0;
		const auto it = vertexSamples.find(vertexKey(wall.sector->index, s32(point - wall.sector->verticesWS)));
		return it == vertexSamples.end() ? 0 : it->second.tick;
	}

	void coopWorldProjectRider(const RSector* sector, u32 tick, vec3_fixed& position, s32& yaw)
	{
		const auto* anchor = riderAnchor(*sector, position.y);
		if (!anchor)
			return;
		const auto samples = [&](const vec2_fixed* point, vec2_fixed& before)
		{
			const auto it = vertexSamples.find(vertexKey(sector->index, s32(point - sector->verticesWS)));
			before = it == vertexSamples.end() ? *point : it->second.position;
			return it == vertexSamples.end() || it->second.tick == tick ||
				(before.x == point->x && before.z == point->z);
		};
		vec2_fixed first, second;
		if (samples(anchor->w0, first) && samples(anchor->w1, second))
			transformRider(riderFrame(first, second), riderFrame(*anchor->w0, *anchor->w1), position, yaw);
	}

	void coopWorldApply(s32 delta, u32 authorityTick, SecObject* rider, bool motionTrace)
	{
		if (!worldReady || clientSectors.empty())
			return;
		worldTime += delta;
		const auto* anchor = rider && rider->sector ? riderAnchor(*rider->sector, rider->posWS.y) : nullptr;
		const RiderFrame prior = anchor ? riderFrame(*anchor->w0, *anchor->w1) : RiderFrame{};
		for (const auto& entry : pendingWorld)
			applyWorld(entry.second);
		pendingWorld.clear();
		for (auto& [key, sample] : vertexSamples)
		{
			if (!sample.preview)
				continue;
			const u32 index = key >> 16;
			auto& point = s_levelState.sectors[index].verticesWS[u16(key)];
			const vec2_fixed position = advanceMotionSample(sample, point, delta, authorityTick, false);
			if (position.x != point.x || position.z != point.z)
			{
				point = position;
				clientSectors[index].verticesChanged = true;
			}
		}
		for (auto& [index, motion] : flatMotion)
		{
			auto& sector = s_levelState.sectors[index];
			const vec2_fixed floor = advanceMotionSample(motion.floor, sector.floorOffset, delta, authorityTick, true);
			const vec2_fixed ceiling = advanceMotionSample(motion.ceiling, sector.ceilOffset, delta, authorityTick, true);
			if (floor.x != sector.floorOffset.x || floor.z != sector.floorOffset.z ||
				ceiling.x != sector.ceilOffset.x || ceiling.z != sector.ceilOffset.z)
			{
				sector.floorOffset = floor;
				sector.ceilOffset = ceiling;
				sector.dirtyFlags |= SDF_FLAT_OFFSETS;
			}
			if (motionTrace && rider && rider->sector == &sector)
			{
				const auto& sample = motion.floor;
				TFE_System::logWrite(LOG_MSG, "Coop",
					"Motion flat sector=%u snapshot=%u sample=%u elapsed=%d native_time=%u floor_raw=%d,%d floor=%d,%d rate=%d,%d",
					unsigned(index), authorityTick, sample.tick, delta, sample.simulationTime,
					sample.position.x, sample.position.z, floor.x, floor.z, sample.velocity.x, sample.velocity.z);
			}
		}
		for (u32 i = 0; i < s_levelState.sectorCount; ++i)
			rebuildSector(s_levelState.sectors[i], clientSectors[i]);
		if (anchor)
		{
			const auto frame = riderFrame(*anchor->w0, *anchor->w1);
			const auto before = rider->posWS;
			s32 yaw = rider->yaw;
			transformRider(prior, frame, rider->posWS, yaw);
			rider->yaw = angle14_16(yaw);
			if (motionTrace)
			{
				const RSector& sector = *anchor->sector;
				const auto first = vertexSamples.find(vertexKey(sector.index, s32(anchor->w0 - sector.verticesWS)));
				const auto second = vertexSamples.find(vertexKey(sector.index, s32(anchor->w1 - sector.verticesWS)));
				if (first != vertexSamples.end() || second != vertexSamples.end())
				{
					const MotionSample empty{};
					const auto& a = first != vertexSamples.end() ? first->second : empty;
					const auto& b = second != vertexSamples.end() ? second->second : empty;
					TFE_System::logWrite(LOG_MSG, "Coop",
						"Motion rider sector=%d snapshot=%u elapsed=%d sample=%u,%u preview=%d,%d age=%lld,%lld "
						"rates=%d,%d,%d,%d anchor_delta=%d,%d angle_delta=%d rider_delta=%d,%d",
						sector.index, authorityTick, delta, a.tick, b.tick, a.preview, b.preview, worldTime - a.sampleTime,
						worldTime - b.sampleTime, a.velocity.x, a.velocity.z, b.velocity.x, b.velocity.z,
						frame.origin.x - prior.origin.x, frame.origin.z - prior.origin.z, frame.angle - prior.angle,
						rider->posWS.x - before.x, rider->posWS.z - before.z);
				}
			}
		}
	}

}
#endif
