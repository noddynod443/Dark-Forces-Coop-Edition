#pragma once

#include "session.h"

#include <cstddef>
#include <limits>

namespace TFE_Coop::Wire
{
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint16_t ProtocolVersion = 35;
constexpr std::size_t HeaderSize = 4;
constexpr std::size_t DeathmatchScoreSize = 14 + 4 * DeathmatchScore::Seats;
// The largest message is a competitive score with a type and generation prefix.
constexpr std::size_t MaxPayload = DeathmatchScoreSize + 2;
constexpr std::uint16_t InputMask = Use | Jump | Crouch | Run | Fire | SecondaryFire | CancelFire | Slow | EquipmentToggles;

enum class Message : std::uint8_t
{
    KillTotals = 56,
    Hello = 1, Welcome, Roster, Start, Reject, Leave, Ping, Pong, Input, Player, Sector, World, Object, Goals, Sound,
    Transition, Ready, Resume, Present, Finish, PresentSeen, Rejoin, Rejoined, RejoinWait, RejoinSynced, SkipVote, SkipTally,
    LobbyConfig, LobbyMember, LobbyReady, AuthChallenge, AuthProof, PickupNotice, ShotNotice, RejoinReady, RecoveryRequest, RecoveryAnswer, RecoveryState, RallyVote, RallyState, CheatRequest, RestoreWorld, JoinWaiting, JoinActive, DeathmatchScore, TeamChoice, CharacterChoice, MissionFailed, RestartMission, SuicideRequest, ReturnLobby, AppearanceRequest, AppearanceStatus, BriefingDifficultyVote, BriefingDifficultyTally, SecurityCodes = 57, CampaignSecrets = 58
};

enum class FrameResult
{
    Pending, Ready, Invalid
};

struct Frame
{
    Message type;
    Bytes body;
};

class Writer
{
public:
    void u8(std::uint8_t value) { data.push_back(value); }
    void u16(std::uint16_t value)
    {
        u8(static_cast<std::uint8_t>(value >> 8));
        u8(static_cast<std::uint8_t>(value));
    }
    void u32(std::uint32_t value)
    {
        u16(static_cast<std::uint16_t>(value >> 16));
        u16(static_cast<std::uint16_t>(value));
    }

    Bytes data;
};

class Reader
{
public:
    explicit Reader(const Bytes& bytes, std::size_t offset = 0) : data(bytes), next(offset) {}

    std::uint8_t u8() { return data[next++]; }
    std::uint16_t u16()
    {
        const auto high = u8();
        return static_cast<std::uint16_t>(high << 8 | u8());
    }
    std::uint32_t u32()
    {
        const auto high = u16();
        return static_cast<std::uint32_t>(high) << 16 | u16();
    }
    std::int16_t i16()
    {
        const auto value = u16();
        return (value <= std::numeric_limits<std::int16_t>::max()) ? static_cast<std::int16_t>(value)
            : static_cast<std::int16_t>(static_cast<int>(value) - 65536);
    }
    std::int32_t i32()
    {
        const auto value = u32();
        if (value <= std::numeric_limits<std::int32_t>::max())
            return static_cast<std::int32_t>(value);
        return -1 - static_cast<std::int32_t>(std::numeric_limits<std::uint32_t>::max() - value);
    }

private:
    const Bytes& data;
    std::size_t next = 0;
};

// Gameplay frames include the current mission-instance generation.
inline Bytes frame(Message type, const Bytes& body = {}, std::uint8_t generation = 0)
{
    Writer writer;
    writer.u8('T');
    writer.u8('F');
    writer.u16(static_cast<std::uint16_t>(body.size() + 1 + (generation != 0)));
    writer.u8(static_cast<std::uint8_t>(type));
    if (generation)
        writer.u8(generation);
    writer.data.insert(writer.data.end(), body.begin(), body.end());
    return writer.data;
}

inline FrameResult nextFrame(const Bytes& bytes, std::size_t& offset, Frame& packet)
{
    if (offset > bytes.size())
        return FrameResult::Invalid;
    if (bytes.size() - offset < HeaderSize)
        return FrameResult::Pending;
    if (bytes[offset] != 'T' || bytes[offset + 1] != 'F')
        return FrameResult::Invalid;
    const std::size_t length = static_cast<std::size_t>(bytes[offset + 2]) << 8 | bytes[offset + 3];
    if (length == 0 || length > MaxPayload)
        return FrameResult::Invalid;
    if (bytes.size() - offset < HeaderSize + length)
        return FrameResult::Pending;
    const auto type = static_cast<Message>(bytes[offset + HeaderSize]);
    if (type < Message::Hello || type > Message::CampaignSecrets)
        return FrameResult::Invalid;
    packet = {type, Bytes(bytes.begin() + offset + HeaderSize + 1, bytes.begin() + offset + HeaderSize + length)};
    offset += HeaderSize + length;
    return FrameResult::Ready;
}

inline Bytes encode(const DeathmatchScore& state)
{
    Writer writer;
    writer.u16(state.remaining);
    writer.u32(state.winners);
    writer.u8(state.finished);
    for (auto frags : state.frags) writer.u16(static_cast<std::uint16_t>(frags));
    for (auto deaths : state.deaths) writer.u16(deaths);
    for (auto score : state.teamFrags) writer.u16(static_cast<std::uint16_t>(score));
    writer.u8(static_cast<std::uint8_t>(state.plans.phase));
    writer.u8(state.plans.carrier);
    writer.u8(state.plans.secondsToReturn);
    return writer.data;
}

inline bool decode(const Bytes& data, DeathmatchScore& state)
{
    if (data.size() != DeathmatchScoreSize)
        return false;
    Reader reader(data);
    state.remaining = reader.u16();
    state.winners = reader.u32();
    const auto finished = reader.u8();
    state.finished = finished != 0;
    if (finished > 1 || state.remaining > 3600 || (!state.finished && state.winners))
        return false;
    for (auto& frags : state.frags) frags = reader.i16();
    for (auto& deaths : state.deaths) deaths = reader.u16();
    for (auto& score : state.teamFrags) score = reader.i16();
    state.plans.phase = static_cast<PlansPhase>(reader.u8());
    state.plans.carrier = reader.u8();
    state.plans.secondsToReturn = reader.u8();
    return state.plans.phase <= PlansPhase::Dropped &&
        (state.plans.phase == PlansPhase::Carried ? state.plans.carrier < MaxPlayers : state.plans.carrier == NoCarrier) &&
        (state.plans.phase == PlansPhase::Dropped ? state.plans.secondsToReturn <= 120 : state.plans.secondsToReturn == 0);
}

inline Bytes hello(const Compatibility& compatibility)
{
    Writer writer;
    writer.u16(ProtocolVersion);
    writer.u32(compatibility.build);
    writer.data.insert(writer.data.end(), compatibility.gameData.begin(), compatibility.gameData.end());
    return writer.data;
}

inline bool validInput(const PlayerInput& input)
{
    return (input.buttons & ~InputMask) == 0 &&
        (input.weaponRequest == NoWeaponRequest || input.weaponRequest < NativeWeaponCount) &&
        input.weaponCycle >= -WeaponCycleLimit && input.weaponCycle <= WeaponCycleLimit &&
        input.duration <= MaxInputDuration;
}

inline Bytes encode(const PlayerInput& input)
{
    Writer writer;
    writer.u32(input.tick);
    writer.u16(static_cast<std::uint16_t>(input.forward));
    writer.u16(static_cast<std::uint16_t>(input.strafe));
    writer.u16(static_cast<std::uint16_t>(input.turn));
    writer.u16(static_cast<std::uint16_t>(input.look));
    writer.u16(input.buttons);
    writer.u8(input.weaponRequest);
    writer.u8(static_cast<std::uint8_t>(input.weaponCycle + WeaponCycleLimit));
    writer.u16(input.duration);
    writer.u16(input.movementEpoch);
    return writer.data;
}

inline bool decode(const Bytes& bytes, PlayerInput& input)
{
    if (bytes.size() != 20)
        return false;
    Reader reader(bytes);
    input.tick = reader.u32();
    input.forward = reader.i16();
    input.strafe = reader.i16();
    input.turn = reader.i16();
    input.look = reader.i16();
    input.buttons = reader.u16();
    input.weaponRequest = reader.u8();
    input.weaponCycle = static_cast<std::int16_t>(reader.u8()) - WeaponCycleLimit;
    input.duration = reader.u16();
    input.movementEpoch = reader.u16();
    return validInput(input);
}

inline bool validSurfaceMotion(std::int32_t value)
{
    constexpr std::int32_t limit = 8192 * 65536;
    return value >= -limit && value <= limit;
}

inline bool validPlayer(const PlayerState& player)
{
    return player.slot < MaxPlayers && player.weapon < NativeWeaponCount && player.firstPersonFrame < 16 &&
           player.battery >= 0 && player.lives <= 9 && player.weaponLight <= 64 && player.headwaveSpeed <= 48 * 256 &&
           !(player.cheatMovement & ~(CheatFly | CheatNoclip)) &&
           (!(player.flags & RecentShot) || (player.shotSequence && (player.flags & Alive))) &&
           validSurfaceMotion(player.surfaceX) && validSurfaceMotion(player.surfaceZ) &&
           (!(player.flags & (HeadlampOn | GogglesOn | GasmaskOn)) || (player.battery && (player.flags & Alive))) &&
           (!(player.flags & GogglesOn) || (player.flags & HasGoggles)) &&
           (!(player.flags & GasmaskOn) || (player.flags & HasGasmask)) &&
           (!(player.flags & CleatsOn) || (player.flags & HasCleats));
}

constexpr std::size_t LegacyPoseSize = 98;
constexpr std::size_t PlayerStateSize = LegacyPoseSize + 1 + 6 * 2;
static_assert(PlayerStateSize + 2 <= MaxPayload, "player state must fit a mission frame");

inline Bytes encode(const PlayerState& player, bool legacyPose = false)
{
    Writer writer;
    writer.u8(player.slot);
    writer.u32(player.tick);
    writer.u32(static_cast<std::uint32_t>(player.x));
    writer.u32(static_cast<std::uint32_t>(player.y));
    writer.u32(static_cast<std::uint32_t>(player.z));
    writer.u32(static_cast<std::uint32_t>(player.yaw));
    writer.u32(static_cast<std::uint32_t>(player.pitch));
    writer.u32(static_cast<std::uint32_t>(player.velocityX));
    writer.u32(static_cast<std::uint32_t>(player.velocityY));
    writer.u32(static_cast<std::uint32_t>(player.velocityZ));
    writer.u16(player.sector);
    writer.u16(player.health);
    writer.u16(player.shields);
    writer.u16(player.energyAmmo);
    writer.u16(player.weaponAmmo);
    writer.u16(player.weaponSecondaryAmmo);
    writer.u16(player.shotSequence);
    writer.u16(player.flags);
    // Weapon indices use four bits. Checkpoints keep their original representation.
    writer.u8(legacyPose ? player.weapon : std::uint8_t(player.weapon | (player.firstPersonFrame << 4)));
    writer.u8(player.lives);
    writer.u8(player.weaponLight);
    writer.u32(static_cast<std::uint32_t>(player.battery));
    writer.u16(player.headwaveSpeed);
    writer.u32(player.inputAck);
    writer.u32(static_cast<std::uint32_t>(player.momentumX));
    writer.u32(static_cast<std::uint32_t>(player.momentumZ));
    writer.u32(static_cast<std::uint32_t>(player.supportFloor));
    writer.u32(static_cast<std::uint32_t>(player.bodyHeight));
    writer.u16(player.movementEpoch);
    writer.u8(player.jumpHeld ? 1 : 0);
    writer.u32(static_cast<std::uint32_t>(player.surfaceX));
    writer.u32(static_cast<std::uint32_t>(player.surfaceZ));
    writer.u32(player.sceneTick);
    writer.u8(player.cheatMovement);
    if (!legacyPose)
    {
        writer.u8(player.ownedWeapons);
        for (const auto ammo : player.reserveAmmo)
            writer.u16(ammo);
    }
    return writer.data;
}

inline bool decode(const Bytes& bytes, PlayerState& player, bool legacyPose = false)
{
    if (bytes.size() != (legacyPose ? LegacyPoseSize : PlayerStateSize))
        return false;
    Reader reader(bytes);
    player.slot = reader.u8();
    player.tick = reader.u32();
    player.x = reader.i32();
    player.y = reader.i32();
    player.z = reader.i32();
    player.yaw = reader.i32();
    player.pitch = reader.i32();
    player.velocityX = reader.i32();
    player.velocityY = reader.i32();
    player.velocityZ = reader.i32();
    player.sector = reader.u16();
    player.health = reader.u16();
    player.shields = reader.u16();
    player.energyAmmo = reader.u16();
    player.weaponAmmo = reader.u16();
    player.weaponSecondaryAmmo = reader.u16();
    player.shotSequence = reader.u16();
    player.flags = reader.u16();
    const auto weaponView = reader.u8();
    player.weapon = legacyPose ? weaponView : weaponView & 0x0f;
    player.firstPersonFrame = legacyPose ? 0 : weaponView >> 4;
    player.lives = reader.u8();
    player.weaponLight = reader.u8();
    player.battery = reader.i32();
    player.headwaveSpeed = reader.u16();
    player.inputAck = reader.u32();
    player.momentumX = reader.i32();
    player.momentumZ = reader.i32();
    player.supportFloor = reader.i32();
    player.bodyHeight = reader.i32();
    player.movementEpoch = reader.u16();
    const auto jumpHeld = reader.u8();
    player.jumpHeld = jumpHeld != 0;
    player.surfaceX = reader.i32();
    player.surfaceZ = reader.i32();
    player.sceneTick = reader.u32();
    player.cheatMovement = reader.u8();
    player.ownedWeapons = 0;
    player.reserveAmmo = {};
    if (!legacyPose)
    {
        player.ownedWeapons = reader.u8();
        for (auto& ammo : player.reserveAmmo)
            ammo = reader.u16();
    }
    return jumpHeld <= 1 && !(player.ownedWeapons & 0x80) && validPlayer(player) &&
        (!legacyPose || player.slot < MaxCampaignPlayers);
}

inline bool validSector(const SectorState& sector)
{
    // Leave headroom for native signed fixed-point geometry arithmetic.
    constexpr std::int32_t heightLimit = 8192 * 65536;
    const auto validHeight = [](std::int32_t height) { return height >= -heightLimit && height <= heightLimit; };
    // The native lights message swaps a signed fixed-point value with the
    // original sector's flags3. Its value need not fall inside the displayed
    // light range. Keep room for the renderer to add half before rounding.
    constexpr std::int32_t ambientLimit = std::numeric_limits<std::int32_t>::max() - 32768;
    for (const auto motion : sector.surfaceMotion)
        if (!validSurfaceMotion(motion))
            return false;
    return sector.index != 0xffff && validHeight(sector.floor) && validHeight(sector.ceiling) &&
           validHeight(sector.secondHeight) && sector.ambient <= ambientLimit;
}

inline Bytes encode(const SectorState& sector)
{
    Writer writer;
    writer.u32(sector.tick);
    writer.u16(sector.index);
    writer.u32(static_cast<std::uint32_t>(sector.floor));
    writer.u32(static_cast<std::uint32_t>(sector.ceiling));
    writer.u32(static_cast<std::uint32_t>(sector.secondHeight));
    writer.u32(static_cast<std::uint32_t>(sector.ambient));
    for (const auto value : sector.surfaceMotion)
        writer.u32(static_cast<std::uint32_t>(value));
    return writer.data;
}

inline bool decode(const Bytes& bytes, SectorState& sector)
{
    if (bytes.size() != 38)
        return false;
    Reader reader(bytes);
    sector.tick = reader.u32();
    sector.index = reader.u16();
    sector.floor = reader.i32();
    sector.ceiling = reader.i32();
    sector.secondHeight = reader.i32();
    sector.ambient = reader.i32();
    for (auto& value : sector.surfaceMotion)
        value = reader.i32();
    return validSector(sector);
}

inline std::size_t worldBodySize(WorldKind kind)
{
    switch (kind)
    {
        case WorldKind::Vertex: return 17;
        case WorldKind::WallLink: return 0; // The control byte determines the body length.
        case WorldKind::WallSurface: return 57;
        case WorldKind::SectorSurface: return 37;
    }
    return 0;
}

inline bool validWorld(const WorldState& world)
{
    if (world.sector == NoWorldIndex || world.index == NoWorldIndex)
        return false;

    switch (world.kind)
    {
        case WorldKind::Vertex:
        {
            // Keep deltas and the native direction calculation in fixed-point range.
            constexpr std::int32_t coordinateLimit = 8192 * 65536;
            return world.x >= -coordinateLimit && world.x <= coordinateLimit &&
                   world.z >= -coordinateLimit && world.z <= coordinateLimit;
        }
        case WorldKind::WallLink:
            return (world.adjacentSector == NoWorldIndex) == (world.mirrorWall == NoWorldIndex) &&
                   world.wallLight >= -256 * 65536 && world.wallLight <= 256 * 65536;
        case WorldKind::WallSurface:
        case WorldKind::SectorSurface:
        {
            const bool flat = world.kind == WorldKind::SectorSurface;
            if (flat && world.index != 0)
                return false;
            for (std::size_t i = 0; i < (flat ? 2u : 4u); ++i)
            {
                const auto& texture = world.textures[i];
                if ((flat || texture.index >= UnmappedWorldTexture) && texture.frame != NoWorldIndex)
                    return false;
            }
            return true;
        }
    }
    return false;
}

constexpr std::uint8_t WallHasAdjoin = 0x40;
constexpr std::uint8_t WallWideLight = 0x80;
constexpr std::array<std::size_t, 4> WallFlagWidths{0, 1, 2, 4};

inline void writeWallLink(Writer& writer, const WorldState& world)
{
    // INF wall-light effects update complete links even when their flags and adjoins
    // remain constant. Make each record self-contained and omit unused upper bytes.
    std::uint8_t control = 0;
    if (world.adjacentSector != NoWorldIndex || world.mirrorWall != NoWorldIndex)
        control |= WallHasAdjoin;
    if (world.wallLight < -0x800000 || world.wallLight >= 0x800000)
        control |= WallWideLight;
    for (std::size_t i = 0; i < world.wallFlags.size(); ++i)
    {
        const auto value = world.wallFlags[i];
        const auto width = !value ? 0u : value <= 0xff ? 1u : value <= 0xffff ? 2u : 3u;
        control |= static_cast<std::uint8_t>(width << (i * 2));
    }
    writer.u8(control);
    if (control & WallHasAdjoin)
    {
        writer.u16(world.adjacentSector);
        writer.u16(world.mirrorWall);
    }
    for (std::size_t i = 0; i < world.wallFlags.size(); ++i)
    {
        const auto value = world.wallFlags[i];
        switch ((control >> (i * 2)) & 3)
        {
            case 1: writer.u8(static_cast<std::uint8_t>(value)); break;
            case 2: writer.u16(static_cast<std::uint16_t>(value)); break;
            case 3: writer.u32(value); break;
        }
    }
    const auto light = static_cast<std::uint32_t>(world.wallLight);
    if (control & WallWideLight)
        writer.u32(light);
    else
    {
        writer.u8(static_cast<std::uint8_t>(light >> 16));
        writer.u16(static_cast<std::uint16_t>(light));
    }
}

inline bool readWallLink(const Bytes& bytes, Reader& reader, WorldState& world)
{
    constexpr std::size_t prefix = 10; // Common record header plus the wall control byte.
    if (bytes.size() < prefix)
        return false;
    const auto control = reader.u8();
    std::size_t expected = prefix + ((control & WallHasAdjoin) ? 4 : 0) + ((control & WallWideLight) ? 4 : 3);
    for (std::size_t i = 0; i < world.wallFlags.size(); ++i)
        expected += WallFlagWidths[(control >> (i * 2)) & 3];
    if (bytes.size() != expected)
        return false;

    if (control & WallHasAdjoin)
    {
        world.adjacentSector = reader.u16();
        world.mirrorWall = reader.u16();
    }
    for (std::size_t i = 0; i < world.wallFlags.size(); ++i)
    {
        switch ((control >> (i * 2)) & 3)
        {
            case 1: world.wallFlags[i] = reader.u8(); break;
            case 2: world.wallFlags[i] = reader.u16(); break;
            case 3: world.wallFlags[i] = reader.u32(); break;
        }
    }
    if (control & WallWideLight)
        world.wallLight = reader.i32();
    else
    {
        const auto high = std::int32_t(reader.u8());
        const auto low = reader.u16();
        world.wallLight = ((high < 0x80 ? high : high - 0x100) * 65536) + low;
    }
    return validWorld(world);
}

inline Bytes encode(const WorldState& world)
{
    Writer writer;
    writer.u32(world.tick);
    writer.u16(world.sector);
    writer.u16(world.index);
    writer.u8(static_cast<std::uint8_t>(world.kind));
    switch (world.kind)
    {
        case WorldKind::Vertex:
            writer.u32(static_cast<std::uint32_t>(world.x));
            writer.u32(static_cast<std::uint32_t>(world.z));
            break;
        case WorldKind::WallLink:
            writeWallLink(writer, world);
            break;
        case WorldKind::WallSurface:
        case WorldKind::SectorSurface:
        {
            const std::size_t count = world.kind == WorldKind::SectorSurface ? 2u : 4u;
            for (std::size_t i = 0; i < count; ++i)
            {
                writer.u16(world.textures[i].index);
                writer.u16(world.textures[i].frame);
                writer.u32(static_cast<std::uint32_t>(world.offsets[i * 2]));
                writer.u32(static_cast<std::uint32_t>(world.offsets[i * 2 + 1]));
            }
            if (world.kind == WorldKind::SectorSurface)
                writer.u32(world.simulationTime);
            break;
        }
    }
    return writer.data;
}

inline bool decode(const Bytes& bytes, WorldState& world)
{
    if (bytes.size() < 9)
        return false;
    Reader reader(bytes);
    world = {};
    world.tick = reader.u32();
    world.sector = reader.u16();
    world.index = reader.u16();
    world.kind = static_cast<WorldKind>(reader.u8());
    if (world.kind == WorldKind::WallLink)
        return readWallLink(bytes, reader, world);
    if (bytes.size() != worldBodySize(world.kind))
        return false;

    switch (world.kind)
    {
        case WorldKind::Vertex:
            world.x = reader.i32();
            world.z = reader.i32();
            break;
        case WorldKind::WallLink:
            return false;
        case WorldKind::WallSurface:
        case WorldKind::SectorSurface:
        {
            const std::size_t count = world.kind == WorldKind::SectorSurface ? 2u : 4u;
            for (std::size_t i = 0; i < count; ++i)
            {
                world.textures[i].index = reader.u16();
                world.textures[i].frame = reader.u16();
                world.offsets[i * 2] = reader.i32();
                world.offsets[i * 2 + 1] = reader.i32();
            }
            if (world.kind == WorldKind::SectorSurface)
                world.simulationTime = reader.u32();
            break;
        }
    }
    return validWorld(world);
}

inline bool validObject(const ObjectState& object)
{
    if (!object.id || object.kind > ObjectKind::Hidden)
        return false;
    if (object.kind == ObjectKind::Removed || object.kind == ObjectKind::Hidden)
        return true;

    constexpr std::int32_t coordinateLimit = 8192 * 65536;
    const auto validCoordinate = [](std::int32_t value) { return value >= -coordinateLimit && value <= coordinateLimit; };
    constexpr std::uint16_t objectMask = ObjectFullbright | ObjectActor | ObjectProjectile | ObjectPickup |
        ObjectCorpse | ObjectStartup | ObjectAttack | ObjectPain;
    if (object.sector == 0xffff || object.animation >= 32 || object.frame >= 32 || object.assetPool >= 2 ||
        object.health < -1 || ((object.flags & ~objectMask) && !(object.flags & ObjectPickup)) ||
        !validCoordinate(object.x) || !validCoordinate(object.y) || !validCoordinate(object.z) ||
        object.collisionWidth < 0 || object.collisionWidth > coordinateLimit ||
        object.collisionHeight < 0 || object.collisionHeight > coordinateLimit ||
        ((object.collisionWidth != 0 || object.collisionHeight != 0) &&
         (!(object.flags & ObjectActor) || (object.flags & ObjectPickup))))
        return false;

    const char* suffix = object.kind == ObjectKind::Sprite ? "WAX" : object.kind == ObjectKind::Model ? "3DO" : "FME";
    const std::size_t capacity = object.resource.size();
    std::size_t dot = 0;
    for (; dot < capacity && object.resource[dot] != '.'; ++dot)
    {
        const char c = object.resource[dot];
        if (!(c >= '0' && c <= '9') && !(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') && c != '_' && c != '-')
            return false;
    }
    if (!dot || dot + 4 >= capacity)
        return false;
    for (std::size_t i = 0; i < 3; ++i)
    {
        char c = object.resource[dot + 1 + i];
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
        if (c != suffix[i])
            return false;
    }
    for (std::size_t i = dot + 4; i < capacity; ++i)
        if (object.resource[i])
            return false;
    return true;
}

inline Bytes encode(const ObjectState& object)
{
    Writer writer;
    writer.u32(object.id);
    writer.u32(object.tick);
    writer.u8(static_cast<std::uint8_t>(object.kind));
    if (object.kind != ObjectKind::Removed && object.kind != ObjectKind::Hidden)
    {
        writer.u32(static_cast<std::uint32_t>(object.x));
        writer.u32(static_cast<std::uint32_t>(object.y));
        writer.u32(static_cast<std::uint32_t>(object.z));
        writer.u16(object.sector);
        writer.u16(object.flags);
        writer.u16(static_cast<std::uint16_t>(object.health));
        writer.u8(object.assetPool);
        writer.u32(static_cast<std::uint32_t>(object.collisionWidth));
        writer.u32(static_cast<std::uint32_t>(object.collisionHeight));
        for (char c : object.resource)
            writer.u8(static_cast<std::uint8_t>(c));
        if (object.kind == ObjectKind::Model)
        {
            for (std::int16_t component : object.modelTransform)
                writer.u16(static_cast<std::uint16_t>(component));
        }
        else
        {
            writer.u16(static_cast<std::uint16_t>(object.yaw));
            writer.u16(static_cast<std::uint16_t>(object.pitch));
            writer.u16(static_cast<std::uint16_t>(object.roll));
            writer.u8(object.animation);
            writer.u8(object.frame);
        }
    }
    return writer.data;
}

inline bool decode(const Bytes& bytes, ObjectState& object)
{
    if (bytes.size() != 9 && bytes.size() != 60 && bytes.size() != 70)
        return false;
    Reader reader(bytes);
    object = {};
    object.id = reader.u32();
    object.tick = reader.u32();
    object.kind = static_cast<ObjectKind>(reader.u8());
    if (object.kind == ObjectKind::Removed || object.kind == ObjectKind::Hidden)
        return bytes.size() == 9 && validObject(object);
    if (bytes.size() != (object.kind == ObjectKind::Model ? 70u : 60u))
        return false;
    object.x = reader.i32();
    object.y = reader.i32();
    object.z = reader.i32();
    object.sector = reader.u16();
    object.flags = reader.u16();
    object.health = reader.i16();
    object.assetPool = reader.u8();
    object.collisionWidth = reader.i32();
    object.collisionHeight = reader.i32();
    for (char& c : object.resource)
        c = static_cast<char>(reader.u8());
    if (object.kind == ObjectKind::Model)
    {
        for (std::int16_t& component : object.modelTransform)
            component = reader.i16();
    }
    else
    {
        object.yaw = reader.i16();
        object.pitch = reader.i16();
        object.roll = reader.i16();
        object.animation = reader.u8();
        object.frame = reader.u8();
    }
    return validObject(object);
}

inline bool decodeGoals(const Bytes& bytes, std::uint32_t& flags)
{
    if (bytes.size() != 4)
        return false;
    Reader reader(bytes);
    flags = reader.u32();
    return true;
}

inline bool validSound(const SoundState& sound)
{
    constexpr std::int32_t coordinateLimit = 8192 * 65536;
    const auto validCoordinate = [](std::int32_t value) { return value >= -coordinateLimit && value <= coordinateLimit; };
    if (!validCoordinate(sound.x) || !validCoordinate(sound.y) || !validCoordinate(sound.z))
        return false;
    std::size_t dot = 0;
    for (; dot < sound.resource.size() && sound.resource[dot] != '.'; ++dot)
    {
        const char c = sound.resource[dot];
        if (!(c >= '0' && c <= '9') && !(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') && c != '_' && c != '-')
            return false;
    }
    if (!dot || dot + 4 >= sound.resource.size())
        return false;
    constexpr char suffix[] = "VOC";
    for (std::size_t i = 0; i < 3; ++i)
    {
        char c = sound.resource[dot + 1 + i];
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
        if (c != suffix[i])
            return false;
    }
    for (std::size_t i = dot + 4; i < sound.resource.size(); ++i)
        if (sound.resource[i])
            return false;
    return true;
}

inline Bytes encode(const SoundState& sound)
{
    Writer writer;
    writer.u32(static_cast<std::uint32_t>(sound.x));
    writer.u32(static_cast<std::uint32_t>(sound.y));
    writer.u32(static_cast<std::uint32_t>(sound.z));
    for (char c : sound.resource)
        writer.u8(static_cast<std::uint8_t>(c));
    writer.u8(sound.dialogue);
    return writer.data;
}

inline bool decode(const Bytes& bytes, SoundState& sound)
{
    if (bytes.size() != 26 || bytes.back() > 1)
        return false;
    Reader reader(bytes);
    sound.x = reader.i32();
    sound.y = reader.i32();
    sound.z = reader.i32();
    for (char& c : sound.resource)
        c = static_cast<char>(reader.u8());
    sound.dialogue = reader.u8() != 0;
    return validSound(sound);
}
}
