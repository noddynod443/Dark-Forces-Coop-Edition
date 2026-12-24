#pragma once

#include "deathmatch.h"

#include <array>
#include <iosfwd>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace TFE_Coop
{
constexpr std::uint8_t UnassignedSlot = 255;
constexpr std::uint8_t LastCampaignMission = 14;
constexpr std::uint8_t NoWeaponRequest = 255;
constexpr std::uint8_t NativeWeaponCount = 10;

struct Endpoint
{
    std::string address = "127.0.0.1";
    std::uint16_t port = 23415;
};

struct LanOffer
{
    Endpoint endpoint;
    std::string serverName;
    GameMode mode = GameMode::Campaign;
    std::uint16_t protocol = 0;
    std::uint8_t players = 0;
    std::uint8_t capacity = 0;
    bool password = false;
    bool running = false;
    bool compatible = false;
};

class LanBrowser
{
public:
    LanBrowser();
    ~LanBrowser();
    LanBrowser(const LanBrowser&) = delete;
    LanBrowser& operator=(const LanBrowser&) = delete;

    bool refresh(std::string& error, bool localMachineOnly = false);
    void poll();
    void stop();
    bool scanning() const;
    const std::vector<LanOffer>& offers() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

inline constexpr std::uint32_t CustomMapBuild = 0x01224205u;

struct Compatibility
{
    std::uint32_t build = 0;
    std::array<std::uint8_t, 32> gameData{};
};

struct Timeouts
{
    std::chrono::milliseconds handshake{5000};
    std::chrono::milliseconds idle{10000};
    std::chrono::milliseconds heartbeat{2000};
    std::chrono::milliseconds reconnect{120000};
};

struct SessionStats
{
    std::uint64_t sentBytes = 0;
    std::uint64_t receivedBytes = 0;
    std::uint64_t peakQueuedBytes = 0;
    std::uint64_t playerPackets = 0;
    std::uint64_t supersededSnapshots = 0;
    std::uint64_t queueOverflows = 0;
    std::uint64_t worldPackets = 0;
    std::uint64_t objectPackets = 0;
};

struct NetworkTiming
{
    int roundTripMs = -1;
    int averageMs = -1;
    int variationMs = -1;
};

struct LinkStats
{
    std::uint8_t slot = 0;
    std::uint64_t sentBytes = 0;
    std::uint64_t receivedBytes = 0;
    std::uint64_t blockedWrites = 0;
    std::size_t queuedBytes = 0;
    std::size_t peakQueuedBytes = 0;
    std::int64_t receiveAgeMs = 0;
    int roundTripMs = -1;
    int pingSendQueueMs = -1;
    std::size_t deferredRecords = 0;
};

enum class SessionStatus : std::uint8_t
{
    Stopped, Connecting, Lobby, Running, Transitioning, Finishing, Failed, Reconnecting, Failing
};

enum class PresentationAdvance : std::uint8_t
{
    Playback, Continued, VoteSkip, HostSkip
};

enum class Presentation : std::uint8_t
{
    None, Prologue, Debrief, Arrival, Briefing, Launch, Ending, Done
};

enum class DisconnectReason : std::uint8_t
{
    None, HostStopped, PeerClosed, Timeout, ProtocolError, Incompatible, Full, AlreadyPlaying, TransportError,
    WrongPassword, VersionMismatch, NameInUse, LobbyRequired, HostUnavailable, ReconnectExpired,
    ReconnectRejected, ReconnectMissionChanged, CheckpointTicketRequired,
    CampaignLoading, JoinWorldUnavailable, VoluntaryLeave, PlayerRemoved,
    CooperativeIdentityRequired, JoinGameRequired
};

struct TransportFailure
{
    const char* operation;
    int socketError;
    DisconnectReason reason;
    SessionStatus state;
    std::uint8_t peer, mission;
    std::size_t queuedBytes;
    std::uint64_t blockedWrites;
    std::uint32_t acknowledgedInput;
    std::int64_t receiveAgeMs;
    const char* description;
};
using TransportDiagnosticSink = void (*)(const TransportFailure&);
void setTransportDiagnosticSink(TransportDiagnosticSink sink);

constexpr std::size_t MaxPlayerName = 24;
constexpr std::size_t MaxServerName = 32;
constexpr std::size_t MaxLobbyPassword = 128;

enum class ResourceMode : std::uint8_t { Original, Balanced, Generous, Respawning };
constexpr auto DefaultResourceMode = ResourceMode::Balanced;

enum class LivesMode : std::uint8_t { Unlimited, ThreeLives };
enum class DeathRespawn : std::uint8_t { NearestLivingTeammate, MissionStart };
constexpr std::int32_t InitialCampaignLives = 3;

enum class Character : std::uint8_t { Auto, Kyle, Rebel, Stormtrooper, Commando, Officer, Jan };

enum class UniformColor : std::uint8_t { Green, Orange, Red, Blue, Yellow, Purple, Silver };

constexpr bool uniformAllowed(UniformColor color, Character character, GameMode mode)
{
    return color == UniformColor::Green || (color <= UniformColor::Silver && mode == GameMode::Campaign &&
        (character == Character::Auto || character == Character::Kyle || character == Character::Rebel ||
         character == Character::Jan));
}

constexpr bool characterAllowed(Character character, GameMode mode, Team team)
{
    if (character == Character::Auto)
        return true;
    if (character > Character::Jan)
        return false;
    const bool rebel = character == Character::Kyle || character == Character::Rebel || character == Character::Jan;
    if (mode == GameMode::Campaign)
        return rebel;
    return !teamMode(mode) || (team == Team::Rebels && rebel) || (team == Team::Imperials && !rebel);
}

constexpr Character defaultCharacter(std::uint8_t slot, GameMode mode, Team team)
{
    if (teamMode(mode))
        return team == Team::Imperials ? Character::Stormtrooper : Character::Rebel;
    return slot ? Character::Rebel : Character::Kyle;
}

struct LobbySettings
{
    std::string serverName = "Dark Forces Co-op";
    std::uint8_t mission = 1;
    std::uint8_t difficulty = 1;
    std::uint8_t capacity = MaxCampaignPlayers;
    bool allowCheats = false;
    bool friendlyFire = false;
    bool showPresentation = true;
    bool allowRecovery = true;
    bool allowRunningJoins = false;
    bool randomizeSecurityCodes = false;
    bool enemyFriendlyFire = true;
    ResourceMode resourceMode = DefaultResourceMode;
    LivesMode lives = LivesMode::Unlimited;
    DeathRespawn deathRespawn = DeathRespawn::NearestLivingTeammate;
    GameMode mode = GameMode::Campaign;
    DeathmatchSettings deathmatch{};
    bool competitiveFriendlyFire = false;
    bool competitiveCrouchAnimations = true;
};

struct LobbyPlayer
{
    std::string name;
    bool ready = false;
    int pingMs = -1;
    Team team = Team::Auto;
    Character character = Character::Auto;
    UniformColor uniform = UniformColor::Green;
    bool bot = false;
    Character assignedCharacter = Character::Auto;
};

using CampaignKillTotals = std::array<std::uint16_t, MaxCampaignPlayers>;

constexpr std::uint16_t NoSecurityCode = 0xffff;
using SecurityCodeState = std::array<std::uint16_t, 7>;

enum class EventKind : std::uint8_t
{
    PeerJoined, PeerLeft, SessionStarted, Rejected, Disconnected, InputReceived, PlayerReceived, SectorReceived,
    WorldReceived, ObjectReceived, GoalsReceived, SoundReceived, PickupReceived, ShotReceived, MissionChanged, MissionResumed,
    ReconnectStarted, PeerReconnected, ReconnectCompleted, AdmissionCompleted,
    DeathmatchScoreReceived,
    RecoveryRequested, RecoveryAnswered, RecoveryUpdated, RallyVoted, RallyUpdated, CheatRequested,
    MissionFailed, SuicideRequested, AppearanceChanged, CampaignKillsReceived, SecurityCodesReceived, CampaignSecretsReceived
};

enum InputButton : std::uint16_t
{
    Use = 1, Jump = 2, Crouch = 4, Run = 8, Fire = 16, SecondaryFire = 32, CancelFire = 64,
    Slow = 256, ToggleHeadlamp = 512,
    ToggleGoggles = 1024, ToggleGasmask = 2048, ToggleCleats = 4096
};
constexpr std::int16_t WeaponCycleLimit = 8;
constexpr std::uint16_t EquipmentToggles = ToggleHeadlamp | ToggleGoggles | ToggleGasmask | ToggleCleats;

enum class CheatAction : std::uint8_t
{
    God, Fly, Noclip, Ammo, Weapons, Keys, Supplies, Supercharge, FreezeEnemies, Teleport
};

struct CheatRequest
{
    CheatAction action = CheatAction::God;
    std::int32_t x = 0, z = 0, layer = 0;
};

enum CheatMovement : std::uint8_t { CheatFly = 1, CheatNoclip = 2 };

struct PlayerInput
{
    std::uint32_t tick = 0;
    std::int16_t forward = 0;
    std::int16_t strafe = 0;
    std::int16_t turn = 0;
    std::int16_t look = 0;
    std::uint16_t buttons = 0;
    std::uint8_t weaponRequest = NoWeaponRequest;
    std::int16_t weaponCycle = 0;
    std::uint16_t duration = 0; // 16.16 seconds, limited to 50 ms.
    std::uint16_t movementEpoch = 0;
};
constexpr std::uint16_t MaxInputDuration = 65536 / 20;

enum PlayerFlag : std::uint16_t
{
    Alive = 1, Walking = 2, Firing = 4, InPain = 8, Crouched = 16, RecentShot = 32, Grounded = 64,
    SuperchargeActive = 128, HeadlampOn = 256,
    HasGoggles = 512, HasGasmask = 1024, HasCleats = 2048,
    GogglesOn = 4096, GasmaskOn = 8192, CleatsOn = 16384, SuperchargeHud = 32768
};

struct PlayerState
{
    std::uint8_t slot = UnassignedSlot;
    std::uint32_t tick = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
    std::int32_t yaw = 0;
    std::int32_t pitch = 0;
    std::int32_t velocityX = 0;
    std::int32_t velocityY = 0;
    std::int32_t velocityZ = 0;
    std::uint16_t sector = 0xffff;
    std::uint16_t health = 0;
    std::uint16_t shields = 0;
    std::uint16_t energyAmmo = 0;
    std::uint16_t weaponAmmo = 0;
    std::uint16_t weaponSecondaryAmmo = 0;
    std::uint16_t shotSequence = 0;
    std::uint16_t flags = 0;
    std::uint8_t weapon = 0;
    std::uint8_t firstPersonFrame = 0;
    std::uint8_t lives = 3;
    std::uint8_t weaponLight = 0;
    std::int32_t battery = 0;
    std::uint16_t headwaveSpeed = 0; // Native horizontal speed in units of 1/256.
    std::uint32_t inputAck = 0;
    std::int32_t momentumX = 0;
    std::int32_t momentumZ = 0;
    std::int32_t supportFloor = 0;
    std::int32_t bodyHeight = 0;
    std::uint16_t movementEpoch = 0;
    bool jumpHeld = false;
    std::uint8_t cheatMovement = 0;
    std::int32_t surfaceX = 0;
    std::int32_t surfaceZ = 0;
    std::uint32_t sceneTick = 0;
    std::uint8_t ownedWeapons = 0;
    std::array<std::uint16_t, 6> reserveAmmo{};
};

struct SectorState
{
    std::uint32_t tick = 0;
    std::uint16_t index = 0xffff;
    std::int32_t floor = 0;
    std::int32_t ceiling = 0;
    std::int32_t secondHeight = 0;
    std::int32_t ambient = 0;
    std::array<std::int32_t, 4> surfaceMotion{};
};

enum class WorldKind : std::uint8_t
{
    Vertex = 1, WallLink, WallSurface, SectorSurface
};

constexpr std::uint16_t NoWorldIndex = 0xffff;
constexpr std::uint16_t UnmappedWorldTexture = 0xfffe;

struct WorldTexture
{
    std::uint16_t index = NoWorldIndex;
    std::uint16_t frame = NoWorldIndex;

    bool operator==(const WorldTexture& other) const { return index == other.index && frame == other.frame; }
};

// A mission-local record. The two indices address the immutable native level layout.
struct WorldState
{
    std::uint32_t tick = 0;
    std::uint16_t sector = NoWorldIndex;
    std::uint16_t index = 0;
    WorldKind kind = WorldKind::Vertex;
    std::int32_t x = 0;
    std::int32_t z = 0;
    std::uint32_t simulationTime = 0;
    std::uint16_t adjacentSector = NoWorldIndex;
    std::uint16_t mirrorWall = NoWorldIndex;
    std::array<std::uint32_t, 3> wallFlags{};
    std::int32_t wallLight = 0;
    std::array<WorldTexture, 4> textures{};
    std::array<std::int32_t, 8> offsets{};
};

enum class ObjectKind : std::uint8_t
{
    Removed, Sprite, Model, Frame, Hidden
};

enum ObjectStateFlag : std::uint16_t
{
    ObjectFullbright = 1, ObjectActor = 2, ObjectProjectile = 4, ObjectPickup = 8,
    ObjectCorpse = 16, ObjectStartup = 32, ObjectAttack = 64, ObjectPain = 128
};

// An ID stays attached to a single allocation over the lifetime of a mission.
// Resource names identify native local assets. Game content does not travel on the wire.
struct ObjectState
{
    std::uint32_t id = 0;
    std::uint32_t tick = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
    std::uint16_t sector = 0xffff;
    std::int16_t yaw = 0;
    std::int16_t pitch = 0;
    std::int16_t roll = 0;
    std::uint16_t flags = 0;
    std::int16_t health = -1;
    ObjectKind kind = ObjectKind::Removed;
    std::uint8_t animation = 0;
    std::uint8_t frame = 0;
    std::uint8_t assetPool = 0;
    std::array<char, 16> resource{};
    std::array<std::int16_t, 9> modelTransform{};
    std::int32_t collisionWidth = 0;
    std::int32_t collisionHeight = 0;
};

struct SoundState
{
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
    std::array<char, 13> resource{};
    bool dialogue = false;
};

struct ShotNotice
{
    std::uint32_t input = 0;
    std::uint8_t weapon = 0;
    bool secondary = false;
    bool supercharged = false;
};

enum class RecoveryOutcome : std::uint8_t { Pending, Completed, Declined, Expired, Unavailable };

struct RecoveryState
{
    std::uint32_t id = 0;
    std::uint8_t requester = UnassignedSlot;
    std::uint8_t subject = UnassignedSlot;
    std::uint8_t destination = UnassignedSlot;
    std::uint8_t approved = 0;
    RecoveryOutcome outcome = RecoveryOutcome::Pending;
};

struct RallyState
{
    std::uint16_t sector = 0xffff;
    std::uint8_t required = 0;
    std::uint8_t gathered = 0;
    std::uint8_t votes = 0;
    std::uint8_t living = 0;
    std::uint8_t noVotes = 0;
    bool majority = false;
    std::uint8_t countdown = 0;

    static unsigned count(std::uint8_t slots)
    {
        unsigned total = 0;
        for (; slots; slots &= slots - 1)
            ++total;
        return total;
    }
    unsigned threshold() const { return majority ? count(required) / 2 + 1 : count(required); }
    std::uint8_t voters() const { return majority ? required : std::uint8_t(gathered | (required & ~living)); }
    void refresh(std::uint8_t connected, std::uint8_t alive, std::uint8_t present, bool timeExpired)
    {
        // Dead players keep their session slots and can vote after respawning.
        // Only the connected living roster can approve this extraction.
        living = alive & connected;
        required = living;
        gathered = present & living;
        majority = majority || (timeExpired && gathered != living);
        votes &= voters();
        noVotes &= voters();
    }
    bool cast(std::uint8_t slot, bool yes)
    {
        const auto bit = std::uint8_t(playerBit(slot) & playersMask(MaxCampaignPlayers));
        if (!(voters() & bit) || ((yes ? votes : noVotes) & bit))
            return false;
        (yes ? noVotes : votes) &= ~bit;
        (yes ? votes : noVotes) |= bit;
        return true;
    }
    bool passed() const
    {
        return gathered && (majority || gathered == living) && count(votes) >= threshold();
    }
    bool offsiteApproved() const
    {
        return majority && !gathered && count(votes) >= threshold();
    }
};

struct Event
{
    EventKind kind;
    std::uint8_t slot = UnassignedSlot;
    std::uint8_t mission = 0;
    DisconnectReason reason = DisconnectReason::None;
    PlayerInput input{};
    PlayerState player{};
    SectorState sector{};
    ObjectState object{};
    WorldState world{};
    std::uint32_t goalFlags = 0;
    SecurityCodeState securityCodes{};
    SoundState sound{};
    std::uint16_t pickupMessage = 0;
    ShotNotice shot{};
    CheatRequest cheat{};
    RecoveryState recovery{};
    RallyState rally{};
    DeathmatchScore deathmatch{};
    CampaignKillTotals campaignKills{};
    std::uint16_t campaignSecrets = 0;
    bool foundSecret = false;
    bool approved = false;
};

struct SavedSeat
{
    std::string name;
    std::array<std::uint8_t, 16> credential{};
    Character character = Character::Auto;
    UniformColor uniform = UniformColor::Green;
    Character assignedCharacter = Character::Auto;
};

struct RejoinTicket
{
    Endpoint endpoint;
    std::array<std::uint8_t, 16> credential{};
    std::uint8_t slot = UnassignedSlot;
    std::uint8_t mission = 0;
    std::string name;
};

// One session is owned and polled by one thread. All addresses are literal IPv4.
// A player host occupies slot zero. A dedicated authority leaves all slots available to participants.
class Session
{
public:
    explicit Session(Timeouts timeouts = {});
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    bool host(const Endpoint& endpoint, const Compatibility& compatibility, std::uint8_t slots, std::string& error,
              GameMode mode = GameMode::Campaign, bool dedicated = false);
    bool join(const Endpoint& endpoint, const Compatibility& compatibility, std::string& error);
    bool hostLobby(const Endpoint& endpoint, const Compatibility& compatibility, const LobbySettings& settings,
                   const std::string& playerName, const std::string& password, std::string& error, bool dedicated = false);
    bool joinLobby(const Endpoint& endpoint, const Compatibility& compatibility, const std::string& playerName,
                   const std::string& password, std::string& error, Character preferred = Character::Auto,
                   UniformColor preferredUniform = UniformColor::Green, bool chooseActiveAppearance = false,
                   const RejoinTicket* preferredSeat = nullptr);
    bool manualLobby() const;
    bool setLanAdvertised(bool enabled, std::string& error);
    bool lanAdvertised() const;
    const LobbySettings& lobbySettings() const;
    std::uint16_t lobbyRevision() const;
    const LobbyPlayer& lobbyPlayer(std::uint8_t slot) const;
    bool updateLobby(const LobbySettings& settings);
    bool setLobbyReady(bool ready);
    bool canStartLobby() const;
    bool startLobby();
    bool returnToLobby();
    bool beginAppearanceSelection();
    bool confirmAppearanceSelection(Character character, UniformColor uniform);
    bool selectingAppearance() const;
    bool appearancePending() const;
    PlayerMask activeMembership() const;
    bool start(std::uint8_t mission, std::uint8_t difficulty = 1, bool presentation = false,
               ResourceMode resources = DefaultResourceMode, bool allowCheats = false, bool restore = false);
    bool advanceMission();
    // Dedicated competitive authority only. Keeps the connected roster and loads a fresh match.
    bool restartCompetitiveMatch(std::uint8_t mission, std::optional<bool> crouchAnimations = std::nullopt);
    bool failMission();
    bool restartFailedMission();
    bool restartingMission() const;
    bool finishCampaign();
    bool setPresentation(Presentation step, std::uint8_t difficulty, std::uint16_t film = 0,
                         PresentationAdvance advance = PresentationAdvance::Playback);
    bool voteToSkip(bool briefingConfirmation = false);
    std::uint8_t skipVotes() const;
    bool voteBriefingDifficulty(std::uint8_t skill);
    std::array<std::uint8_t, 3> briefingDifficultyCounts() const;
    std::optional<std::uint8_t> agreedBriefingDifficulty() const;
    std::uint8_t presentationSequence() const;
    std::uint16_t presentationFilm() const;
    PresentationAdvance presentationAdvance() const;
    bool presentationSeen(bool finished = false);
    bool presentationFinished() const;
    // Host-only scene seed, installed before it signals mission readiness.
    // Guests receive it through the load barrier before they can submit input.
    bool stageMissionRestore(const std::vector<SectorState>& sectors, const std::vector<WorldState>& world,
                             const std::vector<ObjectState>& objects, const std::vector<PlayerState>& poses,
                             std::uint32_t goals);
    bool missionReady();
    bool resumeGuest(const RejoinTicket& ticket, const Compatibility& compatibility, std::string& error,
                     bool frontEndAttempt = false);
    bool rejoinTicket(RejoinTicket& ticket) const;
    bool waitingToJoinMission() const;
    bool choosingActiveAppearance() const;
    bool confirmActiveAppearance();
    void allowRunningJoins(bool enabled);
    bool configureCampaignRules(LivesMode mode, DeathRespawn respawn);
    bool configureDeathmatch(DeathmatchSettings settings, GameMode mode = GameMode::Deathmatch, bool friendlyFire = false);
    bool configureTeamPattern(const std::array<Team, MaxPlayers>& pattern);
    bool setLobbyTeam(Team team);
    // Host-only. Changes fill free seats without displacing human players.
    bool setLobbyBots(std::uint8_t rebels, std::uint8_t imperials);
    bool setBotPopulation(std::uint8_t rebels, std::uint8_t imperials);
    bool addBots(std::uint8_t count, Team faction, Character model = Character::Auto);
    bool removeBot(std::uint8_t slot);
    bool setLobbyBotModel(std::uint8_t slot, Character model);
    PlayerMask pendingAdmissionSlots() const;
    PlayerMask removablePlayers() const;
    // Authority only. Removes a connected or reserved participant and revokes their seat.
    bool removePlayer(std::uint8_t slot);
    PlayerMask bots() const;
    bool setLobbyCharacter(Character character);
    bool setLobbyAppearance(Character character, UniformColor uniform);
    bool lobbyCharacterLocked() const;
    std::array<Team, MaxPlayers> teams() const;
    bool publishDeathmatchScore(const DeathmatchScore& score);
    bool savedSeat(std::uint8_t slot, SavedSeat& seat) const;
    bool reserveCheckpointParty(std::uint8_t mission, const std::array<SavedSeat, MaxCampaignPlayers>& party);
    bool retryConnection(); // Re-establish the current mission's connection using its slot credential.
    void poll();
    void stop();

    bool submitInput(const PlayerInput& input);
    bool publishPlayer(const PlayerState& player);
    bool publishSector(const SectorState& sector);
    bool publishObject(const ObjectState& object);
    bool publishWorld(const WorldState& world);
    bool publishGoals(std::uint32_t flags);
    bool publishCampaignKills(const CampaignKillTotals& totals);
    bool publishSecurityCodes(const SecurityCodeState& codes);
    bool publishCampaignSecrets(std::uint16_t found);
    bool notifyCampaignSecret(std::uint8_t discoverer, std::uint16_t found);
    bool publishSound(const SoundState& sound, std::uint8_t exceptSlot = UnassignedSlot);
    bool notifyPickup(std::uint8_t slot, std::uint16_t message);
    bool notifyLocalSound(std::uint8_t slot, const std::array<char, 13>& resource);
    bool confirmShot(std::uint8_t slot, const ShotNotice& shot);
    bool requestCheat(const CheatRequest& request);
    bool requestRecovery(std::uint8_t subject, std::uint8_t destination);
    bool requestSuicide();
    bool answerRecovery(std::uint32_t id, bool accept);
    bool publishRecovery(const RecoveryState& state);
    bool voteRally(bool yes = true);
    bool publishRally(const RallyState& state);
    std::vector<Event> takeEvents();

    SessionStatus status() const;
    bool isHost() const;
    bool dedicatedAuthority() const;
    std::uint8_t localSlot() const;
    PlayerMask membership() const;
    PlayerMask reservedSlots() const;
    bool restoringConnection() const;
    std::uint8_t mission() const;
    std::uint8_t missionGeneration() const;
    bool startingFreshMission() const;
    std::uint8_t difficulty() const;
    bool showsPresentation() const;
    Presentation presentation() const;
    std::uint16_t boundPort() const;
    SessionStats stats() const;
    NetworkTiming networkTiming() const;
    std::vector<LinkStats> linkStats() const;
    const std::string& error() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

bool archiveSha256(std::istream& input, std::array<std::uint8_t, 32>& digest);
const char* describe(DisconnectReason reason);
}
