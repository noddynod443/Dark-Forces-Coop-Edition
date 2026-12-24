#include "coopRuntime.h"
#include "coopDedicated.h"
#include "coopManagedServer.h"
#include <TFE_Asset/directionalSprites.h>
#ifdef _WIN32
#include "../../../../session/dedicated_admin.h"
#include "coopCheckpoint.h"
#include "coopInteractionProbe.h"
#include "../hitEffect.h"
#include "coopObjects.h"
#include "coopPickupProbe.h"
#include "coopWorld.h"
#include "../Actor/animTables.h"
#include "../pickup.h"
#include "../sound.h"
#include "../agent.h"
#include "../automap.h"
#include "../cheats.h"
#include "../mission.h"
#include "../hud.h"
#include "../player.h"
#include "../playerCollision.h"
#include "../weaponFireFunc.h"
#include <TFE_Asset/modelAsset_jedi.h>
#include <TFE_Asset/spriteAsset_Jedi.h>
#include <TFE_Audio/audioSystem.h>
#include <TFE_FileSystem/paths.h>
#include <TFE_Input/inputMapping.h>
#include <TFE_Input/input.h>
#include <TFE_FrontEndUI/coopMenu.h>
#include <TFE_Jedi/Collision/collision.h>
#include <TFE_Jedi/IMuse/imuse.h>
#include <TFE_Jedi/InfSystem/infSystem.h>
#include <TFE_Jedi/InfSystem/message.h>
#include <TFE_Jedi/InfSystem/infTypesInternal.h>
#include <TFE_Jedi/Level/levelData.h>
#include <TFE_Jedi/Level/level.h>
#include <TFE_Jedi/Level/rwall.h>
#include <TFE_Jedi/Level/rtexture.h>
#include <TFE_Jedi/Memory/allocator.h>
#include <TFE_Jedi/Renderer/jediRenderer.h>
#include <TFE_Settings/settings.h>
#include <TFE_RenderBackend/renderBackend.h>
#include <TFE_System/system.h>
#include "../../../../session/session.h"

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

#include <algorithm>
#include <utility>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <random>
#include <string>

namespace TFE_Jedi
{
	extern s32 s_drawnObjCount;
	extern SecObject* s_drawnObj[];
}

namespace TFE_DarkForces
{
	extern u8* s_lightSourceRamp;

	namespace
	{
		using namespace TFE_Coop;
		using Clock = std::chrono::steady_clock;
		SecObject* dedicatedMarker = nullptr;
		bool dedicatedOpeningPlacement = false;
		u8 dedicatedOpeningDrop = UnassignedSlot;
		std::string readyAs;
		u16 localReadyRevision = 0;
		bool dedicatedLobbyHeld = false;
		u32 dedicatedAdminSerial = 0;
		bool dedicatedAdminInitialized = false;
		Clock::time_point nextDedicatedAdminPoll{};
		Clock::time_point dedicatedMatchEnded{};
		std::size_t dedicatedRotationNext = 0;
		constexpr fixed16_16 StandHeight = 0x5cccc;
		constexpr fixed16_16 CrouchHeight = PLAYER_COOP_MIN_EYE_HEIGHT;
		constexpr fixed16_16 Radius = 0x1cccc;
		constexpr s32 YawMask = 16383;
		constexpr s32 PitchLimit = 2047;
		constexpr auto NetworkInterval = std::chrono::milliseconds(33);
		constexpr fixed16_16 MovementBudgetLimit = ONE_16 / 8;
		constexpr fixed16_16 PredictionTimeLimit = ONE_16 * 2 / 5;
		constexpr size_t PredictionHistoryLimit = 96;
		constexpr Tick AvatarShotTicks = TICKS_PER_SECOND / 12;

		struct BotNavigation
		{
			s32 sector = -1;
			s32 previousSector = -1;
			s32 objectiveSector = -1;
			s32 objectiveFrom = -1;
			s32 objectiveWall = -1;
			s32 fixtureTarget = -1;
			Tick objectiveRepathAt = 0;
			s32 routeSector = -1;
			s32 routeWall = -1;
			Tick routeProgressAt = 0;
			Tick nextUseAt = 0;
			Tick nextControlSearch = 0;
			Tick discoveryDeadline = 0;
			s32 discoveryRoom = -1;
			s32 discoveryWall = -1;
			s32 discoveryDestination = -1;
			s32 failedSector = -1;
			s32 failedWall = -1;
			Tick retryAt = 0;
			fixed16_16 routeDistance = INT32_MAX;
			s32 wall = -1;
			u32 routeCursor = 0;
			u8 target = UnassignedSlot;
			u8 escort = UnassignedSlot;
			Tick senseAt = 0;
			Tick repathAt = 0;
		};

		struct Player
		{
			SecObject* body = nullptr;
			Tick avatarAnimationStart = 0;
			std::optional<Tick> avatarShotAt;
			u16 avatarShotSequence = 0;
			u8 avatarWeapon = 255;
			s32 avatarAction = -1;
			s32 avatarDrawPose = -1;
			u32 previousAvatarView = 0;
			u32 avatarViewCapture = 0;
			u64 avatarPoseCapture = 0;
			PlayerInfo inventory{};
			std::optional<PlayerInfo> confiscatedInventory;
			CoopEquipment equipment{};
			PlayerInput input{};
			BotNavigation bot;
			std::deque<PlayerInput> commands;
			fixed16_16 movementBudget = MovementBudgetLimit;
			Clock::time_point firstQueuedAt{};
			Clock::time_point nextInputReport{};
			Clock::time_point nextInputWarning{};
			u32 inputAck = 0;
			u16 movementEpoch = 0;
			bool requireInputEpoch = false;
			u32 reconciledTick = 0;
			bool predictionReady = false;
			fixed16_16 predictionTime = 0;
			vec3_fixed cameraError{};
			Clock::time_point correctionTime{};
			Clock::time_point lastLargeCorrection{};
			vec3_fixed velocity{};
			vec2_fixed momentum{};
			vec2_fixed surfaceVelocity{};
			fixed16_16 surfaceTicks = 0;
			fixed16_16 fallDistance = 0;
			fixed16_16 landingSpeed = 0;
			fixed16_16 landingImpact = 0;
			fixed16_16 landingEyeHeight = 0;
			fixed16_16 headwaveTarget = 0;
			Tick reviveTick = 0;
			bool respawnAtEntrance = false;
			fixed16_16 floor = 0;
			bool grounded = true;
			bool jumped = false;
			bool crouched = false;
			bool used = false;
			bool moved = false;
			bool againstProbeWall = false;
			CoopWeaponFireState weaponFire;
			bool fireHeld = false;
			bool godMode = false;
			u8 cheatMovement = 0;
			Clock::time_point nextCheat{};
			Tick shotStarted = 0;
			bool shotSupercharged = false;
			s32 shotWeapon = -1;
			u16 shotSequence = 0;
			Clock::time_point damagedAt{};
			bool spawnedOnce = false;
			bool drawn = false;
			u32 sampledTick = 0;
			u32 movementSampledTick = 0;
			bool hasSnapshot = false;
			bool appliedSnapshot = false;
			CoopDeathView deathView{};
			PlayerState snapshot{};
			vec3_fixed presentationOrigin{};
			s32 presentationYaw = 0;
			s32 presentationPitch = 0;
			Clock::time_point snapshotReceived{};
			Clock::time_point receivedAt{};
			Clock::time_point lastInput{};
			Clock::time_point nextSpawnAttempt{};
		};

		std::unique_ptr<Session> session;
		std::optional<JBool> preCheatAi;
		bool configuredHost = false;
		bool allowActiveJoins = false;
		bool advertiseLan = false;
		std::optional<DeathmatchSettings> requestedDeathmatch;
		GameMode requestedMode = GameMode::Campaign;
		std::optional<std::array<Team, MaxPlayers>> requestedTeams;
		std::optional<std::array<u8, 2>> requestedBots;
		bool requestedTeamFriendlyFire = false;
		Deathmatch deathmatch;
		NeutralPlans neutralPlans;
		JediWax* plansWax = nullptr;
		SecObject* plansObject = nullptr;
		u32 plansClock = 0;
		RSector* rebelBase = nullptr;
		RSector* imperialBase = nullptr;
		RSector* plansCenter = nullptr;
		DeathmatchScore replicaDeathmatch;
		CampaignKillTotals campaignKills{};
		bool campaignKillsPending = false;
		enum class PlansCue : u8 { Key, Complete, Bonus, Locked };
		SoundEffectId plansAnnouncement = 0;
		std::array<SoundSourceId, 4> plansCues{};
		bool plansVerdictPending = false;
		Clock::time_point deathmatchStart{};
		std::mt19937 competitiveSpawnRandom;
		std::array<bool, MaxPlayers> joiningPlayers{};
		bool frontEndOwned = false;
		std::string frontEndRequest;
		bool preserveLobbyOnGameExit = false;
		bool automaticProbe = false;
		bool skipPresentation = false;
		bool presentationProbe = false;
		bool reconnectProbe = false;
		bool reconnectProbeStarted = false;
		std::optional<u32> reconnectLastPoseTick;
		bool equipmentProbe = false;
		s32 equipmentProbeSector = -1;
		u32 equipmentProbeClientTick = 0;
		u32 equipmentProbeMaskTick = 0;
		u16 equipmentProbeProtectedHealth = 0;
		u8 equipmentProbeStep = 0;
		u8 requestedDifficulty = 1;
		bool requestedCheats = false;
		ResourceMode requestedResources = DefaultResourceMode;
		bool resourceAudit = false;
		u32 resourceProbeCommand = 0;
		bool worldProbe = false;
		bool worldCheckpointCaptureProbe = false;
		bool worldCheckpointInspectProbe = false;
		bool worldCheckpointRestoreProbe = false;
		enum class WorldSaveRequest { None, Manual, LastDeparture };
		WorldSaveRequest worldCheckpointRequest = WorldSaveRequest::None;
		WorldSaveRequest worldCheckpointCapture = WorldSaveRequest::None;
		std::string worldCheckpointNotice;
		bool worldCheckpointPrimed = false;
		bool worldCheckpointApplying = false;
		std::optional<CoopWorldCheckpoint> pendingWorldRestore;
		std::vector<WorldState> restoreGeometryBaseline;
		std::vector<SectorState> restorePlaneBaseline;
		s32 restoreEntranceSector = -1;
		bool objectProbe = false;
		bool combatProbe = false;
		bool combatProbePlaced = false;
		bool respawnProbe = false;
		bool respawnReplicaDead = false;
		Clock::time_point respawnProbeMoveUntil{};
		bool hostRespawnProbe = false;
		bool hostRespawnProbeStaged = false;
		bool hostRespawnProbeSawDeath = false;
		bool hostRespawnProbeReported = false;
		Clock::time_point pairDeathProbeAt{};
		bool pairDeathProbeObserved = false;
		bool pairDeathProbeRevived = false;
		u8 headlampProbePhase = 0;
		fixed16_16 headlampProbeStartBattery = 0;
		bool pickupProbe = false;
		bool pickupProbePlaced = false;
		bool jabbaProbe = false;
		bool confiscateNewPlayers = false;
		CoopActorProbe actorProbe = CoopActorProbe::None;
		bool actorProbePlaced = false;
		bool arsenalProbe = false;
		bool arsenalProbeGranted = false;
		bool campaignProbe = false;
		bool dedicatedRooftopProbe = false;
		bool rallyProbe = false;
		u32 rallyProbeCommand = 0;
		const char* rallyProbeCapture = nullptr;
		Clock::time_point rallyProbeCaptureAt{};
		bool campaignProbeHostFire = false;
		CoopInteractionKind interactionProbe = CoopInteractionKind::None;
		bool probeWorldSent = false;
		bool probeHostForward = false;
		bool movementProbe = false;
		bool movementProbePlaced = false;
		bool movementProbeJump = false;
		bool movementTapProbe = false;
		bool motionTrace = false;
		bool motionDetail = false;
		bool feedbackTrace = false;
		bool feedbackFixture = false;
		bool lifeFixtureProtect = false;
		u32 feedbackFixtureSerial = 0;
		bool briefingFixtureMouseDown = false;
		s32 ledgeProbeSlot = -1;
		s32 ledgeProbeSector = 0;
		s32 ledgeProbeWall = 0;
		unsigned ledgeProbeStyle = 0;
		bool ledgeProbePlaced = false;
		Clock::time_point ledgeProbeStart{};
		bool weaponPickupProbe = false;
		bool weaponPickupProbeSawRifle = false;
		bool redKeyProbe = false;
		bool lifePickupProbe = false;
		bool roomLightProbe = false;
		bool remoteLampProbe = false;
		u8 lampProbeCaptures = 0;
		u8 lampProbeMask = 0;
		Clock::time_point lampProbeMaskSince{};
		bool fallProbe = false;
		bool sewerProbe = false;
		bool conveyorProbe = false;
		bool recoveryProbe = false;
		std::optional<JBool> environmentProbeAi;
		u32 environmentStage = 0;
		u32 environmentReported = 0;
		u32 recoveryAnswered = 0;
		std::array<s32, 2> eyeFrames{-1, -1};
		u8 eyeCaptures = 0;
		vec3_fixed sewerHostStart{};
		vec3_fixed sewerGuestStart{};
		bool probeHostLampStarted = false;
		bool probeHostLampEnded = false;
		bool lightProbePlaced = false;
		int lightProbeCapture = 0;
		unsigned flashProbeFrames = 0;
		Clock::time_point lightProbeGuestFire{};
		Clock::time_point lightProbeLastFlash{};
		RWall* movementProbeWall = nullptr;
		bool missionLoaded = false;
		s32 activeMission = 0;
		bool networkFailed = false;
		u8 requestedMission = 1;
		u8 requiredPlayers = 2;
		std::array<Player, MaxPlayers> players;
		std::array<std::optional<PlayerInfo>, MaxPlayers> carriedInventory;
		std::array<std::optional<s32>, MaxPlayers> carriedLives;
		std::array<std::optional<PlayerInfo>, MaxCampaignPlayers> missionEntryInventory;
		u8 loadedGeneration = 0;
		u8 spectatorSlot = UnassignedSlot;
		std::optional<Clock::time_point> retryAt;
		std::optional<Compatibility> checkpointIdentity;
		std::optional<CoopCheckpoint> pendingCheckpoint;
		std::optional<CoopCheckpoint> entryCheckpoint;
		JediModel* playerModel = nullptr;
		JediWax* playerWax = nullptr;
		JediWax* imperialWax = nullptr;
		JediWax* officerWax = nullptr;
		std::string directionProbeTarget;
		bool directionProbeDiagonal = false;
		std::unique_ptr<Session> createCoopSession()
		{
			setTransportDiagnosticSink([](const TransportFailure& failure)
			{
				if (!TFE_System::multiplayerDiagnosticLogActive())
					return;
				static int previousError = 0;
				static const char* previousOperation = nullptr;
				static auto previousRetry = Clock::time_point{};
				const auto now = Clock::now();
				if (failure.state == SessionStatus::Reconnecting && failure.socketError == previousError &&
					previousOperation && !std::strcmp(previousOperation, failure.operation) &&
					now - previousRetry < std::chrono::seconds(10))
					return;
				previousError = failure.socketError;
				previousOperation = failure.operation;
				previousRetry = now;
				const auto utc = std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::system_clock::now().time_since_epoch()).count();
				TFE_System::logWrite(LOG_MSG, "Coop",
					"Transport utc_ms=%lld op=%s wsa=%d peer=%u mission=%u state=%u reason=%s queue=%llu blocked=%llu ack=%u rx_age_ms=%lld error=%s",
					static_cast<long long>(utc), failure.operation, failure.socketError, unsigned(failure.peer),
					unsigned(failure.mission), unsigned(failure.state), describe(failure.reason),
					static_cast<unsigned long long>(failure.queuedBytes), static_cast<unsigned long long>(failure.blockedWrites),
					failure.acknowledgedInput, static_cast<long long>(failure.receiveAgeMs), failure.description);
			});
			return std::make_unique<Session>();
		}

		vec3_fixed startingPosition{};
		RSector* startingSector = nullptr;
		angle14_16 startingYaw = 0;
		Clock::time_point missionStart{};
		Clock::time_point nextPacket{};
		Clock::time_point nextPerfSample{};
		struct DiagnosticInput { u32 sequence = 0; Clock::time_point sent{}; };
		std::array<DiagnosticInput, 512> diagnosticInputs;
		u32 diagnosticAcknowledged = 0;
		s64 diagnosticAckMs = -1;
		u32 diagnosticProjectiles = 0;
		u32 diagnosticProjectileUpdates = 0;
		Clock::time_point lastProbeFrame{};
		s64 probeFrameTime = 0, probeFrameMax = 0;
		s32 publishedCampaignSecrets = -1;
		u32 probeFrameCount = 0;
		Clock::time_point cueWindow{};
		s32 cuesSent = 0;
		u32 publishTick = 0;
		u32 hostSimulationTime = 0;
		u32 sendTick = 0;
		fixed16_16 localWaveSpeed = 0;
		std::vector<SectorState> publishedSectors;
		std::map<u16, SectorState> receivedSectors;
		struct ReplicaPlanes
		{
			SectorState sample;
			std::array<fixed16_16, 3> velocity{};
			fixed16_16 age = 0;
		};
		std::map<u16, ReplicaPlanes> replicaPlanes;
		struct RoomLight
		{
			RSector* sector;
			fixed16_16 ambient;
			s32 lamp;
		};
		std::vector<RoomLight> roomLights;
		std::vector<std::array<vec2_fixed, 2>> replicaSurfaceMotion;
		struct Recovery
		{
			RecoveryState state;
			Clock::time_point expires;
		};
		std::array<std::optional<Recovery>, MaxPlayers> recoveryRequests;
		std::array<Clock::time_point, MaxPlayers> recoveryRateLimit;
		u32 nextRecoveryId = 0;
		std::map<const void*, RSector*> extractionSources;
		RallyState rally;
		bool rallyActive = false;
		bool rallyStaged = false;
		Clock::time_point rallyStarted{};
		std::optional<Clock::time_point> rallyDeadline;
		std::optional<Tick> animationStart;
		Tick animationElapsed = 0;
		std::vector<SoundState> receivedSounds;
		std::vector<u16> pickupNotices;
		std::array<std::array<std::optional<Tick>, 6>, MaxCampaignPlayers> lastKeyNotice{};
		std::vector<ShotNotice> shotNotices;

		struct PredictedShot
		{
			ShotNotice shot;
			s32 ammo;
		};
		struct LocalWeaponFeedback
		{
			struct CommandTime { u32 input = 0; Tick tick = 0; };
			CoopWeaponFireState timing;
			std::deque<PredictedShot> pending;
			std::array<CommandTime, PredictionHistoryLimit> commandTimes{};
			std::optional<ShotNotice> visible;
			std::optional<u32> switchInput;
			std::optional<Tick> switchStarted;
			Tick started = 0;
			u16 sequence = 0;
			bool waitForRelease = true;
		};
		LocalWeaponFeedback localWeapon;
        std::optional<u32> publishedGoals;
        SecurityCodeState securityCodes{};
        bool securityCodesReady = false;
        bool securityCodesPublished = false;
		std::optional<u32> receivedGoals;
		struct DetachedPlayer
		{
			PlayerInfo inventory;
			CoopEquipment equipment;
			std::optional<PlayerInfo> confiscatedInventory;
			Tick reviveTick;
			PlayerState pose;
		};
		std::array<std::optional<DetachedPlayer>, MaxPlayers> detachedPlayers;
		s32 nextSectorIndex = 0;
		s32 probeDoorIndex = -1;
		s32 probeLiftIndex = -1;
		constexpr s32 CombatProbeSector = 166;

		bool executeCampaignSuicide(u8 slot);

		void logCampaignInventory(const char* phase, u8 slot, const PlayerInfo& inventory)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Campaign inventory phase=%s mission=%d slot=%d weapon=%d energy=%d",
				phase, activeMission, slot, inventory.curWeapon, inventory.ammoEnergy);
		}

		void logPerformance(Clock::time_point now)
		{
			const SessionStats stats = session->stats();
			const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - missionStart).count();
			TFE_System::logWrite(LOG_MSG, "Coop", "CoopPerf role=%s tx_bytes=%llu rx_bytes=%llu peak_queue_bytes=%llu player_packets=%llu world_packets=%llu object_packets=%llu snapshots=%u elapsed_ms=%lld superseded=%llu overflows=%llu",
				configuredHost ? "host" : "join", static_cast<unsigned long long>(stats.sentBytes),
				static_cast<unsigned long long>(stats.receivedBytes), static_cast<unsigned long long>(stats.peakQueuedBytes),
				static_cast<unsigned long long>(stats.playerPackets), static_cast<unsigned long long>(stats.worldPackets),
				static_cast<unsigned long long>(stats.objectPackets), configuredHost ? publishTick : sendTick, elapsed,
				static_cast<unsigned long long>(stats.supersededSnapshots), static_cast<unsigned long long>(stats.queueOverflows));
			if (motionTrace)
			{
				const auto time = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
				for (const auto& link : session->linkStats())
				{
					TFE_System::logWrite(LOG_MSG, "Coop",
						"CoopLink us=%lld local=%u peer=%u snapshot=%u input=%u ack=%u tx_bytes=%llu rx_bytes=%llu queue_bytes=%zu peak_queue_bytes=%zu blocked_writes=%llu rx_age_ms=%lld ping_ms=%d ping_send_queue_ms=%d",
						time, unsigned(session->localSlot()), unsigned(link.slot),
						configuredHost ? publishTick : players[session->localSlot()].snapshot.tick,
						configuredHost ? 0u : sendTick,
						configuredHost ? players[link.slot].inputAck : players[session->localSlot()].snapshot.inputAck,
						static_cast<unsigned long long>(link.sentBytes), static_cast<unsigned long long>(link.receivedBytes),
						link.queuedBytes, link.peakQueuedBytes, static_cast<unsigned long long>(link.blockedWrites), link.receiveAgeMs,
						link.roundTripMs, link.pingSendQueueMs);
				}
			}
			if (probeFrameCount)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "CoopFrame role=%s count=%u mean_us=%lld max_us=%lld",
					configuredHost ? "host" : "join", probeFrameCount, probeFrameTime / probeFrameCount, probeFrameMax);
			}
		}

		s32 bounded(s32 value, s32 lower, s32 upper)
		{
			return std::max(lower, std::min(value, upper));
		}

		bool integerOption(const std::string& value, unsigned maximum, unsigned& number)
		{
			if (value.empty() || value.size() > 5 || value.find_first_not_of("0123456789") != std::string::npos)
			{
				return false;
			}
			number = unsigned(std::strtoul(value.c_str(), nullptr, 10));
			return number >= 1 && number <= maximum;
		}

		bool endpointOption(const char* value, Endpoint& endpoint)
		{
			const std::string argument(value);
			const auto delimiter = argument.find(':');
			if (delimiter == 0 || delimiter == std::string::npos)
			{
				return false;
			}
			unsigned port = 0;
			if (!integerOption(argument.substr(delimiter + 1), 65535, port))
			{
				return false;
			}
			endpoint.address = argument.substr(0, delimiter);
			endpoint.port = u16(port);
			return true;
		}

		// These two shipped archives differ only in the paired named sector in SEWERS.LEV and SEWERS.INF.
		constexpr std::array<u8, 32> ClassicDarkDigest = {
			0x3f, 0xf0, 0xef, 0xca, 0x4f, 0xb5, 0xce, 0x82, 0xb2, 0xe0, 0x2b, 0xbf, 0x1e, 0xf3, 0xfc, 0x42,
			0x46, 0xf1, 0xec, 0xce, 0x56, 0x25, 0x95, 0x9f, 0x5e, 0x72, 0x9f, 0x80, 0xa0, 0x57, 0x6c, 0x1b
		};
		constexpr std::array<u8, 32> RemasterDarkDigest = {
			0xaa, 0x41, 0x66, 0x11, 0xa4, 0xb5, 0x0e, 0xc3, 0xc2, 0x32, 0x25, 0xc4, 0x4b, 0x08, 0xfe, 0x72,
			0xbd, 0x16, 0x76, 0xa7, 0x98, 0xb0, 0x83, 0x55, 0xdb, 0x6f, 0x70, 0x16, 0xab, 0xda, 0x6e, 0x5c
		};

		constexpr const char* CustomMapName = "COOPMAP";
		constexpr const char* CustomMapFiles[] = {"COOPMAP.LEV", "COOPMAP.O", "COOPMAP.INF", "COOPMAP.GOL"};
		using CustomMapDigest = std::array<u8, 32>;
		std::optional<CustomMapDigest> customMapIdentity;
		std::string selectedCustomMap;

		void customMapPath(const char* filename, char (&path)[TFE_MAX_PATH])
		{
			const auto relative = selectedCustomMap.empty() ? std::string("CoopCustom/") + filename :
				"CoopMaps/" + selectedCustomMap + "/" + filename;
			TFE_Paths::appendPath(PATH_PROGRAM, relative.c_str(), path);
		}

		bool readCustomMap(std::optional<CustomMapDigest>& identity)
		{
			identity.reset();
			if (selectedCustomMap == "-")
				return true;
			char path[TFE_MAX_PATH];
			customMapPath(CustomMapFiles[0], path);
			std::error_code error;
			const bool exists = std::filesystem::exists(path, error);
			if (!exists)
			{
				if (!selectedCustomMap.empty())
					TFE_System::logWrite(LOG_ERROR, "Coop", "The selected map '%s' is missing COOPMAP.LEV", selectedCustomMap.c_str());
				return !error && selectedCustomMap.empty();
			}
			CustomMapDigest digest{};
			for (size_t index = 0; index < std::size(CustomMapFiles); ++index)
			{
				customMapPath(CustomMapFiles[index], path);
				std::ifstream file(path, std::ios::binary);
				CustomMapDigest member{};
				if (!file || !archiveSha256(file, member))
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Cannot read custom map member %s", CustomMapFiles[index]);
					return false;
				}
				std::copy_n(member.begin(), 8, digest.begin() + index * 8);
			}
			identity = digest;
			return true;
		}

		bool approvedDarkArchive(std::ifstream& file)
		{
			file.clear();
			file.seekg(0);
			std::array<u8, 32> digest{};
			return file && archiveSha256(file, digest) && (digest == ClassicDarkDigest || digest == RemasterDarkDigest);
		}

		// Keep the original archive fingerprints for save validation. The two audited
		// archives share an identity only when negotiating a multiplayer session.
		bool fingerprint(Compatibility& compatibility, Compatibility* network = nullptr)
		{
			const char* archives[] = { "DARK.GOB", "SOUNDS.GOB", "SPRITES.GOB", "TEXTURES.GOB" };
			compatibility.build = 0x01224204u;
			char path[TFE_MAX_PATH];
			std::array<char, 16384> bytes;
			bool useSharedDarkIdentity = false;
			for (size_t i = 0; i < 4; ++i)
			{
				TFE_Paths::appendPath(PATH_SOURCE_DATA, archives[i], path);
				std::ifstream file(path, std::ios::binary);
				if (!file)
				{
					return false;
				}
				u64 value = 14695981039346656037ull;
				while (file.read(bytes.data(), bytes.size()) || file.gcount())
				{
					for (std::streamsize n = 0; n < file.gcount(); ++n)
					{
						value = (value ^ u8(bytes[size_t(n)])) * 1099511628211ull;
					}
				}
				if (!file.eof() || file.bad())
				{
					return false;
				}
				for (size_t b = 0; b < 8; ++b)
				{
					compatibility.gameData[i * 8 + b] = u8(value >> ((7 - b) * 8));
				}
				if (network && i == 0)
					useSharedDarkIdentity = approvedDarkArchive(file);
			}
			if (network)
			{
				*network = compatibility;
				if (useSharedDarkIdentity)
					std::copy_n(ClassicDarkDigest.begin(), 8, network->gameData.begin());
			}
			std::optional<CustomMapDigest> custom;
			if (!readCustomMap(custom) || (!network && session && custom != customMapIdentity))
				return false;
			if (network)
				customMapIdentity = custom;
			if (custom)
			{
				compatibility.build = CustomMapBuild;
				if (network)
					network->build = CustomMapBuild;
				for (size_t b = 0; b < custom->size(); ++b)
				{
					compatibility.gameData[b] ^= (*custom)[b];
					if (network)
						network->gameData[b] ^= (*custom)[b];
				}
			}
			return true;
		}

		void setSector(SecObject* object, RSector* sector)
		{
			if (object->sector != sector)
			{
				sector_removeObjectDirect(object);
				sector_addObjectDirect(sector, object);
			}
		}

		void removePlayer(Player& player)
		{
			if (player.body)
			{
				sector_removeObjectDirect(player.body);
				freeObject(player.body);
			}
			player = {};
		}

		bool spawnClear(RSector* sector, fixed16_16 x, fixed16_16 y, fixed16_16 z,
			fixed16_16 rejoinHeight = 0, const SecObject* ignored = nullptr, bool traceRejoin = false)
		{
			if (!sector_pointInsideDF(sector, x, z))
			{
				if (traceRejoin)
					TFE_System::logWrite(LOG_MSG, "Coop", "Reconnect position outside saved sector=%d x=%d z=%d", sector->index, x, z);
				return false;
			}
			const double worldX = fixed16ToFloat(x);
			const double worldZ = fixed16ToFloat(z);
			for (s32 i = 0; i < sector->wallCount; ++i)
			{
				const RWall& wall = sector->walls[i];
				if (rejoinHeight && wall.nextSector && !(wall.flags3 & WF3_SOLID_WALL))
				{
					fixed16_16 floor, ceiling;
					sector_getObjFloorAndCeilHeight(wall.nextSector, y, &floor, &ceiling);
					if (s64(y) - rejoinHeight > ceiling && y <= floor)
						continue;
				}
				const double ax = fixed16ToFloat(wall.w0->x), az = fixed16ToFloat(wall.w0->z);
				const double dx = fixed16ToFloat(wall.w1->x) - ax, dz = fixed16ToFloat(wall.w1->z) - az;
				const double span = dx * dx + dz * dz;
				const double along = span ? std::max(0.0, std::min(1.0, ((worldX - ax)*dx + (worldZ - az)*dz) / span)) : 0.0;
				const double sx = worldX - (ax + dx * along), sz = worldZ - (az + dz * along);
				if (sx*sx + sz*sz < 2.0 * 2.0)
				{
					if (traceRejoin)
						TFE_System::logWrite(LOG_MSG, "Coop", "Reconnect position obstructed sector=%d wall=%d", sector->index, wall.id);
					return false;
				}
			}
			for (s32 i = 0; i < sector->objectCapacity; ++i)
			{
				const SecObject* other = sector->objectList[i];
				if (!other || other == ignored || other->worldWidth <= 0 || (other->entityFlags & ETFLAG_PICKUP))
				{
					continue;
				}
				const s64 distanceX = std::abs(s64(x) - other->posWS.x), distanceZ = std::abs(s64(z) - other->posWS.z);
				const s64 width = s64(Radius) + other->worldWidth;
				if (distanceX < width && distanceZ < width &&
					y > s64(other->posWS.y) - other->worldHeight && s64(y) - (rejoinHeight ? rejoinHeight : StandHeight) < other->posWS.y)
				{
					if (traceRejoin)
						TFE_System::logWrite(LOG_MSG, "Coop", "Reconnect position obstructed sector=%d objectIndex=%d entity=%u pos=%d,%d,%d",
							sector->index, other->index, other->entityFlags, other->posWS.x, other->posWS.y, other->posWS.z);
					return false;
				}
			}
			return true;
		}

		bool stageEquipmentProbe(Player& player)
		{
			constexpr u32 gas = SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE;
			for (s32 index = 0; index < s_levelState.sectorCount; ++index)
			{
				RSector* sector = &s_levelState.sectors[index];
				if ((sector->flags1 & gas) != gas || (sector->flags1 & SEC_FLAGS1_PIT))
					continue;
				const auto& low = sector->boundsMin;
				const auto& high = sector->boundsMax;
				for (s32 iz = 1; iz < 8; ++iz)
				{
					for (s32 ix = 1; ix < 8; ++ix)
					{
						const fixed16_16 x = fixed16_16(s64(low.x) + (s64(high.x) - low.x) * ix / 8);
						const fixed16_16 z = fixed16_16(s64(low.z) + (s64(high.z) - low.z) * iz / 8);
						fixed16_16 floor, ceiling;
						sector_getObjFloorAndCeilHeight(sector, sector->floorHeight, &floor, &ceiling);
						if (s64(floor) - ceiling < StandHeight + ONE_16 || !spawnClear(sector, x, floor, z))
							continue;
						setSector(player.body, sector);
						player.body->posWS = {x, floor, z};
						player.floor = floor;
						player.velocity = {};
						player.momentum = {};
						player.grounded = true;
						player.inventory.itemGoggles = player.inventory.itemMask = player.inventory.itemCleats = JTRUE;
						equipmentProbeSector = index;
						TFE_System::logWrite(LOG_MSG, "Coop", "Equipment probe staged native gas sector=%d health=%d battery=%d",
							index, player.inventory.health, player.equipment.battery);
						return true;
					}
				}
			}
			return false;
		}

		void applyAvatarArt(SecObject* body, u8 slot)
		{
			const auto& member = session->lobbyPlayer(slot);
			const auto mode = session->lobbySettings().mode;
			const auto character = member.character != Character::Auto ? member.character :
				member.assignedCharacter != Character::Auto ? member.assignedCharacter : defaultCharacter(slot, mode, member.team);
			const bool jan = character == Character::Jan;
			const bool supplemental = character == Character::Kyle || character == Character::Rebel || jan;
			auto* wax = character == Character::Stormtrooper ? imperialWax :
				character == Character::Officer ? officerWax : jan && !TFE_Sprite_Jedi::coopJanPrepared() ? nullptr : playerWax;
			body->coopVisualAnimation = body->coopVisualFrame = 0;
			body->flags &= ~(OBJ_FLAG_COOP_AVATAR | OBJ_FLAG_COOP_REBEL | OBJ_FLAG_COOP_NATIVE_AVATAR |
				OBJ_FLAG_COOP_JAN | OBJ_FLAG_COOP_UNIFORM_MASK);
			const auto* animations = character == Character::Stormtrooper ? s_troopAnimTable :
				character == Character::Officer ? s_officerAnimTable : s_commandoAnimTable;
			if (wax)
			{
				sprite_setData(body, wax);
				body->flags |= supplemental ? OBJ_FLAG_COOP_AVATAR : OBJ_FLAG_COOP_NATIVE_AVATAR;
				if (character == Character::Rebel)
					body->flags |= OBJ_FLAG_COOP_REBEL;
				if (jan)
					body->flags |= OBJ_FLAG_COOP_JAN;
				if (uniformAllowed(member.uniform, character, mode))
					body->flags |= u32(member.uniform) << OBJ_FLAG_COOP_UNIFORM_SHIFT;
				body->anim = animations[ANIM_IDLE];
			}
			else
			{
				obj3d_setData(body, playerModel);
				if (jan)
					TFE_System::logWrite(LOG_WARNING, "Coop", "Experimental Jan art unavailable locally for slot=%u. Showing cooperative marker.", unsigned(slot));
			}
			if (member.character != Character::Auto || member.assignedCharacter != Character::Auto ||
			    member.uniform != UniformColor::Green)
				TFE_System::logWrite(LOG_MSG, "Coop", "Native selected character slot=%u character=%u sprite=%d uniform=%u",
					unsigned(slot), unsigned(character), wax != nullptr, unsigned(member.uniform));
		}

		SecObject* makeBody(RSector* sector, const vec3_fixed& position, u8 slot)
		{
			SecObject* body = allocateObject();
			if (!body)
				return nullptr;
			applyAvatarArt(body, slot);
			body->worldWidth = Radius;
			body->worldHeight = StandHeight;
			body->posWS = position;
			body->yaw = startingYaw;
			body->flags |= OBJ_FLAG_NO_REMOVE;
			if (configuredHost)
			{
				body->flags |= OBJ_FLAG_MOVABLE;
			}
			obj3d_computeTransform(body);
			sector_addObjectDirect(sector, body);
			return body;
		}

		void updateNativeAvatar(Player& player, const PlayerState& state)
		{
			SecObject* body = player.body;
			if (!body || body->type != OBJ_TYPE_SPRITE)
			{
				return;
			}

			const bool walking = state.flags & Walking;
			const bool airborne = !(state.flags & Grounded);
			const bool alive = state.flags & Alive;
			const bool held = state.flags & Firing;
			// Native confirmation also covers punches and thrown or placed
			// explosives, which have no firearm pose or muzzle flash.
			const bool firearm = state.weapon != WPN_FIST && state.weapon != WPN_THERMAL_DET && state.weapon != WPN_MINE;
			const bool aiming = held && firearm;
			const bool interrupted = !alive || (state.flags & InPain);
			const bool weaponChanged = state.weapon != player.avatarWeapon;
			const bool newAttack = state.shotSequence && (state.flags & RecentShot) &&
				(weaponChanged || state.shotSequence != player.avatarShotSequence);
			player.avatarShotSequence = state.shotSequence;
			player.avatarWeapon = state.weapon;
			if (interrupted || weaponChanged)
				player.avatarShotAt.reset();
			if (newAttack && firearm && !interrupted)
				player.avatarShotAt = s_curTick;
			const bool shooting = player.avatarShotAt && s_curTick - *player.avatarShotAt < AvatarShotTicks;
			const bool janHeldAim = (body->flags & OBJ_FLAG_COOP_JAN) && aiming;
			const bool recovering = !shooting && player.avatarShotAt && state.firstPersonFrame && !interrupted && !janHeldAim;
			const bool crouched = !airborne && (state.flags & Crouched) &&
				state.bodyHeight > 0 && state.bodyHeight <= CrouchHeight + HALF_16;

			s32 action = walking || airborne ? ANIM_MOVE : ANIM_IDLE;
			const bool stormtrooper = body->wax == imperialWax;
			const bool officer = body->wax == officerWax;
			const auto* animations = stormtrooper ? s_troopAnimTable : officer ? s_officerAnimTable : s_commandoAnimTable;
			if (!alive)
			{
				action = ANIM_DIE2;
				const auto* death = WAX_AnimPtr(body->wax, animations[ANIM_DIE2]);
				const bool hasCorpse = !(body->flags & OBJ_FLAG_COOP_AVATAR) || (body->flags & OBJ_FLAG_COOP_JAN);
				// Kyle and Rebel packs use the last frame of their own death
				// sequence as the corpse. Their base WAX corpse is a Commando.
				if (hasCorpse && (player.avatarAction == ANIM_DEAD || (player.avatarAction == ANIM_DIE2 && death &&
					u64(s_curTick - player.avatarAnimationStart) * u64(std::clamp(death->frameRate, 1, 12)) >=
						u64(death->frameCount) * TICKS_PER_SECOND)))
					action = ANIM_DEAD;
			}
			else if (state.flags & InPain) { action = ANIM_PAIN; }
			else if (shooting) { action = ANIM_ATTACK1; }
			else if (aiming) { action = ANIM_ATTACK1_END; }

			// Stormtrooper and Officer animation 1 share an unflashed aim frame
			// followed by recoil/flash. Pin that frame rather than looping it.
			const bool pairedAttack = (stormtrooper || officer) && (action == ANIM_ATTACK1 || action == ANIM_ATTACK1_END);
			const s32 animation = pairedAttack ? 1 : animations[action] >= 0 ? animations[action] : animations[ANIM_IDLE];
			const WaxAnim* frames = WAX_AnimPtr(body->wax, animation);
			if (!frames || frames->frameCount <= 0)
			{
				return;
			}
			if (body->anim != animation)
			{
				body->anim = animation;
				player.avatarAnimationStart = s_curTick;
			}

			const s32 frameCount = body->flags & OBJ_FLAG_COOP_AVATAR ?
				TFE_Sprite_Jedi::coopAvatarFrameCount(*body, animation, frames->frameCount) : frames->frameCount;
			s32 rate = std::clamp(frames->frameRate, 1, 12);
			if (action == ANIM_MOVE && frameCount > frames->frameCount)
				rate = std::min(12, (rate * frameCount) / frames->frameCount);
			if (action == ANIM_MOVE && (state.flags & Crouched)) { rate = std::max(1, rate / 2); }
			else if (action == ANIM_MOVE && state.headwaveSpeed >= 18 * 256) { rate = std::min(16, rate * 3 / 2); }
			const s32 age = s32(u64(s_curTick - player.avatarAnimationStart) * u64(rate) / TICKS_PER_SECOND);
			body->frame = pairedAttack ? std::min(action == ANIM_ATTACK1 ? 1 : 0, frameCount - 1) :
				action == ANIM_MOVE && !airborne ? age % frameCount : std::min(age, frameCount - 1);
			using namespace TFE_Sprite_Jedi;
			u8 visual = COOP_VISUAL_NATIVE;
			u8 visualFrame = 0;
			const bool crouchArtwork = !session || !competitive(session->lobbySettings().mode) ||
				session->lobbySettings().competitiveCrouchAnimations;
			if (crouchArtwork && crouched && !interrupted)
			{
				visual = shooting ? COOP_VISUAL_CROUCH_SHOT : aiming || recovering ? COOP_VISUAL_CROUCH_AIM :
					walking ? COOP_VISUAL_CRAWL : COOP_VISUAL_CROUCH_IDLE;
				if (visual == COOP_VISUAL_CRAWL)
					visualFrame = u8(age % 2);
			}
			else if (recovering && !airborne)
				visual = COOP_VISUAL_RECOVERY;
			else if (!alive && action == ANIM_DIE2 && (body->flags & OBJ_FLAG_COOP_REBEL) && age >= frameCount)
				visual = COOP_VISUAL_CORPSE;
			if (feedbackTrace && (player.avatarAction != action || newAttack ||
				body->coopVisualAnimation != visual || body->coopVisualFrame != visualFrame))
				TFE_System::logWrite(LOG_MSG, "Coop", "Avatar pose slot=%u tick=%u action=%d anim=%d frame=%d held=%d shot=%u fresh=%d light=%u weapon=%u ammo=%u visual=%u visualFrame=%u height=%d",
					unsigned(state.slot), state.tick, action, body->anim, body->frame, held, unsigned(state.shotSequence),
					bool(state.flags & RecentShot), unsigned(state.weaponLight), unsigned(state.weapon), unsigned(state.weaponAmmo),
					unsigned(visual), unsigned(visualFrame), state.bodyHeight);
			body->coopVisualAnimation = visual;
			body->coopVisualFrame = visualFrame;
			player.avatarAction = action;
		}

		constexpr s32 SpawnSearchRadius = 14;
		constexpr fixed16_16 SpawnSearchStep = FIXED(5) / 2;

		std::vector<RSector*> reachableSpawnSectors(const vec3_fixed& origin, RSector* originSector)
		{
			const s64 reach = s64(SpawnSearchRadius) * SpawnSearchStep;
			std::vector<RSector*> sectors{originSector};
			for (size_t i = 0; i < sectors.size() && i < 64; ++i)
			{
				const RSector& sector = *sectors[i];
				for (s32 edge = 0; edge < sector.wallCount; ++edge)
				{
					const RWall& wall = sector.walls[edge];
					RSector* next = wall.nextSector;
					if (!next || (wall.flags3 & (WF3_ALWAYS_WALK | WF3_SOLID_WALL)) == WF3_SOLID_WALL ||
						(wall.flags1 & WF1_WALL_MORPHS) || wall.length < Radius * 2 ||
						s64(next->boundsMin.x) - origin.x > reach || s64(origin.x) - next->boundsMax.x > reach ||
						s64(next->boundsMin.z) - origin.z > reach || s64(origin.z) - next->boundsMax.z > reach ||
						std::find(sectors.begin(), sectors.end(), next) != sectors.end())
					{
						continue;
					}
					fixed16_16 floor, ceiling, nextFloor, nextCeiling;
					sector_getObjFloorAndCeilHeight(sectors[i], origin.y, &floor, &ceiling);
					sector_getObjFloorAndCeilHeight(next, origin.y, &nextFloor, &nextCeiling);
					if (s64(std::min(floor, nextFloor)) - std::max(ceiling, nextCeiling) >= CrouchHeight)
					{
						sectors.push_back(next);
					}
				}
			}
			return sectors;
		}

		struct SpawnPosition
		{
			RSector* sector = nullptr;
			vec3_fixed position{};
			angle14_16 yaw = 0;
		};

		SpawnPosition blastFixtureSite{};

		void stageEnvironmentPlayer(SecObject* body, RSector* sector, const vec3_fixed& position, angle14_16 yaw)
		{
			setSector(body, sector);
			body->posWS = position;
			body->yaw = yaw;
			body->pitch = body->roll = 0;
			obj3d_computeTransform(body);
			if (body == s_playerObject)
			{
				player_syncCoopPlacement();
				return;
			}
			const s32 slot = coopPlayerSlot(body);
			if (slot < (coopDedicated ? 0 : 1))
				return;
			auto& player = players[slot];
			player.floor = sector->floorHeight;
			player.grounded = body->posWS.y == player.floor;
			player.velocity = {};
			player.surfaceVelocity = {};
			player.momentum = {};
			player.commands.clear();
			player.input = {};
			player.fallDistance = player.floor - body->posWS.y;
			player.landingImpact = player.landingSpeed = player.surfaceTicks = 0;
			++player.movementEpoch;
		}

		bool placeFallProbe(s32 height, bool water)
		{
			for (u32 index = 0; index < s_levelState.sectorCount; ++index)
			{
				RSector* sector = &s_levelState.sectors[index];
				if ((sector->secHeight > 0) != water || sector->floorHeight - sector->ceilingHeight < FIXED(height + 8) ||
					sector->flags1 & (SEC_FLAGS1_DOOR | SEC_FLAGS1_CRUSHING | SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE))
					continue;
				if (recoveryProbe && ((sector->flags1 & SEC_FLAGS1_PIT) ||
					s64(sector->boundsMax.x) - sector->boundsMin.x < FIXED(24) ||
					s64(sector->boundsMax.z) - sector->boundsMin.z < FIXED(24)))
					continue;
				const fixed16_16 midX = s32((s64(sector->boundsMin.x) + sector->boundsMax.x) / 2);
				const fixed16_16 midZ = s32((s64(sector->boundsMin.z) + sector->boundsMax.z) / 2);
				fixed16_16 floor = sector->floorHeight;
				if (water) floor += sector->secHeight;
				const vec3_fixed a{midX - FIXED(4), floor - FIXED(height), midZ};
				// Cooperative bodies do not block each other. Use the identical
				// origin for the fall comparison to eliminate terrain offsets.
				const vec3_fixed b = fallProbe ? a : vec3_fixed{midX + FIXED(4), floor - FIXED(height), midZ};
				if (!spawnClear(sector, a.x, floor, a.z) || !spawnClear(sector, b.x, floor, b.z))
					continue;
				stageEnvironmentPlayer(s_playerObject, sector, a, 0);
				stageEnvironmentPlayer(players[1].body, sector, b, 0);
				s_playerInfo.health = players[1].inventory.health = 100;
				s_playerInfo.healthFract = players[1].inventory.healthFract = 0;
				s_playerInfo.shields = players[1].inventory.shields = 100;
				TFE_System::logWrite(LOG_MSG, "Coop", "Fall probe staged drop=%d water=%d sector=%u",
					height, water, index);
				return true;
			}
			return false;
		}

		bool placeSewerProbe()
		{
			for (u32 index = 0; index < s_levelState.sectorCount; ++index)
			{
				RSector* sector = &s_levelState.sectors[index];
				const bool robotics = activeMission == 8;
				const auto* target = robotics ? message_getAddress(conveyorProbe ? "c0" : "r3") : nullptr;
				const bool second = !conveyorProbe;
				if ((sector->secHeight > 0) != second || !sector->infLink ||
					(robotics && (!target || target->sector != sector)))
					continue;
				const auto motion = playerSurfaceMotion(sector, second);
				if (std::max(std::abs(motion.x), std::abs(motion.z)) <= ONE_16)
					continue;
				const fixed16_16 midX = s32((s64(sector->boundsMin.x) + sector->boundsMax.x) / 2);
				const fixed16_16 midZ = s32((s64(sector->boundsMin.z) + sector->boundsMax.z) / 2);
				const fixed16_16 y = sector->floorHeight + sector->secHeight;
				const bool orientedZ = std::abs(motion.z) > std::abs(motion.x);
				const vec3_fixed a{midX - (orientedZ ? FIXED(3) : 0), y, midZ - (orientedZ ? 0 : FIXED(3))};
				const vec3_fixed b{midX + (orientedZ ? FIXED(3) : 0), y, midZ + (orientedZ ? 0 : FIXED(3))};
				if (!spawnClear(sector, a.x, y, a.z) || !spawnClear(sector, b.x, y, b.z))
					continue;
				const auto yaw = angle14_16(vec2ToAngle(-motion.x, -motion.z));
				stageEnvironmentPlayer(s_playerObject, sector, a, yaw);
				stageEnvironmentPlayer(players[1].body, sector, b, yaw);
				sewerHostStart = a;
				sewerGuestStart = b;
				TFE_System::logWrite(LOG_MSG, "Coop", "Sewer probe staged sector=%u flow=%d,%d", index, motion.x, motion.z);
				return true;
			}
			return false;
		}

		bool placeEyeProbe()
		{
			static constexpr u16 sectors[]{266, 267};
			static constexpr u16 walls[]{1, 2};
			for (u8 slot = 0; slot <= 1; ++slot)
			{
				if (sectors[slot] >= s_levelState.sectorCount || walls[slot] >= s_levelState.sectors[sectors[slot]].wallCount)
					return false;
				RSector* sector = &s_levelState.sectors[sectors[slot]];
				const RWall& wall = sector->walls[walls[slot]];
				bool placed = false;
				for (const s32 distance : {4, 3, 2, 1, 6})
				{
					for (const s32 fraction : {2, 1, 3})
					{
						const fixed16_16 x = wall.w0->x + s32(s64(wall.w1->x - wall.w0->x) * fraction / 4);
						const fixed16_16 z = wall.w0->z + s32(s64(wall.w1->z - wall.w0->z) * fraction / 4);
						for (const s32 sign : {1, -1})
						{
							const vec3_fixed position{x + wall.wallDir.z * distance * sign, sector->floorHeight,
								z - wall.wallDir.x * distance * sign};
							if (!sector_pointInsideDF(sector, position.x, position.z))
								continue;
							stageEnvironmentPlayer(slot ? players[1].body : s_playerObject, sector, position,
								angle14_16(vec2ToAngle(x - position.x, z - position.z)));
							TFE_System::logWrite(LOG_MSG, "Coop", "Anoat camera staged slot=%u sector=%u",
								unsigned(slot), unsigned(sectors[slot]));
							placed = true;
							break;
						}
						if (placed) break;
					}
					if (placed) break;
				}
				if (!placed)
					return false;
			}
			return true;
		}

		bool placeLightProbe(SecObject* guest)
		{
			for (u32 i = 0; i < s_levelState.sectorCount; ++i)
			{
				auto* sector = &s_levelState.sectors[i];
				if (sector->ambient < FIXED(2) || sector->ambient > FIXED(remoteLampProbe ? 14 : 10) || sector->secHeight > 0 ||
					sector->floorHeight - sector->ceilingHeight < FIXED(9) || !sector->floorTex || !sector->ceilTex ||
					sector->flags1 & (SEC_FLAGS1_EXTERIOR | SEC_FLAGS1_DOOR | SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING |
						SEC_FLAGS1_NOWALL_DRAW | SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE))
					continue;
				const auto current = playerSurfaceMotion(sector, false);
				if (current.x || current.z)
					continue;
				const fixed16_16 y = sector->floorHeight;
				const fixed16_16 midX = s32((s64(sector->boundsMin.x) + sector->boundsMax.x) / 2);
				const fixed16_16 midZ = s32((s64(sector->boundsMin.z) + sector->boundsMax.z) / 2);
				const vec3_fixed a{midX - FIXED(4), y, midZ};
				const vec3_fixed b{midX + FIXED(4), y, midZ};
				if (!spawnClear(sector, a.x, y, a.z) || !spawnClear(sector, b.x, y, b.z) ||
					collision_wallCollisionFromPath(sector, a.x, a.z, b.x, b.z))
					continue;
				const auto wallAhead = [sector](const vec3_fixed& pos, fixed16_16 direction)
				{
					const auto* wall = collision_wallCollisionFromPath(sector, pos.x, pos.z, pos.x, pos.z + direction);
					return wall && !wall->nextSector && wall->midTex;
				};
				const bool north = wallAhead(a, FIXED(18)) && wallAhead(b, FIXED(18));
				if (!remoteLampProbe && !north && !(wallAhead(a, -FIXED(18)) && wallAhead(b, -FIXED(18))))
					continue;
				setSector(s_playerObject, sector);
				setSector(guest, sector);
				s_playerObject->posWS = a;
				guest->posWS = b;
				s_playerYaw = s_playerObject->yaw = remoteLampProbe ? 4096 : north ? 0 : 8192;
				guest->yaw = remoteLampProbe ? 12288 : s_playerObject->yaw;
				player_syncCoopPlacement();
				players[1].floor = y;
				++players[1].movementEpoch;
				TFE_System::logWrite(LOG_MSG, "Coop", "Light probe staged sector=%u ambient=%d", i, floor16(sector->ambient));
				return true;
			}
			return false;
		}

		bool placeLedgeProbe()
		{
			if (ledgeProbeSector >= s_levelState.sectorCount) { return false; }
			RSector* sector = &s_levelState.sectors[ledgeProbeSector];
			if (ledgeProbeWall >= sector->wallCount) { return false; }
			RWall& wall = sector->walls[ledgeProbeWall];
			RSector* next = wall.nextSector;
			const vec2_fixed middle{(wall.w0->x + wall.w1->x) / 2, (wall.w0->z + wall.w1->z) / 2};
			vec2_fixed inward{wall.wallDir.z, -wall.wallDir.x};
			const fixed16_16 distance = Radius + ONE_16 / 16;
			auto beside = [&]() -> vec3_fixed
			{
				return {middle.x + mul16(inward.x, distance), sector->floorHeight,
					middle.z + mul16(inward.z, distance)};
			};
			vec3_fixed position = beside();
			if (!sector_pointInsideDF(sector, position.x, position.z))
			{
				inward = {-inward.x, -inward.z};
				position = beside();
			}
			if (!sector_pointInsideDF(sector, position.x, position.z)) { return false; }
			Player& guest = players[1];
			SecObject* body = ledgeProbeSlot == 0 ? s_playerObject : guest.body;
			setSector(body, sector);
			body->posWS = position;
			body->yaw = angle14_16(vec2ToAngle(-inward.x, -inward.z));
			body->pitch = body->roll = 0;
			if (ledgeProbeSlot == 0) { player_syncCoopPlacement(); }
			else
			{
				guest.commands.clear();
				guest.velocity = {};
				guest.momentum = {};
				guest.floor = position.y;
				guest.grounded = true;
				guest.jumped = false;
				++guest.movementEpoch;
			}
			TFE_System::logWrite(LOG_MSG, "Coop", "Ledge staged slot=%d sector=%d wall=%d target=%d x=%d y=%d z=%d yaw=%d targetFloor=%d",
				ledgeProbeSlot, sector->index, wall.id, next ? next->index : -1, position.x, position.y, position.z,
				s32(body->yaw), next ? next->floorHeight : position.y);
			return true;
		}

		void logLedgePose(const PlayerState& state)
		{
			if (ledgeProbePlaced && state.slot == ledgeProbeSlot)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Ledge pose tick=%u sector=%u x=%d y=%d z=%d grounded=%d energy=%u",
					state.tick, unsigned(state.sector), state.x, state.y, state.z, (state.flags & Grounded) != 0,
					unsigned(state.energyAmmo));
			}
		}

		PlayerInput ledgeProbeControls(Clock::time_point now)
		{
			PlayerInput input;
			if (ledgeProbeStart == Clock::time_point{}) { return input; }
			const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(now - ledgeProbeStart).count();
			if (ledgeProbeStyle == 4)
			{
				if (time >= 500 && time < 3200)
					input.strafe = ((time - 500) / 450) % 2 ? -32767 : 32767;
				return input;
			}
			const bool running = ledgeProbeStyle == 3;
			const auto approach = running ? 140 : ledgeProbeStyle == 2 ? 90 : 0;
			const auto jump = 500 + approach;
			const auto hold = ledgeProbeStyle == 1 ? 380 : 45;
			if (time >= 500 && time < jump + (running ? 280 : 620))
			{
				input.forward = 32767;
				if (running) { input.buttons |= Run; }
			}
			if (time >= jump && time < jump + hold) { input.buttons |= Jump; }
			return input;
		}

		void applyLedgeProbeKeys(const PlayerInput& input)
		{
			const auto key = [](KeyboardCode code, bool down)
			{
				if (down) { TFE_Input::setKeyDown(code, false); }
				else { TFE_Input::setKeyUp(code); }
			};
			if (ledgeProbeStyle == 4)
			{
				key(KEY_A, input.strafe < 0);
				key(KEY_D, input.strafe > 0);
			}
			else
			{
				key(KEY_W, input.forward != 0);
				key(KEY_SPACE, (input.buttons & Jump) != 0);
				key(KEY_LSHIFT, (input.buttons & Run) != 0);
			}
		}

		constexpr u32 MotionRunStart = 70, MotionRunEnd = 81, MotionJumpStart = 145, MotionJumpEnd = 151;
		constexpr u32 MotionWallPlace = 182, MotionWallStart = 196, MotionWallEnd = 228, MotionEnd = 238;

		bool motionProbeForward(u32 tick)
		{
			return (tick >= MotionRunStart && tick < MotionRunEnd) || (tick >= MotionWallStart && tick < MotionWallEnd);
		}

		bool stageMovementProbe(SecObject* guest)
		{
			constexpr u32 unsafe = SEC_FLAGS1_PIT | SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE |
				SEC_FLAGS1_ICE_FLOOR | SEC_FLAGS1_SNOW_FLOOR;
			for (s32 index = 0; index < s_levelState.sectorCount; ++index)
			{
				RSector* sector = &s_levelState.sectors[index];
				if ((sector->flags1 & unsafe) || sector->secHeight || sector->boundsMax.x - sector->boundsMin.x < FIXED(16) ||
					sector->boundsMax.z - sector->boundsMin.z < FIXED(50) || sector->floorHeight - sector->ceilingHeight < FIXED(20))
				{
					continue;
				}
				const fixed16_16 x = (s64(sector->boundsMin.x) + sector->boundsMax.x) / 2;
				const fixed16_16 z = sector->boundsMin.z + FIXED(4);
				const fixed16_16 y = sector->floorHeight;
				bool clear = true;
				for (s32 distance = 0; clear && distance <= 42; distance += 2)
				{
					clear = spawnClear(sector, x - FIXED(4), y, z + FIXED(distance)) &&
						spawnClear(sector, x + FIXED(4), y, z + FIXED(distance));
				}
				if (!clear)
				{
					continue;
				}
				setSector(s_playerObject, sector);
				setSector(guest, sector);
				s_playerObject->posWS = {x - FIXED(4), y, z};
				guest->posWS = {x + FIXED(4), y, z};
				s_playerYaw = s_playerObject->yaw = guest->yaw = 0;
				s_playerYPos = y;
				TFE_System::logWrite(LOG_MSG, "Coop", "Movement probe staged sector=%d floor=%d", index, y);
				return true;
			}
			return false;
		}

		RWall* stageMovementWallProbe(SecObject* guest)
		{
			constexpr u32 unsafe = SEC_FLAGS1_PIT | SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE |
				SEC_FLAGS1_ICE_FLOOR | SEC_FLAGS1_SNOW_FLOOR;
			for (s32 sectorIndex = 0; sectorIndex < s_levelState.sectorCount; ++sectorIndex)
			{
				RSector* sector = &s_levelState.sectors[sectorIndex];
				if ((sector->flags1 & unsafe) || sector->secHeight || sector->floorHeight - sector->ceilingHeight < FIXED(16))
				{
					continue;
				}
				for (s32 index = 0; index < sector->wallCount; ++index)
				{
					RWall* wall = &sector->walls[index];
					if (wall->nextSector || wall->length < FIXED(28) || (wall->flags1 & (WF1_WALL_MORPHS | WF1_DAMAGE_WALL)))
					{
						continue;
					}
					const auto dir = wall->wallDir;
					const fixed16_16 x = (s64(wall->w0->x) + wall->w1->x) / 2;
					const fixed16_16 z = (s64(wall->w0->z) + wall->w1->z) / 2;
					const fixed16_16 y = sector->floorHeight;
					for (const s32 inward : {1, -1})
					{
						const vec2_fixed normal{inward * dir.z, -inward * dir.x};
						const fixed16_16 startX = x + normal.x * 5;
						const fixed16_16 startZ = z + normal.z * 5;
						const vec3_fixed host{startX - dir.x * 9, y, startZ - dir.z * 9};
						const vec3_fixed join{startX + dir.x, y, startZ + dir.z};
						if (!spawnClear(sector, host.x, y, host.z) || !spawnClear(sector, join.x, y, join.z))
						{
							continue;
						}
						const auto yaw = angle14_16(vec2ToAngle(-normal.x + dir.x / 5, -normal.z + dir.z / 5));
						setSector(s_playerObject, sector);
						setSector(guest, sector);
						s_playerObject->posWS = host;
						guest->posWS = join;
						s_playerYaw = s_playerObject->yaw = guest->yaw = yaw;
						player_syncCoopPlacement();
						TFE_System::logWrite(LOG_MSG, "Coop", "Movement probe staged wall sector=%d wall=%d", sector->index, wall->id);
						return wall;
					}
				}
			}
			return nullptr;
		}

		void logMovementProbe(const PlayerState& state, bool forward, bool contact, s32 bob, s32 weaponBob)
		{
			const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - missionStart).count();
			TFE_System::logWrite(LOG_MSG, "Coop",
				"Motion slot=%u tick=%u forward=%u sector=%u x=%d y=%d z=%d us=%lld bob=%d weaponBob=%d contact=%d",
				unsigned(state.slot), state.tick, unsigned(forward), unsigned(state.sector), state.x, state.y, state.z,
				us, bob, weaponBob, contact);
		}

		SpawnPosition findSpawnPosition(const vec3_fixed& origin, RSector* originSector, angle14_16 yaw, bool includeOrigin,
			bool stayInSector = false, const SecObject* ignored = nullptr, fixed16_16 rejoinHeight = 0)
		{
			if (!originSector)
			{
				return {};
			}
			constexpr u32 unsafeSector = SEC_FLAGS1_DOOR | SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING |
				SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE;
			const auto sectors = stayInSector ? std::vector<RSector*>{originSector} : reachableSpawnSectors(origin, originSector);
			fixed16_16 startFloor, startCeiling;
			sector_getObjFloorAndCeilHeight(originSector, origin.y, &startFloor, &startCeiling);
			fixed16_16 sine, cosine;
			sinCosFixed(yaw, &sine, &cosine);
			for (s32 radius = includeOrigin ? 0 : 1; radius <= SpawnSearchRadius; ++radius)
			{
				struct Candidate { s32 x, z, score; };
				std::vector<Candidate> offsets;
				for (s32 z = -radius; z <= radius; ++z)
				{
					for (s32 x = -radius; x <= radius; ++x)
					{
						if (std::max(std::abs(x), std::abs(z)) != radius)
						{
							continue;
						}
						offsets.push_back({x, z, 2 * (x*sine + z*cosine) - std::abs(x*cosine - z*sine)});
					}
				}
				std::stable_sort(offsets.begin(), offsets.end(), [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
				for (const Candidate& offset : offsets)
				{
					const s64 xx = s64(origin.x) + offset.x * SpawnSearchStep;
					const s64 zz = s64(origin.z) + offset.z * SpawnSearchStep;
					if (xx < INT32_MIN || xx > INT32_MAX || zz < INT32_MIN || zz > INT32_MAX)
					{
						continue;
					}
					const auto x = fixed16_16(xx), z = fixed16_16(zz);
					for (RSector* sector : sectors)
					{
						if ((sector->flags1 & unsafeSector) || x < sector->boundsMin.x || x > sector->boundsMax.x ||
							z < sector->boundsMin.z || z > sector->boundsMax.z)
						{
							continue;
						}
						fixed16_16 floor, ceiling;
						sector_getObjFloorAndCeilHeight(sector, origin.y, &floor, &ceiling);
						const fixed16_16 clearance = rejoinHeight ? rejoinHeight : StandHeight + ONE_16;
						if (std::abs(s64(floor) - startFloor) > FIXED(12) || s64(floor) - ceiling < clearance ||
							!spawnClear(sector, x, floor, z, rejoinHeight, ignored))
						{
							continue;
						}
						const angle14_16 face = radius ? angle14_16(vec2ToAngle(origin.x - x, origin.z - z)) : yaw;
						return {sector, {x, floor, z}, face};
					}
				}
			}
			return {};
		}

		SpawnPosition findDedicatedEntrance()
		{
			// Leave room for the next arrival in narrow entrances. Starting on the
			// center of the original marker can consume the available width.
			const auto* sector = startingSector;
			const s64 width = s64(sector->boundsMax.x) - sector->boundsMin.x;
			const s64 length = s64(sector->boundsMax.z) - sector->boundsMin.z;
			fixed16_16 floor, ceiling;
			sector_getObjFloorAndCeilHeight(startingSector, startingPosition.y, &floor, &ceiling);
			if (s64(floor) - ceiling >= StandHeight)
			{
				for (const s32 side : {1, -1})
				{
					const auto x = startingPosition.x + (width >= length ? side * SpawnSearchStep : 0);
					const auto z = startingPosition.z + (width < length ? side * SpawnSearchStep : 0);
					if (spawnClear(startingSector, x, floor, z, StandHeight))
						return {startingSector, {x, floor, z}, startingYaw};
				}
			}
			auto spot = findSpawnPosition(startingPosition, startingSector, startingYaw, true, false, nullptr, StandHeight);
			// A fallback spot still belongs to the mission entrance. Facing the
			// marker from just beyond it can point the player back into the choke.
			spot.yaw = startingYaw;
			return spot;
		}

		SpawnPosition findRallyProbePosition()
		{
			// Give extra clients an ordinary, separate play area when SECBASE's start is full.
			for (s32 index = 0; index < s_levelState.sectorCount; ++index)
			{
				RSector* sector = &s_levelState.sectors[index];
				if (sector == startingSector || sector->objectCount || sector->secHeight ||
					sector->boundsMax.x - sector->boundsMin.x < FIXED(20) ||
					sector->boundsMax.z - sector->boundsMin.z < FIXED(20))
					continue;
				const vec3_fixed center{
					fixed16_16((s64(sector->boundsMin.x) + sector->boundsMax.x) / 2), sector->floorHeight,
					fixed16_16((s64(sector->boundsMin.z) + sector->boundsMax.z) / 2)};
				const auto spot = findSpawnPosition(center, sector, startingYaw, true, true);
				if (spot.sector)
					return spot;
			}
			return {};
		}

		bool captureThePlans()
		{
			return session && session->lobbySettings().mode == GameMode::CaptureThePlans;
		}

		RSector* deliverySector(Team team)
		{
			return team == Team::Rebels ? rebelBase : imperialBase;
		}

		vec3_fixed arenaCenter(const RSector* sector)
		{
			return {fixed16_16((s64(sector->boundsMin.x) + sector->boundsMax.x) / 2), sector->floorHeight,
				fixed16_16((s64(sector->boundsMin.z) + sector->boundsMax.z) / 2)};
		}

		vec3_fixed plansBasePosition(Team team)
		{
			return arenaCenter(deliverySector(team));
		}

		SpawnPosition findPlansSpawn(u8 slot)
		{
			const auto team = session->lobbyPlayer(slot).team;
			auto* sector = deliverySector(team);
			const auto origin = plansBasePosition(team);
			const auto yaw = angle14_16(team == Team::Rebels ? 4096 : 12288);
			auto spot = findSpawnPosition(origin, sector, yaw, false, true, slot || coopDedicated ? players[slot].body : s_playerObject);
			spot.yaw = yaw;
			return spot;
		}

		bool placePlans(RSector* sector, const vec3_fixed& position)
		{
			if (!sector || !plansWax)
				return false;
			if (!plansObject)
			{
				plansObject = allocateObject();
				if (!plansObject)
					return false;
				sprite_setData(plansObject, plansWax);
				plansObject->flags |= OBJ_FLAG_FULLBRIGHT | OBJ_FLAG_NO_REMOVE;
				plansObject->worldWidth = plansObject->worldHeight = 0;
			}
			plansObject->posWS = position;
			setSector(plansObject, sector);
			coopNativeObjectId(plansObject);
			return true;
		}

		bool centerPlans()
		{
			return plansCenter && placePlans(plansCenter, arenaCenter(plansCenter));
		}

		DeathmatchScore competitiveScore()
		{
			auto score = deathmatch.score();
			if (captureThePlans())
				score.plans = neutralPlans.status();
			return score;
		}

		bool plansAudioPlaying()
		{
			if (!plansAnnouncement || !TFE_Audio::hasOutput())
				return false;
			TFE_Audio::lock();
			const bool playing = ImGetParam(plansAnnouncement, soundPlayCount) > 0;
			TFE_Audio::unlock();
			return playing;
		}

		void playPlansAnnouncement(const char* message, PlansCue cue)
		{
			hud_sendTextMessage(message, 0, false);
			sound_stop(plansAnnouncement);
			plansAnnouncement = TFE_Audio::hasOutput() ? sound_play(plansCues[u8(cue)]) : 0;
			TFE_System::logWrite(LOG_MSG, "Coop", "Plans announcement slot=%u started=%d cue=%u text=%s",
				unsigned(session->localSlot()), plansAudioPlaying(), unsigned(cue), message);
		}

		void announcePlansVerdict(const DeathmatchScore& score)
		{
			const auto slot = session->localSlot();
			const bool draw = score.teamFrags[0] == score.teamFrags[1];
			const bool victory = slot < MaxPlayers && (score.winners & playerBit(slot)) != 0;
			playPlansAnnouncement(draw ? "Match drawn." : victory ? "Match victory." : "Match defeat.",
				draw ? PlansCue::Key : victory ? PlansCue::Complete : PlansCue::Locked);
		}

		// Competitive score updates arrive reliably and in order. A state change
		// is the event, so timer refreshes cannot repeat the cue.
		void announcePlansChange(const DeathmatchScore& before, const DeathmatchScore& after)
		{
			if (!captureThePlans() || !missionLoaded || before.finished)
				return;
			const auto slot = session->localSlot();
			const auto localTeam = session->lobbyPlayer(slot).team;
			const bool rebelsScored = after.teamFrags[0] > before.teamFrags[0];
			const bool imperialsScored = after.teamFrags[1] > before.teamFrags[1];
			if (rebelsScored || imperialsScored)
			{
				const bool friendly = (rebelsScored ? Team::Rebels : Team::Imperials) == localTeam;
				playPlansAnnouncement(rebelsScored ? "Rebels scored." : "Imperials scored.",
					friendly ? PlansCue::Bonus : PlansCue::Key);
				plansVerdictPending = after.finished;
			}
			else if (after.finished)
				announcePlansVerdict(after);
			else if (after.plans.phase == PlansPhase::Carried && before.plans.carrier != after.plans.carrier)
			{
				const bool friendly = session->lobbyPlayer(after.plans.carrier).team == localTeam;
				const char* message = after.plans.carrier == slot ? "You collected the plans." :
					friendly ? "Your team collected the plans." : "The enemy collected the plans.";
				playPlansAnnouncement(message, friendly ? PlansCue::Complete : PlansCue::Key);
			}
			else if (after.plans.phase == PlansPhase::Dropped && before.plans.phase != PlansPhase::Dropped)
				playPlansAnnouncement("Plans dropped.", PlansCue::Key);
			else if (after.plans.phase == PlansPhase::Central && before.plans.phase != PlansPhase::Central)
				playPlansAnnouncement("Plans returned to the center.", PlansCue::Key);
		}

		void publishCompetitiveScore()
		{
			const auto next = competitiveScore();
			announcePlansChange(replicaDeathmatch, next);
			replicaDeathmatch = next;
			session->publishDeathmatchScore(next);
		}

		bool dropPlans(u8 slot, const SecObject* body)
		{
			if (!captureThePlans() || !neutralPlans.drop(slot, plansClock))
				return false;
			if (!body || !body->sector || !placePlans(body->sector, {body->posWS.x, body->sector->floorHeight, body->posWS.z}))
			{
				neutralPlans.reset();
				centerPlans();
			}
			TFE_System::logWrite(LOG_MSG, "Coop", "Capture the Plans dropped slot=%u sector=%d",
				unsigned(slot), plansObject && plansObject->sector ? plansObject->sector->index : -1);
			return true;
		}

		bool updatePlans()
		{
			const auto previous = neutralPlans.status().secondsToReturn;
			if (neutralPlans.time(plansClock))
			{
				centerPlans();
				TFE_System::logWrite(LOG_MSG, "Coop", "Capture the Plans returned to center");
				return true;
			}
			const auto plan = neutralPlans.status();
			if (plan.phase == PlansPhase::Carried)
			{
				const u8 carrier = plan.carrier;
				const auto* body = coopLivePlayer(carrier);
				const auto team = session->lobbyPlayer(carrier).team;
				if (!body || !body->sector || !(session->activeMembership() & playerBit(carrier)))
					return dropPlans(carrier, carrier || coopDedicated ? players[carrier].body : s_playerObject);
				const auto base = plansBasePosition(team);
				if (body->sector == deliverySector(team) &&
					distApprox(body->posWS.x, body->posWS.z, base.x, base.z) <= FIXED(12))
				{
					neutralPlans.deliver(carrier);
					deathmatch.delivery(team, session->membership());
					centerPlans();
					const auto& score = deathmatch.score();
					TFE_System::logWrite(LOG_MSG, "Coop", "Capture the Plans delivered slot=%u team=%u rebels=%d imperials=%d",
						unsigned(carrier), unsigned(team), score.teamFrags[0], score.teamFrags[1]);
					return true;
				}
				return false;
			}
			if (plansObject)
			{
				for (u8 slot = 0; slot < MaxPlayers; ++slot)
				{
					const auto* body = coopLivePlayer(slot);
					if (!(session->activeMembership() & playerBit(slot)) || !body || body->sector != plansObject->sector ||
						distApprox(body->posWS.x, body->posWS.z, plansObject->posWS.x, plansObject->posWS.z) > FIXED(5) ||
						std::abs(body->posWS.y - plansObject->posWS.y) > FIXED(4) || !neutralPlans.take(slot))
						continue;
					freeObject(plansObject);
					plansObject = nullptr;
					TFE_System::logWrite(LOG_MSG, "Coop", "Capture the Plans picked up slot=%u", unsigned(slot));
					return true;
				}
			}
			return previous != plan.secondsToReturn;
		}

		// Native walking uses a 3.5 DFU step. Use current INF-adjusted planes
		// and require enough clearance in both directions before choosing a spawn.
		bool competitivePortal(const RWall& wall, fixed16_16 clearance = StandHeight + HALF_16)
		{
			const auto* peer = wall.nextSector;
			const auto* mirror = wall.mirrorWall;
			if (!peer || !mirror || mirror->nextSector != wall.sector || wall.length < Radius * 2 + HALF_16 ||
				((wall.flags1 | mirror->flags1) & WF1_WALL_MORPHS) ||
				((wall.flags3 | mirror->flags3) & WF3_SOLID_WALL))
				return false;
			fixed16_16 floor, ceiling, otherFloor, otherCeiling;
			sector_getObjFloorAndCeilHeight(wall.sector, wall.sector->floorHeight, &floor, &ceiling);
			sector_getObjFloorAndCeilHeight(wall.nextSector, peer->floorHeight, &otherFloor, &otherCeiling);
			return std::abs(s64(floor) - otherFloor) <= 0x38000 &&
				s64(std::min(floor, otherFloor)) - std::max(ceiling, otherCeiling) >= clearance;
		}

		constexpr u32 UnsafeCompetitiveRoom = SEC_FLAGS1_DOOR | SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING |
			SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE | SEC_FLAGS1_SECRET;

		struct CompetitiveAnchor
		{
			SpawnPosition spawn;
			Team team = Team::Auto;
		};
		std::vector<CompetitiveAnchor> competitiveAnchors;
		std::vector<bool> competitiveCore;

		double competitivePointToSegmentSquared(const vec2_fixed& point, const vec2_fixed& start, const vec2_fixed& end)
		{
			const double dx = double(end.x) - start.x, dz = double(end.z) - start.z;
			const double px = double(point.x) - start.x, pz = double(point.z) - start.z;
			const double squaredLength = dx * dx + dz * dz;
			const double fraction = squaredLength ? std::clamp((px * dx + pz * dz) / squaredLength, 0.0, 1.0) : 0.0;
			const double x = px - fraction * dx, z = pz - fraction * dz;
			return x * x + z * z;
		}

		bool competitiveApproachClear(const RWall& opening, const vec2_fixed& start, const vec2_fixed& end)
		{
			const auto side = [](const vec2_fixed& a, const vec2_fixed& b, const vec2_fixed& point) {
				return (double(b.x) - a.x) * (double(point.z) - a.z) -
					(double(b.z) - a.z) * (double(point.x) - a.x);
			};
			const double reach = double(Radius) * Radius;
			for (const auto* portal : {&opening, static_cast<const RWall*>(opening.mirrorWall)})
			{
				const auto* sector = portal->sector;
				for (s32 i = 0; i < sector->wallCount; ++i)
				{
					const auto& wall = sector->walls[i];
					if (&wall == portal)
						continue;
					const auto& a = *wall.w0;
					const auto& b = *wall.w1;
					const bool crosses = side(start, end, a) * side(start, end, b) < 0 &&
						side(a, b, start) * side(a, b, end) < 0;
					if ((crosses || competitivePointToSegmentSquared(start, a, b) < reach ||
						competitivePointToSegmentSquared(end, a, b) < reach ||
						competitivePointToSegmentSquared(a, start, end) < reach ||
						competitivePointToSegmentSquared(b, start, end) < reach) && !competitivePortal(wall))
						return false;
				}
			}
			return true;
		}

		struct CompetitiveExit
		{
			const RWall* wall = nullptr;
			bool clearApproach = false;
		};

		CompetitiveExit competitiveExit(const SpawnPosition& spawn)
		{
			const auto* sector = spawn.sector;
			CompetitiveExit best;
			s64 bestDistance = INT64_MAX;
			for (s32 i = 0; i < sector->wallCount; ++i)
			{
				const auto& wall = sector->walls[i];
				if (!competitivePortal(wall) || !competitiveCore[wall.nextSector->index])
					continue;
				const fixed16_16 x = fixed16_16((s64(wall.w0->x) + wall.w1->x) / 2);
				const fixed16_16 z = fixed16_16((s64(wall.w0->z) + wall.w1->z) / 2);
				const fixed16_16 normalX = mul16(wall.wallDir.z, FIXED(3));
				const fixed16_16 normalZ = -mul16(wall.wallDir.x, FIXED(3));
				const s32 side = sector_pointInsideDF(wall.nextSector, x + normalX, z + normalZ) ? 1 : -1;
				const auto beyondX = x + side * normalX, beyondZ = z + side * normalZ;
				const vec2_fixed start{spawn.position.x, spawn.position.z};
				if (!sector_pointInsideDF(wall.nextSector, beyondX, beyondZ) ||
					collision_wallCollisionFromPath(spawn.sector, start.x, start.z, beyondX, beyondZ) != &wall)
					continue;

				fixed16_16 dx, dz;
				computeDirAndLength(x - start.x, z - start.z, &dx, &dz);
				const vec2_fixed beyond{x + mul16(dx, FIXED(3)), z + mul16(dz, FIXED(3))};
				// Prefer a straight route wide enough for the player body. A
				// tighter turn or a Use-operated route can still be an exit.
				const bool clear = sector_pointInsideDF(wall.nextSector, beyond.x, beyond.z) &&
					competitiveApproachClear(wall, start, beyond);
				const s64 distance = std::abs(s64(spawn.position.x) - x) + std::abs(s64(spawn.position.z) - z);
				if (clear > best.clearApproach || (clear == best.clearApproach && distance < bestDistance))
				{
					best = {&wall, clear};
					bestDistance = distance;
				}
			}
			return best;
		}

		s64 competitiveSpawnDistance(const SpawnPosition& a, const SpawnPosition& b)
		{
			return std::abs(s64(a.position.x) - b.position.x) + std::abs(s64(a.position.z) - b.position.z) +
				std::abs(s64(a.position.y) - b.position.y);
		}

		bool prepareCompetitiveSpawns()
		{
			competitiveAnchors.clear();
			const u64 seed = u64(Clock::now().time_since_epoch().count());
			std::seed_seq randomSeed{u32(seed), u32(seed >> 32)};
			competitiveSpawnRandom.seed(randomSeed);

			std::vector<bool> visited(s_levelState.sectorCount);
			competitiveCore.assign(s_levelState.sectorCount, false);
			std::vector<RSector*> largest;
			for (s32 index = 0; index < s_levelState.sectorCount; ++index)
			{
				auto* start = &s_levelState.sectors[index];
				constexpr auto unsafeTraversal = UnsafeCompetitiveRoom & ~SEC_FLAGS1_DOOR;
				if (visited[index] || (start->flags1 & unsafeTraversal) ||
					((start->flags1 & SEC_FLAGS1_DOOR) && !inf_competitiveDoorHeldOpen(start)))
					continue;
				visited[index] = true;
				std::vector<RSector*> component{start};
				for (size_t at = 0; at < component.size(); ++at)
				{
					auto* sector = component[at];
					for (s32 i = 0; i < sector->wallCount; ++i)
					{
						const auto& wall = sector->walls[i];
						if (!competitivePortal(wall) || visited[wall.nextSector->index] ||
							(wall.nextSector->flags1 & unsafeTraversal) ||
							((wall.nextSector->flags1 & SEC_FLAGS1_DOOR) && !inf_competitiveDoorHeldOpen(wall.nextSector)))
							continue;
						visited[wall.nextSector->index] = true;
						component.push_back(wall.nextSector);
					}
				}
				if (component.size() > largest.size())
					largest = std::move(component);
			}
			for (const auto* sector : largest)
				competitiveCore[sector->index] = true;

			for (auto* sector : largest)
			{
				const vec3_fixed center{fixed16_16((s64(sector->boundsMin.x) + sector->boundsMax.x) / 2),
					sector->floorHeight, fixed16_16((s64(sector->boundsMin.z) + sector->boundsMax.z) / 2)};
				const s64 width = s64(sector->boundsMax.x) - sector->boundsMin.x;
				const s64 depth = s64(sector->boundsMax.z) - sector->boundsMin.z;
				if ((sector->flags1 & UnsafeCompetitiveRoom) || width < FIXED(8) || depth < FIXED(8))
					continue;
				const size_t first = competitiveAnchors.size();
				const auto add = [&](const vec3_fixed& point)
				{
					const auto candidate = findSpawnPosition(point, sector, startingYaw, true, true, s_playerObject);
					if (candidate.sector && competitiveExit(candidate).wall &&
						std::none_of(competitiveAnchors.begin() + first, competitiveAnchors.end(), [&](const auto& existing) {
							return competitiveSpawnDistance(existing.spawn, candidate) < FIXED(8);
						}))
						competitiveAnchors.push_back({candidate});
				};
				add(center);
				const auto offsetX = width >= FIXED(24) ? fixed16_16(width / 4) : 0;
				const auto offsetZ = depth >= FIXED(24) ? fixed16_16(depth / 4) : 0;
				for (const s32 side : {-1, 1})
				{
					if (offsetX)
						add({center.x + side * offsetX, center.y, center.z});
					if (offsetZ)
						add({center.x, center.y, center.z + side * offsetZ});
				}
			}
			if (customMapIdentity)
			{
				std::vector<RSector*> authored;
				for (int i = 1; i <= MaxPlayers; ++i)
				{
					const auto name = "DMSpawn_" + std::to_string(i);
					const auto* marker = message_getAddress(name.c_str(), false);
					if (marker && marker->sector)
						authored.push_back(marker->sector);
				}
				const auto tagged = [&](const auto& entry)
				{
					return std::find(authored.begin(), authored.end(), entry.spawn.sector) != authored.end();
				};
				if (authored.size() >= 2 && std::count_if(competitiveAnchors.begin(), competitiveAnchors.end(), tagged) >= 2)
					competitiveAnchors.erase(std::remove_if(competitiveAnchors.begin(), competitiveAnchors.end(),
						[&](const auto& entry) { return !tagged(entry); }), competitiveAnchors.end());
			}
			if (competitiveAnchors.size() < 2)
			{
				TFE_System::logWrite(LOG_ERROR, "Coop", "Competitive map has fewer than two safe spawn rooms");
				return false;
			}

			// Partition the pool into equal groups using the axis between two
			// widely separated rooms. This leaves the original encounters open.
			const auto furthest = [](const SpawnPosition& origin)
			{
				return std::max_element(competitiveAnchors.begin(), competitiveAnchors.end(), [&](const auto& a, const auto& b) {
					return competitiveSpawnDistance(origin, a.spawn) < competitiveSpawnDistance(origin, b.spawn);
				})->spawn;
			};
			const auto west = furthest(competitiveAnchors.front().spawn);
			const auto east = furthest(west);
			std::stable_sort(competitiveAnchors.begin(), competitiveAnchors.end(), [&](const auto& a, const auto& b) {
				return competitiveSpawnDistance(west, a.spawn) - competitiveSpawnDistance(east, a.spawn) <
					competitiveSpawnDistance(west, b.spawn) - competitiveSpawnDistance(east, b.spawn);
			});
			bool reverseTeams = (competitiveSpawnRandom() & 1) != 0;
			if (customMapIdentity && teamMode(session->lobbySettings().mode))
			{
				const auto* rebels = message_getAddress("Rebel_Base", false);
				if (rebels && rebels->sector)
				{
					const auto* place = rebels->sector;
					const SpawnPosition center{rebels->sector, {
						fixed16_16((s64(place->boundsMin.x) + place->boundsMax.x) / 2), place->floorHeight,
						fixed16_16((s64(place->boundsMin.z) + place->boundsMax.z) / 2)}, 0};
					reverseTeams = competitiveSpawnDistance(center, west) > competitiveSpawnDistance(center, east);
				}
			}
			for (size_t i = 0; i < competitiveAnchors.size(); ++i)
				competitiveAnchors[i].team = ((i < competitiveAnchors.size() / 2) != reverseTeams) ?
					Team::Rebels : Team::Imperials;
			TFE_System::logWrite(LOG_MSG, "Coop", "Competitive spawn audit sectors=%zu connected=%zu anchors=%zu random_seed=%llu",
				visited.size(), largest.size(), competitiveAnchors.size(), static_cast<unsigned long long>(seed));
			return true;
		}

		void prepareCompetitiveSupplies(bool plans)
		{
			pickup_placeCompetitiveObjectiveRewards();
			ItemId supplies[]{
				ITEM_CANNON, ITEM_REVIVE, ITEM_CONCUSSION, ITEM_INVINCIBLE, ITEM_SUPERCHARGE, ITEM_MORTAR,
				ITEM_FUSION, ITEM_AUTOGUN, ITEM_RIFLE, ITEM_GOGGLES, ITEM_MASK, ITEM_CLEATS, ITEM_BATTERY,
				ITEM_MEDKIT, ITEM_SHIELD, ITEM_PLASMA, ITEM_MISSILES, ITEM_SHELLS, ITEM_ENERGY, ITEM_POWER,
				ITEM_DETONATORS, ITEM_MINES, ITEM_DETONATOR, ITEM_MINE, ITEM_SHELL, ITEM_MISSILE
			};
			// Supplies can reward crouch routes even when their small aperture
			// makes them unsuitable for an independent standing spawn.
			auto supplySectors = competitiveCore;
			if (!plans)
			{
				std::vector<const RSector*> reachable;
				for (s32 index = 0; index < s_levelState.sectorCount; ++index)
					if (supplySectors[index])
						reachable.push_back(&s_levelState.sectors[index]);
				for (size_t current = 0; current < reachable.size(); ++current)
				{
					const auto* sector = reachable[current];
					for (s32 index = 0; index < sector->wallCount; ++index)
					{
						const auto& wall = sector->walls[index];
						if (!competitivePortal(wall, CrouchHeight + ONE_16) || supplySectors[wall.nextSector->index] ||
							(wall.nextSector->flags1 & (SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING | SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE)))
							continue;
						supplySectors[wall.nextSector->index] = true;
						reachable.push_back(wall.nextSector);
					}
				}
			}
			std::vector<SpawnPosition> candidates;
			for (s32 index = 0; index < s_levelState.sectorCount; ++index)
			{
				auto* sector = &s_levelState.sectors[index];
				if ((!plans && !supplySectors[index]) || (plans && (sector == rebelBase || sector == imperialBase || sector == plansCenter)) ||
					(sector->flags1 & (UnsafeCompetitiveRoom & ~SEC_FLAGS1_SECRET)))
					continue;
				const s64 width = s64(sector->boundsMax.x) - sector->boundsMin.x;
				const s64 depth = s64(sector->boundsMax.z) - sector->boundsMin.z;
				const auto samples = [](s64 span) { return s32(std::clamp<s64>(span / FIXED(7) - 1, 1, 5)); };
				const s32 columns = samples(width);
				const s32 rows = samples(depth);
				fixed16_16 floor, ceiling;
				sector_getObjFloorAndCeilHeight(sector, sector->floorHeight, &floor, &ceiling);
				if (s64(floor) - ceiling < CrouchHeight + ONE_16)
					continue;
				for (s32 row = 0; row < rows; ++row)
				{
					const auto z = fixed16_16(sector->boundsMin.z + depth * (row + 1) / (rows + 1));
					for (s32 column = 0; column < columns; ++column)
					{
						const auto x = fixed16_16(sector->boundsMin.x + width * (column + 1) / (columns + 1));
						if (spawnClear(sector, x, floor, z, 0, s_playerObject))
							candidates.push_back({sector, {x, floor, z}, 0});
					}
				}
			}
			const size_t available = candidates.size();
			const u64 existing = pickup_competitiveSupplyMask();
			const auto needsPlacement = [existing](ItemId item) { return !(existing & (u64(1) << item)); };
			// Fill missing stock before doubling up on original supply, so a
			// compact arena still has the full range of equipment and ammo.
			std::stable_partition(std::begin(supplies), std::end(supplies), needsPlacement);
			std::vector<SpawnPosition> placed;
			for (const auto item : supplies)
			{
				while (!candidates.empty())
				{
					const auto separation = [&](const SpawnPosition& point)
					{
						s64 distance = INT64_MAX;
						for (const auto& prior : placed)
							distance = std::min(distance, competitiveSpawnDistance(point, prior));
						if (plans)
						{
							// Keep the heaviest weapons off the initial base approach.
							if (item == ITEM_CANNON || item == ITEM_CONCUSSION || item == ITEM_INVINCIBLE)
							{
								for (auto* base : {rebelBase, imperialBase})
									distance = std::min(distance, competitiveSpawnDistance(point, {base, arenaCenter(base), 0}));
							}
						}
						else if (placed.empty())
						{
							distance = competitiveSpawnDistance(point, {startingSector, startingPosition, 0});
						}
						return distance;
					};
					const auto best = std::max_element(candidates.begin(), candidates.end(),
						[&](const auto& a, const auto& b) { return separation(a) < separation(b); });
					const auto position = *best;
					candidates.erase(best);
					if (pickup_addCompetitiveSupply(item, position.sector, position.position))
					{
						placed.push_back(position);
						break;
					}
				}
			}
			const u64 stocked = pickup_competitiveSupplyMask();
			const bool complete = std::all_of(std::begin(supplies), std::end(supplies), [stocked](ItemId item) {
				return stocked & (u64(1) << item);
			});
			TFE_System::logWrite(complete ? LOG_MSG : LOG_WARNING, "Coop",
				"Competitive supply audit plans=%d candidates=%zu placed=%zu target=%zu original_stock=%llx stock=%llx",
				plans, available, placed.size(), size_t(TFE_ARRAYSIZE(supplies)),
				static_cast<unsigned long long>(existing), static_cast<unsigned long long>(stocked));
		}

		SpawnPosition findDeathmatchPosition(u8 slot)
		{
			if (captureThePlans())
				return findPlansSpawn(slot);
			const auto team = session->lobbyPlayer(slot).team;
			struct AvailableSpawn
			{
				SpawnPosition position;
				CompetitiveExit route;
				s64 distance;
			};
			std::vector<AvailableSpawn> available;
			const SecObject* moving = slot || coopDedicated ? players[slot].body : s_playerObject;
			for (const auto& anchor : competitiveAnchors)
			{
				if (team != Team::Auto && anchor.team != team)
					continue;
				const auto candidate = findSpawnPosition(anchor.spawn.position, anchor.spawn.sector, startingYaw, true, true, moving);
				if (!candidate.sector)
					continue;
				const auto route = competitiveExit(candidate);
				if (!route.wall)
					continue;
				s64 distance = INT64_MAX;
				for (u8 peer = 0; peer < MaxPlayers; ++peer)
				{
					const auto* player = peer != slot ? coopLivePlayer(peer) : nullptr;
					if (player)
						distance = std::min(distance, competitiveSpawnDistance(candidate, {player->sector, player->posWS, 0}));
				}
				available.push_back({candidate, route, distance});
			}
			if (available.empty())
				return {};
			std::sort(available.begin(), available.end(), [](const auto& a, const auto& b) {
				return a.route.clearApproach != b.route.clearApproach ?
					a.route.clearApproach : a.distance > b.distance;
			});
			// Choose among the strongest rooms while excluding a blocked or
			// exposed start if qualifying alternatives exist.
			const auto& safest = available.front();
			const auto safeEnd = std::find_if(available.begin(), available.end(), [&](const auto& candidate) {
				return candidate.route.clearApproach != safest.route.clearApproach ||
					(safest.distance >= FIXED(24) && candidate.distance < FIXED(12));
			});
			const size_t safeCount = size_t(safeEnd - available.begin());
			const size_t pool = std::min(safeCount, std::max<size_t>(2, (safeCount + 3) / 4));
			std::uniform_int_distribution<size_t> select(0, pool - 1);
			const auto& selected = available[select(competitiveSpawnRandom)];
			auto best = selected.position;
			const auto* wall = selected.route.wall;
			const auto x = fixed16_16((s64(wall->w0->x) + wall->w1->x) / 2);
			const auto z = fixed16_16((s64(wall->w0->z) + wall->w1->z) / 2);
			best.yaw = angle14_16(vec2ToAngle(x - best.position.x, z - best.position.z));
			TFE_System::logWrite(LOG_MSG, "Coop", "Competitive spawn slot=%u sector=%d exit=%d wall=%d clear_approach=%d x=%d z=%d pool=%zu",
				unsigned(slot), best.sector->index, wall->nextSector->index, wall->id, selected.route.clearApproach,
				best.position.x, best.position.z, pool);
			return best;
		}

		void resetDeathmatchInventory(PlayerInfo& inventory)
		{
			inventory = player_startingInventory();
		}

		bool limitedCampaignLives()
		{
			return session && session->lobbySettings().mode == GameMode::Campaign &&
				session->lobbySettings().lives == LivesMode::ThreeLives;
		}

		bool campaignEliminated(u8 slot)
		{
			if (slot >= MaxCampaignPlayers || !limitedCampaignLives())
				return false;
			if (!configuredHost)
			{
				const auto& replica = players[slot];
				return replica.hasSnapshot && !replica.snapshot.health && !replica.snapshot.lives;
			}
			if (!slot && !coopDedicated)
				return s_playerDying && s_lifeCount == 0;
			const auto& player = players[slot];
			if (player.body)
				return !player.inventory.health && !player.equipment.lives;
			const auto& detached = detachedPlayers[slot];
			return detached && !detached->inventory.health && !detached->equipment.lives;
		}

		bool allCampaignLivesExhausted()
		{
			if (!limitedCampaignLives())
				return false;
			const auto participants = session->membership();
			if (!participants)
				return false;
			for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
				if ((participants & playerBit(slot)) && !campaignEliminated(slot))
					return false;
			return true;
		}

		SpawnPosition objectiveRespawnAnchor()
		{
			// Read the authoritative native goals. Checkpoint serialization already preserves them.
			const char* level = agent_getLevelName();
			if (!level)
				return {};
			s32 sector = -1, x = 0, z = 0;
			bool useNativeSafe = false;
			if (activeMission == 2 && !strcasecmp(level, "TALAY") && s_levelState.complete[COMPL_ITEM][5])
			{
				sector = 228; // TALAY.GOL item goal 5 is the weapon sample, not item ID 3.
				useNativeSafe = true;
			}
			else if (activeMission == 4 && !strcasecmp(level, "TESTBASE") && s_levelState.complete[COMPL_ITEM][ITEM_PHRIK])
			{
				sector = 222; // Vault control room on the safe side of the core.
				x = -33;
				z = 107;
			}
			else if (activeMission == 5 && !strcasecmp(level, "GROMAS") && s_levelState.complete[COMPL_TRIG][0])
			{
				sector = 147; // Mine chamber approach beside the charge alcove.
				x = -370;
				z = 352;
			}
			else if (activeMission == 8 && !strcasecmp(level, "ROBOTICS") &&
				s_levelState.complete[COMPL_TRIG][0] && s_levelState.complete[COMPL_TRIG][1] &&
				s_levelState.complete[COMPL_TRIG][2] && s_levelState.complete[COMPL_TRIG][4])
			{
				sector = 216; // Native SAFE in a service corridor outside the gas sectors.
				useNativeSafe = true;
			}
			else if (activeMission == 11 && !strcasecmp(level, "IMPCITY") && s_levelState.complete[COMPL_ITEM][ITEM_DATATAPE])
			{
				sector = 388; // Native SAFE in the datatape vault approach, off the moving card lift.
				useNativeSafe = true;
			}
			if (sector < 0 || u32(sector) >= s_levelState.sectorCount)
				return {};
			auto* room = &s_levelState.sectors[sector];
			constexpr u32 unsafe = SEC_FLAGS1_DOOR | SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING |
				SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE;
			if (room->flags1 & unsafe)
				return {};
			if (useNativeSafe)
			{
				for (auto* safe = (Safe*)allocator_getHead(s_levelState.safeLoc); safe;
					safe = (Safe*)allocator_getNext(s_levelState.safeLoc))
				{
					if (safe->sector == room && sector_pointInsideDF(room, safe->x, safe->z))
						return {room, {safe->x, room->floorHeight, safe->z}, safe->yaw};
				}
				return {};
			}
			if (!sector_pointInsideDF(room, intToFixed16(x), intToFixed16(z)))
				return {};
			return {room, {intToFixed16(x), room->floorHeight, intToFixed16(z)}, 0};
		}

		SpawnPosition customRespawnAnchor()
		{
			if (!customMapIdentity)
				return {};
			for (s32 category : {COMPL_ITEM, COMPL_TRIG})
			{
				for (s32 objective = 0; objective < NUM_COMPLETE; ++objective)
				{
					if (!s_levelState.complete[category][objective])
						continue;
					const auto name = std::string(category == COMPL_ITEM ? "CoopItem_" : "CoopTrig_") + std::to_string(objective);
					const auto* address = message_getAddress(name.c_str(), false);
					if (!address || !address->sector)
						continue;
					auto* room = address->sector;
					if (room->flags1 & (SEC_FLAGS1_DOOR | SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING |
						SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE))
						continue;
					const auto x = fixed16_16((s64(room->boundsMin.x) + room->boundsMax.x) / 2);
					const auto z = fixed16_16((s64(room->boundsMin.z) + room->boundsMax.z) / 2);
					if (sector_pointInsideDF(room, x, z))
						return {room, {x, room->floorHeight, z}, startingYaw};
				}
			}
			return {};
		}

		SpawnPosition findRecoveryPosition(u8 slot, bool forceEntrance = false)
		{
			const SecObject* fallen = slot || coopDedicated ? players[slot].body : s_playerObject;
			const vec3_fixed origin = fallen ? fallen->posWS : startingPosition;
			const bool missionStart = forceEntrance || session->lobbySettings().deathRespawn == DeathRespawn::MissionStart;
			if (!missionStart)
			{
				std::vector<std::pair<s64, u8>> companions;
				for (u8 peer = 0; peer < MaxCampaignPlayers; ++peer)
				{
					const auto* body = peer == slot ? nullptr : coopLivePlayer(peer);
					if (!body || !body->sector)
						continue;
					const auto& pos = body->posWS;
					const s64 distance = std::abs(s64(origin.x) - pos.x) +
						std::abs(s64(origin.y) - pos.y) + std::abs(s64(origin.z) - pos.z);
					companions.emplace_back(distance, peer);
				}
				std::sort(companions.begin(), companions.end());
				for (const auto& companion : companions)
				{
					const auto* body = coopLivePlayer(companion.second);
					const auto spot = findSpawnPosition(body->posWS, body->sector, body->yaw, false, false, fallen, StandHeight);
					if (spot.sector)
						return spot;
				}
			}
			const SpawnPosition anchor = customMapIdentity ? customRespawnAnchor() : objectiveRespawnAnchor();
			if (anchor.sector)
			{
				// Retry if temporarily occupied; the original entrance would skip the return trip.
				return findSpawnPosition(anchor.position, anchor.sector, anchor.yaw, true, true, fallen, StandHeight);
			}
			const SpawnPosition start = coopDedicated ? findDedicatedEntrance() :
				findSpawnPosition(startingPosition, startingSector, startingYaw, true, false, fallen, StandHeight);
			if (start.sector)
			{
				return start;
			}
			SpawnPosition nearest;
			fixed16_16 bestDistance = COL_INFINITY;
			for (auto* safe = (Safe*)allocator_getHead(s_levelState.safeLoc); safe;
				safe = (Safe*)allocator_getNext(s_levelState.safeLoc))
			{
				if (!safe->sector)
				{
					continue;
				}
				const fixed16_16 distance = distApprox(startingPosition.x, startingPosition.z, safe->x, safe->z);
				if (distance < bestDistance)
				{
					const SpawnPosition spot = findSpawnPosition({safe->x, safe->sector->floorHeight, safe->z},
						safe->sector, safe->yaw, true, false, fallen, StandHeight);
					if (spot.sector)
					{
						bestDistance = distance;
						nearest = spot;
					}
				}
			}
			return nearest;
		}

		SpawnPosition findReconnectPosition(const PlayerState& pose, const char*& reason, bool trace)
		{
			if (pose.sector < s_levelState.sectorCount)
			{
				RSector* sector = &s_levelState.sectors[pose.sector];
				fixed16_16 floor, ceiling;
				const bool grounded = pose.flags & Grounded;
				sector_getObjFloorAndCeilHeight(sector, pose.y, &floor, &ceiling);
				const fixed16_16 height = bounded(pose.bodyHeight, CrouchHeight, StandHeight);
				const s64 top = s64(ceiling) + height;
				if (floor >= top)
				{
					const fixed16_16 y = grounded ? floor : fixed16_16(std::clamp<s64>(pose.y, top, floor));
					if (spawnClear(sector, pose.x, y, pose.z, height, nullptr, trace))
					{
						reason = y == pose.y ? "rejoin-pose" : "rejoin-floor";
						return {sector, {pose.x, y, pose.z}, angle14_16(pose.yaw)};
					}
				}
				else if (trace)
					TFE_System::logWrite(LOG_MSG, "Coop", "Reconnect position lacks clearance sector=%d floor=%d ceiling=%d height=%d",
						sector->index, floor, ceiling, height);
				reason = "rejoin-near-previous-pose";
				const auto nearby = findSpawnPosition({pose.x, pose.y, pose.z}, sector, angle14_16(pose.yaw),
					false, false, nullptr, height);
				if (nearby.sector)
				{
					return {nearby.sector, nearby.position, angle14_16(pose.yaw)};
				}
			}
			reason = "rejoin-mission-start-obstructed-pose";
			return findSpawnPosition(startingPosition, startingSector, startingYaw, true, false, nullptr,
				bounded(pose.bodyHeight, CrouchHeight, StandHeight));
		}

		void logPlacement(const char* reason, u8 slot, const vec3_fixed& before, s32 beforeSector,
			const SecObject* body, u32 input, u32 snapshot)
		{
			const auto& after = body->posWS;
			TFE_System::logWrite(LOG_MSG, "Coop",
				"Placement reason=%s slot=%u old=%d,%d,%d sector=%d new=%d,%d,%d sector=%d input=%u snapshot=%u mission=%u status=%u",
				reason, unsigned(slot), before.x, before.y, before.z, beforeSector, after.x, after.y, after.z,
				body->sector ? body->sector->index : -1, input, snapshot, unsigned(session->mission()), unsigned(session->status()));
		}

		SpawnPosition findRecoveryLanding(const SecObject& subject, const SecObject& destination)
		{
			RSector* sector = destination.sector;
			if (!sector || u32(sector->index) >= s_levelState.sectorCount ||
				&s_levelState.sectors[sector->index] != sector)
				return {};
			const auto origin = destination.posWS;
			// Try an adjacent spot in the same sector. The teammate's actual
			// position remains usable in tight passages and on small platforms.
			constexpr s32 offsets[][2] = {{4, 0}, {-4, 0}, {0, 4}, {0, -4}};
			for (const auto& offset : offsets)
			{
				const s64 x = s64(origin.x) + offset[0] * ONE_16;
				const s64 z = s64(origin.z) + offset[1] * ONE_16;
				if (x >= sector->boundsMin.x && x <= sector->boundsMax.x &&
					z >= sector->boundsMin.z && z <= sector->boundsMax.z &&
					spawnClear(sector, s32(x), origin.y, s32(z),
						std::max(CrouchHeight, destination.worldHeight), &subject))
					return {sector, {s32(x), origin.y, s32(z)}, subject.yaw};
			}
			return {sector, origin, subject.yaw};
		}

		bool stageDistantRecoveryProbe()
		{
			const auto* host = s_playerObject;
			auto* guest = players[1].body;
			for (u32 i = 0; i < s_levelState.sectorCount; ++i)
			{
				auto* sector = &s_levelState.sectors[i];
				if (sector == host->sector || sector->secHeight ||
					sector->flags1 & (SEC_FLAGS1_DOOR | SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING |
						SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE) ||
					s64(sector->floorHeight) - sector->ceilingHeight < FIXED(8))
					continue;
				const vec3_fixed center{fixed16_16((s64(sector->boundsMin.x) + sector->boundsMax.x) / 2),
					sector->floorHeight, fixed16_16((s64(sector->boundsMin.z) + sector->boundsMax.z) / 2)};
				if (std::max(std::abs(s64(center.x) - host->posWS.x), std::abs(s64(center.z) - host->posWS.z)) < FIXED(80) ||
					!spawnClear(sector, center.x, center.y, center.z))
					continue;
				stageEnvironmentPlayer(guest, sector, center, 0);
				TFE_System::logWrite(LOG_MSG, "Coop", "Recovery probe distant host=%d guest=%d", host->sector->index, sector->index);
				return true;
			}
			return false;
		}

		bool recoveryAllowed(u8 subject, u8 destination)
		{
			return session->lobbySettings().allowRecovery && subject != destination &&
				(session->membership() & playerBit(subject)) && (session->membership() & playerBit(destination)) &&
				coopLivePlayer(subject) && coopLivePlayer(destination);
		}

		bool placeRecovery(const RecoveryState& request)
		{
			if (!recoveryAllowed(request.subject, request.destination))
				return false;
			SecObject* subject = coopLivePlayer(request.subject);
			const SecObject* destination = coopLivePlayer(request.destination);
			const auto spot = findRecoveryLanding(*subject, *destination);
			if (!spot.sector || !subject->sector)
				return false;
			fixed16_16 floor, ceiling;
			sector_getObjFloorAndCeilHeight(spot.sector, spot.position.y, &floor, &ceiling);
			const vec3_fixed before = subject->posWS;
			const s32 beforeSector = subject->sector->index;
			setSector(subject, spot.sector);
			subject->posWS = spot.position;
			subject->worldHeight = bounded(destination->worldHeight, CrouchHeight, StandHeight);
			obj3d_computeTransform(subject);
			auto& player = players[request.subject];
			player.commands.clear();
			player.input = {};
			player.velocity = {};
			player.momentum = {};
			player.surfaceVelocity = {};
			player.surfaceTicks = player.fallDistance = player.landingSpeed = player.landingImpact = 0;
			player.floor = floor;
			player.grounded = spot.position.y >= floor;
			++player.movementEpoch;
			player.requireInputEpoch = request.subject != 0 || coopDedicated;
			if (!player.requireInputEpoch)
				player_syncCoopPlacement();
			logPlacement("accepted-recovery", request.subject, before, beforeSector, subject, player.inputAck, publishTick);
			return true;
		}

		void updateRecovery(const RecoveryState& state)
		{
			auto& request = recoveryRequests[state.subject];
			const bool fresh = !request || request->state.id != state.id;
			if (state.outcome == RecoveryOutcome::Pending)
			{
				const auto expiry = fresh ? Clock::now() + std::chrono::seconds(20) : request->expires;
				request = Recovery{state, expiry};
			}
			else if (!fresh)
				request.reset();
			const u8 local = session->localSlot();
			if (local != state.subject && local != state.destination && local != state.requester)
				return;
			if (state.outcome == RecoveryOutcome::Pending && fresh && local != state.requester)
			{
				const std::string label = coopPlayerLabel(state.requester).substr(0, 18) + " requests recovery to " +
					coopPlayerLabel(state.destination).substr(0, 18) + ". Alt+F1 to respond.";
				hud_sendTextMessage(label.c_str(), 1, false);
			}
			else if (state.outcome != RecoveryOutcome::Pending)
			{
				const char* message = state.outcome == RecoveryOutcome::Completed ? "Recovery teleport complete." :
					state.outcome == RecoveryOutcome::Declined ? "Recovery request declined." :
					state.outcome == RecoveryOutcome::Expired ? "Recovery request expired." :
					"Recovery unavailable. Choose a living teammate in this mission.";
				hud_sendTextMessage(message, 1, false);
			}
		}

		void sendRecovery(const RecoveryState& state)
		{
			session->publishRecovery(state);
			updateRecovery(state);
			TFE_System::logWrite(LOG_MSG, "Coop", "Recovery id=%u requester=%u subject=%u destination=%u accepted=%u outcome=%u",
				state.id, unsigned(state.requester), unsigned(state.subject), unsigned(state.destination),
				unsigned(state.approved), unsigned(state.outcome));
		}

		void resolveRecovery(RecoveryState state)
		{
			const u8 required = playerBit(state.subject) | playerBit(state.destination);
			if (state.outcome == RecoveryOutcome::Pending && (state.approved & required) == required)
				state.outcome = placeRecovery(state) ? RecoveryOutcome::Completed : RecoveryOutcome::Unavailable;
			sendRecovery(state);
		}

		bool requestRecovery(u8 requester, u8 subject, u8 destination)
		{
			const auto now = Clock::now();
			if (requester >= MaxPlayers || subject >= MaxPlayers || destination >= MaxPlayers ||
				now < recoveryRateLimit[requester] || recoveryRequests[subject])
				return false;
			recoveryRateLimit[requester] = now + std::chrono::seconds(4);
			if (++nextRecoveryId == 0)
				++nextRecoveryId;
			RecoveryState state{nextRecoveryId, requester, subject, destination, u8(playerBit(requester))};
			if (!recoveryAllowed(subject, destination))
				state.outcome = RecoveryOutcome::Unavailable;
			resolveRecovery(state);
			return true;
		}

		bool answerRecovery(u8 voter, u32 id, bool accept)
		{
			for (const auto& request : recoveryRequests)
			{
				if (!request || request->state.id != id || (voter != request->state.subject && voter != request->state.destination))
					continue;
				auto state = request->state;
				if (request->expires <= Clock::now())
					state.outcome = RecoveryOutcome::Expired;
				else if (!accept)
					state.outcome = RecoveryOutcome::Declined;
				else
				{
					if (state.approved & playerBit(voter))
						return false;
					state.approved |= playerBit(voter);
				}
				resolveRecovery(state);
				return true;
			}
			return false;
		}

		void checkRecovery(Clock::time_point now)
		{
			for (const auto& request : recoveryRequests)
			{
				if (!request)
					continue;
				auto state = request->state;
				if (request->expires <= now)
					state.outcome = RecoveryOutcome::Expired;
				else if (!(session->membership() & playerBit(state.requester)) || !recoveryAllowed(state.subject, state.destination))
					state.outcome = RecoveryOutcome::Unavailable;
				if (state.outcome != RecoveryOutcome::Pending)
					sendRecovery(state);
			}
		}

		void rallyNotice(const char* message, const char* display)
		{
			hud_sendTextMessage(display, 0, false);
			TFE_System::logWrite(LOG_MSG, "Coop", "Extraction HUD: %s", message);
			if (rallyProbe && session->localSlot() < 2)
			{
				rallyProbeCapture = !rallyActive ? "Screenshots/extraction-gathering.png" :
					"Screenshots/extraction-majority.png";
				rallyProbeCaptureAt = Clock::now() + std::chrono::milliseconds(180);
			}
		}

		void updateRally(const RallyState& state)
		{
			if (!rallyActive && !state.majority)
			{
				constexpr char message[] = "Mission Success, all players gather at ending.";
				rallyNotice(message, message);
			}
			if (state.majority && (!rallyActive || !rally.majority))
				rallyNotice("Not all players have reached the end. Majority vote on mission ending now.",
					"Not all players have reached the end.\nMajority vote on mission ending now.");
			if (rally.countdown && !state.countdown && !state.passed())
				rallyNotice("Off-site extraction cancelled.", "Off-site extraction cancelled.");
			rallyActive = true;
			rally = state;
		}

		void gatherRally()
		{
			const u8 connected = u8(session->activeMembership());
			u8 living = 0, present = 0;
			for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
			{
				const SecObject* body = connected & playerBit(slot) ? coopLivePlayer(slot) : nullptr;
				if (!body)
					continue;
				living |= playerBit(slot);
				if (body->sector && body->sector->index == rally.sector)
					present |= playerBit(slot);
			}
			RallyState updated = rally;
			updated.refresh(connected, living, present, Clock::now() - rallyStarted >= std::chrono::seconds(5));
			if (updated.required != rally.required || updated.living != rally.living || updated.gathered != rally.gathered ||
				updated.votes != rally.votes || updated.noVotes != rally.noVotes || updated.majority != rally.majority)
			{
				updateRally(updated);
				session->publishRally(rally);
			}
		}

		bool voteExtraction(u8 voter, bool yes = true)
		{
			if (s_levelComplete || !agent_canCompleteMission() || coopDeathmatch() ||
				!(session->activeMembership() & playerBit(voter)) || !coopLivePlayer(voter))
				return false;
			if (!rallyActive)
			{
				if (!yes)
					return false;
				RallyState state;
				state.majority = true;
				rallyStarted = Clock::now();
				updateRally(state);
			}
			gatherRally();
			if (!rally.cast(voter, yes))
				return false;
			session->publishRally(rally);
			TFE_System::logWrite(LOG_MSG, "Coop", "Extraction ballot slot=%u yes=%u total=%u threshold=%u majority=%d",
				unsigned(voter), unsigned(yes), RallyState::count(rally.votes), rally.threshold(), rally.majority);
			return true;
		}

		void checkRally()
		{
			if (!rallyActive || s_levelComplete)
				return;
			gatherRally();
			if (!rallyProbe && (campaignProbe || coopIsTalayProbe(interactionProbe)) && !rallyStaged &&
				Clock::now() - rallyStarted >= std::chrono::seconds(2))
			{
				const bool outsideVote = !(rally.gathered & playerBit(0)) && voteExtraction(0);
				TFE_System::logWrite(LOG_MSG, "Coop", "Extraction gathering mission=%d required=%u arrived=%u votes=%u outsideVote=%d",
					activeMission, unsigned(rally.required), unsigned(rally.gathered), unsigned(rally.votes), outsideVote);
				rallyStaged = true;
				if (rally.sector < s_levelState.sectorCount)
				{
					SecObject* anchor = nullptr;
					for (u8 slot = 0; slot < MaxPlayers && !anchor; ++slot)
						if (rally.gathered & playerBit(slot))
							anchor = coopLivePlayer(slot);
					for (u8 slot = 0; anchor && slot < MaxPlayers; ++slot)
					{
						if (!(rally.required & playerBit(slot)) || (rally.gathered & playerBit(slot)))
							continue;
						if (auto* body = coopLivePlayer(slot))
						{
							const auto spot = findSpawnPosition(anchor->posWS, anchor->sector, anchor->yaw, false, true);
							setSector(body, anchor->sector);
							body->posWS = spot.sector ? spot.position : anchor->posWS;
							if (!slot) player_syncCoopPlacement();
							else ++players[slot].movementEpoch;
						}
					}
				}
			}
			if ((campaignProbe || coopIsTalayProbe(interactionProbe)) && rallyStaged && (rally.gathered & playerBit(0)))
				voteExtraction(0);
			const bool objectives = agent_canCompleteMission();
			const auto now = Clock::now();
			if (objectives && rally.offsiteApproved())
			{
				if (!rallyDeadline)
				{
					rallyDeadline = now + std::chrono::seconds(5);
					TFE_System::logWrite(LOG_MSG, "Coop", "Off-site extraction countdown started");
				}
				const auto remaining = std::chrono::ceil<std::chrono::seconds>(*rallyDeadline - now).count();
				const u8 seconds = u8(std::max<decltype(remaining)>(0, remaining));
				if (seconds && seconds != rally.countdown)
				{
					rally.countdown = seconds;
					session->publishRally(rally);
				}
			}
			else if (rallyDeadline)
			{
				rallyDeadline.reset();
				rally.countdown = 0;
				session->publishRally(rally);
				TFE_System::logWrite(LOG_MSG, "Coop", "Off-site extraction countdown cancelled");
			}
			if (objectives && (rally.passed() || (rallyDeadline && now >= *rallyDeadline)))
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Extraction votes accepted mission=%d gathered=%u votes=%u",
					activeMission, unsigned(rally.gathered), unsigned(rally.votes));
				agent_levelComplete();
				agent_createLevelEndTask();
			}
		}

		bool spawnPlayer(u8 slot, Player& player, const SpawnPosition& spawn)
		{
			if (!spawn.sector)
			{
				return false;
			}
			const bool initial = !player.body;
			player.respawnAtEntrance = false;
			if (initial)
			{
				player.body = makeBody(spawn.sector, spawn.position, slot);
			}
			if (!player.body)
			{
				return false;
			}
			setSector(player.body, spawn.sector);
			player.body->posWS = spawn.position;
			player.body->worldWidth = Radius;
			player.body->worldHeight = StandHeight;
			player.body->pitch = player.body->roll = 0;
			player.body->yaw = spawn.yaw;
			obj3d_computeTransform(player.body);
			fixed16_16 ceiling;
			sector_getObjFloorAndCeilHeight(spawn.sector, spawn.position.y, &player.floor, &ceiling);
			player.velocity = {};
			player.momentum = {};
			player.headwaveTarget = 0;
			player.surfaceVelocity = {};
			player.surfaceTicks = player.fallDistance = player.landingSpeed = player.landingImpact = 0;
			++player.movementEpoch;
			player.input = {};
			player.grounded = spawn.position.y >= player.floor;
			player.jumped = player.used = player.crouched = false;
			player.weaponFire = {};
			player.fireHeld = player.godMode = false;
			player.cheatMovement = 0;
			player.shotSequence = 0;
			player.damagedAt = {};
			player.spawnedOnce = true;
			if (initial && carriedInventory[slot])
			{
				player.inventory = *carriedInventory[slot];
				carriedInventory[slot].reset();
			}
			else if (initial)
			{
				player.inventory = player_startingInventory();
			}
			if (initial)
			{
				player.equipment.battery = s_batteryPowerMax;
				if (confiscateNewPlayers && !s_levelState.complete[COMPL_ITEM][6])
				{
					if (jabbaProbe) { player.inventory.ammoEnergy = 67; }
					player.confiscatedInventory = player.inventory;
					player_clearConfiscatedItems(player.inventory);
					player.inventory.curWeapon = WPN_FIST;
					if (jabbaProbe)
					{
						TFE_System::logWrite(LOG_MSG, "Coop", "Inventory probe confiscated slot=%u weapon=%d energy=%d pistol=%d",
							unsigned(slot), player.inventory.curWeapon, player.inventory.ammoEnergy, player.inventory.itemPistol != 0);
					}
				}
			}
			player.equipment.invincibleUntil = player.equipment.superchargeUntil = 0;
			if (initial && carriedLives[slot])
			{
				player.equipment.lives = std::max(3, *carriedLives[slot]);
				carriedLives[slot].reset();
			}
			player.equipment.headlamp = player.equipment.goggles = player.equipment.mask = false;
			player.inventory.health = s_healthMax;
			player.inventory.healthFract = 0;
			const s32 spawnShields = initial ? std::max(100, player.inventory.shields) : 100;
			player.inventory.shields = std::min(s_shieldsMax, spawnShields);
			player.inventory.newWeapon = -1;
			return true;
		}

		fixed16_16 nativeAxis(s16 axis)
		{
			return fixed16_16(axis) * 2;
		}

		void logMotionSnapshot(const char* stage, const PlayerState& state)
		{
			TFE_System::logWrite(LOG_MSG, "Coop",
				"Motion snapshot stage=%s slot=%u snapshot=%u ack=%u sector=%u pos=%d,%d,%d momentum=%d,%d",
				stage, unsigned(state.slot), state.tick, state.inputAck, unsigned(state.sector),
				state.x, state.y, state.z, state.momentumX, state.momentumZ);
		}

		u32 motionPlaneTick(const RSector* sector)
		{
			if (!sector)
				return 0;
			const auto it = replicaPlanes.find(sector->index);
			return it == replicaPlanes.end() ? 0 : it->second.sample.tick;
		}

		void logMotionStep(const Player& player, const SecObject& body, const PlayerInput& input,
			fixed16_16 delta, bool authoritative, bool livePrediction, const CoopCollisionTrace& trace,
			const RSector& sector, const vec3_fixed& before, const vec2_fixed& momentum, fixed16_16 dx, fixed16_16 dz,
			const CoopPlayerCollision& collision, const char* decision)
		{
			const s32 slot = authoritative ? coopPlayerSlot(&body) : session->localSlot();
			const char* stage = authoritative ? "host" : livePrediction ? "live" : "replay";
			const u32 snapshot = authoritative ? publishTick : player.snapshot.tick;
			const u32 ack = authoritative ? player.inputAck : player.snapshot.inputAck;
			const vec3_fixed& after = body.posWS;
			TFE_System::logWrite(LOG_MSG, "Coop",
				"Motion step stage=%s slot=%d input=%u snapshot=%u ack=%u requested_dt=%u applied_dt=%d engine_tick=%u "
				"axes=%d,%d turn=%d buttons=%u yaw=%d sector=%d,%d before=%d,%d,%d after=%d,%d,%d momentum=%d,%d->%d,%d "
				"requested=%d,%d accepted=%d,%d hit=%d moved=%d slide=%d,%d result=%s plane_tick=%u,%u support=%d floor=%d ceiling=%d",
				stage, slot, input.tick, snapshot, ack, unsigned(input.duration), delta, unsigned(s_curTick),
				int(input.forward), int(input.strafe), int(input.turn), unsigned(input.buttons), int(body.yaw),
				sector.index, body.sector->index, before.x, before.y, before.z, after.x, after.y, after.z,
				momentum.x, momentum.z, player.momentum.x, player.momentum.z, dx, dz, after.x - before.x, after.z - before.z,
				collision.hit, collision.moved, collision.slide.x, collision.slide.z, decision,
				authoritative ? 0 : motionPlaneTick(&sector), authoritative ? 0 : motionPlaneTick(collision.support),
				collision.support ? collision.support->index : -1, collision.floor, collision.ceiling);

			for (unsigned i = 0; i < trace.count; ++i)
			{
				const auto& attempt = trace.attempts[i];
				if (!std::strcmp(attempt.decision, "accepted") ||
					(i == 0 && !std::strcmp(attempt.decision, "no-displacement")))
					continue;
				const RWall* wall = attempt.wall;
				const RSector* featureSector = attempt.sector;
				TFE_System::logWrite(LOG_MSG, "Coop",
					"Motion contact stage=%s slot=%d input=%u snapshot=%u ack=%u attempt=%u decision=%s trial=%d,%d "
					"slide=%d,%d feature_sector=%d wall_sector=%d wall=%d adjacent=%d object_index=%d object_flags=%u "
					"object_id=%u object_tick=%u object_pos=%d,%d,%d vertices=%d,%d,%d,%d vertex_ticks=%u,%u plane_ticks=%u,%u engine_tick=%u",
					stage, slot, input.tick, snapshot, ack, i + 1, attempt.decision,
					attempt.displacement.x, attempt.displacement.z, attempt.slide.x, attempt.slide.z,
					featureSector ? featureSector->index : -1, wall ? wall->sector->index : -1, wall ? wall->id : -1,
					wall && wall->nextSector ? wall->nextSector->index : -1, attempt.objectIndex, attempt.objectFlags,
					attempt.objectId, attempt.objectTick, attempt.objectPosition.x, attempt.objectPosition.y, attempt.objectPosition.z,
					wall ? wall->w0->x : 0, wall ? wall->w0->z : 0, wall ? wall->w1->x : 0, wall ? wall->w1->z : 0,
					wall && !authoritative ? coopWorldVertexSampleTick(*wall, false) : 0,
					wall && !authoritative ? coopWorldVertexSampleTick(*wall, true) : 0,
					authoritative ? 0 : motionPlaneTick(featureSector ? featureSector : wall ? wall->sector : nullptr),
					wall && !authoritative ? motionPlaneTick(wall->nextSector) : 0, unsigned(s_curTick));
			}
		}

		CoopPlayerCollision stepMovement(Player& player, SecObject* body, const PlayerInput& input,
			fixed16_16 delta, bool authoritative, bool livePrediction = false)
		{
			body->yaw = angle14_16((body->yaw + input.turn) & YawMask);
			body->pitch = angle14_16(bounded(s32(body->pitch) + input.look, -PitchLimit, PitchLimit));
			if (!delta)
			{
				if (motionDetail)
					logMotionStep(player, *body, input, delta, authoritative, livePrediction, {}, *body->sector,
						body->posWS, player.momentum, 0, 0, {}, "zero-duration");
				return {};
			}

			fixed16_16 floor, ceiling;
			sector_getObjFloorAndCeilHeight(body->sector, body->posWS.y, &floor, &ceiling);
			if (livePrediction && !(player.cheatMovement & CheatFly))
				playerUpdateFallScream(floor - body->posWS.y, player.velocity.y);
			const auto* sector = body->sector;
			const bool second = body->posWS.y != sector->floorHeight;
			vec2_fixed current{};
			if (!second || body->posWS.y == sector->floorHeight + sector->secHeight)
			{
				current = authoritative ? playerSurfaceMotion(body->sector, second) :
					replicaSurfaceMotion[sector->index][second];
			}
			const bool movingSurface = current.x || current.z;
			if (movingSurface)
				player.surfaceVelocity = current;
			const bool fly = (player.cheatMovement & CheatFly) != 0;
			const bool noclip = (player.cheatMovement & CheatNoclip) != 0;
			const bool jump = (input.buttons & Jump) != 0;
			if (!fly && jump && !player.jumped && player.grounded)
			{
				if (authoritative || livePrediction)
					playerPlayCoopJump(body, authoritative ? coopPlayerSlot(body) : -1);
				player.velocity.y = playerCoopJumpImpulse();
				player.grounded = false;
				player.jumped = true;
			}
			else if (!jump)
			{
				player.jumped = false;
			}
			const bool wasAirborne = !player.grounded;

			const vec3_fixed previous = body->posWS;
			const vec2_fixed previousMomentum = motionDetail ? player.momentum : vec2_fixed{};
			CoopCollisionTrace trace{};
			const vec2_fixed velocity = playerCoopHorizontal(body, player.momentum, nativeAxis(input.forward),
				nativeAxis(input.strafe), delta, player.grounded, (input.buttons & Run) != 0,
				(input.buttons & Slow) != 0, player.equipment.wearingCleats, movingSurface);
			const fixed16_16 dx = mul16(velocity.x + player.surfaceVelocity.x, delta);
			const fixed16_16 dz = mul16(velocity.z + player.surfaceVelocity.z, delta);
			CoopPlayerCollision collision{};
			if (fly)
			{
				player.velocity.y = jump ? -FIXED(12) : (input.buttons & Crouch) ? FIXED(12) : 0;
				player.jumped = jump;
			}
			if (noclip)
			{
				const fixed16_16 x = body->posWS.x + dx;
				const fixed16_16 z = body->posWS.z + dz;
				if (RSector* target = sector_which3D(x, body->posWS.y - HALF_16, z))
				{
					setSector(body, target);
					body->posWS.x = x;
					body->posWS.z = z;
					collision.moved = dx || dz;
				}
				collision.support = body->sector;
				sector_getObjFloorAndCeilHeight(body->sector, body->posWS.y, &collision.floor, &collision.ceiling);
			}
			else
			{
				collision = playerMoveCoopObject(body, dx, dz, player.velocity.y, delta, authoritative,
					motionDetail ? &trace : nullptr);
			}
			player.moved = collision.moved;
			player.againstProbeWall = movementProbeWall && movementProbeWall == collision.wall;
			player.velocity.x = player.moved && delta ? div16(body->posWS.x - previous.x, delta) : 0;
			player.velocity.z = player.moved && delta ? div16(body->posWS.z - previous.z, delta) : 0;
			if ((dx || dz) && !player.moved)
			{
				player.momentum = {};
			}
			else if (player.moved && collision.hit)
			{
				// The native controller projects carried velocity onto the wall. The
				// cylinder correction in accepted displacement carries no momentum.
				const auto& slide = collision.slide;
				const fixed16_16 projected = mul16(player.momentum.x, slide.x) + mul16(player.momentum.z, slide.z);
				player.momentum = {mul16(projected, slide.x), mul16(projected, slide.z)};
			}
			if (collision.hit && (collision.slide.x || collision.slide.z))
			{
				const auto& slide = collision.slide;
				const fixed16_16 projected = mul16(player.surfaceVelocity.x, slide.x) + mul16(player.surfaceVelocity.z, slide.z);
				player.surfaceVelocity = {mul16(projected, slide.x), mul16(projected, slide.z)};
			}
			player.surfaceTicks += delta * TICKS_PER_SECOND;
			playerDecaySurfaceMotion(player.surfaceVelocity, floor16(player.surfaceTicks));
			player.surfaceTicks = fract16(player.surfaceTicks);
			player.headwaveTarget = playerHeadwaveTarget(body, player.momentum, player.moved, player.equipment.wearingCleats);
			floor = player.floor = collision.floor;
			ceiling = collision.ceiling;
			if (!fly) { player.velocity.y += mul16(s_gravityAccel, delta); }
			body->posWS.y += mul16(player.velocity.y, delta);
			if (body->posWS.y >= floor)
			{
				body->posWS.y = floor;
				player.grounded = true;
				if (livePrediction)
					playerStopFallScream();
				if (wasAirborne && authoritative && !fly && player.fallDistance)
				{
					RSector* support = collision.support ? collision.support : body->sector;
					playerPlayRemoteLanding(body, support, player.fallDistance);
					message_sendToSector(support, body, INF_EVENT_LAND, MSG_TRIGGER);
					player.landingImpact = player.velocity.y;
					player.landingSpeed = playerLandingCompression(player.landingImpact);
					player.landingEyeHeight = body->worldHeight;
				}
				player.fallDistance = 0;
				player.velocity.y = 0;
			}
			else
			{
				player.grounded = false;
				if (s64(body->posWS.y) - body->worldHeight - ONE_16 < ceiling)
				{
					body->posWS.y = std::min(floor, ceiling + body->worldHeight + ONE_16);
					player.velocity.y = std::max(fixed16_16(0), player.velocity.y);
				}
			}
			const auto stanceSpeed = playerStanceSpeed(player.grounded && (input.buttons & Crouch),
				(input.buttons & Run) != 0, (input.buttons & Slow) != 0);
			body->worldHeight = std::min(playerEyeHeightLimit(body->posWS.y, ceiling),
				std::max(playerLandingEyeFloor(body->sector, CrouchHeight),
					body->worldHeight - mul16(stanceSpeed, delta)));
			player.crouched = body->worldHeight < StandHeight;
			const bool crushing = body->worldHeight < CrouchHeight && (!noclip || !fly);
			if (livePrediction)
				playerUpdateCrushSound(crushing);
			if (motionDetail)
			{
				const char* decision = collision.moved ? "accepted" : "no-displacement";
				if (!collision.moved && (dx || dz))
				{
					if (noclip)
						decision = "no-target-sector";
					else
					{
						const auto& last = trace.attempts[trace.count - 1];
						decision = trace.count == 4 && (last.slide.x || last.slide.z) ? "retry-limit" : last.decision;
					}
				}
				logMotionStep(player, *body, input, delta, authoritative, livePrediction, trace, *sector,
					previous, previousMomentum, dx, dz, collision, decision);
			}
			if (authoritative && crushing)
			{
				coopDamageRemote(body, 0, playerCrushingDamage(delta));
				body->worldHeight = playerLandingEyeFloor(body->sector, CrouchHeight);
				message_sendToSector(collision.support ? collision.support : body->sector, body, 0, MSG_CRUSH);
				if (!player.inventory.health)
					return collision;
			}
			if (fly) { player.fallDistance = 0; }
			else if (!player.grounded)
				player.fallDistance = std::max(player.fallDistance, floor - body->posWS.y);
			if (authoritative && player.landingSpeed > 0)
			{
				player.landingEyeHeight -= mul16(player.landingSpeed, delta);
				player.landingSpeed = std::max(0, player.landingSpeed - mul16(FIXED(20), delta));
				const auto eyeFloor = playerLandingEyeFloor(body->sector, FIXED(2));
				if (player.landingEyeHeight < eyeFloor)
				{
					player.landingEyeHeight = eyeFloor;
					if (const auto damage = playerLandingDamage(player.landingImpact))
					{
						const s32 shields = player.inventory.shields;
						coopDamageRemote(body, damage, 0);
						TFE_System::logWrite(LOG_MSG, "Coop", "Landing damage slot=%d sector=%d impact=%d damage=%d health=%d shields=%d,%d",
							coopPlayerSlot(body), body->sector->index, player.landingImpact, damage, player.inventory.health,
							shields, player.inventory.shields);
					}
					player.landingImpact = 0;
				}
			}
			return collision;
		}

		void moveRemote(Player& player, const PlayerInput& input, fixed16_16 delta)
		{
			SecObject* body = player.body;
			CoopEquipment& equipment = player.equipment;
			const u16 toggles = input.buttons & EquipmentToggles;
			if (toggles & ToggleHeadlamp)
			{
				equipment.headlamp = !equipment.headlamp && equipment.battery > 0;
				if (hostRespawnProbe)
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Headlamp probe authority active=%d battery=%d",
						equipment.headlamp, equipment.battery);
				}
			}
			if ((toggles & ToggleGoggles) && player.inventory.itemGoggles)
			{
				equipment.goggles = !equipment.goggles && equipment.battery > 0;
			}
			if ((toggles & ToggleGasmask) && player.inventory.itemMask)
			{
				equipment.mask = !equipment.mask && equipment.battery > 0;
			}
			if ((toggles & ToggleCleats) && player.inventory.itemCleats)
			{
				equipment.wearingCleats = !equipment.wearingCleats;
			}
			equipment.battery = std::max(0, equipment.battery - player_equipmentDrain(delta,
				equipment.headlamp, equipment.goggles, equipment.mask));
			if (!equipment.battery)
			{
				equipment.headlamp = equipment.goggles = equipment.mask = false;
			}
			const CoopPlayerCollision collision = stepMovement(player, body, input, delta, true);
			obj3d_computeTransform(body);
			if (!player.inventory.health)
				return;
			const fixed16_16 damage = player_coopHazardDamage(body->sector->flags1, player.grounded, equipment.mask,
				collision.wall && (collision.wall->flags1 & WF1_DAMAGE_WALL), delta);
			if (damage > 0)
			{
				coopDamageRemote(body, damage, 0);
				if (!player.inventory.health)
				{
					return;
				}
			}
			const s32 previousWeapon = player.inventory.curWeapon;
			playerCollectCoopPickups(body);
			// The native pickup marks only newly granted weapons for selection.
			// Its separate Automount toggle governs empty-weapon behavior.
			const s32 pickupSelection = player.inventory.newWeapon;
			player.inventory.newWeapon = -1;
			const s32 cycledWeapon = weapon_cycleOwned(player.inventory, player.inventory.curWeapon, input.weaponCycle);
			const u8 requested = input.weaponRequest;
			player.inventory.curWeapon = weapon_isOwned(player.inventory, requested) ? requested :
				weapon_isOwned(player.inventory, pickupSelection) ? pickupSelection : cycledWeapon;
			player.inventory.maxWeapon = std::max(player.inventory.maxWeapon, player.inventory.curWeapon);
			if (weaponPickupProbe && previousWeapon != player.inventory.curWeapon)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Weapon selection slot=%d from=%d to=%d ammo=%d pickup=%d",
					coopPlayerSlot(body), previousWeapon, player.inventory.curWeapon, player.inventory.ammoEnergy, pickupSelection);
			}
			const bool use = (input.buttons & Use) != 0;
			if (use && !player.used)
			{
				vec2_fixed forward;
				sinCosFixed(body->yaw, &forward.x, &forward.z);
				playerUseAction(body, forward);
				if (worldProbe)
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Remote input reached native use handling");
				}
			}
			player.used = use;
			if (previousWeapon != player.inventory.curWeapon)
			{
				player.shotSequence = 0;
			}
			const bool supercharged = player.equipment.supercharged();
			const s32* primaryAmmo = arsenalProbe ? weapon_inventoryAmmo(player.inventory, player.inventory.curWeapon, false) : nullptr;
			const s32* secondaryAmmo = arsenalProbe ? weapon_inventoryAmmo(player.inventory, player.inventory.curWeapon, true) : nullptr;
			const s32 primaryBefore = primaryAmmo ? *primaryAmmo : -1;
			const s32 secondaryBefore = secondaryAmmo ? *secondaryAmmo : -1;
			const bool fireAllowed = !(input.buttons & CancelFire);
			player.fireHeld = fireAllowed && (input.buttons & (Fire | SecondaryFire));
			if (!fireAllowed) { player.weaponFire.charging = false; }
			if (fireAllowed && weaponFire_coop(body, player.inventory, player.weaponFire, input.buttons & Fire,
				input.buttons & SecondaryFire, supercharged, player.shotSequence))
			{
				const s32 slot = coopPlayerSlot(body);
				session->confirmShot(u8(slot), {input.tick ? input.tick : player.inputAck,
					u8(player.inventory.curWeapon), player.weaponFire.secondaryAnimation, supercharged});
				player.shotStarted = s_curTick;
				player.shotSupercharged = supercharged;
				player.shotWeapon = player.inventory.curWeapon;
				if (++player.shotSequence == 0)
				{
					++player.shotSequence;
				}
				if (objectProbe || feedbackTrace)
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Native remote shot slot=%d weapon=%d ammo=%d input=%u",
						slot, player.inventory.curWeapon, player.inventory.ammoEnergy, input.tick);
				}
				if (arsenalProbe)
				{
					TFE_System::logWrite(LOG_MSG, "Coop",
						"Native arsenal shot slot=%d weapon=%d primary=%d secondary=%d fire=%d alt=%d sequence=%u",
						coopPlayerSlot(body), player.inventory.curWeapon,
						primaryAmmo ? primaryBefore - *primaryAmmo : 0, secondaryAmmo ? secondaryBefore - *secondaryAmmo : 0,
						(input.buttons & Fire) != 0, (input.buttons & SecondaryFire) != 0, unsigned(player.shotSequence));
				}
			}
		}

		vec2_fixed botPortalDestination(const RWall& portal)
		{
			const auto x = fixed16_16((s64(portal.w0->x) + portal.w1->x) / 2);
			const auto z = fixed16_16((s64(portal.w0->z) + portal.w1->z) / 2);
			const auto dx = mul16(portal.wallDir.z, FIXED(3));
			const auto dz = -mul16(portal.wallDir.x, FIXED(3));
			const s32 side = sector_pointInsideDF(portal.nextSector, x + dx, z + dz) ? 1 : -1;
			return {x + side * dx, z + side * dz};
		}

		enum class BotPassage { Blocked, Walk, Use, Ride, Rotate };

		const InfElevator* botRotatingGate(const RWall& wall)
		{
			for (const auto* sector : {wall.sector, wall.nextSector})
			{
				const u32 event = sector == wall.sector ? INF_EVENT_NUDGE_FRONT : INF_EVENT_NUDGE_BACK;
				for (auto* link = (InfLink*)allocator_getHead_noIterUpdate(sector->infLink); link;
					 link = (InfLink*)allocator_getNext_noIterUpdate(link))
				{
					const auto* elev = link->type == LTYPE_SECTOR ? link->elev : nullptr;
					if (elev && elev->sector == sector && elev->type == IELEV_ROTATE_WALL && elev->stops &&
						!elev->deleted && (elev->updateFlags & ELEV_MASTER_ON) && elev->trigMove != TRIGMOVE_HOLD &&
						(link->eventMask & event) && (link->entityMask & ETFLAG_PLAYER))
						return elev;
				}
			}
			return nullptr;
		}

		struct BotGateApproach
		{
			vec2_fixed approach;
			vec2_fixed opening;
			vec2_fixed crossing;
			bool clear = false;
		};

		std::optional<BotGateApproach> botGateApproach(const SecObject& body, const RWall& wall)
		{
			std::optional<BotGateApproach> result;
			fixed16_16 shortest = INT32_MAX;
			const vec2_fixed normal{mul16(wall.wallDir.z, FIXED(3)), -mul16(wall.wallDir.x, FIXED(3))};
			for (const s32 path : {2, 1, 3})
			{
				if (s64(wall.length) * std::min(path, 4 - path) / 4 < Radius)
					continue;
				BotGateApproach point;
				point.opening = {fixed16_16((s64(wall.w0->x) * (4 - path) + s64(wall.w1->x) * path) / 4),
					fixed16_16((s64(wall.w0->z) * (4 - path) + s64(wall.w1->z) * path) / 4)};
				point.approach = {point.opening.x + normal.x, point.opening.z + normal.z};
				point.crossing = {point.opening.x - normal.x, point.opening.z - normal.z};
				if (!sector_pointInsideDF(body.sector, point.approach.x, point.approach.z))
					continue;
				if (collision_wallCollisionFromPath(body.sector, body.posWS.x, body.posWS.z, point.approach.x, point.approach.z))
					continue;
				if (collision_wallCollisionFromPath(body.sector, point.approach.x, point.approach.z, point.crossing.x, point.crossing.z) != &wall)
					continue;
				point.clear = competitiveApproachClear(wall, point.approach, point.crossing);
				const auto distance = distApprox(body.posWS.x, body.posWS.z, point.approach.x, point.approach.z);
				if (!result || point.clear > result->clear || (point.clear == result->clear && distance < shortest))
				{
					result = point;
					shortest = distance;
				}
			}
			return result;
		}

		bool botElevatorStopFits(const InfElevator& elevator, RSector& landing, const Stop& stop)
		{
			const auto& sector = *elevator.sector;
			fixed16_16 floor = sector.floorHeight, ceiling = sector.ceilingHeight;
			if (elevator.type == IELEV_MOVE_CEILING)
				ceiling = stop.value;
			else if (elevator.type == IELEV_MOVE_FLOOR || elevator.type == IELEV_MOVE_FC)
			{
				if (elevator.type == IELEV_MOVE_FC)
					ceiling += stop.value - floor;
				floor = stop.value;
			}
			else
				return false;

			fixed16_16 landingFloor, landingCeiling;
			sector_getObjFloorAndCeilHeight(&landing, landing.floorHeight, &landingFloor, &landingCeiling);
			return std::abs(s64(floor) - landingFloor) <= 0x38000 &&
				s64(std::min(floor, landingFloor)) - std::max(ceiling, landingCeiling) >= StandHeight + HALF_16;
		}

		bool botElevatorCanMeet(const InfElevator& elevator, RSector& landing, s32 which = -1)
		{
			if (!elevator.stops || elevator.deleted || !(elevator.updateFlags & ELEV_MASTER_ON))
				return false;
			// Native INF advances timed stops from the allocator's saved cursor.
			// Inspecting possible landings must leave that cursor untouched.
			for (auto* stop = (Stop*)allocator_getHead_noIterUpdate(elevator.stops); stop;
				 stop = (Stop*)allocator_getNext_noIterUpdate(stop))
			{
				if ((which < 0 || which == stop->index) && botElevatorStopFits(elevator, landing, *stop))
					return true;
			}
			return false;
		}

		bool botTriggerOperates(const RWall& wall, u32 event, const InfElevator& elevator, RSector& landing)
		{
			for (auto* link = (InfLink*)allocator_getHead_noIterUpdate(wall.infLink); link;
				 link = (InfLink*)allocator_getNext_noIterUpdate(link))
			{
				if (link->type != LTYPE_TRIGGER || !(link->eventMask & event) || !(link->entityMask & ETFLAG_PLAYER))
					continue;
				const auto* trigger = link->trigger;
				if (!trigger || trigger->deleted || !trigger->master)
					continue;
				if (trigger->cmd != MSG_GOTO_STOP && trigger->cmd != MSG_TRIGGER)
					continue;
				for (auto* target = (TriggerTarget*)allocator_getHead_noIterUpdate(trigger->targets); target;
					 target = (TriggerTarget*)allocator_getNext_noIterUpdate(target))
				{
					if (target->sector == elevator.sector && !target->wall &&
						botElevatorCanMeet(elevator, landing, trigger->cmd == MSG_GOTO_STOP ? s32(trigger->arg0) : -1))
						return true;
				}
			}
			return false;
		}

		bool botDoorHasLandingControl(const InfElevator& door, RSector& exit)
		{
			if (door.type != IELEV_MOVE_CEILING)
				return false;
			for (s32 i = 0; i < door.sector->wallCount; ++i)
			{
				const auto& entrance = door.sector->walls[i];
				const auto* landing = entrance.nextSector;
				if (!landing || !entrance.mirrorWall || entrance.mirrorWall->nextSector != door.sector)
					continue;
				if (botTriggerOperates(entrance, INF_EVENT_NUDGE_BACK, door, exit))
					return true;
				for (s32 control = 0; control < landing->wallCount; ++control)
					if (botTriggerOperates(landing->walls[control], INF_EVENT_NUDGE_FRONT, door, exit))
						return true;
			}
			return false;
		}

		BotPassage botPassage(const RWall& wall, const InfElevator** operatorElevator = nullptr,
			const RWall** operatorWall = nullptr, const RWall** signWall = nullptr)
		{
			constexpr u32 danger = SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING | SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE;
			auto* peer = wall.nextSector;
			if (!peer || !wall.mirrorWall || wall.mirrorWall->nextSector != wall.sector ||
				wall.length < Radius * 2 + HALF_16 || (peer->flags1 & danger) ||
				((wall.flags1 | wall.mirrorWall->flags1) & WF1_WALL_MORPHS) ||
				((wall.flags3 | wall.mirrorWall->flags3) & WF3_SOLID_WALL))
				return BotPassage::Blocked;
			if (competitivePortal(wall))
				return botRotatingGate(wall) ? BotPassage::Rotate : BotPassage::Walk;
			for (const auto* moving : {wall.sector, peer})
			{
				const bool aboard = moving == wall.sector;
				auto& landing = aboard ? *peer : *wall.sector;
				for (auto* link = (InfLink*)allocator_getHead_noIterUpdate(moving->infLink); link;
					 link = (InfLink*)allocator_getNext_noIterUpdate(link))
				{
					const auto* elevator = link->type == LTYPE_SECTOR ? link->elev : nullptr;
					if (!elevator || elevator->sector != moving || !botElevatorCanMeet(*elevator, landing))
						continue;
					const u32 event = aboard ? INF_EVENT_NUDGE_FRONT : INF_EVENT_NUDGE_BACK;
					const RWall* control = nullptr;
					const RWall* sign = nullptr;
					if ((link->eventMask & event) && (link->entityMask & ETFLAG_PLAYER) && elevator->trigMove != TRIGMOVE_HOLD)
						control = &wall;
					else if (botTriggerOperates(wall, INF_EVENT_NUDGE_FRONT, *elevator, landing))
					{
						control = &wall;
						sign = &wall;
					}
					else if (botTriggerOperates(*wall.mirrorWall, INF_EVENT_NUDGE_BACK, *elevator, landing))
					{
						control = &wall;
						sign = wall.mirrorWall;
					}
					// The physical panel may be a separate wall beside the door,
					// on the current landing, or inside the lift.
					else for (s32 i = 0; i < wall.sector->wallCount; ++i)
					{
						const auto& candidate = wall.sector->walls[i];
						if (botTriggerOperates(candidate, INF_EVENT_NUDGE_FRONT, *elevator, landing))
						{
							control = &candidate;
							sign = &candidate;
							break;
						}
					}
					if (control)
					{
						if (operatorElevator) *operatorElevator = elevator;
						if (operatorWall) *operatorWall = control;
						if (signWall) *signWall = sign;
						return BotPassage::Use;
					}
					// A reachable panel can open both edges of a thin door.
					// Inside that door, passage is passive while it opens.
					if (aboard && botDoorHasLandingControl(*elevator, landing))
						return BotPassage::Ride;
					// INF keeps the future stop after a HOLD but puts its movement clock to sleep.
					if (elevator->nextStop && elevator->nextTick != std::numeric_limits<Tick>::max() &&
						(elevator->nextStop->delay < IDELAY_COMPLETE ||
						((elevator->updateFlags & ELEV_MOVING) && botElevatorStopFits(*elevator, landing, *elevator->nextStop))))
						return BotPassage::Ride;
				}
			}
			return BotPassage::Blocked;
		}

		bool botControlAim(const RWall& wall, const RWall* sign, fixed16_16 eye, vec2_fixed& aim)
		{
			fixed16_16 along = wall.length / 2;
			InfUseBounds bounds;
			if (sign && inf_wallUseBounds(sign, bounds))
			{
				const auto left = std::max(bounds.left, ONE_16 / 8);
				const auto right = std::min(bounds.right, wall.length - ONE_16 / 8);
				if (eye < bounds.top || eye > bounds.bottom || left >= right)
					return false;
				along = left / 2 + right / 2;
			}
			aim = {wall.w0->x + mul16(wall.wallDir.x, along), wall.w0->z + mul16(wall.wallDir.z, along)};
			return true;
		}

		bool botCanUse(const SecObject& body, const RWall& wall, const vec2_fixed& aim)
		{
			const auto yaw = vec2ToAngle(aim.x - body.posWS.x, aim.z - body.posWS.z);
			const s32 turn = ((yaw - body.yaw + 8192) & YawMask) - 8192;
			if (std::abs(turn) >= 96)
				return false;
			vec2_fixed forward;
			sinCosFixed(body.yaw, &forward.x, &forward.z);
			return collision_wallCollisionFromPath(body.sector, body.posWS.x, body.posWS.z,
				body.posWS.x + mul16(FIXED(4), forward.x), body.posWS.z + mul16(FIXED(4), forward.z)) == &wall;
		}

		bool followBotPassage(u8 slot, Player& player, const RWall& wall, PlayerInput& input, vec2_fixed& goal)
		{
			const InfElevator* elevator = nullptr;
			const RWall* control = nullptr;
			const RWall* sign = nullptr;
			const auto access = botPassage(wall, &elevator, &control, &sign);
			if (access == BotPassage::Blocked)
				return false;
			const auto& body = *player.body;
			auto& bot = player.bot;
			if (bot.routeSector != body.sector->index || bot.routeWall != wall.id)
			{
				bot.routeSector = body.sector->index;
				bot.routeWall = wall.id;
				bot.routeProgressAt = s_curTick + TICKS_PER_SECOND * 8;
				bot.routeDistance = INT32_MAX;
			}
			goal = botPortalDestination(wall);
			input.forward = 23000;
			bool crossing = access == BotPassage::Walk;
			if (access == BotPassage::Rotate)
			{
				const auto route = botGateApproach(body, wall);
				if (!route)
					return false;
				crossing = route->clear;
				goal = route->approach;
				const auto distance = distApprox(body.posWS.x, body.posWS.z, goal.x, goal.z);
				const auto reach = vec2Length(route->opening.x - body.posWS.x, route->opening.z - body.posWS.z);
				const bool facingPortal = reach <= FIXED(4) - ONE_16 / 4 &&
					collision_wallCollisionFromPath(body.sector, body.posWS.x, body.posWS.z,
						route->crossing.x, route->crossing.z) == &wall;
				if (facingPortal || distance <= ONE_16)
				{
					goal = crossing ? route->crossing : route->opening;
					input.forward = crossing ? 23000 : 0;
					const auto* rotor = botRotatingGate(wall);
					constexpr Tick sleeping = std::numeric_limits<Tick>::max();
					if (!crossing && botCanUse(body, wall, goal) && rotor && rotor->nextTick == sleeping &&
						TickSigned(s_curTick - bot.nextUseAt) >= 0)
					{
						bot.nextUseAt = s_curTick + TICKS_PER_SECOND;
						input.buttons |= Use;
						if (feedbackTrace)
							TFE_System::logWrite(LOG_MSG, "Coop", "Bot used rotating passage slot=%u sector=%d wall=%d next=%d",
								unsigned(slot), body.sector->index, wall.id, wall.nextSector->index);
					}
				}
			}
			else if (access == BotPassage::Use)
			{
				vec2_fixed aim;
				if (!botControlAim(*control, sign, body.posWS.y - body.worldHeight, aim))
					return false;
				goal = {aim.x + mul16(control->wallDir.z, FIXED(3)), aim.z - mul16(control->wallDir.x, FIXED(3))};
				if (distApprox(body.posWS.x, body.posWS.z, aim.x, aim.z) <= FIXED(4))
				{
					goal = aim;
					input.forward = 0;
					const bool moving = elevator->nextTick == s_curTick || (elevator->updateFlags & ELEV_MOVING);
					if (!moving && botCanUse(body, *control, aim) && TickSigned(s_curTick - bot.nextUseAt) >= 0)
					{
						bot.nextUseAt = s_curTick + TICKS_PER_SECOND;
						input.buttons |= Use;
						if (feedbackTrace)
							TFE_System::logWrite(LOG_MSG, "Coop", "Bot used passage slot=%u sector=%d wall=%d next=%d control=%d",
								unsigned(slot), body.sector->index, wall.id, wall.nextSector->index, control->id);
					}
				}
			}
			else if (!crossing)
			{
				const auto x = fixed16_16((s64(wall.w0->x) + wall.w1->x) / 2);
				const auto z = fixed16_16((s64(wall.w0->z) + wall.w1->z) / 2);
				// Stand on the source side of the opening until native INF has
				// aligned the floors or raised the ceiling.
				goal = {x + x - goal.x, z + z - goal.z};
				const auto distance = distApprox(body.posWS.x, body.posWS.z, x, z);
				if (distance <= FIXED(4))
				{
					goal = {x, z};
					input.forward = 0;
				}
			}
			const auto remaining = distApprox(body.posWS.x, body.posWS.z, goal.x, goal.z);
			if (remaining + ONE_16 < bot.routeDistance)
			{
				bot.routeDistance = remaining;
				bot.routeProgressAt = s_curTick + TICKS_PER_SECOND * (crossing ? 3 : 9);
			}
			if (TickSigned(s_curTick - bot.routeProgressAt) < 0)
				return true;

			bot.failedSector = body.sector->index;
			bot.failedWall = wall.id;
			bot.retryAt = s_curTick + TICKS_PER_SECOND * 10;
			bot.routeSector = -1;
			input.forward = 0;
			return false;
		}

		s32 choosePlansPortal(const SecObject& body, const RSector* target, const BotNavigation& bot)
		{
			std::vector<s32> distance(s_levelState.sectorCount, INT32_MAX);
			using QueueItem = std::pair<s32, s32>;
			std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> pending;
			pending.emplace(0, target->index);
			distance[target->index] = 0;
			const auto cost = [](const RWall& wall, BotPassage access) {
				// Entering and leaving a closed shutter share one opening.
				const auto clearance = [](const RSector& sector) { return s64(sector.floorHeight) - sector.ceilingHeight; };
				if (access == BotPassage::Walk || clearance(*wall.sector) < StandHeight)
					return 1;
				return clearance(*wall.nextSector) < StandHeight ? 3 : 4;
			};
			while (!pending.empty())
			{
				const auto [length, index] = pending.top();
				pending.pop();
				if (distance[index] != length)
					continue;
				const auto& sector = s_levelState.sectors[index];
				for (s32 i = 0; i < sector.wallCount; ++i)
				{
					const auto* incoming = sector.walls[i].mirrorWall;
					if (!incoming || incoming->nextSector != &sector)
						continue;
					const auto access = botPassage(*incoming);
					if (access == BotPassage::Blocked)
						continue;
					const auto prior = incoming->sector->index;
					const auto proposed = length + cost(*incoming, access);
					if (proposed < distance[prior])
					{
						distance[prior] = proposed;
						pending.emplace(proposed, prior);
					}
				}
			}
			s32 chosen = -1, bestCost = INT32_MAX;
			fixed16_16 nearest = INT32_MAX;
			for (s32 i = 0; i < body.sector->wallCount; ++i)
			{
				const auto& portal = body.sector->walls[i];
				if (bot.failedSector == body.sector->index && bot.failedWall == portal.id &&
					TickSigned(s_curTick - bot.retryAt) < 0)
					continue;
				const RWall* control = nullptr;
				const auto access = botPassage(portal, nullptr, &control);
				if (access == BotPassage::Blocked)
					continue;
				const auto next = distance[portal.nextSector->index];
				if (next == INT32_MAX || next + cost(portal, access) > bestCost)
					continue;
				const auto goal = botPortalDestination(portal);
				if (access == BotPassage::Rotate)
				{
					if (!botGateApproach(body, portal))
						continue;
				}
				else
				{
					const auto* approachWall = control ? control : &portal;
					const auto centerX = fixed16_16((s64(approachWall->w0->x) + approachWall->w1->x) / 2);
					const auto centerZ = fixed16_16((s64(approachWall->w0->z) + approachWall->w1->z) / 2);
					const auto* first = collision_wallCollisionFromPath(body.sector, body.posWS.x, body.posWS.z, centerX, centerZ);
					if (first && first != approachWall)
						continue;
				}
				const auto length = distApprox(body.posWS.x, body.posWS.z, goal.x, goal.z);
				if (next + cost(portal, access) < bestCost || length < nearest)
				{
					chosen = i;
					bestCost = next + cost(portal, access);
					nearest = length;
				}
			}
			return chosen;
		}

		bool followBotObjective(u8 slot, Player& player, const RSector* target, PlayerInput& input, vec2_fixed& goal)
		{
			const auto& body = *player.body;
			auto& bot = player.bot;
			if (bot.objectiveSector != target->index || bot.objectiveFrom != body.sector->index ||
				TickSigned(s_curTick - bot.objectiveRepathAt) >= 0)
			{
				bot.objectiveSector = target->index;
				bot.objectiveFrom = body.sector->index;
				bot.objectiveWall = choosePlansPortal(body, target, bot);
				bot.objectiveRepathAt = s_curTick + TICKS_PER_SECOND;
			}
			if (bot.objectiveWall < 0)
				return false;
			const auto& opening = body.sector->walls[bot.objectiveWall];
			if (followBotPassage(slot, player, opening, input, goal))
				return true;
			bot.objectiveRepathAt = s_curTick;
			return false;
		}

		// A speculative Use must lead to a known opening. Do not operate a
		// control that would overwrite busy links, trigger a level exit, or
		// hand an arbitrary script the same authority as a human player.
		const Stop* botOpeningStop(const InfElevator& elevator, const InfTrigger& trigger)
		{
			if (!elevator.stops || !elevator.value || elevator.deleted || elevator.key != KEY_NONE ||
				!(elevator.updateFlags & ELEV_MASTER_ON) || (elevator.updateFlags & (ELEV_MOVING | ELEV_CRUSH)) ||
				elevator.nextTick != std::numeric_limits<Tick>::max())
				return nullptr;
			const Stop* selected = nullptr;
			if (trigger.cmd == MSG_TRIGGER && elevator.trigMove == TRIGMOVE_CONT)
				selected = elevator.nextStop;
			else if (trigger.cmd == MSG_GOTO_STOP || (trigger.cmd == MSG_TRIGGER && elevator.trigMove == TRIGMOVE_LAST))
			{
				for (auto* stop = (Stop*)allocator_getHead_noIterUpdate(elevator.stops); stop;
					stop = (Stop*)allocator_getNext_noIterUpdate(stop))
				{
					if (trigger.cmd == MSG_TRIGGER || u32(stop->index) == trigger.arg0)
						selected = stop;
				}
			}
			if (!selected || selected->value == *elevator.value || selected->delay == IDELAY_COMPLETE ||
				allocator_getHead_noIterUpdate(selected->scriptCalls))
				return nullptr;
			for (auto* message = (InfMessage*)allocator_getHead_noIterUpdate(selected->messages); message;
				message = (InfMessage*)allocator_getNext_noIterUpdate(message))
			{
				if (message->msgType != MSG_DONE || !message->wall)
					return nullptr;
			}
			return selected;
		}

		s32 botOpeningDestination(const InfElevator& elevator, const Stop& stop, const RSector& source)
		{
			constexpr u32 danger = SEC_FLAGS1_PIT | SEC_FLAGS1_CRUSHING | SEC_FLAGS1_LOW_DAMAGE | SEC_FLAGS1_HIGH_DAMAGE;
			const auto* sector = elevator.sector;
			if (sector->flags1 & danger)
				return -1;
			// A permanent adjoin can be absent on both ends until this stop.
			// Follow the real link only after INF has created it.
			for (auto* link = (AdjoinCmd*)allocator_getHead_noIterUpdate(stop.adjoinCmds); link;
				link = (AdjoinCmd*)allocator_getNext_noIterUpdate(link))
			{
				const auto* portal = link->sector0 == &source ? link->wall1 : link->sector1 == &source ? link->wall0 : nullptr;
				if (portal && link->wall0 && link->wall1 && !link->wall0->nextSector && !link->wall1->nextSector &&
					!(portal->sector->flags1 & danger) && portal->length >= Radius * 2 + HALF_16)
					return portal->sector->index;
			}
			if (sector == &source || stop.adjoinCmds)
				return -1;
			for (s32 i = 0; i < sector->wallCount; ++i)
			{
				const auto& opening = sector->walls[i];
				auto* other = opening.nextSector;
				if (other && opening.mirrorWall && opening.mirrorWall->nextSector == sector &&
					!(other->flags1 & danger) && opening.length >= Radius * 2 + HALF_16 &&
					!((opening.flags3 | opening.mirrorWall->flags3) & WF3_SOLID_WALL) &&
					!((opening.flags1 | opening.mirrorWall->flags1) & WF1_WALL_MORPHS) &&
					!competitivePortal(opening) && botElevatorStopFits(elevator, *other, stop))
					return sector->index;
			}
			return -1;
		}

		s32 botControlDestination(const RWall& control)
		{
			// Native Use nudges the room before testing the aimed wall and
			// can continue through a portal. Keep speculative wall controls
			// local and leave those compound operations to explicit routes.
			if (control.nextSector)
				return -1;
			for (auto* link = (InfLink*)allocator_getHead_noIterUpdate(control.sector->infLink); link;
				link = (InfLink*)allocator_getNext_noIterUpdate(link))
			{
				if ((link->eventMask & INF_EVENT_NUDGE_FRONT) && (link->entityMask & ETFLAG_PLAYER))
					return -1;
			}
			s32 destination = -1;
			for (auto* link = (InfLink*)allocator_getHead_noIterUpdate(control.infLink); link;
				link = (InfLink*)allocator_getNext_noIterUpdate(link))
			{
				if (!(link->eventMask & INF_EVENT_NUDGE_FRONT) || !(link->entityMask & ETFLAG_PLAYER))
					continue;
				const auto* trigger = link->type == LTYPE_TRIGGER ? link->trigger : nullptr;
				if (!trigger || destination >= 0)
					return -1;
				if (trigger->deleted || !trigger->master)
					continue;
				if (allocator_getHead_noIterUpdate(trigger->scriptCalls) ||
					(trigger->cmd != MSG_TRIGGER && trigger->cmd != MSG_GOTO_STOP))
					return -1;
				for (auto* target = (TriggerTarget*)allocator_getHead_noIterUpdate(trigger->targets); target;
					target = (TriggerTarget*)allocator_getNext_noIterUpdate(target))
				{
					if (!target->sector || target->wall)
						return -1;
					s32 opened = -1;
					for (auto* mover = (InfLink*)allocator_getHead_noIterUpdate(target->sector->infLink); mover;
						mover = (InfLink*)allocator_getNext_noIterUpdate(mover))
					{
						const auto* elevator = mover->type == LTYPE_SECTOR ? mover->elev : nullptr;
						if (!elevator || opened >= 0)
							return -1;
						const auto* stop = botOpeningStop(*elevator, *trigger);
						if (!stop)
							return -1;
						opened = botOpeningDestination(*elevator, *stop, *control.sector);
					}
					if (opened < 0)
						return -1;
					if (destination < 0)
						destination = opened;
				}
			}
			return destination;
		}

		std::map<std::pair<s32, s32>, Tick> exploredControls;

		bool botControlApproach(const SecObject& body, const RWall& wall, vec2_fixed& aim, vec2_fixed& approach)
		{
			if (!botControlAim(wall, &wall, body.posWS.y - body.worldHeight, aim))
				return false;
			approach = {aim.x + mul16(wall.wallDir.z, FIXED(3)), aim.z - mul16(wall.wallDir.x, FIXED(3))};
			return sector_pointInsideDF(body.sector, approach.x, approach.z) &&
				!collision_wallCollisionFromPath(body.sector, body.posWS.x, body.posWS.z, approach.x, approach.z);
		}

		bool exploreBotControl(u8 slot, Player& player, PlayerInput& input, vec2_fixed& goal)
		{
			const auto& body = *player.body;
			auto& bot = player.bot;
			const auto& sector = *body.sector;
			if (bot.discoveryDestination >= 0 && TickSigned(s_curTick - bot.discoveryDeadline) < 0)
			{
				if (sector.index != bot.discoveryDestination)
					return followBotObjective(slot, player, &s_levelState.sectors[bot.discoveryDestination], input, goal);
				bot.discoveryDestination = -1;
			}
			if (bot.discoveryRoom != sector.index || TickSigned(s_curTick - bot.discoveryDeadline) >= 0)
				bot.discoveryWall = -1;
			if (bot.discoveryWall < 0 && TickSigned(s_curTick - bot.nextControlSearch) >= 0)
			{
				bot.nextControlSearch = s_curTick + TICKS_PER_SECOND;
				fixed16_16 nearest = FIXED(18);
				for (s32 i = 0; i < sector.wallCount; ++i)
				{
					const auto& wall = sector.walls[i];
					if (!wall.infLink)
						continue;
					const auto tried = exploredControls.find({sector.index, i});
					if (tried != exploredControls.end() && TickSigned(s_curTick - tried->second) < 0)
						continue;
					vec2_fixed aim, approach;
					if (!botControlApproach(body, wall, aim, approach))
						continue;
					const auto distance = distApprox(body.posWS.x, body.posWS.z, aim.x, aim.z);
					if (distance >= nearest || botControlDestination(wall) < 0)
						continue;
					nearest = distance;
					bot.discoveryWall = i;
				}
				bot.discoveryRoom = sector.index;
				bot.discoveryDeadline = s_curTick + TICKS_PER_SECOND * 4;
			}
			if (bot.discoveryWall < 0)
				return false;
			const auto& wall = sector.walls[bot.discoveryWall];
			const auto destination = botControlDestination(wall);
			vec2_fixed aim, approach;
			if (destination < 0 || !botControlApproach(body, wall, aim, approach))
			{
				bot.discoveryWall = -1;
				return false;
			}
			if (vec2Length(aim.x - body.posWS.x, aim.z - body.posWS.z) > FIXED(4) - ONE_16 / 8)
			{
				goal = approach;
				input.forward = 23000;
				return true;
			}
			goal = aim;
			if (botCanUse(body, wall, aim))
			{
				const auto key = std::pair{sector.index, bot.discoveryWall};
				const auto tried = exploredControls.find(key);
				if (tried == exploredControls.end() || TickSigned(s_curTick - tried->second) >= 0)
				{
					exploredControls.insert_or_assign(key, s_curTick + TICKS_PER_SECOND * 10);
					bot.discoveryDestination = destination;
					bot.discoveryDeadline = s_curTick + TICKS_PER_SECOND * 12;
					bot.nextUseAt = s_curTick + TICKS_PER_SECOND;
					input.buttons |= Use;
					if (feedbackTrace)
						TFE_System::logWrite(LOG_MSG, "Coop", "Bot explored switch slot=%u sector=%d wall=%d opens=%d",
							unsigned(slot), sector.index, bot.discoveryWall, destination);
				}
				bot.discoveryWall = -1;
			}
			return true;
		}

		bool plansBotMovement(u8 slot, Player& player, const SecObject* opponent, PlayerInput& input, vec2_fixed& goal)
		{
			const auto& body = *player.body;
			const auto team = session->lobbyPlayer(slot).team;
			const auto plan = neutralPlans.status();
			const bool carrying = plan.phase == PlansPhase::Carried && plan.carrier == slot;
			const auto* escort = !carrying && plan.phase == PlansPhase::Carried && player.bot.escort == plan.carrier
				? coopLivePlayer(plan.carrier) : nullptr;
			const SecObject* focus = plansObject ? plansObject : escort;
			const auto* target = carrying ? deliverySector(team) : focus ? focus->sector : plansCenter;
			const auto position = focus ? focus->posWS : arenaCenter(target);
			// A nearby opponent takes priority while supporting the carrier.
			if (!carrying && opponent && !plansObject)
				return false;
			if (body.sector == target)
			{
				goal = {position.x, position.z};
				const auto followDistance = escort ? FIXED(12) : FIXED(2);
				input.forward = distApprox(body.posWS.x, body.posWS.z, goal.x, goal.z) > followDistance ? 28000 : 0;
				return true;
			}
			return followBotObjective(slot, player, target, input, goal);
		}

		void moveCompetitiveBot(u8 slot, Player& player, fixed16_16 delta)
		{
			auto* body = player.body;
			if (!delta || !body || !body->sector || !player.inventory.health)
				return;
			auto& bot = player.bot;
			const bool newRoom = bot.sector != body->sector->index;
			if (newRoom)
			{
				bot.previousSector = bot.sector;
				bot.sector = body->sector->index;
				bot.wall = -1;
				bot.repathAt = s_curTick;
				if (feedbackTrace)
					TFE_System::logWrite(LOG_MSG, "Coop", "Bot entered sector slot=%u sector=%d from=%d",
						unsigned(slot), bot.sector, bot.previousSector);
			}
			const auto angleDelta = [&](s32 yaw) { return ((yaw - body->yaw + 8192) & YawMask) - 8192; };
			if (TickSigned(s_curTick - bot.senseAt) >= 0)
			{
				bot.senseAt = s_curTick + TICKS_PER_SECOND / 8;
				const auto oldTarget = bot.target;
				bot.target = UnassignedSlot;
				fixed16_16 closest = FIXED(72);
				const auto team = session->lobbyPlayer(slot).team;
				const u8 carrier = captureThePlans() ? neutralPlans.status().carrier : UnassignedSlot;
				const auto priorEscort = bot.escort;
				bot.escort = UnassignedSlot;
				if (carrier < MaxPlayers && carrier != slot && session->lobbyPlayer(carrier).team == team)
				{
					auto* companion = coopLivePlayer(carrier);
					if (companion && companion->sector &&
						distApprox(body->posWS.x, body->posWS.z, companion->posWS.x, companion->posWS.z) < FIXED(72) &&
						actor_canSeeObject(body, companion))
						bot.escort = carrier;
				}
				if (feedbackTrace && bot.escort != UnassignedSlot && bot.escort != priorEscort)
					TFE_System::logWrite(LOG_MSG, "Coop", "Bot found friendly plans carrier slot=%u carrier=%u",
						unsigned(slot), unsigned(bot.escort));
				for (u8 peer = 0; peer < MaxPlayers; ++peer)
				{
					if (peer == slot || (team != Team::Auto && session->lobbyPlayer(peer).team == team))
						continue;
					auto* target = coopLivePlayer(peer);
					if (!target)
						continue;
					const auto& point = target->posWS;
					const auto distance = distApprox(body->posWS.x, body->posWS.z, point.x, point.z);
					const auto turn = angleDelta(vec2ToAngle(point.x - body->posWS.x, point.z - body->posWS.z));
					const bool priority = peer == carrier && distance < FIXED(72);
					if ((priority || distance < closest) && (std::abs(turn) < 4096 || peer == oldTarget) && actor_canSeeObject(body, target))
					{
						bot.target = peer;
						if (priority)
							break;
						closest = distance;
					}
				}
				if (feedbackTrace && bot.target != oldTarget && bot.target != UnassignedSlot)
					TFE_System::logWrite(LOG_MSG, "Coop", "Bot acquired visible opponent slot=%u target=%u",
						unsigned(slot), unsigned(bot.target));
			}

			PlayerInput input{};
			input.tick = s_curTick;
			vec2_fixed goal{body->posWS.x, body->posWS.z};
			auto* opponent = bot.target == UnassignedSlot ? nullptr : coopLivePlayer(bot.target);
			bool followingPlans = captureThePlans() && plansBotMovement(slot, player, opponent, input, goal);
			if (feedbackTrace && bot.fixtureTarget >= 0)
			{
				const auto* destination = &s_levelState.sectors[bot.fixtureTarget];
				if (body->sector != destination)
					followBotObjective(slot, player, destination, input, goal);
				followingPlans = true;
			}
			if (!followingPlans && opponent)
			{
				goal = {opponent->posWS.x, opponent->posWS.z};
				const fixed16_16 dx = goal.x - body->posWS.x, dz = goal.z - body->posWS.z;
				const fixed16_16 rise = body->posWS.y - body->worldHeight - (opponent->posWS.y - opponent->worldHeight / 2);
				const s32 pitch = bounded(((vec2ToAngle(rise, vec2Length(dx, dz)) + 8192) & YawMask) - 8192, -PitchLimit, PitchLimit);
				input.look = s16(bounded(pitch - body->pitch, -128, 128));
				const auto distance = distApprox(body->posWS.x, body->posWS.z, goal.x, goal.z);
				const bool unarmed = player.inventory.ammoEnergy <= 0;
				input.forward = unarmed ? (distance > FIXED(3) ? 26000 : 0) :
					distance > FIXED(18) ? 18000 : distance < FIXED(6) ? -18000 : 0;
				const s32 turn = angleDelta(vec2ToAngle(dx, dz));
				if (std::abs(turn) <= 250 && std::abs(pitch - body->pitch) <= 180)
					input.buttons |= Fire;
				if (unarmed)
					input.weaponRequest = WPN_FIST;
				else if (weapon_isOwned(player.inventory, WPN_RIFLE))
					input.weaponRequest = WPN_RIFLE;
			}
			else if (!followingPlans && !exploreBotControl(slot, player, input, goal))
			{
				auto* sector = body->sector;
				if (TickSigned(s_curTick - bot.repathAt) >= 0)
				{
					const s32 failedWall = bot.wall;
					bot.repathAt = s_curTick + TICKS_PER_SECOND * 3;
					bot.wall = -1;
					s32 best = -1;
					const auto provenExit = captureThePlans() ? CompetitiveExit{} : competitiveExit({sector, body->posWS, body->yaw});
					for (s32 i = 0; i < sector->wallCount; ++i)
					{
						const s32 index = (slot + bot.routeCursor + i) % sector->wallCount;
						const auto& wall = sector->walls[index];
						const RWall* control = nullptr;
						const auto access = botPassage(wall, nullptr, &control);
						if (access == BotPassage::Blocked ||
							(bot.failedSector == sector->index && bot.failedWall == wall.id && TickSigned(s_curTick - bot.retryAt) < 0))
							continue;
						const auto* approachWall = control ? control : &wall;
						const fixed16_16 x = fixed16_16((s64(approachWall->w0->x) + approachWall->w1->x) / 2);
						const fixed16_16 z = fixed16_16((s64(approachWall->w0->z) + approachWall->w1->z) / 2);
						const auto* firstWall = collision_wallCollisionFromPath(sector, goal.x, goal.z, x, z);
						if (access == BotPassage::Rotate ? !botGateApproach(*body, wall) : firstWall && firstWall != approachWall)
							continue;
						const s32 priority = (index != failedWall ? 8 : 0) +
							(wall.nextSector->index != bot.previousSector ? 4 : 0) +
							(access != BotPassage::Walk && (!control || control == &wall) &&
								distApprox(body->posWS.x, body->posWS.z, x, z) < FIXED(12) ? 4 :
								competitivePortal(wall) ? 2 : 0) + (&wall == provenExit.wall ? 1 : 0);
						if (priority > best)
						{
							bot.wall = index;
							best = priority;
						}
					}
					++bot.routeCursor;
					if (feedbackTrace)
						TFE_System::logWrite(LOG_MSG, "Coop", "Bot route slot=%u sector=%d wall=%d x=%d z=%d",
							unsigned(slot), bot.sector, bot.wall, goal.x, goal.z);
				}
				if (bot.wall >= 0 && bot.wall < sector->wallCount)
				{
					const auto& opening = sector->walls[bot.wall];
					if (opening.nextSector)
					{
						if (followBotPassage(slot, player, opening, input, goal))
							bot.repathAt = s_curTick + TICKS_PER_SECOND;
						else
							bot.repathAt = s_curTick;
					}
				}
			}

			if (goal.x != body->posWS.x || goal.z != body->posWS.z)
			{
				const auto dx = goal.x - body->posWS.x, dz = goal.z - body->posWS.z;
				// Use the normal run control against native conveyors. A walking
				// bot can make enough progress to keep the route but miss the exit.
				if (input.forward > 0 && player.grounded &&
					s64(dx) * player.surfaceVelocity.x + s64(dz) * player.surfaceVelocity.z < 0)
					input.buttons |= Run;
				const auto turn = angleDelta(vec2ToAngle(dx, dz));
				const auto step = std::max<s32>(1, mul16(3800, delta));
				input.turn = s16(bounded(turn, -step, step));
				if (std::abs(turn) > 1400)
					input.forward = 0;
			}
			player.input = input;
			moveRemote(player, input, delta);
		}

		void applyRemoteCommands(Player& player, fixed16_16 delta, Clock::time_point now)
		{
			player.movementBudget = std::min(MovementBudgetLimit, player.movementBudget + delta);
			s32 requested = 0;
			for (const PlayerInput& command : player.commands)
				requested += command.duration;

			// Drain the received batch promptly. Rate mismatch or a TCP burst
			// can present more elapsed guest time than the host can simulate.
			// Scale that batch to the available host time while keeping every
			// received turn, release, equipment toggle and use edge in order.
			const s32 allowed = std::min(requested, player.movementBudget);
			const bool inputBurst = requested - allowed >= ONE_16 / 25 && now >= player.nextInputWarning;
			if (!player.commands.empty() && (inputBurst || (motionTrace && now >= player.nextInputReport)))
			{
				const auto queueMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - player.firstQueuedAt).count();
				TFE_System::logWrite(LOG_MSG, "Coop", "Input batch mission=%u slot=%d count=%u requested_ms=%d simulated_ms=%d residence_ms=%lld first=%u last=%u",
					unsigned(activeMission), coopPlayerSlot(player.body), unsigned(player.commands.size()),
					requested * 1000 / ONE_16, allowed * 1000 / ONE_16, queueMs,
					player.commands.front().tick, player.commands.back().tick);
				player.nextInputReport = now + std::chrono::seconds(5);
				if (inputBurst)
					player.nextInputWarning = player.nextInputReport;
			}
			player.movementBudget -= allowed;
			s32 cumulative = 0;
			s32 simulated = 0;
			while (!player.commands.empty())
			{
				const PlayerInput input = player.commands.front();
				player.commands.pop_front();
				player.inputAck = input.tick;
				player.input = input;
				cumulative += input.duration;
				const s32 endpoint = requested > allowed ? s32(s64(cumulative) * allowed / requested) : cumulative;
				if (player.inventory.health)
				{
					moveRemote(player, input, endpoint - simulated);
				}
				simulated = endpoint;
			}
			if (delta && player.inventory.health && player.commands.empty() &&
				now - player.lastInput > std::chrono::milliseconds(250))
			{
				PlayerInput idle;
				idle.buttons = CancelFire;
				moveRemote(player, idle, delta);
			}
		}

		s32 remoteFirstPersonFrame(const Player& player, s32 weapon)
		{
			const Tick age = s_curTick - player.shotStarted;
			return player.shotSequence && player.shotWeapon == weapon && age < 180 ?
				weapon_coopTextureFrame(weapon, player.weaponFire.secondaryAnimation, player.shotSupercharged, age) : 0;
		}

		s32 remoteWeaponLight(const Player& player)
		{
			const Tick age = s_curTick - player.shotStarted;
			return player.shotSequence && age < 180 ? weapon_coopFrameLight(player.shotWeapon,
				player.weaponFire.secondaryAnimation, player.shotSupercharged, age) : 0;
		}

		constexpr JBool PlayerInfo::* replicatedWeapons[] = {
			&PlayerInfo::itemPistol, &PlayerInfo::itemRifle, &PlayerInfo::itemAutogun, &PlayerInfo::itemFusion,
			&PlayerInfo::itemMortar, &PlayerInfo::itemConcussion, &PlayerInfo::itemCannon
		};
		constexpr s32 PlayerInfo::* replicatedReserveAmmo[] = {
			&PlayerInfo::ammoPower, &PlayerInfo::ammoPlasma, &PlayerInfo::ammoDetonator,
			&PlayerInfo::ammoShell, &PlayerInfo::ammoMine, &PlayerInfo::ammoMissile
		};

		void captureWeaponInventory(PlayerState& state, const PlayerInfo& info)
		{
			for (u8 i = 0; i < std::size(replicatedWeapons); ++i)
				if (info.*replicatedWeapons[i])
					state.ownedWeapons |= u8(1u << i);
			for (size_t i = 0; i < state.reserveAmmo.size(); ++i)
				state.reserveAmmo[i] = u16(bounded(info.*replicatedReserveAmmo[i], 0, 65535));
		}

		void applyWeaponInventory(const PlayerState& state, PlayerInfo& info)
		{
			for (u8 i = 0; i < std::size(replicatedWeapons); ++i)
				info.*replicatedWeapons[i] = state.ownedWeapons & (1u << i) ? JTRUE : JFALSE;
			for (size_t i = 0; i < state.reserveAmmo.size(); ++i)
				info.*replicatedReserveAmmo[i] = state.reserveAmmo[i];
		}

		PlayerState capturePlayer(u8 slot, const SecObject* body, PlayerInfo& info, const vec3_fixed& velocity,
			bool walking, bool crouched)
		{
			const bool remote = slot != 0 || coopDedicated;
			PlayerState state;
			state.slot = slot;
			state.tick = publishTick;
			state.x = body->posWS.x;
			state.y = body->posWS.y;
			state.z = body->posWS.z;
			state.sector = u16(body->sector->index);
			state.yaw = s32(body->yaw) & YawMask;
			state.pitch = bounded(body->pitch, -PitchLimit, PitchLimit);
			state.velocityX = velocity.x;
			state.velocityY = velocity.y;
			state.velocityZ = velocity.z;
			state.bodyHeight = body->worldHeight;
			state.health = u16(bounded(info.health, 0, 65535));
			state.shields = u16(bounded(info.shields, 0, 65535));
			state.battery = std::max(0, remote ? players[slot].equipment.battery : s_batteryPower);
			state.flags |= (info.itemGoggles ? HasGoggles : 0) | (info.itemMask ? HasGasmask : 0) |
				(info.itemCleats ? HasCleats : 0);
			if (remote)
			{
				const Player& player = players[slot];
				state.headwaveSpeed = u16(bounded(player.headwaveTarget, 0, FIXED(48)) >> 8);
				state.inputAck = player.inputAck;
				state.momentumX = player.momentum.x;
				state.momentumZ = player.momentum.z;
				state.supportFloor = player.floor;
				state.jumpHeld = player.jumped;
				state.surfaceX = player.surfaceVelocity.x;
				state.surfaceZ = player.surfaceVelocity.z;
				state.movementEpoch = player.movementEpoch;
			}
			if (info.health > 0 && state.battery && (remote ? players[slot].equipment.headlamp : s_headlampActive != 0))
			{
				state.flags |= HeadlampOn;
			}
			if (info.health > 0)
			{
				const auto& equipment = players[slot].equipment;
				if (state.battery)
				{
					state.flags |= (info.itemGoggles && (remote ? equipment.goggles : s_nightVisionActive != 0) ? GogglesOn : 0) |
						(info.itemMask && (remote ? equipment.mask : s_wearingGasmask != 0) ? GasmaskOn : 0);
				}
				state.flags |= info.itemCleats && (remote ? equipment.wearingCleats : s_wearingCleats != 0) ? CleatsOn : 0;
				const TickSigned charge = TickSigned(equipment.superchargeUntil - s_curTick);
				const bool hud = remote ? equipment.supercharged() && (charge > 870 || charge % 174 > 87) : s_superChargeHud != 0;
				state.flags |= hud ? SuperchargeHud : 0;
				const TickSigned shield = TickSigned(equipment.invincibleUntil - s_curTick);
				if ((remote && equipment.invincible() && (shield > 870 || shield % 174 <= 87)) || (!remote && info.shields == -1))
				{
					state.shields = 65535;
				}
			}
			state.lives = u8(bounded(remote ? players[slot].equipment.lives : s_lifeCount, 0, 9));
			state.weaponLight = info.health > 0 ? u8(bounded(remote ? remoteWeaponLight(players[slot]) : s_weaponLight, 0, 64)) : 0;
			state.energyAmmo = u16(bounded(info.ammoEnergy, 0, 65535));
			if (!remote)
				state.headwaveSpeed = u16(bounded(playerHeadwaveTarget(body, {velocity.x, velocity.z}, walking,
					s_wearingCleats != 0), 0, FIXED(48)) >> 8);
			captureWeaponInventory(state, info);
			static_assert(NativeWeaponCount <= 16 && WEAPON_NUM_TEXTURES == 16);
			state.weapon = u8(bounded(info.curWeapon, 0, NativeWeaponCount - 1));
			const s32* ammo = weapon_inventoryAmmo(info, state.weapon, false);
			const s32* secondaryAmmo = weapon_inventoryAmmo(info, state.weapon, true);
			state.weaponAmmo = ammo ? u16(bounded(*ammo, 0, 65535)) : 0;
			state.weaponSecondaryAmmo = secondaryAmmo ? u16(bounded(*secondaryAmmo, 0, 65535)) : 0;
			const auto& shooter = players[slot];
			if (shooter.shotWeapon == state.weapon)
			{
				state.shotSequence = shooter.shotSequence;
				if (info.health > 0 && state.shotSequence && s_curTick - shooter.shotStarted < AvatarShotTicks)
					state.flags |= RecentShot;
				if (info.health > 0 && state.shotSequence && s_curTick - shooter.shotStarted < 180)
					state.firstPersonFrame = u8(bounded(remote ? remoteFirstPersonFrame(shooter, state.weapon) :
						weapon_currentFrame(state.weapon), 0, WEAPON_NUM_TEXTURES - 1));
			}
			if (remote && shooter.equipment.supercharged())
				state.flags |= SuperchargeActive;
			state.sceneTick = (!slot || coopDedicated) ? animationElapsed : 0;
			state.cheatMovement = info.health > 0 && remote ? players[slot].cheatMovement : 0;
			state.flags |= (info.health > 0 ? Alive : 0) | (walking ? Walking : 0) | (crouched ? Crouched : 0);
			state.flags |= (remote ? players[slot].grounded : !velocity.y) ? Grounded : 0;
			if (info.health > 0 && (!remote ? s_weaponFiring || s_weaponFiringSec : shooter.fireHeld))
			{
				state.flags |= Firing;
			}
			if (info.health > 0 && Clock::now() - shooter.damagedAt < std::chrono::milliseconds(160))
			{
				state.flags |= InPain;
			}
			return state;
		}

		void receivePlayerSnapshot(Player& player, const PlayerState& state)
		{
			player.snapshotReceived = {};
			const bool local = state.slot == session->localSlot();
			const SecObject* body = player.body;
			player.receivedAt = Clock::now();
			if (local && TFE_System::multiplayerDiagnosticLogActive() && state.inputAck &&
				state.inputAck != diagnosticAcknowledged)
			{
				diagnosticAcknowledged = state.inputAck;
				const auto& record = diagnosticInputs[state.inputAck % diagnosticInputs.size()];
				diagnosticAckMs = record.sequence == state.inputAck ?
					std::chrono::duration_cast<std::chrono::milliseconds>(player.receivedAt - record.sent).count() : -1;
			}
			if (!local && body && body->sector && body->sector->index == state.sector &&
				std::abs(s64(body->posWS.x) - state.x) < FIXED(8) &&
				std::abs(s64(body->posWS.y) - state.y) < FIXED(8) &&
				std::abs(s64(body->posWS.z) - state.z) < FIXED(8))
			{
				player.presentationOrigin = body->posWS;
				player.presentationYaw = body->yaw;
				player.presentationPitch = body->pitch;
				player.snapshotReceived = player.receivedAt;
			}
			player.snapshot = state;
			player.hasSnapshot = true;
		}

		vec3_fixed cameraCorrection(const Player& player, const SecObject* body, Clock::time_point now)
		{
			constexpr auto duration = std::chrono::microseconds(85000);
			const auto age = std::chrono::duration_cast<std::chrono::microseconds>(now - player.correctionTime);
			if (!body->sector || age >= duration || (!player.cameraError.x && !player.cameraError.y && !player.cameraError.z))
			{
				return {};
			}
			const auto remaining = (duration - age).count();
			const auto decay = [remaining, duration](fixed16_16 component)
			{
				return s32(s64(component) * remaining / duration.count());
			};
			vec3_fixed offset{decay(player.cameraError.x), decay(player.cameraError.y), decay(player.cameraError.z)};
			const auto& pos = body->posWS;
			if (offset.x || offset.z)
			{
				if (const RWall* wall = collision_wallCollisionFromPath(body->sector, pos.x, pos.z,
					pos.x + offset.x, pos.z + offset.z))
				{
					// A correction into a wall can still have a usable component
					// along it. Keep that component and validate the new path.
					const fixed16_16 along = mul16(offset.x, wall->wallDir.x) + mul16(offset.z, wall->wallDir.z);
					offset.x = mul16(along, wall->wallDir.x);
					offset.z = mul16(along, wall->wallDir.z);
				}
				if (!sector_pointInsideDF(body->sector, pos.x + offset.x, pos.z + offset.z) ||
					collision_wallCollisionFromPath(body->sector, pos.x, pos.z, pos.x + offset.x, pos.z + offset.z))
				{
					offset.x = offset.z = 0;
				}
			}
			fixed16_16 floor, ceiling;
			sector_getObjFloorAndCeilHeight(body->sector, pos.y, &floor, &ceiling);
			// Smooth the camera over small steps while collision uses the corrected body.
			if (pos.y + offset.y - body->worldHeight <= ceiling || pos.y + offset.y - body->worldHeight >= floor)
			{
				offset.y = 0;
			}
			return offset;
		}

		fixed16_16 previewSupport(const RSector* sector, const PlayerState& state)
		{
			const auto it = replicaPlanes.find(state.sector);
			if (it == replicaPlanes.end() || it->second.sample.tick != state.tick ||
				!(state.flags & Grounded) || (state.slot && state.y != state.supportFloor))
				return 0;
			const auto& raw = it->second.sample;
			if (state.y == raw.floor)
				return sector->floorHeight - raw.floor;
			if (state.y == raw.floor + raw.secondHeight)
				return sector->floorHeight + sector->secHeight - raw.floor - raw.secondHeight;
			return 0;
		}

		void reconcileMovement(Player& player, SecObject* body, RSector* sector, Clock::time_point now)
		{
			const PlayerState& state = player.snapshot;
			if (player.predictionReady && player.reconciledTick == state.tick)
			{
				return;
			}
			const bool alive = state.flags & Alive;
			const bool initial = !player.predictionReady;
			const bool reset = initial || alive != (s_playerInfo.health > 0) ||
				state.movementEpoch != player.movementEpoch || reconnectLastPoseTick.has_value();
			const auto previous = body->posWS;
			RSector* previousSector = body->sector;
			const auto previousError = cameraCorrection(player, body, now);
			while (!player.commands.empty() && s32(player.commands.front().tick - state.inputAck) <= 0)
			{
				player.commands.pop_front();
			}
			if (reset)
			{
				playerStopFallScream();
				player.commands.clear();
			}
			setSector(body, sector);
			body->posWS = {state.x, state.y, state.z};
			s32 yaw = state.yaw;
			if (state.flags & Grounded)
				coopWorldProjectRider(sector, state.tick, body->posWS, yaw);
			const fixed16_16 supportShift = previewSupport(sector, state);
			body->posWS.y += supportShift;
			body->yaw = angle14_16(yaw);
			body->pitch = angle14_16(state.pitch);
			body->worldHeight = bounded(state.bodyHeight, 0, StandHeight);
			player.momentum = {state.momentumX, state.momentumZ};
			player.surfaceVelocity = {state.surfaceX, state.surfaceZ};
			player.surfaceTicks = 0;
			if (reset)
				player.fallDistance = 0;
			player.velocity = {state.velocityX, state.velocityY, state.velocityZ};
			player.floor = state.supportFloor + supportShift;
			player.grounded = state.flags & Grounded;
			player.jumped = state.jumpHeld;
			const auto changedCheats = player.cheatMovement ^ state.cheatMovement;
			player.cheatMovement = state.cheatMovement;
			if (changedCheats & CheatFly)
				hud_sendTextMessage(state.cheatMovement & CheatFly ? "Fly mode enabled." : "Fly mode disabled.", 1);
			if (changedCheats & CheatNoclip)
				hud_sendTextMessage(state.cheatMovement & CheatNoclip ? "Noclip enabled." : "Noclip disabled.", 1);
			player.headwaveTarget = fixed16_16(state.headwaveSpeed) << 8;
			player.equipment.wearingCleats = state.flags & CleatsOn;
			player.movementEpoch = state.movementEpoch;
			player.predictionReady = true;
			player.reconciledTick = state.tick;
			player.predictionTime = 0;
			if (alive)
			{
				for (const PlayerInput& input : player.commands)
				{
					if (player.predictionTime + input.duration > PredictionTimeLimit)
					{
						if (motionDetail)
							TFE_System::logWrite(LOG_MSG, "Coop", "Motion skipped stage=replay slot=%u input=%u snapshot=%u ack=%u reason=prediction-limit",
								unsigned(state.slot), input.tick, state.tick, state.inputAck);
						break;
					}
					stepMovement(player, body, input, input.duration, false);
					player.predictionTime += input.duration;
				}
			}
			const s64 dx = s64(previous.x) - body->posWS.x;
			const s64 dz = s64(previous.z) - body->posWS.z;
			const s64 dy = s64(previous.y) - body->posWS.y;
			const bool close = std::abs(dx) <= ONE_16 && std::abs(dz) <= ONE_16 && std::abs(dy) <= FIXED(3);
			const bool snap = reset || !close;
			if (reset || std::max({std::abs(dx), std::abs(dy), std::abs(dz)}) >= FIXED(8))
			{
				if (reset || now - player.lastLargeCorrection >= std::chrono::seconds(1))
				{
					player.lastLargeCorrection = now;
					logPlacement(reconnectLastPoseTick ? "rejoin-authority" : initial ? "initial-authority" :
						reset ? "movement-epoch" : "large-correction",
						state.slot, previous, previousSector ? previousSector->index : -1, body, state.inputAck, state.tick);
				}
			}
			if (motionDetail)
			{
				TFE_System::logWrite(LOG_MSG, "Coop",
					"Motion reconcile slot=%u input=%u snapshot=%u ack=%u sector=%d,%d before=%d,%d,%d raw=%d,%d,%d after=%d,%d,%d pending=%u snap=%d reset=%d",
					unsigned(state.slot), player.input.tick, state.tick, state.inputAck, previousSector ? previousSector->index : -1,
					body->sector->index, previous.x, previous.y, previous.z, state.x, state.y, state.z,
					body->posWS.x, body->posWS.y, body->posWS.z, unsigned(player.commands.size()), snap, reset);
			}
			if (motionTrace)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Motion correction tick=%u ack=%u dx=%lld dy=%lld dz=%lld snap=%d reset=%d",
					state.tick, state.inputAck, dx, dy, dz, snap, reset);
			}
			if (snap)
			{
				player.cameraError = {};
			}
			else if (dx || dy || dz)
			{
				const bool sameSector = previousSector == body->sector;
				player.cameraError = {sameSector ? bounded(s32(dx) + previousError.x, -ONE_16, ONE_16) : 0,
					bounded(s32(dy) + previousError.y, -FIXED(3), FIXED(3)),
					sameSector ? bounded(s32(dz) + previousError.z, -ONE_16, ONE_16) : 0};
				player.correctionTime = now;
			}
		}

		// Host and guest native clocks can place an automatic shot on adjacent
		// held-input commands. Exact command matches take precedence.
		constexpr s32 ShotMatchCommands = 4;

		void traceShotFeedback(const char* mode, const ShotNotice& shot, bool cue = false)
		{
			if (feedbackTrace)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Weapon feedback mode=%s input=%u weapon=%u alt=%d cue=%d",
					mode, shot.input, unsigned(shot.weapon), shot.secondary, cue);
			}
		}

		void showLocalShot(const ShotNotice& shot, const char* mode)
		{
			localWeapon.visible = shot;
			localWeapon.started = s_curTick;
			traceShotFeedback(mode, shot, weapon_playCoopShot(shot.weapon, shot.secondary));
		}

		void applyLocalFeedback(const PlayerState& state, bool allowInput)
		{
			for (const u16 id : pickupNotices)
			{
				if (id >= INF_KEY_USED_RED && id <= INF_KEY_USED_BLUE)
					infShowUsedKey(static_cast<InfKeyUseNotice>(id));
				else if (id >= 6 && id <= 8)
					infShowRequiredKey(id);
				else
					hud_sendTextMessage(id);
				if (feedbackTrace)
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Individual pickup notice message=%u hud=%d",
						unsigned(id), hud_getCurrentMessageId());
				}
			}
			pickupNotices.clear();
			if (!(state.flags & Alive))
			{
				playerUpdateCrushSound(false);
				localWeapon = {};
				shotNotices.clear();
				return;
			}
			if (localWeapon.switchInput && s32(state.inputAck - *localWeapon.switchInput) >= 0)
			{
				localWeapon.switchInput.reset();
				if (localWeapon.timing.selected == state.weapon) { localWeapon.switchStarted.reset(); }
			}
			if (!allowInput)
			{
				localWeapon.waitForRelease = true;
				localWeapon.visible.reset();
			}
			for (const ShotNotice& shot : shotNotices)
			{
				auto match = localWeapon.pending.end();
				s32 best = ShotMatchCommands + 1;
				for (auto it = localWeapon.pending.begin(); it != localWeapon.pending.end(); ++it)
				{
					const s64 distance = std::abs(s64(s32(shot.input - it->shot.input)));
					if (it->shot.weapon == shot.weapon && it->shot.secondary == shot.secondary && distance < best)
					{
						match = it;
						best = s32(distance);
					}
				}
				if (match != localWeapon.pending.end())
				{
					localWeapon.pending.erase(match);
					traceShotFeedback("confirmed", shot);
				}
				else if (allowInput && shot.weapon == state.weapon && !localWeapon.switchInput)
				{
					const auto& origin = localWeapon.commandTimes[shot.input % localWeapon.commandTimes.size()];
					if (localWeapon.timing.selected == shot.weapon && origin.input == shot.input)
					{
						const Tick ready = origin.tick + weapon_coopShotDelay(shot.weapon, shot.secondary, shot.supercharged);
						if (TickSigned(ready - localWeapon.timing.ready) > 0) { localWeapon.timing.ready = ready; }
					}
					showLocalShot(shot, "authority");
				}
			}
			shotNotices.clear();
			while (!localWeapon.pending.empty() &&
				s32(state.inputAck - localWeapon.pending.front().shot.input) > ShotMatchCommands)
			{
				const auto& rejected = localWeapon.pending.front().shot;
				if (localWeapon.visible && localWeapon.visible->input == rejected.input)
				{
					localWeapon.visible.reset();
				}
				traceShotFeedback("rejected", rejected);
				localWeapon.pending.pop_front();
			}
		}

		void predictLocalShot(const PlayerState& state, const PlayerInput& input)
		{
			if (!(state.flags & Alive)) { return; }
			localWeapon.commandTimes[input.tick % localWeapon.commandTimes.size()] = {input.tick, s_curTick};
			const bool selectingOtherWeapon = input.weaponRequest != NoWeaponRequest && input.weaponRequest != state.weapon;
			if ((selectingOtherWeapon || input.weaponCycle) && !localWeapon.switchInput)
			{
				localWeapon.switchInput = input.tick;
				localWeapon.switchStarted = s_curTick;
				localWeapon.visible.reset();
				localWeapon.timing.charging = false;
			}
			const bool mounted = !localWeapon.switchInput;
			const bool supercharged = (state.flags & SuperchargeActive) != 0;
			if (localWeapon.timing.selected != state.weapon)
			{
				const Tick ready = localWeapon.timing.selected < 0 ? s_curTick :
					localWeapon.switchStarted.value_or(s_curTick) + weapon_coopSwitchTicks();
				localWeapon.timing = {state.weapon, ready};
				localWeapon.switchStarted.reset();
				localWeapon.sequence = state.shotSequence;
			}
			PlayerInfo available = s_playerInfo;
			for (const PredictedShot& pending : localWeapon.pending)
			{
				if (pending.shot.weapon != state.weapon || s32(pending.shot.input - state.inputAck) <= 0) { continue; }
				s32* ammo = weapon_inventoryAmmo(available, pending.shot.weapon, pending.shot.secondary);
				if (!ammo) { ammo = weapon_inventoryAmmo(available, pending.shot.weapon, false); }
				if (ammo) { *ammo = std::max(0, *ammo - pending.ammo); }
			}
			s32 reservedAmmo = 0;
			bool dryCue = false;
			if (weapon_predictCoopShot(available, localWeapon.timing, mounted && (input.buttons & Fire),
				mounted && (input.buttons & SecondaryFire), supercharged, localWeapon.sequence, reservedAmmo, dryCue))
			{
				if (++localWeapon.sequence == 0) { ++localWeapon.sequence; }
				const ShotNotice shot{input.tick, state.weapon, localWeapon.timing.secondaryAnimation, supercharged};
				if (localWeapon.pending.size() == 32) { localWeapon.pending.pop_front(); }
				localWeapon.pending.push_back({shot, reservedAmmo});
				showLocalShot(shot, "predicted");
			}
			else if (dryCue)
			{
				traceShotFeedback("dry", {input.tick, state.weapon, !bool(input.buttons & Fire), supercharged}, true);
			}
		}

		void presentLocalMovement(Player& player, Clock::time_point now, fixed16_16 delta)
		{
			SecObject* body = s_playerObject;
			if (!player.predictionReady || !body || !body->sector)
			{
				return;
			}
			const auto& state = player.snapshot;
			if (player.grounded || !(state.flags & Alive) || (player.cheatMovement & CheatFly))
				playerStopFallScream();
			const bool headwave = TFE_Settings::getA11ySettings()->enableHeadwave && (state.flags & Alive);
			const bool water = body->sector->secHeight > 0 && (player.surfaceVelocity.x || player.surfaceVelocity.z);
			const vec2_fixed wave = playerHeadwave(localWaveSpeed, headwave ? player.headwaveTarget : 0, delta, water);
			const vec3_fixed correction = cameraCorrection(player, body, now);
			const vec3_fixed cameraOffset{correction.x, correction.y + (headwave ? wave.z : 0), correction.z};
			playerCoopCameraOffset(cameraOffset);
			if (movementProbe && state.tick > 0 && state.tick <= MotionEnd && player.movementSampledTick != state.tick)
			{
				player.movementSampledTick = state.tick;
				logMovementProbe(state, false, false, cameraOffset.y, wave.x);
			}
			const auto& shot = localWeapon.visible;
			weapon_presentCoop(state.weapon, state.flags & Alive, shot && shot->weapon == state.weapon,
				shot && shot->secondary, shot && shot->supercharged, s_curTick - localWeapon.started,
				headwave ? wave.x : 0, cameraOffset.y >> 13, body->pitch, objectProbe);
		}

		void applySnapshot(Player& player, u8 slot, Clock::time_point now, fixed16_16 delta)
		{
			const PlayerState& state = player.snapshot;
			if (!player.hasSnapshot || state.sector >= s_levelState.sectorCount ||
				state.yaw < 0 || state.yaw > YawMask || state.pitch < -PitchLimit || state.pitch > PitchLimit)
			{
				return;
			}
			RSector* sector = &s_levelState.sectors[state.sector];
			if (state.x < sector->boundsMin.x || state.x > sector->boundsMax.x ||
				state.z < sector->boundsMin.z || state.z > sector->boundsMax.z)
			{
				return;
			}
			vec3_fixed position{ state.x, state.y, state.z };
			const bool local = slot == session->localSlot();
			s32 presentedYaw = state.yaw;
			if (!local && (state.flags & Grounded))
			{
				position.y += previewSupport(sector, state);
				coopWorldProjectRider(sector, state.tick, position, presentedYaw);
			}
			SecObject* body = local ? s_playerObject : player.body;
			if (!body && !local)
			{
				player.body = body = makeBody(sector, position, slot);
			}
			if (!body)
			{
				return;
			}
			if (!local) { setSector(body, sector); }
			const auto lerpTime = std::chrono::duration_cast<std::chrono::microseconds>(NetworkInterval).count();
			const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - player.snapshotReceived).count();
			if (!local && player.snapshotReceived != Clock::time_point{} && elapsed >= 0 && elapsed < lerpTime)
			{
				const auto blend = [=](s32 from, s32 to) { return from + s32((s64(to) - from) * elapsed / lerpTime); };
				const vec3_fixed& from = player.presentationOrigin;
				fixed16_16 floor, ceiling;
				sector_getObjFloorAndCeilHeight(sector, state.y, &floor, &ceiling);
				const fixed16_16 y = position.y == floor ? floor : blend(from.y, position.y);
				body->posWS = {blend(from.x, position.x), y, blend(from.z, position.z)};
				const s32 yawDelta = ((presentedYaw - player.presentationYaw + 8192) & YawMask) - 8192;
				body->yaw = angle14_16(blend(player.presentationYaw, player.presentationYaw + yawDelta) & YawMask);
				body->pitch = angle14_16(blend(player.presentationPitch, state.pitch));
			}
			else if (!local)
			{
				body->posWS = position;
				body->yaw = angle14_16(presentedYaw);
				body->pitch = angle14_16(state.pitch);
			}
			if (!local)
			{
				body->worldHeight = bounded(state.bodyHeight, 0, StandHeight);
			}
			if (local)
			{
				reconcileMovement(player, body, sector, now);
				if (reconnectLastPoseTick && !session->restoringConnection() && state.tick > *reconnectLastPoseTick)
				{
					reconnectLastPoseTick.reset();
					TFE_System::logWrite(LOG_MSG, "Coop", "Reconnect replica slot=%u sector=%u weapon=%u energy=%u health=%u",
						unsigned(slot), unsigned(state.sector), unsigned(state.weapon), unsigned(state.energyAmmo), unsigned(state.health));
				}
				if (respawnProbe && !respawnReplicaDead && !state.health)
				{
					respawnReplicaDead = true;
					TFE_System::logWrite(LOG_MSG, "Coop", "Respawn probe joiner applied dead state");
				}
				else if (respawnProbe && respawnReplicaDead && state.health)
				{
					respawnReplicaDead = false;
					TFE_System::logWrite(LOG_MSG, "Coop", "Respawn probe joiner restored health=%u sector=%u",
						unsigned(state.health), unsigned(state.sector));
				}
				const s32 shields = state.shields == 65535 ? -1 : state.shields;
				if (!player.appliedSnapshot && (state.flags & Alive))
				{
					weapon_traceCoopStart();
				}
				playerCoopDeathView(player.deathView, body, state.health, shields < 0 ? s_shieldsMax : shields, player.appliedSnapshot,
					s_playerInfo.health, s_playerInfo.shields < 0 ? s_shieldsMax : s_playerInfo.shields, delta);
				player.appliedSnapshot = true;
				if (lifePickupProbe && state.lives > s_lifeCount)
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Life pickup replica slot=%u lives=%u", unsigned(slot), unsigned(state.lives));
				}
				s_lifeCount = state.lives;
				s_playerInfo.health = state.health;
				s_playerInfo.shields = shields;
				s_playerInfo.ammoEnergy = state.energyAmmo;
				applyWeaponInventory(state, s_playerInfo);
				s_playerInfo.curWeapon = state.weapon;
				if (s32* ammo = weapon_inventoryAmmo(s_playerInfo, state.weapon, false))
				{
					*ammo = state.weaponAmmo;
				}
				if (s32* ammo = weapon_inventoryAmmo(s_playerInfo, state.weapon, true))
				{
					*ammo = state.weaponSecondaryAmmo;
				}
				s_playerInfo.itemGoggles = (state.flags & HasGoggles) ? JTRUE : JFALSE;
				s_playerInfo.itemMask = (state.flags & HasGasmask) ? JTRUE : JFALSE;
				s_playerInfo.itemCleats = (state.flags & HasCleats) ? JTRUE : JFALSE;
				s_batteryPower = state.battery;
				if ((state.flags & GogglesOn) && !s_nightVisionActive) { enableNightVision(); }
				else if (!(state.flags & GogglesOn) && s_nightVisionActive) { disableNightVision(); }
				if ((state.flags & GasmaskOn) && !s_wearingGasmask) { enableMask(); }
				else if (!(state.flags & GasmaskOn) && s_wearingGasmask) { disableMask(); }
				if ((state.flags & CleatsOn) && !s_wearingCleats) { enableCleats(); }
				else if (!(state.flags & CleatsOn) && s_wearingCleats) { disableCleats(); }
				s_superChargeHud = (state.flags & SuperchargeHud) ? JTRUE : JFALSE;
				player_applyCoopHeadlamp((state.flags & HeadlampOn) != 0, state.battery);
				if (equipmentProbe && state.tick != equipmentProbeClientTick && (state.flags & HasGasmask))
				{
					equipmentProbeClientTick = state.tick;
					const unsigned owned = unsigned(s_playerInfo.itemMask != 0) |
						(unsigned(s_playerInfo.itemGoggles != 0) << 1) | (unsigned(s_playerInfo.itemCleats != 0) << 2);
					const unsigned active = unsigned(s_wearingGasmask != 0) |
						(unsigned(s_nightVisionActive != 0) << 1) | (unsigned(s_wearingCleats != 0) << 2) |
						(unsigned(s_headlampActive != 0) << 3);
					TFE_System::logWrite(LOG_MSG, "Coop", "Equipment probe replica tick=%u sector=%u health=%u battery=%d owned=%u active=%u",
						state.tick, unsigned(state.sector), unsigned(state.health), s_batteryPower, owned, active);
				}
				s_playerYaw = body->yaw;
				s_playerYPos = body->posWS.y;
			}
			else
			{
				body->roll = state.flags & Alive ? 0 : 4096;
				obj3d_computeTransform(body);
				updateNativeAvatar(player, state);
				if (hostRespawnProbe && !slot && !hostRespawnProbeReported)
				{
					if (!(state.flags & Alive) && !hostRespawnProbeSawDeath)
					{
						hostRespawnProbeSawDeath = true;
						TFE_System::logWrite(LOG_MSG, "Coop", "Host death probe replica dead sector=%u flags=%u",
							unsigned(state.sector), pickup_getCoopPartyFlags());
					}
					else if ((state.flags & Alive) && hostRespawnProbeSawDeath)
					{
						hostRespawnProbeReported = true;
						TFE_System::logWrite(LOG_MSG, "Coop", "Host death probe replica revived health=%u sector=%u flags=%u",
							unsigned(state.health), unsigned(state.sector), pickup_getCoopPartyFlags());
					}
				}
			}
			if (automaticProbe && !player.spawnedOnce)
			{
				player.spawnedOnce = true;
				TFE_System::logWrite(LOG_MSG, "Coop", "Native replica slot=%d sector=%d local=%d", slot, state.sector, local);
				if (campaignProbe && local)
				{
					logCampaignInventory("replica", slot, s_playerInfo);
				}
			}
			if (automaticProbe && state.tick % 25 == 0 && state.tick != player.sampledTick)
			{
				player.sampledTick = state.tick;
				TFE_System::logWrite(LOG_MSG, "Coop", "Replica slot=%d tick=%u sector=%d x=%d y=%d z=%d",
					slot, state.tick, state.sector, state.x, state.y, state.z);
			}
		}

		SectorState captureSector(s32 index)
		{
			RSector& sector = s_levelState.sectors[index];
			SectorState state{publishTick, u16(index), sector.floorHeight, sector.ceilingHeight, sector.secHeight, sector.ambient};
			if (configuredHost && sector.infLink)
			{
				const auto floor = playerSurfaceMotion(&sector, false);
				const auto second = playerSurfaceMotion(&sector, true);
				state.surfaceMotion = {floor.x, floor.z, second.x, second.z};
			}
			return state;
		}

		void logSector(const char* role, const SectorState& state)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "%s sector=%u tick=%u floor=%d ceiling=%d second=%d ambient=%d",
				role, unsigned(state.index), state.tick, state.floor, state.ceiling, state.secondHeight, state.ambient);
			const auto& sector = s_levelState.sectors[state.index];
			u32 anchors = 2166136261u;
			const auto add = [&anchors](const RWall& wall)
			{
				if (wall.flags1 & WF1_TEX_ANCHORED)
					anchors = (anchors ^ u32(wall.nextSector ? wall.botOffset.z : wall.midOffset.z)) * 16777619u;
				if (wall.flags1 & WF1_SIGN_ANCHORED)
					anchors = (anchors ^ u32(wall.signOffset.z)) * 16777619u;
			};
			for (s32 i = 0; i < sector.wallCount; ++i)
			{
				const RWall& wall = sector.walls[i];
				add(wall);
				if (wall.mirrorWall)
					add(*wall.mirrorWall);
			}
			TFE_System::logWrite(LOG_MSG, "Coop", "%s anchored textures sector=%u tick=%u signature=%08x",
				role, unsigned(state.index), state.tick, anchors);
		}

		void publishWorldChanges()
		{
			s32 remaining = 24;
			for (size_t scanned = 0; scanned < publishedSectors.size() && remaining; ++scanned)
			{
				SectorState& previous = publishedSectors[nextSectorIndex];
				const SectorState state = captureSector(nextSectorIndex);
				if (++nextSectorIndex == s_levelState.sectorCount)
				{
					nextSectorIndex = 0;
				}
				if (state.floor == previous.floor && state.ceiling == previous.ceiling &&
					state.secondHeight == previous.secondHeight && state.ambient == previous.ambient &&
					state.surfaceMotion == previous.surfaceMotion)
				{
					continue;
				}
				if (session->publishSector(state))
				{
					previous = state;
					--remaining;
					if (worldProbe && (state.index == probeDoorIndex || state.index == probeLiftIndex))
					{
						logSector("AuthorityWorld", state);
					}
				}
			}
		}

		void applyWorldChanges(fixed16_16 delta, u32 authorityTick)
		{
			for (auto& entry : replicaPlanes)
				entry.second.age = std::min(entry.second.age + delta, ONE_16 * 42 / 1000);
			for (const auto& [index, state] : receivedSectors)
			{
				if (index >= s_levelState.sectorCount)
					continue;
				RSector& sector = s_levelState.sectors[index];
				const auto& flow = state.surfaceMotion;
				replicaSurfaceMotion[index] = {vec2_fixed{flow[0], flow[1]}, vec2_fixed{flow[2], flow[3]}};
				auto& motion = replicaPlanes[index];
				const s32 elapsed = s32(state.tick - motion.sample.tick);
				motion.velocity = {};
				if (motion.sample.index == index && elapsed > 0 && elapsed <= 2 &&
					!(sector.flags1 & SEC_FLAGS1_CRUSHING))
				{
					const auto rate = [elapsed](fixed16_16 next, fixed16_16 previous) -> fixed16_16
					{
						const s64 offset = s64(next) - previous;
						return std::abs(offset) <= FIXED(8) ? div16(s32(offset), elapsed * (ONE_16 * 33 / 1000)) : 0;
					};
					motion.velocity = {rate(state.floor, motion.sample.floor), rate(state.ceiling, motion.sample.ceiling),
						rate(state.secondHeight, motion.sample.secondHeight)};
				}
				motion.sample = state;
				motion.age = 0;
				if (state.ambient != sector.ambient)
				{
					sector.ambient = state.ambient;
					sector.dirtyFlags |= SDF_AMBIENT;
				}
			}
			for (const auto& [index, motion] : replicaPlanes)
			{
				const auto& state = motion.sample;
				auto& sector = s_levelState.sectors[index];
				const fixed16_16 age = s32(authorityTick - state.tick) <= 0 ? motion.age : 0;
				const auto floor = state.floor + mul16(motion.velocity[0], age);
				const auto ceiling = state.ceiling + mul16(motion.velocity[1], age);
				const auto second = state.secondHeight + mul16(motion.velocity[2], age);
				const auto floorDelta = floor - sector.floorHeight;
				if (floorDelta || ceiling != sector.ceilingHeight || second != sector.secHeight)
				{
					if (floorDelta)
					{
						sector_adjustTextureWallOffsets_Floor(&sector, floorDelta);
						sector_adjustTextureMirrorOffsets_Floor(&sector, floorDelta);
					}
					sector_adjustHeights(&sector, floorDelta, ceiling - sector.ceilingHeight, second - sector.secHeight);
				}
				if (worldProbe && receivedSectors.count(index))
				{
					SectorState applied = captureSector(index);
					applied.tick = state.tick;
					logSector("ReplicaWorld", applied);
				}
			}
			receivedSectors.clear();
		}

		void publishGoals()
		{
			const u32 flags = pickup_getCoopPartyFlags();
			if (flags != publishedGoals && session->publishGoals(flags))
			{
				publishedGoals = flags;
				if (objectProbe || coopIsTalayProbe(interactionProbe))
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Authority goals flags=%u", flags);
				}
			}
		}

		void applyGoals()
		{
			if (!receivedGoals)
			{
				return;
			}
			pickup_applyCoopPartyFlags(*receivedGoals);
			if (motionDetail || objectProbe || coopIsTalayProbe(interactionProbe))
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Replica goals flags=%u", *receivedGoals);
			}
			receivedGoals.reset();
		}

		bool isProbeLift(const RSector& sector)
		{
			for (auto* link = (InfLink*)allocator_getHead(sector.infLink); link;
				link = (InfLink*)allocator_getNext(sector.infLink))
			{
				if (link->type != LTYPE_SECTOR || !link->elev || !(link->entityMask & ETFLAG_PLAYER))
				{
					continue;
				}
				const InfElevator& elevator = *link->elev;
				if ((elevator.type == IELEV_MOVE_FLOOR || elevator.type == IELEV_MOVE_FC || elevator.type == IELEV_MOVE_OFFSET) &&
					elevator.key == KEY_NONE && elevator.speed > 0 && elevator.stops && allocator_getCount(elevator.stops) > 1)
				{
					return true;
				}
			}
			return false;
		}

		void probeActivateWorld()
		{
			probeWorldSent = true;
			double doorDistance = std::numeric_limits<double>::infinity();
			double liftDistance = doorDistance;
			for (s32 i = 0; i < s_levelState.sectorCount; ++i)
			{
				const RSector& sector = s_levelState.sectors[i];
				if (!sector.infLink)
				{
					continue;
				}
				const double x = (double(sector.boundsMin.x) + sector.boundsMax.x) / 2 - s_playerObject->posWS.x;
				const double z = (double(sector.boundsMin.z) + sector.boundsMax.z) / 2 - s_playerObject->posWS.z;
				const double squareDistance = x*x + z*z;
				if ((sector.flags1 & SEC_FLAGS1_DOOR) && sector.floorHeight == sector.ceilingHeight && squareDistance < doorDistance)
				{
					doorDistance = squareDistance;
					probeDoorIndex = i;
				}
				if (!(sector.flags1 & SEC_FLAGS1_DOOR) && squareDistance < liftDistance && isProbeLift(sector))
				{
					liftDistance = squareDistance;
					probeLiftIndex = i;
				}
			}
			if (probeDoorIndex >= 0)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "World probe native INF door sector=%d", probeDoorIndex);
				message_sendToSector(&s_levelState.sectors[probeDoorIndex], s_playerObject, INF_EVENT_NUDGE_BACK, MSG_TRIGGER);
			}
			if (probeLiftIndex >= 0)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "World probe native INF lift sector=%d", probeLiftIndex);
				message_sendToSector(&s_levelState.sectors[probeLiftIndex], s_playerObject, INF_EVENT_NONE, MSG_TRIGGER);
			}
		}

		bool placeCheatTeleport(u8 slot, SecObject* body, const CheatRequest& request)
		{
			constexpr s64 mapLimit = s64(16384) * ONE_16;
			if (std::abs(s64(request.x)) >= mapLimit || std::abs(s64(request.z)) >= mapLimit)
				return false;
			RSector* sector = sector_which3D_Map(request.x, request.z, request.layer);
			if (!sector)
				return false;
			const auto spot = findSpawnPosition({request.x, sector->floorHeight, request.z},
				sector, body->yaw, true, true, body);
			if (!spot.sector)
				return false;
			const vec3_fixed previous = body->posWS;
			const s32 previousSector = body->sector->index;
			setSector(body, spot.sector);
			body->posWS = spot.position;
			obj3d_computeTransform(body);
			coopPlayerTeleported(body, previous, previousSector);
			if (slot != 0 || coopDedicated)
			{
				players[slot].requireInputEpoch = true;
				players[slot].fireHeld = false;
			}
			else
			{
				player_syncCoopPlacement();
			}
			return true;
		}

		bool executeCoopCheat(u8 slot, const CheatRequest& request)
		{
			if (!configuredHost || !missionLoaded || session->status() != SessionStatus::Running ||
				!session->lobbySettings().allowCheats || slot >= MaxPlayers ||
				!(session->membership() & playerBit(slot)))
				return false;
			SecObject* body = coopLivePlayer(slot);
			if (!body || !body->sector)
				return false;

			auto& player = players[slot];
			const auto now = Clock::now();
			if (now < player.nextCheat)
				return false;
			player.nextCheat = now + std::chrono::milliseconds(180);
			const bool remote = slot != 0 || coopDedicated;
			auto& inventory = remote ? player.inventory : s_playerInfo;
			auto& battery = remote ? player.equipment.battery : s_batteryPower;
			const bool restricted = activeMission == 10 && (remote ? bool(player.confiscatedInventory) : s_playerInvSaved != nullptr);
			if (restricted && request.action != CheatAction::God && request.action != CheatAction::FreezeEnemies)
				return false;

			u16 notice = 0;
			switch (request.action)
			{
				case CheatAction::God:
					if (remote) { player.godMode = !player.godMode; }
					else { s_invincibility = s_invincibility == -2 ? 0 : -2; }
					notice = 702;
					break;
				case CheatAction::Fly:
					if (remote) { player.cheatMovement ^= CheatFly; }
					else { cheat_fly(); }
					break;
				case CheatAction::Noclip:
					if (remote) { player.cheatMovement ^= CheatNoclip; }
					else { cheat_noclip(); }
					break;
				case CheatAction::Ammo:
				case CheatAction::Weapons:
				case CheatAction::Supplies:
					player_fillCheatSupplies(inventory, request.action != CheatAction::Ammo);
					if (request.action == CheatAction::Supplies)
						player_grantCheatKeys(inventory);
					battery = s_batteryPowerMax;
					if (!remote)
						weapon_emptyAnim();
					notice = request.action == CheatAction::Ammo ? 708 : request.action == CheatAction::Weapons ? 703 : 710;
					break;
				case CheatAction::Keys:
					player_grantCheatKeys(inventory);
					notice = 709;
					break;
				case CheatAction::Supercharge:
					if (remote) { player.equipment.superchargeUntil = s_curTick + std::max(0, s_weaponSuperchargeDuration) + 870; }
					else { cheat_supercharge(); }
					notice = remote ? 701 : 0;
					break;
				case CheatAction::FreezeEnemies:
					if (!preCheatAi) { preCheatAi = s_aiActive; }
					cheat_pauseAI();
					notice = remote ? 706 : 0;
					break;
				case CheatAction::Teleport:
					if (!placeCheatTeleport(slot, body, request))
					{
						if (feedbackTrace)
							TFE_System::logWrite(LOG_MSG, "Coop", "Cheat teleport refused slot=%u x=%d z=%d layer=%d",
								unsigned(slot), request.x, request.z, request.layer);
						return false;
					}
					break;
			}
			if (notice)
			{
				if (remote) { session->notifyPickup(slot, notice); }
				else { hud_sendTextMessage(notice); }
			}
			if (feedbackTrace)
				TFE_System::logWrite(LOG_MSG, "Coop", "Cheat applied slot=%u action=%u god=%d mode=%u energy=%d ai=%d",
					unsigned(slot), unsigned(request.action), remote ? player.godMode : s_invincibility == -2,
					unsigned(player.cheatMovement), inventory.ammoEnergy, s_aiActive);
			return true;
		}

		void readEvents()
		{
			session->poll();
			for (const Event& event : session->takeEvents())
			{
				if (event.kind == EventKind::CheatRequested && configuredHost)
					executeCoopCheat(event.slot, event.cheat);
				else if (event.kind == EventKind::RecoveryRequested && configuredHost)
					requestRecovery(event.slot, event.recovery.subject, event.recovery.destination);
				else if (event.kind == EventKind::RecoveryAnswered && configuredHost)
					answerRecovery(event.slot, event.recovery.id, event.approved);
				else if (event.kind == EventKind::RecoveryUpdated && !configuredHost)
					updateRecovery(event.recovery);
				else if (event.kind == EventKind::SuicideRequested && configuredHost)
					executeCampaignSuicide(event.slot);
				else if (event.kind == EventKind::RallyVoted && configuredHost)
					voteExtraction(event.slot, event.approved);
				else if (event.kind == EventKind::RallyUpdated && !configuredHost)
					updateRally(event.rally);
				if (event.kind == EventKind::SectorReceived && !configuredHost)
				{
					receivedSectors[event.sector.index] = event.sector;
				}
				if (event.kind == EventKind::WorldReceived && !configuredHost)
				{
					coopWorldReceive(event.world);
				}
				if (event.kind == EventKind::ObjectReceived && !configuredHost)
				{
					coopQueueObject(event.object);
					if ((event.object.flags & ObjectProjectile) && TFE_System::multiplayerDiagnosticLogActive())
						++diagnosticProjectileUpdates;
				}
				if (event.kind == EventKind::CampaignSecretsReceived && !configuredHost && missionLoaded)
				{
					s_secretsFound = std::min(s32(event.campaignSecrets), s_levelState.secretCount);
					level_updateSecretPercent();
					if (event.foundSecret)
						tfe_showSecretFoundMsg();
					if (TFE_System::multiplayerDiagnosticLogActive())
						TFE_System::logWrite(LOG_MSG, "Coop", "Campaign secrets found=%d/%d discoverer=%d",
							s_secretsFound, s_levelState.secretCount, int(event.foundSecret));
				}
				if (event.kind == EventKind::CampaignKillsReceived && !configuredHost)
				{
					campaignKills = event.campaignKills;
					if (TFE_System::multiplayerDiagnosticLogActive())
						TFE_System::logWrite(LOG_MSG, "Coop", "Campaign kill totals %u %u %u %u %u %u %u %u",
							unsigned(campaignKills[0]), unsigned(campaignKills[1]), unsigned(campaignKills[2]), unsigned(campaignKills[3]),
							unsigned(campaignKills[4]), unsigned(campaignKills[5]), unsigned(campaignKills[6]), unsigned(campaignKills[7]));
				}
				if (event.kind == EventKind::SecurityCodesReceived && !configuredHost)
                {
                    securityCodes = event.securityCodes;
                    securityCodesReady = true;
                    TFE_System::logWrite(LOG_MSG, "Coop", "Received randomized security clues for mission %u", unsigned(event.mission));
                }
                if (event.kind == EventKind::GoalsReceived && !configuredHost)
				{
					receivedGoals = event.goalFlags;
				}
				if (event.kind == EventKind::PickupReceived && missionLoaded)
				{
					pickupNotices.push_back(event.pickupMessage);
				}
				if (event.kind == EventKind::ShotReceived && missionLoaded)
				{
					shotNotices.push_back(event.shot);
				}
				if (event.kind == EventKind::SoundReceived && !configuredHost && missionLoaded)
				{
					receivedSounds.push_back(event.sound);
				}
				if (event.kind == EventKind::PeerJoined || event.kind == EventKind::PeerLeft)
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Peer %s slot=%d mission=%u reason=%s",
						event.kind == EventKind::PeerJoined ? "joined" : "left", event.slot,
						unsigned(event.mission), describe(event.reason));
					if (event.kind == EventKind::PeerJoined && event.mission && configuredHost)
					{
						joiningPlayers[event.slot] = true;
						if (missionLoaded && !coopDeathmatch() && event.slot < campaignKills.size())
						{
							// A new identity in this seat must not inherit totals or delayed shots.
							campaignKillsPending |= campaignKills[event.slot] != 0;
							campaignKills[event.slot] = 0;
							projectileRetireCoopSeat(event.slot, nullptr);
							hitEffectRetireCoopSeat(event.slot, nullptr);
						}
						if (missionLoaded && coopDeathmatch())
						{
							projectileRetireCoopSeat(event.slot, nullptr);
							hitEffectRetireCoopSeat(event.slot, nullptr);
							deathmatch.activateSeat(event.slot, session->lobbyPlayer(event.slot).team, false);
							publishCompetitiveScore();
						}
					}
					if (event.kind == EventKind::PeerLeft && event.slot < MaxPlayers)
					{
						Player& departed = players[event.slot];
						if (configuredHost && (session->reservedSlots() & (1u << event.slot)))
						{
							if (departed.body)
							{
								const PlayerState pose = capturePlayer(event.slot, departed.body, departed.inventory,
									departed.velocity, departed.moved, departed.crouched);
								detachedPlayers[event.slot] = DetachedPlayer{departed.inventory, departed.equipment,
									departed.confiscatedInventory, departed.reviveTick, pose};
								TFE_System::logWrite(LOG_MSG, "Coop", "Reconnect retained slot=%u weapon=%d energy=%d health=%d",
									unsigned(event.slot), departed.inventory.curWeapon, departed.inventory.ammoEnergy, departed.inventory.health);
							}
						}
						else
						{
							detachedPlayers[event.slot].reset();
						}
						if (configuredHost && dropPlans(event.slot, departed.body))
							publishCompetitiveScore();
						if (configuredHost && missionLoaded &&
							(!(session->reservedSlots() & playerBit(event.slot)) || event.reason == DisconnectReason::PlayerRemoved))
						{
							projectileRetireCoopSeat(event.slot, departed.body);
							hitEffectRetireCoopSeat(event.slot, departed.body);
						}
						removePlayer(departed);
						joiningPlayers[event.slot] = false;
						carriedInventory[event.slot].reset();
						if (configuredHost && coopDedicated && coopDedicatedSettings.autosaveOnEmpty && missionLoaded &&
							session->lobbySettings().mode == GameMode::Campaign && session->status() == SessionStatus::Running &&
							session->missionGeneration() == loadedGeneration && !session->membership() && session->reservedSlots())
							worldCheckpointRequest = WorldSaveRequest::LastDeparture;
					}
				}
				if (event.kind == EventKind::AppearanceChanged && missionLoaded && event.slot < MaxPlayers)
				{
					auto& player = players[event.slot];
					const bool active = !configuredHost || (session->activeMembership() & playerBit(event.slot));
					if (configuredHost)
					{
						player.commands.clear();
						player.input = {};
						player.fireHeld = false;
						if (!active && dropPlans(event.slot, coopLivePlayer(event.slot)))
							publishCompetitiveScore();
						const auto& chosen = session->lobbyPlayer(event.slot);
						TFE_System::logWrite(LOG_MSG, "Coop",
							"Appearance slot=%u active=%d character=%u uniform=%u lives=%d health=%d",
							unsigned(event.slot), int(active), unsigned(chosen.character), unsigned(chosen.uniform),
							!coopDedicated && event.slot == 0 ? s_lifeCount : player.equipment.lives,
							!coopDedicated && event.slot == 0 ? s_playerInfo.health : player.inventory.health);
					}
					if (active && player.body && player.body != s_playerObject)
					{
						const auto height = player.body->worldHeight;
						const auto width = player.body->worldWidth;
						applyAvatarArt(player.body, event.slot);
						player.body->worldHeight = height;
						player.body->worldWidth = width;
					}
				}
				if (event.kind == EventKind::ReconnectStarted || event.kind == EventKind::PeerReconnected ||
					event.kind == EventKind::ReconnectCompleted)
				{
					const char* state = event.kind == EventKind::ReconnectStarted ? "started" :
						event.kind == EventKind::PeerReconnected ? "admitted" : "caught-up";
					TFE_System::logWrite(LOG_MSG, "Coop", "Reconnect %s mission=%u slot=%u reason=%s",
						state, unsigned(event.mission), unsigned(event.slot), describe(event.reason));
					if (configuredHost && missionLoaded && coopDeathmatch() && event.kind == EventKind::PeerReconnected)
					{
						deathmatch.activateSeat(event.slot, session->lobbyPlayer(event.slot).team, true);
						publishCompetitiveScore();
					}
					if (event.kind == EventKind::ReconnectStarted && event.slot < MaxPlayers)
					{
						reconnectLastPoseTick = players[event.slot].snapshot.tick;
						players[event.slot].commands.clear();
						localWeapon = {};
						shotNotices.clear();
					}
				}
				if (event.kind == EventKind::DeathmatchScoreReceived && !configuredHost)
				{
					const auto& incoming = event.deathmatch;
					if (incoming.plans.phase != replicaDeathmatch.plans.phase || incoming.plans.carrier != replicaDeathmatch.plans.carrier)
						TFE_System::logWrite(LOG_MSG, "Coop", "Capture the Plans update phase=%u carrier=%u",
							unsigned(incoming.plans.phase), unsigned(incoming.plans.carrier));
					if (!session->restoringConnection())
						announcePlansChange(replicaDeathmatch, incoming);
					replicaDeathmatch = incoming;
					if (replicaDeathmatch.finished)
						TFE_System::logWrite(LOG_MSG, "Coop", "Deathmatch result received winners=%u remaining=%u",
							unsigned(replicaDeathmatch.winners), unsigned(replicaDeathmatch.remaining));
				}
				if (event.kind == EventKind::AdmissionCompleted)
				{
					RejoinTicket ticket;
					if (session->rejoinTicket(ticket) && !coopWriteRejoinTicket(ticket))
						TFE_System::logWrite(LOG_WARNING, "Coop", "Could not store the private last-session credential");
					TFE_System::logWrite(LOG_MSG, "Coop", "Active mission synchronized mission=%u slot=%u",
						unsigned(event.mission), unsigned(event.slot));
				}
				if (event.kind == EventKind::SessionStarted)
				{
					// A participant can leave the opening briefing before the first native load.
					// Keep the protected campaign identity as soon as the mission is assigned.
					RejoinTicket ticket;
					if (!configuredHost && session->lobbySettings().mode == GameMode::Campaign &&
						session->status() == SessionStatus::Transitioning && session->rejoinTicket(ticket) &&
						!coopWriteRejoinTicket(ticket))
						TFE_System::logWrite(LOG_WARNING, "Coop", "Could not store the private last-session credential");
					TFE_System::logWrite(LOG_MSG, "Coop", "Session started mission=%d local slot=%d", event.mission, session->localSlot());
				}
				if (event.kind == EventKind::MissionFailed)
				{
					rallyActive = false;
					TFE_System::logWrite(LOG_MSG, "Coop", "MISSION FAILED synchronized mission=%u", unsigned(event.mission));
				}
				if (event.kind == EventKind::MissionChanged || event.kind == EventKind::MissionResumed)
				{
					if (configuredHost && event.kind == EventKind::MissionResumed)
						pickup_resumeCheckpointSupply();
					TFE_System::logWrite(LOG_MSG, "Coop", "Campaign %s mission=%d local slot=%d",
						event.kind == EventKind::MissionChanged ? "transition" : "resumed", event.mission, session->localSlot());
				}
				if (event.kind == EventKind::Disconnected || (event.kind == EventKind::Rejected && !configuredHost))
				{
					networkFailed = true;
					TFE_System::logWrite(LOG_ERROR, "Coop", "Session ended: %s", describe(event.reason));
				}
				if (event.kind == EventKind::InputReceived && event.slot < MaxPlayers)
				{
					Player& player = players[event.slot];
					if (campaignEliminated(event.slot) || (player.requireInputEpoch && event.input.movementEpoch != player.movementEpoch))
						continue;
					player.requireInputEpoch = false;
					if (player.commands.size() == 32)
					{
						player.commands.pop_front();
					}
					player.lastInput = Clock::now();
					if (player.commands.empty())
						player.firstQueuedAt = player.lastInput;
					player.commands.push_back(event.input);
				}
				if (event.kind == EventKind::PlayerReceived && event.player.slot < MaxPlayers)
				{
					if (motionDetail && event.player.slot == session->localSlot())
						logMotionSnapshot("received", event.player);
					receivePlayerSnapshot(players[event.player.slot], event.player);
				}
			}
			if (session->status() == SessionStatus::Failed && !networkFailed)
			{
				networkFailed = true;
				TFE_System::logWrite(LOG_ERROR, "Coop", "%s", session->error().c_str());
			}
		}

		SpawnPosition combatProbePosition(u32& targetId)
		{
			if (CombatProbeSector >= s_levelState.sectorCount)
			{
				return {};
			}
			RSector* sector = &s_levelState.sectors[CombatProbeSector];
			const SecObject* target = nullptr;
			for (s32 i = 0; i < sector->objectCapacity; ++i)
			{
				const SecObject* object = sector->objectList[i];
				if (object && (object->entityFlags & ETFLAG_AI_ACTOR) && object->worldWidth > 0)
				{
					target = object;
					break;
				}
			}
			if (!target)
			{
				return {};
			}
			fixed16_16 floor, ceiling;
			sector_getObjFloorAndCeilHeight(sector, target->posWS.y, &floor, &ceiling);
			if (s64(floor) - ceiling < StandHeight + ONE_16)
			{
				return {};
			}
			const vec3_fixed targetPos = {target->posWS.x, target->posWS.y - target->worldHeight / 2, target->posWS.z};
			for (s32 distance = 10; distance >= 6; --distance)
			{
				for (s32 direction = 0; direction < 16384; direction += 1024)
				{
					fixed16_16 sine, cosine;
					sinCosFixed(direction, &sine, &cosine);
					const vec3_fixed spot = {targetPos.x + sine * distance, floor, targetPos.z + cosine * distance};
					const vec3_fixed eye = {spot.x, spot.y - StandHeight, spot.z};
					if (!spawnClear(sector, spot.x, floor, spot.z) ||
						!collision_canHitObject(sector, sector, eye, targetPos, WF3_CANNOT_FIRE_THROUGH))
					{
						continue;
					}
					targetId = coopNativeObjectId(target);
					return {sector, spot, angle14_16((direction + 8192) & YawMask)};
				}
			}
			return {};
		}

		bool placeCombatProbe(Player& player)
		{
			combatProbePlaced = true;
			u32 targetId = 0;
			const auto spot = combatProbePosition(targetId);
			if (!spot.sector)
			{
				return false;
			}
			setSector(player.body, spot.sector);
			player.body->posWS = spot.position;
			player.body->yaw = spot.yaw;
			player.floor = spot.position.y;
			player.velocity = {};
			TFE_System::logWrite(LOG_MSG, "Coop", "Combat probe staged remote next to a native actor sector=%d id=%u",
				spot.sector->index, targetId);
			return true;
		}

		bool stageHostDeathProbe()
		{
			u32 targetId = 0;
			const auto spot = combatProbePosition(targetId);
			if (!spot.sector)
			{
				return false;
			}
			setSector(s_playerObject, spot.sector);
			s_playerObject->posWS = spot.position;
			s_playerObject->yaw = spot.yaw;
			player_syncCoopPlacement();
			s_playerInfo.health = 1;
			s_playerInfo.healthFract = 0;
			s_playerInfo.shields = 0;
			TFE_System::logWrite(LOG_MSG, "Coop", "Host death probe staged sector=%d actor=%u flags=%u energy=%d battery=%d",
				spot.sector->index, targetId, pickup_getCoopPartyFlags(), s_playerInfo.ammoEnergy, s_batteryPower);
			return true;
		}

		void observePairDeathProbe(bool hostAlive, bool joinAlive, s32 hostSector, s32 joinSector)
		{
			if (!pairDeathProbeObserved && !hostAlive && !joinAlive)
			{
				pairDeathProbeObserved = true;
				TFE_System::logWrite(LOG_MSG, "Coop", "Simultaneous death probe %s both dead flags=%u",
					configuredHost ? "authority" : "replica", pickup_getCoopPartyFlags());
			}
			else if (pairDeathProbeObserved && !pairDeathProbeRevived && hostAlive && joinAlive)
			{
				pairDeathProbeRevived = true;
				TFE_System::logWrite(LOG_MSG, "Coop",
					"Simultaneous death probe %s both alive hostSector=%d joinSector=%d flags=%u",
					configuredHost ? "authority" : "replica", hostSector, joinSector, pickup_getCoopPartyFlags());
			}
		}

		void sampleCombatProbe(PlayerInput& input, const SecObject* viewer, s64 elapsed)
		{
			if (elapsed < 3700 || viewer->sector->index != CombatProbeSector)
			{
				return;
			}
			const SecObject* actor = coopProbeNearestReplicaActor(viewer);
			if (!actor)
			{
				return;
			}
			const fixed16_16 dx = actor->posWS.x - viewer->posWS.x;
			const fixed16_16 dz = actor->posWS.z - viewer->posWS.z;
			const fixed16_16 rise = viewer->posWS.y - viewer->worldHeight - (actor->posWS.y - actor->worldHeight / 2);
			const s32 yaw = vec2ToAngle(dx, dz);
			const s32 pitch = bounded(((vec2ToAngle(rise, vec2Length(dx, dz)) + 8192) & YawMask) - 8192, -PitchLimit, PitchLimit);
			input.turn = s16((((yaw - viewer->yaw + 8192) & YawMask) - 8192) / 2);
			input.look = s16((pitch - viewer->pitch) / 2);
			if (std::abs(input.turn) < 256 && std::abs(input.look) < 180)
			{
				input.buttons |= Fire;
			}
		}

		PlayerInput arsenalProbeInput(s64 elapsed)
		{
			struct Step
			{
				u8 weapon;
				u16 button;
			};
			static constexpr Step Steps[] = {
				{WPN_FIST, Fire}, {WPN_PISTOL, Fire}, {WPN_RIFLE, Fire}, {WPN_REPEATER, Fire},
				{WPN_REPEATER, SecondaryFire}, {WPN_FUSION, SecondaryFire}, {WPN_CONCUSSION, Fire},
				{WPN_MORTAR, Fire}, {WPN_CANNON, Fire}, {WPN_CANNON, SecondaryFire},
				{WPN_THERMAL_DET, SecondaryFire}, {WPN_MINE, SecondaryFire}, {WPN_MINE, Fire}
			};
			constexpr s64 Start = 1200;
			constexpr s64 StepTime = 1050;
			PlayerInput input{};
			if (elapsed < Start || elapsed >= Start + StepTime * s64(std::size(Steps)))
			{
				return input;
			}
			const Step& step = Steps[(elapsed - Start) / StepTime];
			const s64 withinStep = (elapsed - Start) % StepTime;
			input.weaponRequest = step.weapon;
			if (withinStep >= 390 && withinStep < 770)
			{
				input.buttons = step.button;
			}
			return input;
		}

		PlayerInput sampleInput(fixed16_16 delta, bool allowInput)
		{
			using namespace TFE_Input;
			PlayerInput input;
			if (!allowInput)
			{
				return input;
			}
			const auto down = [](InputAction action) { return inputMapping_getActionState(action) != 0; };
			input.forward = s16((down(IADF_FORWARD) - down(IADF_BACKWARD)) * 32767);
			input.strafe = s16((down(IADF_STRAFE_RT) - down(IADF_STRAFE_LT)) * 32767);
			const bool slow = down(IADF_SLOW);
			const bool running = !slow && (TFE_Settings::getGameSettings()->df_autorun != down(IADF_RUN));
			const s32 turn = (down(IADF_TURN_RT) - down(IADF_TURN_LT)) *
				mul16(3413, delta) * (running ? 2 : 1) / (slow ? 2 : 1);
			s32 mouseYaw, mousePitch;
			playerMouseLookDelta(mouseYaw, mousePitch);
			input.turn = s16(bounded(turn + mouseYaw, -4096, 4096));
			input.look = s16(mousePitch);
			input.buttons = (down(IADF_JUMP) ? Jump : 0) | (down(IADF_CROUCH) ? Crouch : 0) |
				(running ? Run : 0) | (slow ? Slow : 0) | (down(IADF_USE) ? Use : 0) |
				(down(IADF_PRIMARY_FIRE) ? Fire : 0) | (down(IADF_SECONDARY_FIRE) ? SecondaryFire : 0);
			if (inputMapping_getActionState(IADF_HEAD_LAMP_TOGGLE) == STATE_PRESSED)
			{
				input.buttons |= ToggleHeadlamp;
			}
			if (inputMapping_getActionState(IADF_NIGHT_VISION_TOG) == STATE_PRESSED) { input.buttons |= ToggleGoggles; }
			if (inputMapping_getActionState(IADF_GAS_MASK_TOGGLE) == STATE_PRESSED) { input.buttons |= ToggleGasmask; }
			if (inputMapping_getActionState(IADF_CLEATS_TOGGLE) == STATE_PRESSED) { input.buttons |= ToggleCleats; }
			const bool previous = inputMapping_getActionState(IADF_CYCLEWPN_PREV) == STATE_PRESSED;
			const bool next = inputMapping_getActionState(IADF_CYCLEWPN_NEXT) == STATE_PRESSED;
			input.weaponCycle = previous ? -1 : next ? 1 : 0;
			for (u8 weapon = 0; weapon < WPN_COUNT; ++weapon)
			{
				if (inputMapping_getActionState(InputAction(IADF_WEAPON_1 + weapon)) == STATE_PRESSED)
				{
					input.weaponRequest = u8(weapon_fromKeyIndex(weapon));
					break;
				}
			}
			return input;
		}

		unsigned occupied(PlayerMask mask)
		{
			unsigned count = 0;
			for (; mask; mask >>= 1)
			{
				count += mask & 1;
			}
			return count;
		}
	}

	std::vector<std::string> coopInstalledMaps()
	{
		char path[TFE_MAX_PATH];
		TFE_Paths::appendPath(PATH_PROGRAM, "CoopMaps", path);
		std::vector<std::string> maps;
		std::error_code error;
		for (std::filesystem::directory_iterator file(path, error), end; !error && file != end; file.increment(error))
		{
			const auto name = file->path().filename().u8string();
			if (coopValidMapDirectory(name) &&
				std::filesystem::is_regular_file(file->path() / CustomMapFiles[0], error))
				maps.push_back(name);
			error.clear();
		}
		std::sort(maps.begin(), maps.end());
		return maps;
	}

	const std::string& coopMapSelection() { return selectedCustomMap; }

	bool coopSelectCustomMap(const std::string& name)
	{
		if (session || (!name.empty() && !coopValidMapDirectory(name)))
			return false;
		selectedCustomMap = name;
		return true;
	}

	bool coopOpenFrontEndLobby(const Endpoint& endpoint, const LobbySettings* hostSettings,
		const std::string& name, const std::string& password, std::string& error, bool restoreWorld, bool joinAsNew)
	{
		if (session)
		{
			error = "Leave the current session before opening another lobby.";
			return false;
		}
		Compatibility compatibility, networkCompatibility;
		if (!fingerprint(compatibility, &networkCompatibility))
		{
			error = selectedCustomMap.empty() || selectedCustomMap == "-" ? "Choose the Dark Forces data folder in Settings." :
				"The selected custom map or your installed Dark Forces data is incomplete.";
			return false;
		}
		auto pending = createCoopSession();
		const auto* local = TFE_Settings::getGameSettings();
		const auto preference = static_cast<Character>(local->df_coopCharacter);
		const bool janPreference = preference == Character::Jan;
		const auto preferredUniform = static_cast<UniformColor>(janPreference ? local->df_coopJanUniform : local->df_coopUniform);
		RejoinTicket saved;
		std::string ticketError;
		const bool restoreSeat = !hostSettings && !joinAsNew && coopReadRejoinTicket(saved, ticketError) &&
			saved.endpoint.address == endpoint.address && saved.endpoint.port == endpoint.port;
		auto localHostSettings = hostSettings ? *hostSettings : LobbySettings{};
		if (customMapIdentity)
		{
			localHostSettings.mission = 1;
			localHostSettings.showPresentation = false;
		}
		const bool opened = hostSettings
			? pending->hostLobby(endpoint, networkCompatibility, localHostSettings, name, password, error)
			: pending->joinLobby(endpoint, networkCompatibility, name, password, error,
				janPreference && !TFE_Sprite_Jedi::hasCoopJanPack() ? Character::Kyle : preference,
				preferredUniform != UniformColor::Green && uniformAllowed(preferredUniform, preference, GameMode::Campaign) &&
					(janPreference ? TFE_Sprite_Jedi::hasCoopJanUniformColors() : TFE_Sprite_Jedi::hasCoopUniformColors()) ?
					preferredUniform : UniformColor::Green, true, restoreSeat ? &saved : nullptr);
		if (opened && restoreSeat)
			TFE_System::logWrite(LOG_MSG, "Coop", "Frontend Join selected saved seat=%u", unsigned(saved.slot));
		if (opened && restoreWorld)
		{
			CoopWorldCheckpoint checkpoint;
			if (!coopReadWorldCheckpoint(compatibility, checkpoint, error))
				return false;
			if (checkpoint.party.port)
			{
				if (checkpoint.party.port != endpoint.port)
				{
					error = "Use the saved host port so the party's reconnect records can reach this lobby.";
					return false;
				}
				if (!pending->reserveCheckpointParty(checkpoint.mission, checkpoint.party.seats))
				{
					error = "Could not reserve the identities in this world checkpoint.";
					return false;
				}
			}
			pendingWorldRestore = std::move(checkpoint);
		}
		if (opened)
		{
			configuredHost = hostSettings != nullptr;
			frontEndOwned = true;
			session = std::move(pending);
		}
		return opened;
	}

	bool coopCanRejoin() { return !session && coopHasRejoinTicket(); }

	bool coopSavedRejoinEndpoint(Endpoint& endpoint, std::string& error)
	{
		RejoinTicket ticket;
		error.clear();
		if (!coopReadRejoinTicket(ticket, error))
			return false;
		endpoint = ticket.endpoint;
		return true;
	}

	bool coopRejoinLastSession(std::string& error, bool readyProbe, bool interactive)
	{
		Compatibility compatibility, networkCompatibility;
		RejoinTicket ticket;
		if (session)
			return false;
		if (!fingerprint(compatibility, &networkCompatibility))
		{
			error = "Choose the classic Dark Forces data folder in Settings before rejoining.";
			return false;
		}
		error.clear();
		if (!coopReadRejoinTicket(ticket, error))
			return false;
		if (readyProbe && ticket.endpoint.address != "127.0.0.1")
		{
			error = "The checkpoint readiness probe requires a saved loopback session.";
			return false;
		}
		if (readyProbe)
			readyAs = "Checkpoint probe";
		auto pending = createCoopSession();
		if (!pending->resumeGuest(ticket, networkCompatibility, error, interactive))
			return false;
		configuredHost = false;
		frontEndOwned = true;
		session = std::move(pending);
		return true;
	}

	Session* coopMissionNetworkSession()
	{
		return session && (missionLoaded || session->presentation() == Presentation::Briefing) ? session.get() : nullptr;
	}

	Session* coopFrontEndSession()
	{
		return frontEndOwned ? session.get() : nullptr;
	}

	void coopCloseFrontEndLobby()
	{
		if (coopFrontEndSession() && !missionLoaded)
		{
			session->stop();
			session.reset();
			pendingWorldRestore.reset();
			configuredHost = frontEndOwned = false;
		}
	}

	bool coopInRunningMission()
	{
		return missionLoaded && session && session->status() == SessionStatus::Running;
	}

	bool coopInManualMission()
	{
		return coopFrontEndSession() && missionLoaded && session->status() == SessionStatus::Running;
	}

	bool coopRequestFrontEnd(const char* message)
	{
		if (!coopFrontEndSession())
			return false;
		frontEndRequest = networkFailed && session && !session->error().empty() ? session->error() : message;
		return true;
	}

	bool coopCancelReconnect()
	{
		if (!session || session->isHost() ||
			(session->status() != SessionStatus::Reconnecting && !session->restoringConnection()))
			return false;
		frontEndRequest = "Reconnection cancelled.";
		TFE_System::logWrite(LOG_MSG, "Coop", "%s", frontEndRequest.c_str());
		return true;
	}

	bool coopAbortActiveMission()
	{
		return session && session->beginAppearanceSelection();
	}

	bool coopLocalAppearanceOpen()
	{
		return session && (session->selectingAppearance() || session->appearancePending());
	}

	bool coopEndMissionForRoster()
	{
		if (!session || !session->isHost() || !session->returnToLobby())
			return false;
		if (missionLoaded)
			mission_exitLevel();
		return true;
	}

	bool coopRetainedInGameLobby()
	{
		return session && !frontEndOwned && session->manualLobby() && session->status() == SessionStatus::Lobby;
	}

	bool coopReturnLobbyFromPresentation()
	{
		if (!session || session->status() != SessionStatus::Lobby || missionLoaded || !session->manualLobby())
			return false;
		if (frontEndOwned)
		{
			preserveLobbyOnGameExit = true;
			frontEndRequest = "Mission ended. Configure the next mission in this lobby.";
		}
		TFE_System::logWrite(LOG_MSG, "Coop", "Returned to connected multiplayer lobby from briefing");
		return true;
	}

	bool coopUnloadingToLobby()
	{
		if (!session || !session->manualLobby() || !missionLoaded || session->status() != SessionStatus::Lobby)
			return false;
		coopUnloadMission();
		carriedInventory.fill(std::nullopt);
		carriedLives.fill(std::nullopt);
		missionEntryInventory.fill(std::nullopt);
		joiningPlayers.fill(false);
		checkpointIdentity.reset();
		pendingCheckpoint.reset();
		entryCheckpoint.reset();
		pendingWorldRestore.reset();
		if (frontEndOwned)
		{
			preserveLobbyOnGameExit = true;
			frontEndRequest = "Mission ended. Configure the next mission in this lobby.";
		}
		TFE_System::logWrite(LOG_MSG, "Coop", "Returned to connected multiplayer lobby");
		return true;
	}

	bool coopKeepLobbyOnGameExit()
	{
		return std::exchange(preserveLobbyOnGameExit, false);
	}

	std::string coopTakeFrontEndRequest()
	{
		std::string message;
		message.swap(frontEndRequest);
		return message;
	}

	bool coopFriendlyFire()
	{
		return coopDeathmatch() || (coopFrontEndSession() && session->lobbySettings().friendlyFire);
	}

	bool coopEnemyFriendlyFire()
	{
		return !coopAuthoritative() || coopDeathmatch() || session->lobbySettings().enemyFriendlyFire;
	}

	bool coopCanDamagePlayer(s32 attacker, s32 victim)
	{
		if (attacker < 0 || victim < 0 || attacker == victim)
			return true;
		if (!session || !teamMode(session->lobbySettings().mode))
			return coopFriendlyFire();
		return session->lobbySettings().competitiveFriendlyFire ||
			session->lobbyPlayer(u8(attacker)).team != session->lobbyPlayer(u8(victim)).team;
	}

    s32 coopSecurityClue(s32 inventoryFrame)
    {
        constexpr s32 firstCode = 12;
        constexpr s32 slots[] = {3, 1, 4, 6, 5};
        const s32 item = inventoryFrame - firstCode;
        if (!session || !session->lobbySettings().randomizeSecurityCodes || customMapIdentity ||
            item < 0 || item >= s32(std::size(slots)) ||
            (activeMission != 6 && (activeMission != 4 || item != 4)))
            return -1; // Native clue.
        if (!securityCodesReady)
            return -2; // The authority's retained attempt state is still loading.
        const u16 code = securityCodes[activeMission == 4 ? 0 : slots[item]];
        return code == NoSecurityCode ? -1 : s32(code);
    }

    bool coopDeathmatch()
    {
		return session && competitive(session->lobbySettings().mode);
	}

	Team coopPlansBase()
	{
		if (!captureThePlans() || !missionLoaded || !s_playerObject || !s_playerObject->sector)
			return Team::Auto;
		const auto* sector = s_playerObject->sector;
		return sector == rebelBase ? Team::Rebels : sector == imperialBase ? Team::Imperials : Team::Auto;
	}

	void coopApplyEnemyDamage(SecObject* enemy, s32& health, s32 damage, s32 attacker)
	{
		const s32 previous = health;
		health -= damage;
		if (previous <= 0 || health > 0 || attacker < 0 || attacker >= s32(campaignKills.size()) ||
			!missionLoaded || !configuredHost || !session || coopDeathmatch() || !enemy ||
			!(enemy->entityFlags & ETFLAG_AI_ACTOR) ||
			!((session->membership() | session->reservedSlots()) & playerBit(attacker)))
			return;
		auto& total = campaignKills[attacker];
		if (total == std::numeric_limits<u16>::max())
			return;
		++total;
		campaignKillsPending = true;
		if (TFE_System::multiplayerDiagnosticLogActive())
			TFE_System::logWrite(LOG_MSG, "Coop", "Campaign enemy kill slot=%d total=%u", attacker, unsigned(total));
	}

	bool coopCampaignKillCount(s32 slot, u16& count)
	{
		if (!missionLoaded || !session || coopDeathmatch() || slot < 0 || slot >= s32(campaignKills.size()))
			return false;
		count = campaignKills[slot];
		return true;
	}

	bool coopDeathmatchScore(DeathmatchScore& score)
	{
		if (!coopDeathmatch() || !missionLoaded)
			return false;
		score = configuredHost ? competitiveScore() : replicaDeathmatch;
		return true;
	}

	bool coopDeathmatchFinished()
	{
		return coopDeathmatch() && (configuredHost ? deathmatch.score().finished : replicaDeathmatch.finished);
	}

	void coopRecordDeath(s32 victim, s32 attacker)
	{
		if (!coopAuthoritative() || victim < 0 || victim >= MaxPlayers ||
			!(session->membership() & playerBit(victim)))
			return;
		if (!coopDeathmatch())
		{
			if (limitedCampaignLives())
			{
				auto& lives = victim || coopDedicated ? players[victim].equipment.lives : s_lifeCount;
				lives = std::max(0, lives - 1);
				TFE_System::logWrite(LOG_MSG, "Coop", "Campaign death slot=%d lives=%d", victim, lives);
			}
			return;
		}
		if (!deathmatch.death(u8(victim), attacker, session->membership()))
			return;
		dropPlans(u8(victim), victim || coopDedicated ? players[victim].body : s_playerObject);
		const auto& score = deathmatch.score();
		TFE_System::logWrite(LOG_MSG, "Coop", "Deathmatch death victim=%d attacker=%d frags=%d deaths=%u finished=%d rebels=%d imperials=%d",
			victim, attacker, score.frags[victim], unsigned(score.deaths[victim]), score.finished,
			score.teamFrags[0], score.teamFrags[1]);
		publishCompetitiveScore();
	}

	bool coopRunCheat(s32 cheat)
	{
		if (!session || !missionLoaded || session->status() != SessionStatus::Running ||
			!session->lobbySettings().allowCheats)
			return false;
		CheatRequest request{};
		switch (cheat)
		{
			case CHEAT_LACDS: cheat_revealMap(); return true;
			case CHEAT_LADATA: cheat_toggleData(); return true;
			case CHEAT_LABRIGHT: cheat_toggleFullBright(); return true;
			case CHEAT_LAIMLAME: request.action = CheatAction::God; break;
			case CHEAT_LAFLY: request.action = CheatAction::Fly; break;
			case CHEAT_LANOCLIP: request.action = CheatAction::Noclip; break;
			case CHEAT_LABRADY: request.action = CheatAction::Ammo; break;
			case CHEAT_LAPOSTAL: request.action = CheatAction::Weapons; break;
			case CHEAT_LAUNLOCK: request.action = CheatAction::Keys; break;
			case CHEAT_LAMAXOUT: request.action = CheatAction::Supplies; break;
			case CHEAT_LARANDY: request.action = CheatAction::Supercharge; break;
			case CHEAT_LAREDLITE: request.action = CheatAction::FreezeEnemies; break;
			case CHEAT_LANTFH:
				automap_updateMapData(MAP_TELEPORT);
				request = {CheatAction::Teleport, s_mapX0, s_mapZ0, s_mapLayer};
				break;
			default: return false;
		}
		return configuredHost ? executeCoopCheat(0, request) : session->requestCheat(request);
	}

	bool coopConfigure(s32 argc, const char* argv[], bool loadingSave)
	{
		if (coopFrontEndSession())
		{
			const auto state = session->status();
			return !loadingSave && (state == SessionStatus::Running || state == SessionStatus::Transitioning);
		}
		if (coopDedicated)
		{
			auto& settings = coopDedicatedSettings;
			selectedCustomMap = settings.customMap;
			feedbackTrace = feedbackFixture = coopDedicatedFeedbackFixture;
			if (!dedicatedAdminInitialized)
			{
				char adminPath[TFE_MAX_PATH];
				TFE_Paths::appendPath(PATH_USER_DOCUMENTS, "ServerAdmin.txt", adminPath);
				std::ifstream previous(adminPath);
				previous >> dedicatedAdminSerial;
				dedicatedAdminInitialized = true;
			}
			Compatibility content, network;
			std::string error;
			session = createCoopSession();
			configuredHost = true;
			dedicatedLobbyHeld = false;
			dedicatedMatchEnded = {};
			requestedMode = settings.lobby.mode;
			motionTrace = settings.metrics;
			const bool verified = fingerprint(content, &network);
			if (verified && customMapIdentity)
			{
				settings.lobby.mission = 1;
				settings.lobby.showPresentation = false;
				settings.rotation.clear();
			}
			if (verified && std::exchange(coopDedicatedRestoreRequested, false))
			{
				CoopWorldCheckpoint saved;
				if (!coopReadWorldCheckpoint(content, saved, error) || !saved.party.dedicated || saved.party.port != settings.endpoint.port)
				{
					if (error.empty())
						error = "Use the original dedicated profile and port.";
					TFE_System::logWrite(LOG_ERROR, "Dedicated", "Checkpoint load refused. %s", error.c_str());
					publishManagedDedicatedStatus(nullptr, error);
					coopEnd();
					return false;
				}
				settings.lobby = saved.party.settings;
				settings.minimum = u8(std::count_if(saved.party.players.begin(), saved.party.players.end(),
					[](const auto& player) { return player.has_value(); }));
				pendingWorldRestore = std::move(saved);
			}
			if (!verified ||
				!session->hostLobby(settings.endpoint, network, settings.lobby, {}, settings.password, error, true) ||
				(pendingWorldRestore && !session->reserveCheckpointParty(pendingWorldRestore->mission, pendingWorldRestore->party.seats)) ||
				((settings.rebels || settings.imperials) && !session->setLobbyBots(settings.rebels, settings.imperials)) ||
				(settings.advertise && !session->setLanAdvertised(true, error)))
			{
				if (error.empty())
					error = verified ? "The server rejected its lobby settings." : "The server could not read the four Dark Forces archives.";
				TFE_System::logWrite(LOG_ERROR, "Dedicated", "Could not open the server lobby. %s", error.c_str());
				publishManagedDedicatedStatus(nullptr, error);
				coopEnd();
				return false;
			}
			publishManagedDedicatedStatus(session.get());
			if (settings.endpoint.address.rfind("127.", 0) == 0)
				TFE_System::logWrite(LOG_MSG, "Dedicated", "Loopback binding. Only clients on this computer can connect. Set bind in the server configuration for external clients.");
			TFE_System::logWrite(LOG_MSG, "Dedicated", "Hosting %s:%u, capacity=%u. Authority has no player slot.",
				settings.endpoint.address.c_str(), unsigned(session->boundPort()), unsigned(settings.lobby.capacity));
			return true;
		}
		Endpoint endpoint;
		std::optional<LivesMode> requestedLives;
		std::optional<DeathRespawn> requestedRespawn;
		bool seen = false, modifier = false, mod = false, rejoinLast = false, rejoinReadyProbe = false;
		for (s32 i = 1; i < argc; ++i)
		{
			const char* arg = argv[i];
			if (!std::strcmp(arg, "--coop-custom-map"))
			{
				if (++i >= argc || !coopSelectCustomMap(argv[i]))
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Invalid custom map directory name");
					return false;
				}
				modifier = true;
				continue;
			}
			const bool host = !std::strcmp(arg, "--coop-host");
			const bool join = !std::strcmp(arg, "--coop-join");
			if (host || join)
			{
				if (seen || ++i >= argc || !endpointOption(argv[i], endpoint))
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Select one --coop-host or --coop-join with a literal IPv4:PORT");
					return false;
				}
				seen = true;
				configuredHost = host;
			}
			else if (!std::strcmp(arg, "--coop-ready-as"))
			{
				if (++i >= argc || argv[i][0] == 0 || std::strlen(argv[i]) > MaxPlayerName)
					return false;
				readyAs = argv[i];
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-world-save-probe"))
			{
				worldCheckpointCaptureProbe = automaticProbe = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-world-restore-probe"))
			{
				worldCheckpointRestoreProbe = automaticProbe = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-world-inspect-probe"))
			{
				worldCheckpointInspectProbe = true;
			}
			else if (!std::strcmp(arg, "--coop-deathmatch") || !std::strcmp(arg, "--coop-team-deathmatch") ||
				!std::strcmp(arg, "--coop-capture-the-plans"))
			{
				requestedMode = !std::strcmp(arg, "--coop-capture-the-plans") ? GameMode::CaptureThePlans :
					!std::strcmp(arg, "--coop-team-deathmatch") ? GameMode::TeamDeathmatch : GameMode::Deathmatch;
				if (i + 2 >= argc)
					return false;
				char *endFrags = nullptr, *endSeconds = nullptr;
				const long frags = std::strtol(argv[++i], &endFrags, 10);
				const long seconds = std::strtol(argv[++i], &endSeconds, 10);
				if (*endFrags || *endSeconds || frags < 1 || frags > 50 || seconds < 15 || seconds > 3600)
					return false;
				requestedDeathmatch = DeathmatchSettings{u8(frags), u16(seconds)};
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-plans-return"))
			{
				if (!requestedDeathmatch || requestedMode != GameMode::CaptureThePlans || ++i >= argc)
					return false;
				char* end = nullptr;
				const long seconds = std::strtol(argv[i], &end, 10);
				if (*end || seconds < 5 || seconds > 120)
					return false;
				requestedDeathmatch->plansReturnSeconds = u8(seconds);
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-team-friendly-fire"))
			{
				requestedTeamFriendlyFire = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-bots"))
			{
				if (i + 2 >= argc)
					return false;
				char *endRebels = nullptr, *endImperials = nullptr;
				const long rebels = std::strtol(argv[++i], &endRebels, 10);
				const long imperials = std::strtol(argv[++i], &endImperials, 10);
				if (*endRebels || *endImperials || rebels < 0 || imperials < 0 ||
					rebels >= MaxPlayers || imperials >= MaxPlayers || rebels + imperials >= MaxPlayers)
					return false;
				requestedBots = std::array<u8, 2>{u8(rebels), u8(imperials)};
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-team-pattern"))
			{
				if (++i >= argc || std::strlen(argv[i]) > MaxPlayers)
					return false;
				auto& teams = requestedTeams.emplace();
				for (size_t slot = 0; argv[i][slot]; ++slot)
				{
					const char code = argv[i][slot];
					if (code != 'A' && code != 'R' && code != 'I')
						return false;
					teams[slot] = code == 'R' ? Team::Rebels : code == 'I' ? Team::Imperials : Team::Auto;
				}
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-advertise-lan"))
			{
				advertiseLan = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-allow-active-joins"))
			{
				allowActiveJoins = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-rejoin-last") || !std::strcmp(arg, "--coop-rejoin-ready-probe"))
			{
				rejoinLast = true;
				rejoinReadyProbe = std::strcmp(arg, "--coop-rejoin-last") != 0;
			}
			else if (!std::strcmp(arg, "--coop-allow-cheats"))
			{
				requestedCheats = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-difficulty"))
			{
				if (++i >= argc || std::strlen(argv[i]) != 1 || argv[i][0] < '0' || argv[i][0] > '2')
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Select difficulty 0, 1 or 2");
					return false;
				}
				requestedDifficulty = u8(argv[i][0] - '0');
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-resources"))
			{
				if (++i >= argc || std::strlen(argv[i]) != 1 || argv[i][0] < '0' || argv[i][0] > '3')
					return false;
				requestedResources = static_cast<ResourceMode>(argv[i][0] - '0');
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-resource-audit"))
			{
				resourceAudit = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-skip-presentation"))
			{
				skipPresentation = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-presentation-probe"))
			{
				presentationProbe = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-mission") || !std::strcmp(arg, "--coop-min-players"))
			{
				const bool mission = !std::strcmp(arg, "--coop-mission");
				unsigned value;
				if (++i >= argc || !integerOption(argv[i], mission ? LastCampaignMission : MaxPlayers, value))
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Invalid value for %s", arg);
					return false;
				}
				(mission ? requestedMission : requiredPlayers) = u8(value);
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-rally-probe") || !std::strcmp(arg, "--coop-probe") || !std::strcmp(arg, "--coop-world-probe") ||
				!std::strcmp(arg, "--coop-object-probe") || !std::strcmp(arg, "--coop-combat-probe") ||
				!std::strcmp(arg, "--coop-pickup-probe") || !std::strcmp(arg, "--coop-respawn-probe") ||
				!std::strcmp(arg, "--coop-host-respawn-probe") || !std::strcmp(arg, "--coop-campaign-probe"))
			{
				automaticProbe = true;
				worldProbe |= !std::strcmp(arg, "--coop-world-probe");
				respawnProbe |= !std::strcmp(arg, "--coop-respawn-probe");
				hostRespawnProbe |= !std::strcmp(arg, "--coop-host-respawn-probe");
				combatProbe |= respawnProbe || !std::strcmp(arg, "--coop-combat-probe");
				rallyProbe |= !std::strcmp(arg, "--coop-rally-probe");
				campaignProbe |= rallyProbe || !std::strcmp(arg, "--coop-campaign-probe");
				pickupProbe |= campaignProbe || hostRespawnProbe || !std::strcmp(arg, "--coop-pickup-probe");
				objectProbe |= combatProbe || pickupProbe || !std::strcmp(arg, "--coop-object-probe");
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-interaction-probe"))
			{
				if (++i >= argc)
					return false;
				if (!std::strcmp(argv[i], "slide"))
					interactionProbe = CoopInteractionKind::SlidingDoor;
				else if (!std::strcmp(argv[i], "lift"))
					interactionProbe = CoopInteractionKind::OccupiedLift;
				else if (!std::strcmp(argv[i], "talay-host"))
					interactionProbe = CoopInteractionKind::TalayPowerHost;
				else if (!std::strcmp(argv[i], "talay-join"))
					interactionProbe = CoopInteractionKind::TalayPowerJoin;
				else if (!std::strcmp(argv[i], "research-host"))
					interactionProbe = CoopInteractionKind::ResearchRotateHost;
				else if (!std::strcmp(argv[i], "research-join"))
					interactionProbe = CoopInteractionKind::ResearchRotateJoin;
				else if (!std::strcmp(argv[i], "shuttle-host"))
					interactionProbe = CoopInteractionKind::ShuttleMoveHost;
				else if (!std::strcmp(argv[i], "shuttle-join"))
					interactionProbe = CoopInteractionKind::ShuttleMoveJoin;
				else
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Unknown native interaction probe");
					return false;
				}
				automaticProbe = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-arsenal-probe"))
			{
				arsenalProbe = automaticProbe = modifier = objectProbe = true;
			}
			else if (!std::strcmp(arg, "--coop-jabba-probe"))
			{
				jabbaProbe = pickupProbe = automaticProbe = modifier = objectProbe = true;
			}
			else if (!std::strcmp(arg, "--coop-reconnect-probe"))
			{
				reconnectProbe = automaticProbe = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-equipment-probe"))
			{
				equipmentProbe = automaticProbe = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-weapon-pickup-probe"))
			{
				weaponPickupProbe = pickupProbe = automaticProbe = modifier = objectProbe = true;
			}
			else if (!std::strcmp(arg, "--coop-light-probe") || !std::strcmp(arg, "--coop-headlamp-probe"))
			{
				roomLightProbe = automaticProbe = feedbackTrace = modifier = true;
				remoteLampProbe = !std::strcmp(arg, "--coop-headlamp-probe");
			}
			else if (!std::strcmp(arg, "--coop-fall-probe") || !std::strcmp(arg, "--coop-sewer-probe") ||
				!std::strcmp(arg, "--coop-conveyor-probe") ||
				!std::strcmp(arg, "--coop-recovery-probe"))
			{
				fallProbe = !std::strcmp(arg, "--coop-fall-probe");
				conveyorProbe = !std::strcmp(arg, "--coop-conveyor-probe");
				sewerProbe = conveyorProbe || !std::strcmp(arg, "--coop-sewer-probe");
				recoveryProbe = !std::strcmp(arg, "--coop-recovery-probe");
				automaticProbe = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-life-pickup-probe"))
			{
				lifePickupProbe = pickupProbe = automaticProbe = modifier = objectProbe = true;
			}
			else if (!std::strcmp(arg, "--coop-red-key-probe"))
			{
				redKeyProbe = pickupProbe = automaticProbe = modifier = objectProbe = true;
			}
			else if (!std::strcmp(arg, "--coop-movement-probe") || !std::strcmp(arg, "--coop-movement-tap-probe"))
			{
				movementProbe = automaticProbe = modifier = true;
				movementTapProbe = !std::strcmp(arg, "--coop-movement-tap-probe");
			}
			else if (!std::strcmp(arg, "--coop-motion-trace") || !std::strcmp(arg, "--coop-motion-detail"))
			{
				motionDetail |= !std::strcmp(arg, "--coop-motion-detail");
				motionTrace = true;
			}
			else if (!std::strcmp(arg, "--coop-lives"))
			{
				if (++i >= argc)
					return false;
				const std::string mode = argv[i];
				if (mode != "three" && mode != "unlimited")
					return false;
				requestedLives = mode == "three" ? LivesMode::ThreeLives : LivesMode::Unlimited;
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-death-respawn"))
			{
				if (++i >= argc)
					return false;
				const std::string location = argv[i];
				if (location != "mission-start" && location != "nearest-teammate")
					return false;
				requestedRespawn = location == "mission-start" ? DeathRespawn::MissionStart : DeathRespawn::NearestLivingTeammate;
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-feedback-fixture"))
			{
				feedbackFixture = feedbackTrace = automaticProbe = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-feedback-trace"))
			{
				feedbackTrace = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-ledge-probe"))
			{
				unsigned slot, sector, wall, style;
				if (i + 4 >= argc || !integerOption(argv[++i], 2, slot) ||
					!integerOption(argv[++i], 65535, sector) || !integerOption(argv[++i], 65535, wall) ||
					!integerOption(argv[++i], 5, style))
				{
					return false;
				}
				ledgeProbeSlot = s32(slot - 1);
				ledgeProbeSector = s32(sector - 1);
				ledgeProbeWall = s32(wall - 1);
				ledgeProbeStyle = style - 1;
				automaticProbe = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-direction-target"))
			{
				if (++i >= argc || std::strlen(argv[i]) > 15)
					return false;
				directionProbeTarget = argv[i];
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-direction-diagonal"))
			{
				directionProbeDiagonal = modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-native-avatar"))
			{
				modifier = true;
			}
			else if (!std::strcmp(arg, "--coop-actor-probe"))
			{
				if (++i >= argc || (std::strcmp(argv[i], "mouse") && std::strcmp(argv[i], "direction") &&
					std::strcmp(argv[i], "special") && std::strcmp(argv[i], "avatar") && std::strcmp(argv[i], "enhanced-direction")))
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Select mouse, direction, special, avatar or enhanced-direction for the actor probe");
					return false;
				}
				actorProbe = !std::strcmp(argv[i], "mouse") ? CoopActorProbe::Mouse :
					!std::strcmp(argv[i], "direction") ? CoopActorProbe::Direction :
					!std::strcmp(argv[i], "special") ? CoopActorProbe::Special :
					!std::strcmp(argv[i], "avatar") ? CoopActorProbe::Avatar : CoopActorProbe::EnhancedDirection;
					automaticProbe = modifier = objectProbe = true;
			}
			else if ((arg[0] == '-' || arg[0] == '/') && (arg[1] == 'u' || arg[1] == 'U'))
			{
				mod = true;
			}
		}
		if (worldCheckpointInspectProbe && (seen || modifier || motionTrace || mod || rejoinLast || loadingSave))
			return false;
		if (worldCheckpointCaptureProbe && (!configuredHost || !worldProbe || requiredPlayers != 2))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "The world checkpoint fixture needs a two-player native host world probe.");
			return false;
		}
		if (rejoinLast)
		{
			std::string error;
			if (!seen && !modifier && !mod && !loadingSave && coopRejoinLastSession(error, rejoinReadyProbe))
				return true;
			TFE_System::logWrite(LOG_ERROR, "Coop", "%s", error.empty() ?
				"Use --coop-rejoin-last without another session option" : error.c_str());
			return false;
		}
		if (!seen && !modifier && !motionTrace)
		{
			return true;
		}
		const u8 capacity = competitive(requestedMode) ? MaxPlayers : MaxCampaignPlayers;
		if (requiredPlayers > capacity || ((requestedTeamFriendlyFire || requestedTeams) && !teamMode(requestedMode)))
			return false;
		if ((requestedLives || requestedRespawn) && (!configuredHost || requestedMode != GameMode::Campaign))
			return false;
		if (requestedBots && (!configuredHost || !requestedDeathmatch ||
			(requestedMode == GameMode::CaptureThePlans && requestedMission > 2)))
			return false;
		if (requestedDeathmatch && (!configuredHost || (requestedMode == GameMode::CaptureThePlans && requestedMission > 2) || requestedCheats ||
			worldCheckpointRestoreProbe || worldCheckpointCaptureProbe))
			return false;
		if (!seen || (!configuredHost && (allowActiveJoins || advertiseLan || requestedMission != 1 || requiredPlayers != 2 || requestedDifficulty != 1 || requestedResources != DefaultResourceMode || resourceAudit || skipPresentation || requestedCheats)) ||
			mod || loadingSave || ((automaticProbe || presentationProbe || resourceAudit) && endpoint.address != "127.0.0.1") ||
			(((interactionProbe != CoopInteractionKind::None && !coopIsTalayProbe(interactionProbe) && !coopIsPlatformProbe(interactionProbe)) || combatProbe || pickupProbe) &&
				(requestedMission != (configuredHost ? (jabbaProbe ? 10 : redKeyProbe ? 7 : weaponPickupProbe ? 4 : lifePickupProbe ? 2 : 1) : 1) ||
				 (requiredPlayers != 2 && !rallyProbe && interactionProbe != CoopInteractionKind::SlidingDoor) ||
					worldProbe)) || (combatProbe && pickupProbe) ||
			(coopIsTalayProbe(interactionProbe) && ((configuredHost && requestedMission != 2) || requiredPlayers != 2 ||
				worldProbe || combatProbe || pickupProbe)) ||
			(coopIsPlatformProbe(interactionProbe) && ((configuredHost && requestedMission != (coopIsResearchProbe(interactionProbe) ? 4 : 6)) || requiredPlayers != 2 ||
				worldProbe || combatProbe || pickupProbe)) ||
			(hostRespawnProbe && (campaignProbe || interactionProbe != CoopInteractionKind::None)))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Coop requires a clean native campaign session. Probe mode uses loopback only.");
			return false;
		}
		const bool enhancedDirectionProbe = actorProbe == CoopActorProbe::EnhancedDirection;
		if ((!directionProbeTarget.empty() || directionProbeDiagonal) && !enhancedDirectionProbe)
			return false;
		const bool laterProbeMission = actorProbe == CoopActorProbe::Special ||
			(enhancedDirectionProbe && (requestedMission == 4 || !directionProbeTarget.empty()));
		if ((actorProbe != CoopActorProbe::None || arsenalProbe) &&
			((requestedMission != 1 && !laterProbeMission) ||
				(requiredPlayers != 2 && !(requiredPlayers == 3 && (enhancedDirectionProbe ||
					(feedbackFixture && actorProbe == CoopActorProbe::Avatar && requestedMode == GameMode::CaptureThePlans)))) || worldProbe || combatProbe ||
				pickupProbe || interactionProbe != CoopInteractionKind::None ||
				(arsenalProbe && actorProbe != CoopActorProbe::None)))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Actor probes require a supported mission and party size, and a single probe scenario");
			return false;
		}
		if (movementProbe && (requiredPlayers != 2 || requestedMission != 1 || worldProbe || objectProbe ||
			interactionProbe != CoopInteractionKind::None))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Movement comparison requires two players in mission 1 and no other scenario probe");
			return false;
		}
		if (jabbaProbe && (campaignProbe || hostRespawnProbe || interactionProbe != CoopInteractionKind::None))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Jabba inventory probe requires mission 10 on its own");
			return false;
		}
		if (reconnectProbe && (requestedMission != 1 || requiredPlayers != 2 || movementProbe || objectProbe ||
			worldProbe || presentationProbe || interactionProbe != CoopInteractionKind::None))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Reconnect probe requires two loopback players in mission 1 on its own");
			return false;
		}
		if ((fallProbe || sewerProbe || recoveryProbe) && (requiredPlayers != 2 ||
			(configuredHost && fallProbe ? requestedMission != 3 && requestedMission != 4 :
				(configuredHost && sewerProbe ? requestedMission != 3 && requestedMission != 8 : requestedMission != 1))))
			return false;
		if (roomLightProbe && ((configuredHost ? requestedMission != 2 && (!remoteLampProbe || requestedMission != 3) :
			requestedMission != 1) || requiredPlayers != 2 ||
			worldProbe || movementProbe || objectProbe || interactionProbe != CoopInteractionKind::None))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Light probe requires two loopback players in Talay");
			return false;
		}
		if (equipmentProbe && (requestedMission != (configuredHost ? 6 : 1) || requiredPlayers != 2 || reconnectProbe ||
			movementProbe || objectProbe || worldProbe || presentationProbe || interactionProbe != CoopInteractionKind::None))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Equipment probe requires two loopback players in native mission 6 on its own");
			return false;
		}
		Compatibility compatibility, networkCompatibility;
		if (!fingerprint(compatibility, &networkCompatibility))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Could not fingerprint all four classic game archives");
			return false;
		}
		std::string error;
		if (worldCheckpointRestoreProbe)
		{
			CoopWorldCheckpoint saved;
			if (!configuredHost || !skipPresentation || worldProbe || worldCheckpointCaptureProbe ||
				!coopReadWorldCheckpoint(compatibility, saved, error))
			{
				TFE_System::logWrite(LOG_ERROR, "Coop", "World checkpoint restore fixture rejected: %s",
					error.empty() ? "Use the loopback host and skip presentation." : error.c_str());
				return false;
			}
			requiredPlayers = 0;
			for (const auto& player : saved.party.players)
				requiredPlayers += player.has_value();
			if (requiredPlayers < 2)
				return false;
			requestedMission = saved.mission;
			requestedDifficulty = saved.party.settings.difficulty;
			requestedResources = saved.party.settings.resourceMode;
			requestedCheats = saved.party.settings.allowCheats;
			requestedLives = saved.party.settings.lives;
			requestedRespawn = saved.party.settings.deathRespawn;
			pendingWorldRestore = std::move(saved);
		}
		session = createCoopSession();
		if (configuredHost && !readyAs.empty())
			return false;
		const bool ready = configuredHost ? session->host(endpoint, networkCompatibility, capacity, error, requestedMode)
			: readyAs.empty() ? session->join(endpoint, networkCompatibility, error)
			: session->joinLobby(endpoint, networkCompatibility, readyAs, {}, error);
		if (!ready)
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "%s", error.c_str());
			coopEnd();
			return false;
		}
		if ((requestedLives || requestedRespawn) &&
			!session->configureCampaignRules(requestedLives.value_or(LivesMode::Unlimited),
				requestedRespawn.value_or(DeathRespawn::NearestLivingTeammate)))
		{
			coopEnd();
			return false;
		}
		if (requestedDeathmatch && (!session->configureDeathmatch(*requestedDeathmatch, requestedMode, requestedTeamFriendlyFire) ||
			(requestedTeams && !session->configureTeamPattern(*requestedTeams))))
		{
			coopEnd();
			return false;
		}
		if (requestedBots && !session->setLobbyBots((*requestedBots)[0], (*requestedBots)[1]))
			return false;
		if (configuredHost)
			session->allowRunningJoins(allowActiveJoins ||
				(pendingWorldRestore && pendingWorldRestore->party.settings.allowRunningJoins));
		if (worldCheckpointRestoreProbe && pendingWorldRestore->party.port &&
			(endpoint.port != pendingWorldRestore->party.port ||
				!session->reserveCheckpointParty(requestedMission, pendingWorldRestore->party.seats)))
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Use the saved host endpoint to admit the checkpoint's protected party.");
			coopEnd();
			return false;
		}
		if (advertiseLan && !session->setLanAdvertised(true, error))
			TFE_System::logWrite(LOG_WARNING, "Coop", "%s", error.c_str());
		TFE_System::logWrite(LOG_MSG, "Coop", "%s %s:%d", configuredHost ? "Hosting" : "Joining", endpoint.address.c_str(), endpoint.port);
		return true;
	}

	void coopSetDedicatedSpawn(SecObject* marker) { dedicatedMarker = marker; }
	bool coopEnabled() { return bool(session); }
	bool coopClient() { return session && !configuredHost; }
	bool coopAuthoritative() { return configuredHost && missionLoaded; }

	s32 coopPlayerSlot(const SecObject* body)
	{
		if (!coopAuthoritative() || !body)
		{
			return -1;
		}
		if (body == s_playerObject)
		{
			return 0;
		}
		for (s32 slot = coopDedicated ? 0 : 1; slot < MaxPlayers; ++slot)
		{
			if (players[slot].body == body)
			{
				return slot;
			}
		}
		return -1;
	}

	void coopObserveAvatarView(const SecObject* body, s32 view, bool enhanced, bool hd, bool avatarPose)
	{
		if (actorProbe != CoopActorProbe::Avatar || !body || !(body->flags & (OBJ_FLAG_COOP_AVATAR | OBJ_FLAG_COOP_NATIVE_AVATAR)) ||
			Clock::now() - missionStart < std::chrono::milliseconds(1000))
			return;
		for (u8 slot = 0; slot < MaxPlayers; ++slot)
		{
			auto& player = players[slot];
			if (body != player.body)
				continue;
			if (avatarPose)
			{
				using namespace TFE_Sprite_Jedi;
				const u8 animation = body->coopVisualAnimation;
				const unsigned pose = animation == COOP_VISUAL_CORPSE ? 6 :
					animation == COOP_VISUAL_CRAWL ? 1 + body->coopVisualFrame :
					animation > COOP_VISUAL_CRAWL ? animation - COOP_VISUAL_CROUCH_IDLE + 1 : 0;
				const u64 mask = u64(1) << (pose * 8 + unsigned(view) / 4);
				if (player.avatarPoseCapture & mask)
					return;
				player.avatarPoseCapture |= mask;
				char filename[96], path[TFE_MAX_PATH];
				std::snprintf(filename, sizeof(filename), "avatar-s%u-p%u-f%u-v%d-hd%d.png", unsigned(slot),
					unsigned(animation), unsigned(body->coopVisualFrame), view, hd);
				TFE_Paths::appendPath(PATH_USER_DOCUMENTS, filename, path);
				TFE_RenderBackend::queueScreenshot(path);
				TFE_System::logWrite(LOG_MSG, "Coop", "Semantic avatar rendered slot=%u pose=%u frame=%u view=%d hd=%d %s",
					unsigned(slot), unsigned(animation), unsigned(body->coopVisualFrame), view, hd, filename);
				return;
			}
			const unsigned event = body->anim == 1 ? 1 : body->anim == 12 ? 2 : body->anim == 3 ? 3 : 0;
			const unsigned sector = unsigned(view) / 8;
			const unsigned mask = 1u << (sector + event * 4 + unsigned(enhanced) * 16);
			if (player.previousAvatarView != mask)
			{
				player.previousAvatarView = mask;
				return;
			}
			if (player.avatarViewCapture & mask)
				return;
			player.avatarViewCapture |= mask;
			char filename[96], path[TFE_MAX_PATH];
			std::snprintf(filename, sizeof(filename), "avatar-s%u-y%u-a%d-f%d-v%d-e%d.png",
				unsigned(slot), unsigned(body->yaw), body->anim, body->frame, view, int(enhanced));
			TFE_Paths::appendPath(PATH_USER_DOCUMENTS, filename, path);
			TFE_RenderBackend::queueScreenshot(path);
			TFE_System::logWrite(LOG_MSG, "Coop", "Avatar frame %s hd=%d", filename, hd);
			return;
		}
	}

	bool coopPlayerBody(const SecObject* body)
	{
		if (!missionLoaded || !session || !body)
		{
			return false;
		}
		if (body == s_playerObject)
		{
			return true;
		}
		return std::any_of(players.begin(), players.end(), [body](const Player& player) { return player.body == body; });
	}

	const SecObject* coopTeammate(s32 slot)
	{
		if (!missionLoaded || !session || slot < 0 || slot >= MaxPlayers || slot == session->localSlot() ||
			!(session->membership() & playerBit(slot)))
		{
			return nullptr;
		}
		const auto& player = players[slot];
		return (configuredHost ? player.inventory.health > 0 : (player.snapshot.flags & Alive) != 0) ? player.body : nullptr;
	}

	const SecObject* coopAutomapPlayer(s32 slot)
	{
		const SecObject* body = coopTeammate(slot);
		if (!body)
			return nullptr;
		const auto mode = session->lobbySettings().mode;
		if (mode == GameMode::Campaign)
			return body;
		const u8 local = session->localSlot();
		if (!teamMode(mode) || local >= MaxPlayers)
			return nullptr;
		const Team team = session->lobbyPlayer(local).team;
		return team != Team::Auto && session->lobbyPlayer(u8(slot)).team == team ? body : nullptr;
	}

	s32 coopAutomapUniform(s32 slot)
	{
		if (!missionLoaded || !session || session->lobbySettings().mode != GameMode::Campaign)
			return -1;
		const s32 peer = slot < 0 ? session->localSlot() : slot;
		if (peer >= MaxPlayers || !(session->membership() & playerBit(peer)))
			return -1;
		return s32(session->lobbyPlayer(u8(peer)).uniform);
	}

	s32 coopSnapshotAge()
	{
		if (!missionLoaded || !session || configuredHost || session->localSlot() >= MaxPlayers)
		{
			return -1;
		}
		const auto& state = players[session->localSlot()];
		return state.hasSnapshot ? s32(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - state.receivedAt).count()) : -1;
	}

	void coopCaptureRoomFlash(s32 flash)
	{
		if (rallyProbeCapture && Clock::now() >= rallyProbeCaptureAt)
		{
			char path[TFE_MAX_PATH];
			TFE_Paths::appendPath(PATH_USER_DOCUMENTS, rallyProbeCapture, path);
			TFE_RenderBackend::queueScreenshot(path);
			rallyProbeCapture = nullptr;
		}
		if (sewerProbe && activeMission == 3 && missionLoaded && s_playerObject->sector)
		{
			const u16 sector = session->localSlot() ? 267 : 266;
			const u8 wall = session->localSlot() ? 2 : 1;
			if (s_playerObject->sector->index == sector && sector < s_levelState.sectorCount && wall < s_playerObject->sector->wallCount)
			{
				TextureData** sign = s_playerObject->sector->walls[wall].signTex;
				const auto* texture = sign ? *sign : nullptr;
				if (texture && texture->frameIdx >= 0 && texture->frameIdx < 2 && !(eyeCaptures & (1u << texture->frameIdx)))
				{
					eyeCaptures |= 1u << texture->frameIdx;
					char filename[72];
					std::snprintf(filename, sizeof(filename), "Screenshots/anoat-eye-%u-frame-%d.png",
						unsigned(sector), texture->frameIdx);
					char path[TFE_MAX_PATH];
					TFE_Paths::appendPath(PATH_USER_DOCUMENTS, filename, path);
					TFE_RenderBackend::queueScreenshot(path);
				}
			}
		}
		if (remoteLampProbe && missionLoaded && s_playerObject->sector)
		{
			const u8 local = session->localSlot();
			const bool remoteOn = configuredHost ? players[1].equipment.headlamp :
				(players[0].snapshot.flags & HeadlampOn) != 0;
			const u8 mask = (s_headlampActive ? 1 << local : 0) | (remoteOn ? (configuredHost ? 2 : 1) : 0);
			const auto now = Clock::now();
			if (mask != lampProbeMask)
			{
				lampProbeMask = mask;
				lampProbeMaskSince = now;
			}
			if (now - missionStart >= std::chrono::milliseconds(2900) &&
				now - lampProbeMaskSince >= std::chrono::milliseconds(220) && !(lampProbeCaptures & (1 << mask)))
			{
				lampProbeCaptures |= 1 << mask;
				char filename[64], path[TFE_MAX_PATH];
				std::snprintf(filename, sizeof(filename), "Screenshots/room-headlamp-mask-%u.png", unsigned(mask));
				TFE_Paths::appendPath(PATH_USER_DOCUMENTS, filename, path);
				TFE_RenderBackend::queueScreenshot(path);
			}
		}
		if (!roomLightProbe || !missionLoaded || !s_playerObject->sector || lightProbeCapture >= 3)
			return;
		const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - missionStart).count();
		const auto now = Clock::now();
		if (flash)
			lightProbeLastFlash = now;
		if (elapsed < 2400 || (lightProbeCapture == 1) != (flash > 0) ||
			(lightProbeCapture == 2 && now - lightProbeLastFlash < std::chrono::milliseconds(350)))
			return;
		if (flash && ++flashProbeFrames < 3)
			return;
		if (!configuredHost && lightProbeCapture == 1)
			lightProbeGuestFire = Clock::now() + std::chrono::milliseconds(remoteLampProbe ? 950 : 1600);
		static constexpr const char* frames[] = {"before", "during", "after"};
		const char* frame = frames[lightProbeCapture++];
		char filename[64];
		std::snprintf(filename, sizeof(filename), "Screenshots/room-%s-%s.png", remoteLampProbe ? "headlamp" : "flash", frame);
		char path[TFE_MAX_PATH];
		TFE_Paths::appendPath(PATH_USER_DOCUMENTS, filename, path);
		TFE_RenderBackend::queueScreenshot(path);
		TFE_System::logWrite(LOG_MSG, "Coop", "Light probe capture phase=%s boost=%d sector=%d", frame,
			floor16(flash), s_playerObject->sector->index);
	}

	fixed16_16 coopApplyRoomLighting(const SecObject* eye)
	{
		if (!missionLoaded || !session || !eye || eye != s_playerObject || !eye->sector)
			return 0;

		const auto record = [](RSector* sector) -> RoomLight&
		{
			const auto item = std::find_if(roomLights.begin(), roomLights.end(),
				[sector](const RoomLight& light) { return light.sector == sector; });
			if (item != roomLights.end())
				return *item;
			roomLights.push_back({sector, sector->ambient, 0});
			return roomLights.back();
		};

		s32 flash = 0;
		const bool weaponLighting = !TFE_Settings::getA11ySettings()->disablePlayerWeaponLighting;
		const auto now = Clock::now();
		for (s32 slot = 0; slot < MaxPlayers; ++slot)
		{
			const SecObject* source = coopTeammate(slot);
			if (!source || !source->sector)
				continue;
			const s64 distance = std::max({std::abs(s64(eye->posWS.x) - source->posWS.x),
				std::abs(s64(eye->posWS.y) - source->posWS.y), std::abs(s64(eye->posWS.z) - source->posWS.z)});
			const auto age = now - players[slot].receivedAt;
			const auto& player = players[slot];

			if (weaponLighting && source->sector == eye->sector && distance < FIXED(24) &&
				!collision_wallCollisionFromPath(eye->sector, eye->posWS.x, eye->posWS.z, source->posWS.x, source->posWS.z))
			{
				const s32 pulse = configuredHost ? remoteWeaponLight(player) :
					age < std::chrono::milliseconds(180) ? player.snapshot.weaponLight : 0;
				flash = std::max(flash, s32(pulse * (FIXED(24) - distance) / FIXED(48)));
			}

			const bool enabled = configuredHost ? player.equipment.headlamp :
				age < std::chrono::milliseconds(650) && (player.snapshot.flags & HeadlampOn);
			const fixed16_16 battery = configuredHost ? player.equipment.battery : player.snapshot.battery;
			if (!enabled || battery <= 0 || distance >= FIXED(56))
				continue;

			const s32 strength = playerHeadlampAttenuation(battery);
			const vec3_fixed origin{source->posWS.x, source->posWS.y - source->worldHeight, source->posWS.z};
			fixed16_16 pitchSine, pitchCosine;
			sinCosFixed(source->pitch, &pitchSine, &pitchCosine);
			// The classic renderers light by sector. Cast a narrow fan from the remote eye
			// and light each reachable sector at the strength of its closest sample.
			std::array<std::pair<RSector*, s32>, 10> beam{};
			size_t count = 0;
			const auto illuminate = [&](RSector* sector, s32 amount)
			{
				const auto end = beam.begin() + count;
				const auto item = std::find_if(beam.begin(), end,
					[sector](const auto& entry) { return entry.first == sector; });
				if (item != end) { item->second = std::max(item->second, amount); }
				else if (count < beam.size()) { beam[count++] = {sector, amount}; }
			};
			illuminate(source->sector, std::max(1, strength / 6));
			for (const s32 turn : {-896, 0, 896})
			{
				fixed16_16 sine, cosine;
				sinCosFixed((source->yaw + turn) & YawMask, &sine, &cosine);
				for (const s32 reach : {5, 12, 22})
				{
					const fixed16_16 horizontal = pitchCosine * reach;
					const vec3_fixed target{origin.x + mul16(sine, horizontal), origin.y - pitchSine * reach,
						origin.z + mul16(cosine, horizontal)};
					RSector* sector = collision_tryMove(source->sector, origin.x, origin.z, target.x, target.z);
					if (!sector || !collision_canHitObject(source->sector, sector, origin, target, WF3_CANNOT_FIRE_THROUGH))
						break;
					illuminate(sector, strength * (28 - reach) / 48);
				}
			}
			for (size_t i = 0; i < count && s_lightSourceRamp; ++i)
			{
				RSector* sector = beam[i].first;
				// Classic ambient lighting affects the whole sector. Limit it by the
				// native ramp at the far edge so a near hit cannot light a long tunnel.
				s64 extent = 0;
				for (s32 vertex = 0; vertex < sector->vertexCount; ++vertex)
				{
					const auto& corner = sector->verticesWS[vertex];
					const s64 dx = std::abs(s64(corner.x) - origin.x);
					const s64 dz = std::abs(s64(corner.z) - origin.z);
					extent = std::max(extent, std::max(dx, dz) + std::min(dx, dz) / 2);
				}
				const auto ramp = std::min<s64>(extent / (ONE_16 / 4), 127);
				const auto gain = strength - s_lightSourceRamp[ramp] - floor16(sector->ambient);
				const s32 amount = std::min(beam[i].second, std::max(0, gain));
				if (amount > 0)
				{
					auto& light = record(sector);
					light.lamp = std::max(light.lamp, amount);
				}
			}
		}

		if (flash > 0)
			record(eye->sector);
		fixed16_16 visible = 0;
		for (const auto& light : roomLights)
		{
			const s32 strength = std::max(std::min(light.lamp, 18), light.sector == eye->sector ? flash : 0);
			const fixed16_16 delta = s32(std::min<s64>(FIXED(strength),
				std::max<s64>(0, s64(FIXED(31)) - light.ambient)));
			if (delta)
			{
				light.sector->ambient = light.ambient + delta;
				light.sector->dirtyFlags |= SDF_AMBIENT;
				visible = std::max(visible, delta);
			}
		}
		return visible;
	}

	void coopRestoreRoomLighting()
	{
		for (const auto& light : roomLights)
		{
			if (light.sector->ambient != light.ambient)
			{
				light.sector->ambient = light.ambient;
				light.sector->dirtyFlags |= SDF_AMBIENT;
			}
		}
		roomLights.clear();
	}

	SecObject* coopLivePlayer(s32 slot)
	{
		if (!coopAuthoritative() || slot < 0 || slot >= MaxPlayers)
		{
			return nullptr;
		}
		if (slot == 0 && !coopDedicated)
		{
			return s_playerDying ? nullptr : s_playerObject;
		}
		Player& player = players[slot];
		return player.inventory.health > 0 ? player.body : nullptr;
	}

	bool coopPlayerVelocity(const SecObject* player, TFE_Jedi::vec3_fixed* velocity)
	{
		const s32 slot = coopPlayerSlot(player);
		if (slot < (coopDedicated ? 0 : 1))
		{
			return false;
		}
		*velocity = players[slot].velocity;
		return true;
	}

	PlayerInfo* coopRemoteInventory(const SecObject* body)
	{
		const s32 slot = coopPlayerSlot(body);
		return slot >= (coopDedicated ? 0 : 1) ? &players[slot].inventory : nullptr;
	}

	CoopEquipment* coopRemoteEquipment(const SecObject* body)
	{
		const s32 slot = coopPlayerSlot(body);
		return slot >= (coopDedicated ? 0 : 1) ? &players[slot].equipment : nullptr;
	}

	static void restoreConfiscatedInventory(PlayerInfo& info, std::optional<PlayerInfo>& confiscated)
	{
		if (!confiscated)
		{
			return;
		}
		const PlayerInfo& saved = *confiscated;
		const JBool currentNava = info.itemNava;
		pickup_mergeSavedInventory(info, &saved);
		info.itemNava = currentNava;
		info.maxWeapon = std::max(info.maxWeapon, saved.maxWeapon);
		if (info.maxWeapon > WPN_FIST && info.maxWeapon < WPN_COUNT && weapon_isOwned(info, info.maxWeapon))
		{
			info.curWeapon = info.maxWeapon;
		}
		confiscated.reset();
	}

	void coopRestorePartyInventory()
	{
		if (jabbaProbe)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Inventory probe recovered slot=0 energy=%d pistol=%d",
				s_playerInfo.ammoEnergy, s_playerInfo.itemPistol != 0);
		}
		for (u8 slot = coopDedicated ? 0 : 1; slot < MaxPlayers; ++slot)
		{
			Player& player = players[slot];
			if (auto& detached = detachedPlayers[slot])
			{
				restoreConfiscatedInventory(detached->inventory, detached->confiscatedInventory);
			}
			if (!player.confiscatedInventory)
			{
				continue;
			}
			restoreConfiscatedInventory(player.inventory, player.confiscatedInventory);
			if (jabbaProbe)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Inventory probe recovered slot=%u energy=%d pistol=%d",
					unsigned(slot), player.inventory.ammoEnergy, player.inventory.itemPistol != 0);
			}
		}
	}

	void coopPlayerTeleported(SecObject* body, const vec3_fixed& previous, s32 sector)
	{
		const s32 slot = coopPlayerSlot(body);
		if (slot < 0) { return; }
		Player& player = players[slot];
		logPlacement("native-teleport", u8(slot), previous, sector, body, player.inputAck, publishTick);
		if (!slot && !coopDedicated) { return; }
		player.commands.clear();
		player.momentum = {};
		player.velocity = {};
		player.grounded = false;
		player.surfaceVelocity = {};
		player.surfaceTicks = player.fallDistance = player.landingSpeed = player.landingImpact = 0;
		++player.movementEpoch;
	}

	bool coopDamageRemote(SecObject* body, s32 healthDamage, s32 shieldDamage, s32 attacker)
	{
		const s32 slot = coopPlayerSlot(body);
		if (slot < (coopDedicated ? 0 : 1))
		{
			return false;
		}
		Player& player = players[slot];
		PlayerInfo& info = player.inventory;
		if (!info.health || player.godMode || coopDeathmatchFinished() || !coopCanDamagePlayer(attacker, slot))
		{
			return true;
		}
		const auto now = Clock::now();
		if (shieldDamage > 0 && !player.equipment.invincible())
		{
			player_damageShields(info, shieldDamage, healthDamage);
		}
		const fixed16_16 health = std::max(0, intToFixed16(info.health) + info.healthFract - healthDamage);
		info.health = floor16(health);
		info.healthFract = info.health ? fract16(health) : 0;
		player.damagedAt = now;
		if (!info.health)
		{
			body->worldWidth = 0;
			body->flags &= ~OBJ_FLAG_MOVABLE;
			body->roll = 4096;
			obj3d_computeTransform(body);
			player.equipment.invincibleUntil = player.equipment.superchargeUntil = 0;
			player.equipment.headlamp = player.equipment.goggles = player.equipment.mask = false;
			player.commands.clear();
			player.headwaveTarget = 0;
			player.reviveTick = s_curTick + PlayerDeathDelay;
			player.nextSpawnAttempt = now;
			coopRecordDeath(slot, attacker);
		}
		if (objectProbe)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Remote damage slot=%d health=%d shields=%d", slot, info.health, info.shields);
		}
		return true;
	}

	namespace
	{
		bool executeCampaignSuicide(u8 slot)
		{
			if (!session || !missionLoaded || !configuredHost || session->lobbySettings().mode != GameMode::Campaign ||
				session->status() != SessionStatus::Running || !(session->membership() & playerBit(slot)))
				return false;
			auto* body = coopLivePlayer(slot);
			if (!body)
				return false;
			auto& player = players[slot];
			player.respawnAtEntrance = true;
			if (slot || coopDedicated)
			{
				player.godMode = false;
				coopDamageRemote(body, FIXED(1000), 0);
			}
			else
				player_coopSuicide();
			TFE_System::logWrite(LOG_MSG, "Coop", "Campaign suicide slot=%u", unsigned(slot));
			return true;
		}
	}

	bool coopCanRequestSuicide()
	{
		if (!session || !missionLoaded || session->lobbySettings().mode != GameMode::Campaign ||
			session->status() != SessionStatus::Running)
			return false;
		const u8 slot = session->localSlot();
		if (slot >= MaxCampaignPlayers || !(session->membership() & playerBit(slot)))
			return false;
		return configuredHost ? coopLivePlayer(slot) != nullptr :
			players[slot].hasSnapshot && (players[slot].snapshot.flags & Alive);
	}

	bool coopRequestSuicide()
	{
		return coopCanRequestSuicide() && (configuredHost ? executeCampaignSuicide(session->localSlot()) : session->requestSuicide());
	}

	bool coopSpectating()
	{
		return missionLoaded && session && campaignEliminated(session->localSlot());
	}

	bool coopWaitingForCampaignSpawn()
	{
		if (!missionLoaded || !session || configuredHost || coopDeathmatch() ||
			session->status() != SessionStatus::Running || session->restoringConnection())
			return false;
		const u8 slot = session->localSlot();
		return slot < MaxCampaignPlayers && !players[slot].hasSnapshot;
	}

	static SecObject* spectatorTarget(u8 slot)
	{
		if (slot >= MaxCampaignPlayers || slot == session->localSlot() || !(session->membership() & playerBit(slot)))
			return nullptr;
		if (configuredHost)
			return coopLivePlayer(slot);
		auto& player = players[slot];
		return player.hasSnapshot && (player.snapshot.flags & Alive) ? player.body : nullptr;
	}

	void coopCycleSpectator(s32 direction)
	{
		if (!coopSpectating())
			return;
		const s32 step = direction < 0 ? -1 : 1;
		const s32 first = spectatorSlot < MaxCampaignPlayers ? spectatorSlot : (step < 0 ? 0 : -1);
		for (s32 offset = 1; offset <= MaxCampaignPlayers; ++offset)
		{
			const auto slot = u8((first + step * offset + 2 * MaxCampaignPlayers) % MaxCampaignPlayers);
			if (spectatorTarget(slot))
			{
				if (spectatorSlot != slot)
					TFE_System::logWrite(LOG_MSG, "Coop", "Spectator camera slot=%u target=%u", unsigned(session->localSlot()), unsigned(slot));
				spectatorSlot = slot;
				return;
			}
		}
		spectatorSlot = UnassignedSlot;
	}

	SecObject* coopSpectatorView()
	{
		if (!coopSpectating())
		{
			spectatorSlot = UnassignedSlot;
			return nullptr;
		}
		if (!spectatorTarget(spectatorSlot))
			coopCycleSpectator(1);
		return spectatorTarget(spectatorSlot);
	}

	bool coopSpectatorStatus(CoopSpectatorStatus& status)
	{
		if (!coopSpectating())
			return false;
		status = {};
		if (auto* target = coopSpectatorView())
		{
			status.target = spectatorSlot;
			status.pitch = target->pitch;
			auto& player = players[spectatorSlot];
			if (configuredHost)
			{
				auto& info = target == s_playerObject ? s_playerInfo : player.inventory;
				status.health = info.health;
				status.shields = info.shields;
				status.weapon = info.curWeapon;
				status.weaponFrame = remoteFirstPersonFrame(player, status.weapon);
				status.weaponLight = remoteWeaponLight(player);
				status.headwaveSpeed = player.headwaveTarget;
				status.waterMotion = target->sector->secHeight > 0 && (player.surfaceVelocity.x || player.surfaceVelocity.z);
				const auto* ammo = weapon_inventoryAmmo(info, info.curWeapon, false);
				status.ammo = ammo ? *ammo : 0;
			}
			else
			{
				status.health = player.snapshot.health;
				status.shields = player.snapshot.shields == 65535 ? -1 : player.snapshot.shields;
				status.weapon = player.snapshot.weapon;
				status.ammo = player.snapshot.weaponAmmo;
				status.headwaveSpeed = fixed16_16(player.snapshot.headwaveSpeed) << 8;
				status.waterMotion = target->sector->secHeight > 0 && (player.snapshot.surfaceX || player.snapshot.surfaceZ);
				if (Clock::now() - player.receivedAt < std::chrono::milliseconds(200))
				{
					status.weaponFrame = player.snapshot.firstPersonFrame;
					status.weaponLight = player.snapshot.weaponLight;
				}
			}
		}
		return true;
	}

	s32 coopLivesRemaining()
	{
		return missionLoaded && limitedCampaignLives() && session->localSlot() < MaxCampaignPlayers ? s_lifeCount : -1;
	}

	bool coopMissionFailed()
	{
		return missionLoaded && session && session->status() == SessionStatus::Failing;
	}

	bool coopRetryingMission()
	{
		return session && session->restartingMission();
	}

	bool coopPlaceHostForRespawn()
	{
		if (!coopAuthoritative() || !s_playerObject)
		{
			return false;
		}
		if (campaignEliminated(0))
			return false;
		const SpawnPosition spot = coopDeathmatch() ? findDeathmatchPosition(0) :
			findRecoveryPosition(0, players[0].respawnAtEntrance);
		if (!spot.sector)
		{
			return false;
		}
		const vec3_fixed previous = s_playerObject->posWS;
		const s32 previousSector = s_playerObject->sector ? s_playerObject->sector->index : -1;
		const bool forceEntrance = players[0].respawnAtEntrance;
		players[0].respawnAtEntrance = false;
		setSector(s_playerObject, spot.sector);
		s_playerObject->posWS = spot.position;
		logPlacement(forceEntrance ? "respawn-at-entrance" : "host-respawn", 0,
			previous, previousSector, s_playerObject, 0, publishTick);
		s_playerYPos = spot.position.y;
		s_playerObject->yaw = spot.yaw;
		s_playerYaw = spot.yaw;
		s_playerObject->pitch = s_playerObject->roll = 0;
		s_playerObject->worldWidth = Radius;
		if (coopDeathmatch())
			resetDeathmatchInventory(s_playerInfo);
		TFE_System::logWrite(LOG_MSG, "Coop", "Native host placed for respawn sector=%d", spot.sector->index);
		return true;
	}

	void coopPushRemote(SecObject* body, const vec3_fixed& impulse)
	{
		const s32 slot = coopPlayerSlot(body);
		if (slot < (coopDedicated ? 0 : 1) || !players[slot].inventory.health)
		{
			return;
		}
		Player& player = players[slot];
		player.momentum.x += impulse.x;
		player.momentum.z += impulse.z;
		player.velocity.y += impulse.y;
		if (player.velocity.y < 0)
		{
			player.grounded = false;
		}
	}

	void coopTraceProjectileHit(s32 ownerSlot, const SecObject* target)
	{
		if (hostRespawnProbeStaged && !hostRespawnProbeSawDeath && ownerSlot < 0 && target == s_playerObject)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Host death probe native projectile impact sector=%d",
				target->sector->index);
		}
		if (combatProbe && ownerSlot > 0 && (target->entityFlags & ETFLAG_AI_ACTOR))
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Native remote projectile hit slot=%d target=%u",
				ownerSlot, coopNativeObjectId(target));
		}
	}

	void coopNoteHostHurt()
	{
		if (coopAuthoritative())
			players[0].damagedAt = Clock::now();
	}

	void coopNoteProjectileSpawn(s32 ownerSlot, s32 projectileType)
	{
		if (session && TFE_System::multiplayerDiagnosticLogActive())
			++diagnosticProjectiles;
		if (ownerSlot == 0 && !coopDedicated && coopAuthoritative() && projectileType >= PROJ_PUNCH &&
			projectileType <= PROJ_MISSILE && projectileType != PROJ_LAND_MINE_PLACED)
		{
			auto& host = players[0];
			// Repeater/fusion volleys and melee can allocate several bodies in one native tick.
			if (!host.shotSequence || host.shotStarted != s_curTick || host.shotWeapon != s_playerInfo.curWeapon)
			{
				host.shotStarted = s_curTick;
				host.shotWeapon = s_playerInfo.curWeapon;
				if (++host.shotSequence == 0)
					++host.shotSequence;
			}
		}
		if (arsenalProbe && configuredHost && ownerSlot == 1)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Native arsenal projectile slot=%d weapon=%d type=%d",
				ownerSlot, players[ownerSlot].inventory.curWeapon, projectileType);
		}
	}

	void coopNotifyPickup(const SecObject* body, s32 message)
	{
		const s32 slot = coopPlayerSlot(body);
		if (slot >= (coopDedicated ? 0 : 1) && message > 0 && message <= 65535)
		{
			const bool keyRequired = message >= 6 && message <= 8;
			const bool keyUsed = message >= INF_KEY_USED_RED && message <= INF_KEY_USED_BLUE;
			if (slot < MaxCampaignPlayers && (keyRequired || keyUsed))
			{
				// A single use can trigger more than one keyed INF link.
				const s32 index = keyRequired ? message - 6 : 3 + message - INF_KEY_USED_RED;
				auto& last = lastKeyNotice[slot][index];
				if (last == s_curTick)
					return;
				last = s_curTick;
			}
			session->notifyPickup(u8(slot), u16(message));
		}
	}

	void coopNotifyLocalSound(s32 slot, const char* resource)
	{
		if (coopAuthoritative() && slot >= (coopDedicated ? 0 : 1) && slot < MaxPlayers)
		{
			std::array<char, 13> name{};
			std::strncpy(name.data(), resource, name.size() - 1);
			session->notifyLocalSound(u8(slot), name);
		}
	}

	bool coopTraceWeaponFeedback() { return feedbackTrace; }

	void coopReplicateSound(const char* resource, s32 x, s32 y, s32 z, s32 exceptSlot, bool dialogue)
	{
		const auto now = Clock::now();
		if (now >= cueWindow)
		{
			cueWindow = now + std::chrono::seconds(1);
			cuesSent = 0;
		}
		if (!coopAuthoritative() || (!dialogue && cuesSent >= 96))
		{
			return;
		}
		SoundState sound{x, y, z};
		sound.dialogue = dialogue;
		std::strncpy(sound.resource.data(), resource, sound.resource.size() - 1);
		if (session->publishSound(sound, exceptSlot < 0 ? UnassignedSlot : u8(exceptSlot)) && !dialogue)
		{
			++cuesSent;
		}
	}

	static void pollDedicatedAdmin()
	{
		if (!coopDedicated || Clock::now() < nextDedicatedAdminPoll)
			return;
		nextDedicatedAdminPoll = Clock::now() + std::chrono::milliseconds(250);
		publishManagedDedicatedStatus(session.get());
		char path[TFE_MAX_PATH];
		TFE_Paths::appendPath(PATH_USER_DOCUMENTS, "ServerAdmin.txt", path);
		std::ifstream source(path);
		std::string line;
		std::getline(source, line);
		const auto command = parseDedicatedAdminCommand(line);
		if (command.serial <= dedicatedAdminSerial)
			return;
		dedicatedAdminSerial = command.serial;
		char extra;
		if (source >> extra)
		{
			TFE_System::logWrite(LOG_WARNING, "Dedicated", "Enter one local administration command per file.");
			return;
		}

		using Action = DedicatedAdminAction;
		auto& settings = coopDedicatedSettings;
		switch (command.action)
		{
			case Action::Shutdown:
				TFE_System::postQuitMessage();
				break;
			case Action::EndMission:
				if (coopEndMissionForRoster())
				{
					dedicatedLobbyHeld = true;
					auto next = session->lobbySettings();
					if (competitive(next.mode))
					{
						next.competitiveCrouchAnimations = settings.lobby.competitiveCrouchAnimations;
						session->updateLobby(next);
					}
					TFE_System::logWrite(LOG_MSG, "Dedicated", "Mission ended. Lobby retained and held for start.");
				}
				else
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "End Mission requires an active mission or briefing.");
				break;
			case Action::Start:
				if (session->status() == SessionStatus::Lobby && dedicatedLobbyHeld)
				{
					dedicatedLobbyHeld = false;
					TFE_System::logWrite(LOG_MSG, "Dedicated", "Lobby released. Waiting for the required ready players.");
				}
				else
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Start requires a lobby held by End Mission, Map or Restart.");
				break;
			case Action::Restart:
			case Action::Map:
			{
				auto next = session->lobbySettings();
				next.mission = command.action == Action::Map ? u8(command.first) :
					(session->mission() ? session->mission() : next.mission);
				if (customMapIdentity && next.mission != 1)
				{
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "This installation has one custom map, in slot 1.");
					break;
				}
				if (next.mode == GameMode::CaptureThePlans && next.mission > 2)
				{
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Capture the Plans arena must be 1 or 2.");
					break;
				}
				if (session->status() != SessionStatus::Lobby && !coopEndMissionForRoster())
				{
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Wait for the current transition before staging a mission.");
					break;
				}
				if (!session->updateLobby(next))
				{
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Could not stage that map with the current lobby settings.");
					break;
				}
				dedicatedLobbyHeld = true;
				settings.lobby = next;
				TFE_System::logWrite(LOG_MSG, "Dedicated", "Staged native map %u in the retained lobby. Use start to release it.",
					unsigned(next.mission));
				break;
			}
			case Action::CheckpointSave:
			{
				std::string error;
				if (!coopRequestWorldCheckpointSave(error))
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "%s", error.c_str());
				break;
			}
			case Action::CheckpointLoad:
			{
				CoopWorldCheckpoint checkpoint;
				std::string error;
				if (settings.lobby.mode != GameMode::Campaign ||
					!coopReadWorldCheckpointProbe(checkpoint, error) || !checkpoint.party.dedicated ||
					checkpoint.party.port != settings.endpoint.port)
				{
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Checkpoint load refused. %s",
						error.empty() ? "Use a dedicated campaign checkpoint from this profile and port." : error.c_str());
					break;
				}
				coopDedicatedRestoreRequested = true;
				coopDedicatedRestart = true;
				break;
			}
			case Action::Kick:
				if (session->removePlayer(u8(command.first - 1)))
					TFE_System::logWrite(LOG_MSG, "Dedicated", "Removing human player in slot %d.", command.first);
				else
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Slot %d is unavailable for player removal.", command.first);
				break;
			case Action::BotPopulation:
			{
				const int count = command.first + command.second;
				if (!competitive(settings.lobby.mode) || count + (settings.botOnly ? 0 : settings.minimum) > settings.lobby.capacity ||
					(settings.botOnly && (count < 2 || (teamMode(settings.lobby.mode) && (!command.first || !command.second)))))
				{
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Bot counts must fit the selected competitive mode and player capacity.");
					break;
				}
				if (!session->setBotPopulation(u8(command.first), u8(command.second)))
				{
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Bot counts are unavailable for the current roster or match state.");
					break;
				}
				settings.rebels = u8(command.first);
				settings.imperials = u8(command.second);
				TFE_System::logWrite(LOG_MSG, "Dedicated", "Bot counts rebels=%u imperials=%u applied to the current roster",
					unsigned(settings.rebels), unsigned(settings.imperials));
				break;
			}
			case Action::AddBots:
				if (session->addBots(u8(command.first), command.faction, command.model))
					TFE_System::logWrite(LOG_MSG, "Dedicated", "Added %d bot(s) team=%u model=%u",
						command.first, unsigned(command.faction), unsigned(command.model));
				else
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Cannot add those bots to the current match or roster.");
				break;
			case Action::RemoveBot:
				if (session->removeBot(u8(command.first - 1)))
					TFE_System::logWrite(LOG_MSG, "Dedicated", "Removed bot slot %d.", command.first);
				else
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Slot %d is unavailable for bot removal.", command.first);
				break;
			case Action::BotModel:
				if (session->setLobbyBotModel(u8(command.first - 1), command.model))
					TFE_System::logWrite(LOG_MSG, "Dedicated", "Bot slot %d lobby model=%u", command.first, unsigned(command.model));
				else
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "Choose a valid bot model in a competitive lobby.");
				break;
			case Action::CrouchAnimations:
			{
				auto next = session->lobbySettings();
				if (!competitive(next.mode))
				{
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "The crouching artwork option applies to competitive matches.");
					break;
				}
				next.competitiveCrouchAnimations = command.first != 0;
				const bool lobby = session->status() == SessionStatus::Lobby;
				if (lobby && !session->updateLobby(next))
				{
					TFE_System::logWrite(LOG_WARNING, "Dedicated", "The current lobby refused the crouching artwork setting.");
					break;
				}
				settings.lobby.competitiveCrouchAnimations = next.competitiveCrouchAnimations;
				TFE_System::logWrite(LOG_MSG, "Dedicated", "Crouching animations %s for %s",
					command.first ? "enabled" : "disabled", lobby ? "this lobby" : "the next match");
				break;
			}
			case Action::Status:
			case Action::Players:
			case Action::Bots:
			{
				const bool status = command.action == Action::Status;
				const auto roster = session->membership(), bots = session->bots(), reserved = session->reservedSlots();
				const auto pending = session->pendingAdmissionSlots();
				if (status)
					TFE_System::logWrite(LOG_MSG, "Dedicated", "Mission=%u status=%u roster=%08x bots=%08x reserved=%08x",
						unsigned(session->mission()), unsigned(session->status()), unsigned(roster), unsigned(bots), unsigned(reserved));
				for (u8 slot = 0; slot < MaxPlayers; ++slot)
				{
					const auto bit = playerBit(slot);
					const bool bot = (bots & bit) != 0;
					if (!((roster | reserved | pending) & bit) || (command.action == Action::Bots && !bot) ||
						(command.action == Action::Players && bot))
						continue;
					const auto& member = session->lobbyPlayer(slot);
					const char* state = pending & bit ? "choosing" : reserved & bit ? "reserved" :
						campaignEliminated(slot) ? "spectating" : "connected";
					std::string lives = "-";
					if (settings.lobby.mode == GameMode::Campaign)
					{
						if (!limitedCampaignLives()) lives = "unlimited";
						else if (players[slot].body) lives = std::to_string(players[slot].equipment.lives);
						else if (detachedPlayers[slot]) lives = std::to_string(detachedPlayers[slot]->equipment.lives);
						else lives = "pending";
					}
					TFE_System::logWrite(LOG_MSG, "Dedicated", "Slot=%u name=%s bot=%u ping=%d state=%s lives=%s team=%u model=%u",
						unsigned(slot + 1), member.name.c_str(), unsigned(bot), member.pingMs,
						state, lives.c_str(), unsigned(member.team), unsigned(member.character));
				}
				if (status && missionLoaded)
					logPerformance(Clock::now());
				break;
			}
			case Action::Invalid:
				TFE_System::logWrite(LOG_WARNING, "Dedicated", "Invalid local administration command or arguments.");
				break;
		}
	}

	bool coopPollLobby(s32& mission)
	{
		if (!session || networkFailed)
		{
			return false;
		}
		readEvents();
		if (networkFailed)
		{
			if (!coopRequestFrontEnd("The multiplayer lobby connection was lost."))
				TFE_System::postQuitMessage();
			return false;
		}
		pollDedicatedAdmin();
		if (!readyAs.empty() && session->status() == SessionStatus::Lobby &&
			localReadyRevision != session->lobbyRevision() && session->setLobbyReady(true))
			localReadyRevision = session->lobbyRevision();
		if (coopDedicated && !dedicatedLobbyHeld && session->status() == SessionStatus::Lobby)
		{
			const auto humans = occupied(session->membership() & ~session->bots());
			const auto& settings = coopDedicatedSettings;
			if ((humans >= settings.minimum || (!humans && settings.botOnly)) && session->canStartLobby())
				session->startLobby();
		}
		if (configuredHost && !session->manualLobby() && session->status() == SessionStatus::Lobby && occupied(session->membership()) >= requiredPlayers)
		{
			session->start(requestedMission, requestedDifficulty, !requestedDeathmatch && !skipPresentation && (!automaticProbe || presentationProbe), requestedResources, requestedCheats, worldCheckpointRestoreProbe);
		}
		if (session->status() != SessionStatus::Running && session->status() != SessionStatus::Transitioning)
		{
			return false;
		}
		mission = session->mission();
		return true;
	}

	std::string coopPlayerLabel(u8 slot)
	{
		if (session && slot < MaxPlayers && !session->lobbyPlayer(slot).name.empty())
			return session->lobbyPlayer(slot).name;
		return "Player " + std::to_string(unsigned(slot) + 1);
	}

	bool coopRequestRecovery(u8 subject, u8 destination)
	{
		return missionLoaded && session && session->status() == SessionStatus::Running &&
			(configuredHost ? requestRecovery(0, subject, destination) : session->requestRecovery(subject, destination));
	}

	bool coopAnswerRecovery(u32 id, bool accept)
	{
		return missionLoaded && session && session->status() == SessionStatus::Running &&
			(configuredHost ? answerRecovery(0, id, accept) : session->answerRecovery(id, accept));
	}

	bool coopRecoveryForPlayer(RecoveryState& state)
	{
		if (!missionLoaded || !session)
			return false;
		const u8 slot = session->localSlot();
		for (const auto& request : recoveryRequests)
		{
			if (request && Clock::now() < request->expires && !(request->state.approved & playerBit(slot)) &&
				(slot == request->state.subject || slot == request->state.destination))
			{
				state = request->state;
				return true;
			}
		}
		return false;
	}

	void coopNoteExtractionTrigger(const void* mechanism, RSector* source)
	{
		if (coopAuthoritative() && source)
			extractionSources.insert_or_assign(mechanism, source);
	}

	RSector* coopExtractionTriggerSource(const void* mechanism)
	{
		const auto found = extractionSources.find(mechanism);
		return found == extractionSources.end() ? nullptr : found->second;
	}

	static RSector* trackingExtractionRoom(RSector* source)
	{
		if (activeMission != 7 || !source)
			return nullptr;
		const auto* panel = message_getAddress("track_dev");
		const auto* approach = message_getAddress("engine.0");
		if (!panel || panel->sector != source || !approach || !approach->sector)
			return nullptr;
		for (s32 i = 0; i < source->wallCount; ++i)
			if (source->walls[i].nextSector == approach->sector)
				return approach->sector;
		return nullptr;
	}

	bool coopBeginExtraction(const void* mechanism, RSector* completionSector)
	{
		if (coopDeathmatch())
			return true;
		if (!coopAuthoritative() || !agent_canCompleteMission())
			return false;
		if (rallyActive && rally.sector != NoWorldIndex)
			return true;
		const auto original = extractionSources.find(mechanism);
		RallyState state = rally;
		if (customMapIdentity && completionSector)
			state.sector = u16(completionSector->index);
		else if (original != extractionSources.end())
		{
			// The original Mission 7 nudge targets a shallow, non-walkable panel.
			// Players plant from its adjoining engine room.
			auto* source = original->second;
			auto* approach = trackingExtractionRoom(source);
			state.sector = u16((approach ? approach : source)->index);
		}
		else
		{
			for (u8 slot = 0; slot < MaxPlayers; ++slot)
			{
				const SecObject* body = coopLivePlayer(slot);
				if (body && body->sector == completionSector)
					state.sector = u16(completionSector->index);
			}
		}
		if (!rallyActive)
			rallyStarted = Clock::now();
		updateRally(state);
		gatherRally();
		session->publishRally(rally);
		TFE_System::logWrite(LOG_MSG, "Coop", "Extraction rally started mission=%d sector=%u nativeMechanism=%d",
			activeMission, unsigned(rally.sector), completionSector ? completionSector->index : -1);
		return true;
	}

	bool coopRallyStatus(RallyState& status)
	{
		status = rally;
		return missionLoaded && rallyActive;
	}

	bool coopVoteExtraction(bool yes)
	{
		if (!missionLoaded || !session || coopDeathmatch() || !agent_mandatoryGoalsComplete() || (!rallyActive && !yes))
			return false;
		if (configuredHost)
			return voteExtraction(0, yes);
		const auto slot = session->localSlot();
		return slot < MaxPlayers && (players[slot].snapshot.flags & Alive) && session->voteRally(yes);
	}

	s32 coopCompetitiveTransitionMission()
	{
		return session && coopDeathmatch() && session->missionGeneration() != loadedGeneration &&
			(session->status() == SessionStatus::Transitioning ||
				(!configuredHost && session->status() == SessionStatus::Running && session->restoringConnection())) ?
			session->mission() : 0;
	}

	bool coopAdvanceCampaign()
	{
		if (!session || !missionLoaded || networkFailed)
		{
			return false;
		}
		if (coopDeathmatch())
			return coopCompetitiveTransitionMission() != 0;
		if (customMapIdentity && configuredHost && s_levelComplete)
		{
			if (coopEndMissionForRoster())
			{
				dedicatedLobbyHeld = coopDedicated;
				return true;
			}
		}		return (session->restartingMission() && session->missionGeneration() != loadedGeneration) ||
			session->mission() > activeMission || coopCampaignEnding() ||
			(configuredHost && s_levelComplete && (session->advanceMission() || session->finishCampaign()));
	}

	bool coopShowsPresentation()
	{
		return session && session->showsPresentation() && !session->waitingToJoinMission();
	}

	bool coopCampaignEnding()
	{
		return session && session->status() == SessionStatus::Finishing;
	}

	s32 coopDifficulty()
	{
		return session ? session->difficulty() : 1;
	}

	bool coopPollPresentation(Presentation& step)
	{
		if (!session)
		{
			return false;
		}
		readEvents();
		if (coopDedicated && !networkFailed)
			pollDedicatedAdmin();
		step = session->presentation();
		if (feedbackFixture && !configuredHost)
		{
			if (briefingFixtureMouseDown)
			{
				TFE_Input::setMouseButtonUp(MBUTTON_LEFT);
				briefingFixtureMouseDown = false;
			}
			else if (step == Presentation::Briefing)
			{
				char path[TFE_MAX_PATH];
				TFE_Paths::appendPath(PATH_USER_DOCUMENTS, "CoopFeedbackFixture.txt", path);
				std::ifstream command(path);
				u32 serial = 0;
				std::string action;
				if (command >> serial >> action && serial > feedbackFixtureSerial && action == "briefing-ok")
				{
					feedbackFixtureSerial = serial;
					DisplayInfo display;
					TFE_RenderBackend::getDisplayInfo(&display);
					TFE_Input::setMousePos(display.width * 86 / 100, display.height * 89 / 100);
					TFE_Input::setMouseButtonDown(MBUTTON_LEFT);
					briefingFixtureMouseDown = true;
				}
			}
		}
		return !networkFailed;
	}

	bool coopSetPresentation(Presentation step, s32 skill, u16 film)
	{
		return coopSetPresentation(step, skill, film, PresentationAdvance::Playback);
	}

	bool coopSetPresentation(Presentation step, s32 skill, u16 film, PresentationAdvance advance)
	{
		return session && session->setPresentation(step, u8(skill), film, advance);
	}

	u8 coopPresentationSequence() { return session ? session->presentationSequence() : 0; }
	u16 coopPresentationFilm() { return session ? session->presentationFilm() : 0; }

	void coopVoteToSkip(bool briefingConfirmation)
	{
		if (session)
			session->voteToSkip(briefingConfirmation);
	}

	bool coopLocalPresentationVote()
	{
		return session && session->localSlot() < MaxPlayers && (session->skipVotes() & playerBit(session->localSlot()));
	}

	void coopSkipTally(s32& voted, s32& connected)
	{
		voted = connected = 0;
		const u8 roster = session ? u8(session->membership()) : 0;
		const u8 votes = session ? session->skipVotes() : 0;
		for (u8 bit = 1; bit; bit <<= 1)
		{
			connected += (roster & bit) != 0;
			voted += (votes & bit) != 0;
		}
	}

	void coopPresentationSeen()
	{
		if (session)
			session->presentationSeen();
	}

	void coopPresentationFinished()
	{
		if (session)
			session->presentationSeen(true);
	}

	bool coopAllPresentationFinished()
	{
		return session && session->presentationFinished();
	}

	PresentationAdvance coopPresentationAdvance()
	{
		return session ? session->presentationAdvance() : PresentationAdvance::Playback;
	}

	bool coopPresentationProbe()
	{
		return presentationProbe;
	}

	bool coopCheckpointSettings(LobbySettings& settings, std::string& hostName, std::string& error,
		std::vector<std::string>* savedPlayers)
	{
		pendingCheckpoint.reset();
		Compatibility identity;
		if (!fingerprint(identity))
		{
			error = "Could not verify the four classic game archives for this checkpoint.";
			return false;
		}
		CoopCheckpoint saved;
		if (!coopReadCheckpoint(identity, saved, error))
			return false;
		settings = saved.settings;
		hostName = saved.players[0].name;
		if (savedPlayers)
		{
			savedPlayers->clear();
			for (const auto& player : saved.players)
			{
				if (!player.name.empty())
					savedPlayers->push_back(player.name);
			}
		}
		checkpointIdentity = identity;
		pendingCheckpoint = std::move(saved);
		return true;
	}

	bool coopPrepareCheckpointResume(std::string& error)
	{
		if (!configuredHost || !session || !session->manualLobby() || session->status() != SessionStatus::Lobby)
		{
			error = "Only a host can resume from a multiplayer lobby.";
			return false;
		}
		if (!pendingCheckpoint)
		{
			LobbySettings settings;
			std::string hostName;
			if (!coopCheckpointSettings(settings, hostName, error))
				return false;
		}
		const auto& saved = *pendingCheckpoint;
		const auto& setup = session->lobbySettings();
		const PlayerInfo* hostInventory = coopSavedPlayerInventory(saved, session->lobbyPlayer(0).name, true);
		if (setup.mission != saved.settings.mission || !hostInventory)
		{
			error = "Use the checkpoint's mission and original host name to resume.";
			return false;
		}

		carriedInventory.fill(std::nullopt);
		carriedLives.fill(std::nullopt);
		carriedInventory[0] = *hostInventory;
		for (u8 slot = 1; slot < MaxCampaignPlayers; ++slot)
		{
			if (!(session->membership() & playerBit(slot)))
				continue;
			if (const PlayerInfo* inventory = coopSavedPlayerInventory(saved, session->lobbyPlayer(slot).name, false))
				carriedInventory[slot] = *inventory;
		}
		return true;
	}

	bool coopSaveCampaignCheckpoint(std::string& error)
	{
		if (coopDeathmatch() || !configuredHost || !session || !session->manualLobby() || !missionLoaded ||
			session->status() != SessionStatus::Running || !entryCheckpoint || !checkpointIdentity ||
			entryCheckpoint->settings.mission != activeMission)
		{
			error = "No host mission-entry checkpoint is available in this session.";
			return false;
		}
		if (!coopWriteCheckpoint(*checkpointIdentity, *entryCheckpoint, error))
			return false;
		TFE_System::logWrite(LOG_MSG, "Coop", "Saved mission-entry checkpoint mission=%d", activeMission);
		return true;
	}

	static void captureCheckpointEntry()
	{
		entryCheckpoint.reset();
		pendingCheckpoint.reset();
		if (coopDeathmatch() || !configuredHost || !session->manualLobby())
			return;
		if (!checkpointIdentity)
		{
			Compatibility identity;
			if (!fingerprint(identity))
				return;
			checkpointIdentity = identity;
		}

		entryCheckpoint.emplace();
		auto& entry = *entryCheckpoint;
		entry.settings = session->lobbySettings();
		entry.settings.mission = session->mission();
		entry.settings.difficulty = session->difficulty();
		entry.settings.showPresentation = session->showsPresentation();
		for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
		{
			if (!(session->membership() & playerBit(slot)) && !carriedInventory[slot])
				continue;
			entry.players[slot] = {session->lobbyPlayer(slot).name,
				carriedInventory[slot].value_or(player_startingInventory())};
		}
	}

	bool coopRestoreHostInventory()
	{
		if (!session)
		{
			return false;
		}
		captureCheckpointEntry();
		if (limitedCampaignLives() && session->startingFreshMission())
			s_lifeCount = InitialCampaignLives;
		if (configuredHost && !coopDeathmatch())
		{
			missionEntryInventory.fill(std::nullopt);
			for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
				if (session->membership() & playerBit(slot))
					missionEntryInventory[slot] = carriedInventory[slot].value_or(player_startingInventory());
			if (session->restartingMission())
				s_lifeCount = 3;
		}
		if (coopDedicated)
			return false;
		s_playerInfo = configuredHost && carriedInventory[0] ? *carriedInventory[0] : player_startingInventory();
		if (configuredHost && jabbaProbe && !carriedInventory[0])
		{
			s_playerInfo.ammoEnergy = 82;
		}
		carriedInventory[0].reset();
		s_playerInfo.newWeapon = -1;
		weapon_setNext(s_playerInfo.curWeapon);
		return true;
	}

	bool coopWorldCheckpointSettings(LobbySettings& settings, std::string& hostName,
		std::vector<std::string>& seats, u16& port, std::string& error)
	{
		CoopWorldCheckpoint checkpoint;
		if (!coopReadWorldCheckpointProbe(checkpoint, error))
			return false;
		settings = checkpoint.party.settings;
		port = checkpoint.party.port;
		hostName = checkpoint.party.players[0]->name;
		seats.clear();
		for (u8 slot = 1; slot < MaxCampaignPlayers; ++slot)
		{
			if (const auto& player = checkpoint.party.players[slot])
				seats.push_back(player->name);
		}
		return true;
	}

	bool coopPrepareWorldCheckpointResume(std::string& error)
	{
		if (!configuredHost || !session || !session->manualLobby() || !session->canStartLobby())
		{
			error = "Open a host lobby and wait for the saved guests to ready up.";
			return false;
		}
		if (!pendingWorldRestore)
		{
			error = "Open the world checkpoint from the Multiplayer menu again.";
			return false;
		}
		const auto& checkpoint = *pendingWorldRestore;
		const auto& setup = session->lobbySettings();
		const auto& saved = checkpoint.party.settings;
		if (setup.mission != saved.mission || setup.difficulty != saved.difficulty || setup.capacity != saved.capacity ||
			setup.resourceMode != saved.resourceMode || setup.allowCheats != saved.allowCheats ||
			setup.friendlyFire != saved.friendlyFire || setup.allowRecovery != saved.allowRecovery ||
			setup.showPresentation != saved.showPresentation || setup.allowRunningJoins != saved.allowRunningJoins ||
			setup.lives != saved.lives || setup.deathRespawn != saved.deathRespawn)
		{
			error = "The checkpoint changed after the lobby opened. Return to Multiplayer and open it again.";
			return false;
		}
		for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
		{
			const auto& seat = checkpoint.party.players[slot];
			if (bool(seat) != bool(session->membership() & playerBit(slot)) ||
				(seat && seat->name != session->lobbyPlayer(slot).name))
			{
				error = checkpoint.party.port ? "Wait for the saved party to use Rejoin Last Session." :
					"Have the saved party join with their saved names in the original slot order.";
				return false;
			}
		}
		return true;
	}

	bool coopRequestWorldCheckpointSave(std::string& error)
	{
		if (coopDeathmatch() || !configuredHost || !session || !missionLoaded || session->status() != SessionStatus::Running)
		{
			error = "A running host mission is required to save world progress.";
			return false;
		}
		if (!session->membership())
		{
			error = "Connect the saved party before saving the world.";
			return false;
		}
		for (u8 slot = coopDedicated ? 0 : 1; slot < MaxCampaignPlayers; ++slot)
		{
			if (((session->membership() & playerBit(slot)) && !players[slot].body) ||
				(session->reservedSlots() & playerBit(slot)))
			{
				error = "Wait for the full party to reconnect and finish loading before saving.";
				return false;
			}
		}
		worldCheckpointRequest = WorldSaveRequest::Manual;
		return true;
	}

	bool coopTakeWorldCheckpointSave()
	{
		worldCheckpointCapture = std::exchange(worldCheckpointRequest, WorldSaveRequest::None);
		return worldCheckpointCapture != WorldSaveRequest::None;
	}

	void coopSetWorldCheckpointNotice(std::string notice)
	{
		worldCheckpointNotice = std::move(notice);
	}

	std::string coopTakeWorldCheckpointNotice()
	{
		return std::exchange(worldCheckpointNotice, {});
	}

	const CoopWorldCheckpoint* coopTakeWorldCheckpointRestoreProbe()
	{
		if (!worldCheckpointPrimed || worldCheckpointApplying || !pendingWorldRestore)
			return nullptr;
		worldCheckpointApplying = true;
		return &*pendingWorldRestore;
	}

	bool coopTakeWorldCheckpointInspectProbe()
	{
		return std::exchange(worldCheckpointInspectProbe, false);
	}

	bool coopTakeWorldCheckpointCaptureProbe()
	{
		if (!worldCheckpointCaptureProbe || !missionLoaded || !configuredHost || !session ||
			session->status() != SessionStatus::Running || !probeWorldSent || (activeMission == 1 && !s_playerInfo.itemPlans) ||
			Clock::now() - missionStart < std::chrono::milliseconds(2850))
			return false;
		return std::exchange(worldCheckpointCaptureProbe, false);
	}

	bool coopReadWorldCheckpointProbe(CoopWorldCheckpoint& checkpoint, std::string& error)
	{
		Compatibility identity;
		if (fingerprint(identity))
			return coopReadWorldCheckpoint(identity, checkpoint, error);
		error = "Could not verify the four classic game archives.";
		return false;
	}

	bool coopWriteWorldCheckpointProbe(const void* state, size_t size, std::string& error)
	{
		const bool emptyServerSave = std::exchange(worldCheckpointCapture, WorldSaveRequest::None) ==
			WorldSaveRequest::LastDeparture;
		const auto reserved = emptyServerSave ? session->reservedSlots() : PlayerMask{};
		Compatibility identity;
		if (!fingerprint(identity))
		{
			error = "Could not verify the four classic game archives.";
			return false;
		}
		CoopWorldParty party;
		party.settings = session->lobbySettings();
		party.settings.mission = activeMission;
		party.settings.difficulty = session->difficulty();
		party.settings.showPresentation = session->showsPresentation();
		party.port = session->boundPort();
		party.dedicated = coopDedicated;
		for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
		{
			auto& runtime = players[slot];
			const bool remote = slot || coopDedicated;
			const auto* body = remote ? runtime.body : s_playerObject;
			const auto& detached = detachedPlayers[slot];
			const bool departed = (reserved & playerBit(slot)) && detached.has_value();
			if (!departed && (!body || !body->sector))
			{
				if (reserved & playerBit(slot))
				{
					error = "A reserved player had no captured native avatar. The previous checkpoint was retained.";
					return false;
				}
				continue;
			}
			auto& player = party.players[slot].emplace();
			player.name = session->lobbyPlayer(slot).name;
			player.character = session->lobbyPlayer(slot).character;
			player.assignedCharacter = player.character == Character::Auto ?
				session->lobbyPlayer(slot).assignedCharacter : Character::Auto;
			player.uniform = session->lobbyPlayer(slot).uniform;
			if (player.name.empty() && !session->manualLobby())
				player.name = slot ? "Guest " + std::to_string(slot) : "Host";
			if (remote && !session->savedSeat(slot, party.seats[slot]))
			{
				error = "Could not capture a protected identity for every saved guest.";
				return false;
			}
			player.entryInventory = missionEntryInventory[slot];
			if (departed)
			{
				player.nativeObject = CoopWorldPlayer::DetachedObject;
				player.inventory = detached->inventory;
				player.state = detached->pose;
				player.invincibleUntil = detached->equipment.invincibleUntil;
				player.superchargeUntil = detached->equipment.superchargeUntil;
				player.reviveTick = detached->reviveTick;
				player.confiscated = detached->confiscatedInventory;
			}
			else
			{
				player.nativeObject = body->serializeIndex;
				auto& inventory = remote ? runtime.inventory : s_playerInfo;
				player.inventory = inventory;
				vec3_fixed velocity = runtime.velocity;
				if (!remote)
					player_getVelocity(&velocity);
				player.state = capturePlayer(slot, body, inventory, velocity, velocity.x || velocity.z,
					remote ? runtime.crouched : body->worldHeight < CrouchHeight + HALF_16);
				player.invincibleUntil = runtime.equipment.invincibleUntil;
				player.superchargeUntil = runtime.equipment.superchargeUntil;
				player.reviveTick = runtime.reviveTick;
				player.confiscated = runtime.confiscatedInventory;
			}
		}
		if (!coopWriteWorldCheckpoint(identity, party, state, size, error))
			return false;
		if (emptyServerSave)
			TFE_System::logWrite(LOG_MSG, "Coop", "Dedicated checkpoint saved after final human departure mission=%d", activeMission);
		for (const auto& player : party.players)
		{
			if (player)
				coopDescribeWorldCheckpointPlayer("captured", *player);
		}
		return true;
	}

	bool coopMissionTransitioning()
	{
		return session && (session->status() == SessionStatus::Transitioning || session->status() == SessionStatus::Failing);
	}

	void coopObserveDrawnPlayers()
	{
		if (!automaticProbe || !missionLoaded)
		{
			return;
		}
		coopObserveObjectsDrawn(objectProbe);
		for (u8 slot = 0; slot < MaxPlayers; ++slot)
		{
			Player& player = players[slot];
			const bool sprite = player.body && player.body->type == OBJ_TYPE_SPRITE;
			const s32 pose = sprite ? player.body->anim * 32 + player.body->frame : -1;
			if (!player.body || (sprite ? player.avatarDrawPose == pose : player.drawn))
			{
				continue;
			}
			for (s32 i = 0; i < s_drawnObjCount; ++i)
			{
				if (s_drawnObj[i] == player.body)
				{
					player.drawn = true;
					if (sprite)
					{
						player.avatarDrawPose = pose;
						TFE_System::logWrite(LOG_MSG, "Coop", "Native directional avatar drawn slot=%d anim=%d frame=%d",
							slot, player.body->anim, player.body->frame);
					}
					else
					{
						TFE_System::logWrite(LOG_MSG, "Coop", "Native 3D marker drawn slot=%d", slot);
					}
					break;
				}
			}
		}
	}

	void coopPrepareAvatarArtwork()
	{
		if (!session)
			return;
		// The pack supplies visuals only. The native WAX supplies the state
		// clock, stable scale and fallback for individual frames.
		if (session)
		{
			const auto before = TFE_Sprite_Jedi::getWaxList(POOL_LEVEL).size();
			playerWax = TFE_Sprite_Jedi::getWax("COMMANDO.WAX", POOL_LEVEL);
			if (competitive(session->lobbySettings().mode))
			{
				imperialWax = TFE_Sprite_Jedi::getWax("STORMFIN.WAX", POOL_LEVEL);
				officerWax = TFE_Sprite_Jedi::getWax("OFFCFIN.WAX", POOL_LEVEL);
			}
			if (playerWax)
			{
				const bool prepared = TFE_Sprite_Jedi::prepareCoopAvatarDirections(playerWax, !competitive(session->lobbySettings().mode));
				if (prepared || before != TFE_Sprite_Jedi::getWaxList(POOL_LEVEL).size())
					render_setResolution(true);
			}
			else
				TFE_System::logWrite(LOG_WARNING, "Coop", "Native commando avatar unavailable. Using the cooperative marker.");
		}
	}

	static bool bindRestoredParty(const CoopWorldParty& party)
	{
		for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
		{
			const auto& saved = party.players[slot];
			if (bool(saved) != bool(session->membership() & playerBit(slot)))
				return false;
			if (!saved)
				continue;
			const auto& pose = saved->state;
			const bool detached = saved->nativeObject == CoopWorldPlayer::DetachedObject;
			SecObject* body = nullptr;
			if (detached)
			{
				if (!coopDedicated)
					return false;
				const char* placement = "checkpoint-detached";
				const auto spot = findReconnectPosition(pose, placement, false);
				if (!spot.sector)
					return false;
				body = makeBody(spot.sector, spot.position, slot);
				if (!body)
					return false;
				body->yaw = spot.yaw;
				body->pitch = pose.pitch;
				body->worldHeight = bounded(pose.bodyHeight, 0, StandHeight);
				if (!(pose.flags & Alive))
				{
					body->worldWidth = 0;
					body->flags &= ~OBJ_FLAG_MOVABLE;
					body->roll = 4096;
				}
				obj3d_computeTransform(body);
				logPlacement(placement, slot, {pose.x, pose.y, pose.z}, pose.sector, body, 0, 0);
			}
			else
			{
				body = objData_getObjectBySerializationId(saved->nativeObject);
				if (!body || !body->sector || body->sector->index != pose.sector || body->posWS.x != pose.x ||
					body->posWS.y != pose.y || body->posWS.z != pose.z || (!coopDedicated && !slot && body != s_playerObject))
					return false;
			}
			missionEntryInventory[slot] = saved->entryInventory.value_or(player_startingInventory());
			if (!coopDedicated && !slot)
				continue; // Native serialization restores the host's controller and equipment.
			if (!detached && saved->character == Character::Jan)
			{
				const auto height = body->worldHeight;
				const auto width = body->worldWidth;
				applyAvatarArt(body, slot);
				body->worldHeight = height;
				body->worldWidth = width;
				obj3d_computeTransform(body);
			}
			auto& player = players[slot];
			player.body = body;
			player.spawnedOnce = true;
			player.inventory = saved->inventory;
			player.confiscatedInventory = saved->confiscated;
			player.equipment.battery = pose.battery;
			player.equipment.lives = pose.lives;
			player.equipment.invincibleUntil = saved->invincibleUntil;
			player.equipment.superchargeUntil = saved->superchargeUntil;
			player.equipment.headlamp = (pose.flags & HeadlampOn) != 0;
			player.equipment.goggles = (pose.flags & GogglesOn) != 0;
			player.equipment.mask = (pose.flags & GasmaskOn) != 0;
			player.equipment.wearingCleats = (pose.flags & CleatsOn) != 0;
			player.reviveTick = saved->reviveTick;
			player.velocity = {pose.velocityX, pose.velocityY, pose.velocityZ};
			player.momentum = {pose.momentumX, pose.momentumZ};
			player.surfaceVelocity = {pose.surfaceX, pose.surfaceZ};
			player.floor = pose.supportFloor;
			player.grounded = (pose.flags & Grounded) != 0;
			player.jumped = pose.jumpHeld;
			player.crouched = (pose.flags & Crouched) != 0;
			if (detached && (body->sector->index != pose.sector || body->posWS.x != pose.x ||
				body->posWS.y != pose.y || body->posWS.z != pose.z))
			{
				fixed16_16 ceiling;
				sector_getObjFloorAndCeilHeight(body->sector, body->posWS.y, &player.floor, &ceiling);
				player.grounded = body->posWS.y >= player.floor;
				player.velocity = {};
				player.momentum = {};
				player.surfaceVelocity = {};
			}
		}
		return true;
	}

	const char* coopMissionGeometry(const char* campaignLevel)
	{
		if (session && customMapIdentity)
		{
			std::optional<CustomMapDigest> current;
			if (!readCustomMap(current) || current != customMapIdentity)
			{
				TFE_System::logWrite(LOG_ERROR, "Coop", "The custom map differs from the version negotiated in the lobby.");
				return nullptr;
			}
			for (const auto* filename : CustomMapFiles)
			{
				char path[TFE_MAX_PATH];
				customMapPath(filename, path);
				TFE_Paths::addSingleFilePath(filename, path);
			}
			TFE_System::logWrite(LOG_MSG, "Coop", "Loading native custom map %s", CustomMapName);
			return CustomMapName;
		}
		if (!captureThePlans())
			return campaignLevel;
		const bool complex = session->mission() == 2;
		const char* geometry = complex ? "COOPDC" : "COOPCTP";
		for (const char* suffix : {".LEV", ".O", ".INF", ".GOL"})
		{
			char fullPath[TFE_MAX_PATH];
			const auto filename = std::string(geometry) + suffix;
			const auto relative = std::string("ExternalData/CoopArena/") +
				(complex ? "ImperialDataComplex/" : "") + filename;
			TFE_Paths::appendPath(PATH_PROGRAM, relative.c_str(), fullPath);
			TFE_Paths::addSingleFilePath(filename.c_str(), fullPath);
		}
		return geometry;
	}

	bool coopLoadMission(s32 mission)
	{
		if (!session)
		{
			return true;
		}
		auto* marker = coopDedicated ? dedicatedMarker : s_playerObject;
		if (mission != session->mission() || (!worldCheckpointApplying && (!marker || !marker->sector)) ||
			s_levelState.sectorCount >= 65535)
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Native mission/spawn does not match the negotiated session");
			return false;
		}
        if (configuredHost && session->lobbySettings().randomizeSecurityCodes &&
            (mission == 4 || mission == 6) && !customMapIdentity &&
            (!pendingWorldRestore || worldCheckpointApplying))
        {
            securityCodesReady = inf_prepareSecurityCodes(mission, worldCheckpointApplying, securityCodes);
            if (!securityCodesReady)
            {
                TFE_System::logWrite(LOG_ERROR, "Coop", "The native security panels could not be initialized");
                return false;
            }
        }
        if (pendingWorldRestore && !worldCheckpointApplying)
        {
			// Capture the same authored geometry the guests will load.
			coopWorldLoad(true);
			restoreGeometryBaseline = coopWorldSnapshot();
			coopWorldClear();
			for (u32 i = 0; i < s_levelState.sectorCount; ++i)
				restorePlaneBaseline.push_back(captureSector(i));
			startingPosition = marker->posWS;
			startingYaw = marker->yaw;
			restoreEntranceSector = marker->sector->index;
			if (coopDedicated)
			{
				freeObject(marker);
				dedicatedMarker = nullptr;
			}
			worldCheckpointPrimed = true;
			return true;
		}
		char path[TFE_MAX_PATH];
		TFE_Paths::appendPath(PATH_PROGRAM, "CoopPlayer.3do", path);
		TFE_Paths::addSingleFilePath("CoopPlayer.3do", path);
		playerModel = TFE_Model_Jedi::get("CoopPlayer.3do");
		if (!playerModel)
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Missing the independently authored CoopPlayer.3do marker");
			return false;
		}
		lastKeyNotice = {};
		if (configuredHost && limitedCampaignLives() && session->startingFreshMission())
		{
			carriedLives.fill(std::nullopt);
			for (auto& player : players)
				player.equipment.lives = InitialCampaignLives;
		}
		dedicatedOpeningPlacement = coopDedicated && !worldCheckpointApplying && !coopDeathmatch();
		dedicatedOpeningDrop = UnassignedSlot;
		if (worldCheckpointApplying)
		{
			if (restoreEntranceSector < 0 || restoreEntranceSector >= s_levelState.sectorCount || !pendingWorldRestore)
				return false;
			startingSector = &s_levelState.sectors[restoreEntranceSector];
			if (!bindRestoredParty(pendingWorldRestore->party))
				return false;
		}
		else
		{
			startingPosition = marker->posWS;
			startingSector = marker->sector;
			startingYaw = marker->yaw;
			if (coopDedicated)
			{
				freeObject(marker);
				dedicatedMarker = nullptr;
			}
		}
		if (configuredHost)
		{
			weapon_traceCoopStart();
			publishedSectors.reserve(s_levelState.sectorCount);
			for (s32 i = 0; i < s_levelState.sectorCount; ++i)
			{
				auto initial = captureSector(i);
				initial.surfaceMotion = {};
				publishedSectors.push_back(initial);
			}
		}
		replicaSurfaceMotion.resize(s_levelState.sectorCount);
		missionStart = Clock::now();
		nextPacket = missionStart;
		nextPerfSample = missionStart + std::chrono::seconds(1);
		diagnosticInputs = {};
		diagnosticAcknowledged = diagnosticProjectiles = diagnosticProjectileUpdates = 0;
		diagnosticAckMs = -1;
		lastProbeFrame = {};
		publishedCampaignSecrets = -1;
		if (!worldCheckpointApplying)
		{
			s_secretsFound = 0;
			level_updateSecretPercent();
		}
		probeFrameTime = probeFrameMax = 0;
		probeFrameCount = 0;
		const CoopInteractionKind missionProbe = coopIsTalayProbe(interactionProbe) && mission != 2 ?
			CoopInteractionKind::None : interactionProbe;
		if (coopDeathmatch() && !captureThePlans())
			inf_holdCompetitiveKeyDoorsOpen();
		coopWorldLoad(configuredHost, worldProbe || missionProbe == CoopInteractionKind::SlidingDoor, feedbackTrace);
		coopConfigureActorProbe(actorProbe, mission, directionProbeTarget.c_str(), directionProbeDiagonal);
		const bool competitive = coopDeathmatch();
		if (competitive)
		{
			const bool capture = captureThePlans();
			dedicatedMatchEnded = {};
			deathmatch.begin(session->lobbySettings().deathmatch, session->teams(), capture);
			neutralPlans = {};
			plansClock = 0;
			plansObject = nullptr;
			if (capture)
			{
				const auto* rebels = message_getAddress("Rebel_Base");
				const auto* imperials = message_getAddress("Imperial_Base");
				const auto* objective = message_getAddress("Neutral_Plans");
				if (!rebels || !imperials || !objective || !rebels->sector || !imperials->sector || !objective->sector)
					return false;
				rebelBase = rebels->sector;
				imperialBase = imperials->sector;
				plansCenter = objective->sector;
				TFE_System::logWrite(LOG_MSG, "Coop", "Plans arena mission=%d sectors=%d rebels=%d imperials=%d neutral=%d",
					mission, s_levelState.sectorCount, rebelBase->index, imperialBase->index, plansCenter->index);
				plansCues = {sound_load("key.voc", SOUND_PRIORITY_MED5), sound_load("complete.voc", SOUND_PRIORITY_HIGH5),
					sound_load("bonus.voc", SOUND_PRIORITY_HIGH4), sound_load("locked-1.voc", SOUND_PRIORITY_HIGH4)};
				neutralPlans.begin(session->lobbySettings().deathmatch.plansReturnSeconds);
				plansWax = TFE_Sprite_Jedi::getWax("IDPLANS.WAX", POOL_LEVEL);
			}
			replicaDeathmatch = competitiveScore();
			deathmatchStart = {};
			pickup_prepareDeathmatchArena(!capture && configuredHost);
			if (!capture && configuredHost && !prepareCompetitiveSpawns())
				return false;
		}
		if (!worldCheckpointApplying)
			coopObjectsBegin(configuredHost);
		if (captureThePlans() && configuredHost && !centerPlans())
			return false;
		const auto resources = session->lobbySettings().resourceMode;
		if (configuredHost && !worldCheckpointApplying)
		{
			pickup_beginCoopSupply(resources, u8(session->membership()), resourceAudit, competitive);
			if (competitive)
				prepareCompetitiveSupplies(captureThePlans());
		}
		TFE_System::logWrite(LOG_MSG, "Coop", "Cooperative resources mode=%u roster=%u",
			unsigned(resources), unsigned(session->membership()));
		if (!coopInteractionProbeBegin(missionProbe, configuredHost))
		{
			return false;
		}
		if (pickupProbe && ((weaponPickupProbe && !coopPickupProbeBegin(ITEM_RIFLE, -1)) ||
			(redKeyProbe && !coopPickupProbeBegin(ITEM_RED_KEY, -1)) ||
			(lifePickupProbe && !coopPickupProbeBegin(ITEM_LIFE, -1)) ||
			(mission == 1 && !coopPickupProbeBegin()) ||
			(jabbaProbe && mission == 10 && !coopPickupProbeBegin(ITEM_PILE, 6))))
		{
			return false;
		}
		confiscateNewPlayers = configuredHost && s_playerInvSaved != nullptr;
		if (jabbaProbe && configuredHost)
		{
			TFE_System::logWrite(LOG_MSG, "Coop", "Inventory probe confiscated slot=0 weapon=%d energy=%d pistol=%d",
				s_playerInfo.curWeapon, s_playerInfo.ammoEnergy, s_playerInfo.itemPistol != 0);
		}
		activeMission = mission;
		loadedGeneration = session->missionGeneration();
		retryAt.reset();
		spectatorSlot = UnassignedSlot;
		missionLoaded = true;
		if (competitive && configuredHost && !coopDedicated)
		{
			if (!coopPlaceHostForRespawn())
				return false;
			player_syncCoopPlacement();
		}
		if (remoteLampProbe && configuredHost)
		{
			preCheatAi = s_aiActive;
			s_aiActive = JFALSE;
		}
		if (worldCheckpointApplying)
		{
			// The restored avatars are now discoverable via coopPlayerSlot.
			coopObjectsBegin(configuredHost);
			std::vector<SectorState> planes;
			std::vector<WorldState> geometry;
			std::vector<PlayerState> poses;
			if (restorePlaneBaseline.size() != s_levelState.sectorCount ||
				!coopWorldRestoreDelta(restoreGeometryBaseline, geometry))
				return false;
			for (u32 index = 0; index < s_levelState.sectorCount; ++index)
			{
				const auto after = captureSector(index);
				const auto& before = restorePlaneBaseline[index];
				if (after.floor != before.floor || after.ceiling != before.ceiling || after.secondHeight != before.secondHeight ||
					after.ambient != before.ambient || after.surfaceMotion != before.surfaceMotion)
					planes.push_back(after);
			}
			for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
			{
				if (const auto& saved = pendingWorldRestore->party.players[slot])
				{
					auto pose = saved->state;
					if (saved->nativeObject == CoopWorldPlayer::DetachedObject)
					{
						auto& restored = players[slot];
						pose = capturePlayer(slot, restored.body, restored.inventory, restored.velocity,
							restored.velocity.x || restored.velocity.z, restored.crouched);
					}
					pose.tick = pose.inputAck = pose.sceneTick = pose.shotSequence = 0;
					pose.flags &= ~(Firing | InPain | RecentShot);
					captureWeaponInventory(pose, saved->inventory);
					poses.push_back(pose);
				}
			}
			const auto objects = coopObjectsRestoreSnapshot();
			if (!session->stageMissionRestore(planes, geometry, objects, poses, pickup_getCoopPartyFlags()))
				return false;
			TFE_System::logWrite(LOG_MSG, "Coop", "World checkpoint staged planes=%u geometry=%u objects=%u players=%u",
				unsigned(planes.size()), unsigned(geometry.size()), unsigned(objects.size()), unsigned(poses.size()));
			worldCheckpointRestoreProbe = worldCheckpointPrimed = worldCheckpointApplying = false;
			pendingWorldRestore.reset();
			restoreGeometryBaseline.clear();
			restorePlaneBaseline.clear();
		}
		if (!session->missionReady())
		{
			TFE_System::logWrite(LOG_ERROR, "Coop", "Could not confirm native mission %d ready", mission);
			return false;
		}
		if (!configuredHost && !session->waitingToJoinMission())
		{
			RejoinTicket ticket;
			if (session->rejoinTicket(ticket) && !coopWriteRejoinTicket(ticket))
				TFE_System::logWrite(LOG_WARNING, "Coop", "Could not store the private last-session credential");
		}
		TFE_System::logWrite(LOG_MSG, "Coop", "Native mission ready index=%d sector=%d", mission, startingSector->index);
		return true;
	}

	bool coopMissionFrame(fixed16_16 delta, bool allowInput)
	{
		if (!session)
		{
			return true;
		}
		readEvents();
		pollDedicatedAdmin();
		if (!missionLoaded || networkFailed || session->mission() != activeMission ||
			session->missionGeneration() != loadedGeneration || coopCampaignEnding())
		{
			return false;
		}
		const auto now = Clock::now();
		if (coopMissionFailed())
		{
			lastProbeFrame = {};
			if (configuredHost && retryAt && now >= *retryAt && session->restartFailedMission())
				return false;
			return true;
		}
		if (configuredHost && !s_levelComplete && session->status() == SessionStatus::Running && allCampaignLivesExhausted() &&
			session->failMission())
		{
			retryAt = now + std::chrono::seconds(4);
			rally = {};
			rallyActive = false;
			rallyDeadline.reset();
			TFE_System::logWrite(LOG_MSG, "Coop", "MISSION FAILED mission=%d generation=%u", activeMission, loadedGeneration);
			return true;
		}
		if (coopMissionTransitioning() || session->status() == SessionStatus::Reconnecting)
		{
			lastProbeFrame = {};
			if (!configuredHost && session->localSlot() < MaxPlayers)
			{
				presentLocalMovement(players[session->localSlot()], now, 0);
			}
			return true;
		}
		// Match simulation stops at the result, while the local mixer finishes the score cue.
		if (plansVerdictPending && !plansAudioPlaying())
		{
			plansVerdictPending = false;
			TFE_System::logWrite(LOG_MSG, "Coop", "Plans final score cue inactive slot=%u", unsigned(session->localSlot()));
			announcePlansVerdict(replicaDeathmatch);
		}
		if (coopDeathmatchFinished())
		{
			if (coopDedicated)
			{
				if (dedicatedMatchEnded == Clock::time_point{})
					dedicatedMatchEnded = now;
				auto& settings = coopDedicatedSettings;
				if (now - dedicatedMatchEnded >= std::chrono::seconds(settings.intermission))
				{
					const u8 next = settings.rotation.empty() ? session->mission() : settings.rotation[dedicatedRotationNext];
					settings.lobby.mission = next;
					if (!settings.rotation.empty())
						dedicatedRotationNext = (dedicatedRotationNext + 1) % settings.rotation.size();
					if (!session->restartCompetitiveMatch(next, settings.lobby.competitiveCrouchAnimations))
						coopDedicatedRestart = true;
				}
			}
			return true;
		}
		if (coopDedicated && coopDeathmatch() && !coopDedicatedSettings.botOnly &&
			!(session->membership() & ~session->bots()) && !session->reservedSlots())
			coopDedicatedRestart = true;
		if (configuredHost && coopDeathmatch())
		{
			if (deathmatchStart == Clock::time_point{})
			{
				deathmatchStart = now;
				publishCompetitiveScore();
			}
			plansClock = u32(std::chrono::duration_cast<std::chrono::seconds>(now - deathmatchStart).count());
			const bool timeChanged = deathmatch.time(plansClock, session->membership());
			if (timeChanged && deathmatch.score().finished)
				TFE_System::logWrite(LOG_MSG, "Coop", "Deathmatch time limit winners=%u", unsigned(deathmatch.score().winners));
			const bool plansChanged = captureThePlans() && !deathmatch.score().finished && updatePlans();
			if (timeChanged || plansChanged)
				publishCompetitiveScore();
		}
		if (automaticProbe || motionTrace || TFE_System::multiplayerDiagnosticLogActive())
		{
			if (lastProbeFrame != Clock::time_point{})
			{
				const auto frameTime = std::chrono::duration_cast<std::chrono::microseconds>(now - lastProbeFrame).count();
				probeFrameTime += frameTime;
				probeFrameMax = std::max(probeFrameMax, s64(frameTime));
				++probeFrameCount;
			}
			lastProbeFrame = now;
			if (now >= nextPerfSample)
			{
				logPerformance(now);
				nextPerfSample = now + std::chrono::seconds(1);
			}
		}
		if (configuredHost)
		{
			if (!animationStart)
				animationStart = s_curTick;
			animationElapsed = s_curTick - *animationStart;
		}
		else if (players[0].hasSnapshot)
		{
			const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - players[0].receivedAt).count();
			const Tick estimated = players[0].snapshot.sceneTick + Tick(std::max<s64>(0, since) * TICKS_PER_SECOND / 1000);
			animationElapsed = std::max(animationElapsed, estimated);
		}
		std::optional<KeyboardCode> rallyProbeKey;
		if (rallyProbe && rallyActive)
		{
			char path[TFE_MAX_PATH];
			TFE_Paths::appendPath(PATH_USER_DOCUMENTS, "RallyProbeVote.txt", path);
			std::ifstream command(path);
			u32 serial = 0;
			int yes = 0;
			if (command >> serial >> yes && serial > rallyProbeCommand)
			{
				rallyProbeCommand = serial;
				rallyProbeKey = yes ? KEY_Y : KEY_N;
				TFE_Input::setKeyDown(*rallyProbeKey, false);
			}
		}
		if (allowInput && !TFE_FrontEndUI::coopGamePanelOpen() &&
			(rallyActive ? (rally.voters() & playerBit(session->localSlot())) : agent_mandatoryGoalsComplete()))
		{
			using namespace TFE_Input;
			const auto key = keyPressed(KEY_N) ? KEY_N : KEY_Y;
			if (keyPressed(key) && coopVoteExtraction(key == KEY_Y))
			{
				consumeKeyUntilRelease(key);
				inputMapping_clearKeyBinding(key);
			}
		}
		if (rallyProbeKey)
		{
			TFE_Input::setKeyUp(*rallyProbeKey);
			TFE_Input::clearKeyPressed(*rallyProbeKey);
		}
		texture_updateCoopAnimations(animationElapsed);
		if (sewerProbe && activeMission == 3 && animationElapsed > 0)
		{
			static constexpr u16 sectors[]{266, 267};
			static constexpr u16 walls[]{1, 2};
			for (u8 i = 0; i < 2; ++i)
			{
				if (sectors[i] >= s_levelState.sectorCount || walls[i] >= s_levelState.sectors[sectors[i]].wallCount)
					continue;
				TextureData** sign = s_levelState.sectors[sectors[i]].walls[walls[i]].signTex;
				const auto* frame = sign ? *sign : nullptr;
				if (frame && eyeFrames[i] != frame->frameIdx)
				{
					eyeFrames[i] = frame->frameIdx;
					TFE_System::logWrite(LOG_MSG, "Coop", "Anoat sign sector=%u wall=%u texture=%d frame=%d scene=%u",
						unsigned(sectors[i]), unsigned(walls[i]), frame->animIndex, frame->frameIdx, animationElapsed);
				}
			}
		}
		if (feedbackFixture)
		{
			if (configuredHost && lifeFixtureProtect)
			{
				if (!coopDedicated && !s_playerDying)
					s_invincibility = -2;
				for (u8 slot = coopDedicated ? 0 : 1; slot < MaxCampaignPlayers; ++slot)
					if (coopLivePlayer(slot))
						players[slot].godMode = true;
			}
			char path[TFE_MAX_PATH];
			TFE_Paths::appendPath(PATH_USER_DOCUMENTS, "CoopFeedbackFixture.txt", path);
			std::ifstream file(path);
			u32 serial = 0;
			std::string action;
			if (file >> serial >> action && serial > feedbackFixtureSerial)
			{
				feedbackFixtureSerial = serial;
				if (!coopDeathmatch() && action == "lives-suicide")
				{
					coopRequestSuicide();
				}
				else if (!coopDeathmatch() && action == "lives-state")
				{
					const u8 slot = session->localSlot();
					const bool alive = configuredHost ? coopLivePlayer(slot) != nullptr :
						slot < MaxCampaignPlayers && players[slot].hasSnapshot && (players[slot].snapshot.flags & Alive);
					TFE_System::logWrite(LOG_MSG, "Coop",
						"Campaign lives fixture serial=%u slot=%u mission=%d generation=%u lives=%d alive=%d spectator=%d sector=%d energy=%d",
						serial, unsigned(slot), activeMission, loadedGeneration, s_lifeCount, alive,
						coopSpectating(), s_playerObject && s_playerObject->sector ? s_playerObject->sector->index : -1, s_playerInfo.ammoEnergy);
				}
				else if (configuredHost && !coopDeathmatch() && action == "lives-freeze-enemies")
				{
					if (!preCheatAi) preCheatAi = s_aiActive;
					s_aiActive = JFALSE;
					lifeFixtureProtect = true;
				}
				else if (configuredHost && !coopDeathmatch() && action == "lives-inventory")
				{
					s_playerInfo.ammoEnergy = std::max(0, s_playerInfo.ammoEnergy - 10);
					if (coopLivePlayer(1))
						players[1].inventory.ammoEnergy = std::max(0, players[1].inventory.ammoEnergy - 15);
				}
				else if (configuredHost && !coopDeathmatch() && action == "lives-death")
				{
					unsigned slot;
					if (file >> slot && slot < MaxCampaignPlayers)
					{
						if (auto* body = coopLivePlayer(slot))
						{
							if (slot || coopDedicated)
							{
								players[slot].godMode = false;
								coopDamageRemote(body, FIXED(1000), 0);
							}
							else
								player_coopSuicide();
						}
					}
				}
				else if (configuredHost && activeMission == 5 && action == "gromas-charge")
				{
					const auto* address = message_getAddress("hatred1");
					if (auto* actor = coopLivePlayer(0); actor && address && address->sector && address->sector->wallCount > 3)
					{
						inf_wallSendMessage(&address->sector->walls[3], actor, INF_EVENT_NUDGE_FRONT, MSG_TRIGGER);
						TFE_System::logWrite(LOG_MSG, "Coop", "Gromas probe sent the native charge switch event.");
					}
				}
				else if (action == "automap-probe")
				{
					const u8 viewer = session->localSlot();
					for (u8 peer = 0; peer < MaxPlayers; ++peer)
					{
						if (session->membership() & playerBit(peer))
							TFE_System::logWrite(LOG_MSG, "Coop", "Automap probe serial=%u viewer=%u peer=%u team=%u visible=%d uniform=%d bot=%d",
								serial, unsigned(viewer), unsigned(peer), unsigned(session->lobbyPlayer(peer).team),
								coopAutomapPlayer(peer) != nullptr, coopAutomapUniform(peer), (session->bots() & playerBit(peer)) != 0);
					}
				}
				else if (!configuredHost && action == "automap-appearance")
				{
					session->beginAppearanceSelection();
				}
				else if (!configuredHost && action == "automap-color")
				{
					u32 color = 0;
					if (file >> color && color <= unsigned(UniformColor::Silver))
						session->confirmAppearanceSelection(Character::Kyle, UniformColor(color));
				}
				else if (configuredHost && action == "pickup-native-stage")
				{
					s32 slot, item, health, shields, lives;
					if (file >> slot >> item >> health >> shields >> lives &&
						slot >= 0 && slot < MaxPlayers && item >= 0 && item < ITEM_COUNT &&
						health > 0 && health <= s_healthMax && shields >= 0 && shields <= s_shieldsMax &&
						lives >= 1 && lives <= 9)
					{
						auto* body = coopLivePlayer(slot);
						const bool remote = slot || coopDedicated;
						bool staged = false;
						for (u32 skip = 0; body && !staged && skip < 32; ++skip)
						{
							coopPickupProbeEnd();
							if (!coopPickupProbeBegin(ItemId(item), -1, skip))
								break;
							staged = coopPickupProbePlace(body);
						}
						if (staged)
						{
							stageEnvironmentPlayer(body, body->sector, body->posWS, body->yaw);
							if (remote)
								players[slot].requireInputEpoch = true;
							auto& inventory = remote ? players[slot].inventory : s_playerInfo;
							inventory.health = health;
							inventory.healthFract = 0;
							inventory.shields = shields;
							(remote ? players[slot].equipment.lives : s_lifeCount) = lives;
							if (!preCheatAi)
								preCheatAi = s_aiActive;
							s_aiActive = JFALSE;
						}
						TFE_System::logWrite(LOG_MSG, "Coop", "Pickup native stage serial=%u slot=%d item=%d staged=%d",
							serial, slot, item, staged);
					}
				}
				else if (action == "pickup-native-state")
				{
					s32 slot = session->localSlot();
					if (configuredHost)
						file >> slot;
					if (slot >= 0 && slot < MaxPlayers)
					{
						const bool remote = configuredHost && (slot || coopDedicated);
						const auto& inventory = remote ? players[slot].inventory : s_playerInfo;
						const auto* body = configuredHost ? coopLivePlayer(slot) : s_playerObject;
						TFE_System::logWrite(LOG_MSG, "Coop",
							"Pickup native state serial=%u slot=%d health=%d shields=%d lives=%d hud=%d sector=%d",
							serial, slot, inventory.health, inventory.shields,
							remote ? players[slot].equipment.lives : s_lifeCount, hud_getCurrentMessageId(),
							body && body->sector ? body->sector->index : -1);
					}
				}
				else if (action == "pickup-native-walk")
				{
					int walk = 0;
					if (file >> walk)
					{
						if (walk)
							TFE_Input::setKeyDown(KEY_W, false);
						else
							TFE_Input::setKeyUp(KEY_W);
						TFE_System::logWrite(LOG_MSG, "Coop", "Pickup native walk serial=%u held=%d", serial, walk != 0);
					}
				}
				else if (action == "type")
				{
					std::string text;
					if (file >> text && text.size() <= 15)
						TFE_Input::setBufferedInput(text.c_str());
				}
				else if (action == "inventory" && feedbackTrace)
				{
					PlayerState inventory;
					captureWeaponInventory(inventory, s_playerInfo);
					TFE_System::logWrite(LOG_MSG, "Coop",
						"Inventory fixture serial=%u slot=%u weapon=%d owned=%u pdaFusion=%d ammo=%d,%d,%d,%d,%d,%d,%d",
						serial, unsigned(session->localSlot()), s_playerInfo.curWeapon, unsigned(inventory.ownedWeapons),
						player_hasWeapon(6) != 0, s_playerInfo.ammoEnergy, s_playerInfo.ammoPower,
						s_playerInfo.ammoPlasma, s_playerInfo.ammoDetonator, s_playerInfo.ammoShell,
						s_playerInfo.ammoMine, s_playerInfo.ammoMissile);
				}
				else if (configuredHost && action == "blast")
				{
					s32 victim = -1, owner = -2, effect = -1;
					if (file >> victim >> owner >> effect && victim >= 0 && victim < 2 &&
						owner >= -1 && owner < 2 && effect >= 0 && effect < HEFFECT_COUNT &&
						coopLivePlayer(1) && coopLivePlayer(0))
					{
						if (!blastFixtureSite.sector)
						{
							if (captureThePlans())
							{
								blastFixtureSite = {plansCenter, arenaCenter(plansCenter), 0};
							}
							else if (stageMovementProbe(players[1].body))
							{
								blastFixtureSite = {s_playerObject->sector, s_playerObject->posWS, 0};
								blastFixtureSite.position.z += FIXED(8);
							}
						}
						if (blastFixtureSite.sector)
						{
							// Keep unrelated native actors from firing into the measured lane.
							if (!preCheatAi) preCheatAi = s_aiActive;
							s_aiActive = JFALSE;
							auto* sector = blastFixtureSite.sector;
							const auto origin = blastFixtureSite.position;
							const vec3_fixed target{origin.x, origin.y, origin.z + FIXED(4)};
							const vec3_fixed other{origin.x + FIXED(8), origin.y, origin.z};
							for (s32 slot = 0; slot < 2; ++slot)
							{
								stageEnvironmentPlayer(coopLivePlayer(slot), sector, slot == victim ? target : other, 0);
								auto& info = slot ? players[slot].inventory : s_playerInfo;
								info.health = info.shields = 100;
								info.healthFract = 0;
							}
							s_playerVelX = s_playerVelZ = s_playerUpVel = s_playerUpVel2 = 0;
							spawnHitEffect(HitEffectID(effect), sector, origin, nullptr, owner);
							TFE_System::logWrite(LOG_MSG, "Coop", "Blast fixture serial=%u victim=%d owner=%d effect=%d origin=%d,%d,%d",
								serial, victim, owner, effect, target.x, target.y, target.z);
						}
					}
				}
				else if (configuredHost && action == "blast-sample")
				{
					s32 slot = -1;
					if (file >> slot && slot >= 0 && slot < 2)
					{
						const auto* body = slot ? players[slot].body : s_playerObject;
						const auto& info = slot ? players[slot].inventory : s_playerInfo;
						if (body)
							TFE_System::logWrite(LOG_MSG, "Coop", "Blast sample serial=%u slot=%d health=%d shields=%d pos=%d,%d,%d",
								serial, slot, info.health, info.shields, body->posWS.x, body->posWS.y, body->posWS.z);
					}
				}
				else if (configuredHost && action == "tracking-approach" && activeMission == 7)
				{
					s32 slot = -1;
					const auto* panel = message_getAddress("track_dev");
					auto* approach = panel ? trackingExtractionRoom(panel->sector) : nullptr;
					if (file >> slot && approach)
					{
						if (auto* body = coopLivePlayer(slot))
						{
							stageEnvironmentPlayer(body, approach, {FIXED(-222), approach->floorHeight, FIXED(943)}, 0);
							TFE_System::logWrite(LOG_MSG, "Coop", "Tracking approach slot=%d sector=%d", slot, approach->index);
						}
					}
				}
				else if (configuredHost && action == "tracking" && activeMission == 7)
				{
					s32 slot = -1;
					const auto* tracking = message_getAddress("track_dev");
					if (file >> slot && slot >= 0 && slot < MaxPlayers && tracking && tracking->sector)
					{
						if (auto* body = coopLivePlayer(slot))
						{
							message_sendToSector(tracking->sector, body, INF_EVENT_NUDGE_BACK, MSG_TRIGGER);
							TFE_System::logWrite(LOG_MSG, "Coop", "Tracking fixture serial=%u slot=%d hud=%d",
								serial, slot, hud_getCurrentMessageId());
						}
					}
				}
				else if (configuredHost && rallyProbe && rallyActive && action == "rally-leave")
				{
					s32 slot = -1;
					if (file >> slot)
					{
						if (auto* body = coopLivePlayer(slot))
							stageEnvironmentPlayer(body, startingSector, startingPosition, startingYaw);
					}
				}
				else if (configuredHost && rallyProbe && rallyActive && action == "rally-down")
				{
					s32 slot = 0;
					if (file >> slot && slot > 0 && slot < MaxPlayers)
					{
						if (auto* body = coopLivePlayer(slot))
						{
							coopDamageRemote(body, FIXED(999), 0);
							TFE_System::logWrite(LOG_MSG, "Coop", "Rally probe damage slot=%d health=%d roster=%u",
								slot, players[slot].inventory.health, unsigned(session->membership()));
						}
					}
				}
				else if (configuredHost && action == "checkpoint")
				{
					std::string error;
					if (!coopRequestWorldCheckpointSave(error))
						TFE_System::logWrite(LOG_ERROR, "Coop", "Checkpoint fixture save refused: %s", error.c_str());
				}
				else if (coopDedicated && activeMission == 1 && action == "rooftop-probe" && !dedicatedRooftopProbe)
				{
					const bool accepted = coopBeginExtraction(nullptr, startingSector);
					TFE_System::logWrite(LOG_MSG, "Coop", "Extraction incomplete-goal attempt accepted=%d", accepted);
					auto* body = coopLivePlayer(1);
					if (body && coopPickupProbeBegin() && coopPickupProbePlace(body))
					{
						stageEnvironmentPlayer(body, body->sector, body->posWS, body->yaw);
						dedicatedRooftopProbe = true;
					}
				}
				else if (configuredHost && action == "research")
				{
					std::string operation;
					if (file >> operation)
					{
						auto* actor = coopDedicated ? coopLivePlayer(0) : s_playerObject;
						if (actor)
							infResearchProbeCommand(operation.c_str(), actor);
					}
				}
				else if (configuredHost && captureThePlans() && action == "plans-contest" && plansObject)
				{
					auto* sector = plansObject->sector;
					const auto center = plansObject->posWS;
					if (auto* rebel = coopLivePlayer(0))
						stageEnvironmentPlayer(rebel, sector, {center.x - FIXED(3), center.y, center.z}, 4096);
					u32 contender = 1;
					file >> contender;
					if (contender < MaxPlayers)
						if (auto* imperial = coopLivePlayer(contender))
							stageEnvironmentPlayer(imperial, sector, {center.x + FIXED(3), center.y, center.z}, 12288);
				}
				else if (configuredHost && captureThePlans() && action == "plans-stage")
				{
					u32 slot = MaxPlayers;
					std::string destination;
					if (file >> slot >> destination && slot < MaxPlayers)
					{
						auto* body = coopLivePlayer(s32(slot));
						if (body && destination == "objective" && plansObject)
							stageEnvironmentPlayer(body, plansObject->sector, plansObject->posWS, 0);
						else if (body && (destination == "rebels" || destination == "imperials"))
						{
							const auto home = destination == "rebels" ? Team::Rebels : Team::Imperials;
							stageEnvironmentPlayer(body, deliverySector(home), plansBasePosition(home), 0);
						}
						else if (body && destination == "kill")
						{
							if (slot) coopDamageRemote(body, FIXED(999), 0);
							else player_applyDamage(FIXED(999), 0, JFALSE);
						}
					}
				}
				else if (configuredHost && coopDeathmatch() && feedbackTrace &&
					(action == "bot-route-stage" || action == "bot-explore-stage"))
				{
					u32 slot, origin, yaw;
					s32 destination = -1, x, z;
					const bool explore = action == "bot-explore-stage";
					if (file >> slot >> origin && (explore || bool(file >> destination)) &&
						file >> x >> z >> yaw && slot < MaxPlayers &&
						(session->bots() & playerBit(slot)) && origin < s_levelState.sectorCount &&
						(explore || (destination >= 0 && destination < s_levelState.sectorCount)) && yaw <= YawMask &&
						x >= -32768 && x <= 32767 && z >= -32768 && z <= 32767)
					{
						auto* sector = &s_levelState.sectors[origin];
						const vec3_fixed position{intToFixed16(x), sector->floorHeight, intToFixed16(z)};
						if (auto* body = coopLivePlayer(slot); body && sector_pointInsideDF(sector, position.x, position.z))
						{
							stageEnvironmentPlayer(body, sector, position, yaw);
							players[slot].bot = {};
							players[slot].bot.fixtureTarget = destination;
							TFE_System::logWrite(LOG_MSG, "Coop", "Bot route fixture serial=%u slot=%u from=%u target=%d",
								serial, slot, origin, destination);
						}
					}
				}
				else if (configuredHost && captureThePlans() && activeMission == 2 && action == "arena-bot-route")
				{
					u32 slot = MaxPlayers;
					std::string origin, destination;
					if (file >> slot >> origin >> destination && slot < MaxPlayers && (session->bots() & playerBit(slot)))
					{
						auto* body = coopLivePlayer(slot);
						const auto* start = message_getAddress(origin.c_str());
						const auto* target = message_getAddress(destination.c_str());
						if (body && start && start->sector && target && target->sector && plansObject)
						{
							vec3_fixed position = arenaCenter(start->sector);
							s32 x, z;
							if (file >> x >> z && x >= -158 && x <= 158 && z >= -176 && z <= 176 &&
								sector_pointInsideDF(start->sector, intToFixed16(x), intToFixed16(z)))
								position = {intToFixed16(x), position.y, intToFixed16(z)};
							stageEnvironmentPlayer(body, start->sector, position, 0);
							players[slot].bot = {};
							placePlans(target->sector, arenaCenter(target->sector));
							TFE_System::logWrite(LOG_MSG, "Coop", "Arena bot route serial=%u slot=%u from=%d target=%d",
								serial, slot, start->sector->index, target->sector->index);
						}
					}
				}
				else if (configuredHost && captureThePlans() && activeMission == 2 && action == "arena-approach")
				{
					std::string name;
					s32 x, z;
					u32 yaw;
					if (file >> name >> x >> z >> yaw && x >= -158 && x <= 158 && z >= -176 && z <= 176 && yaw <= YawMask)
					{
						const auto* address = message_getAddress(name.c_str());
						if (address && address->sector && sector_pointInsideDF(address->sector, intToFixed16(x), intToFixed16(z)))
						{
							auto* sector = address->sector;
							stageEnvironmentPlayer(s_playerObject, sector, {intToFixed16(x), sector->floorHeight, intToFixed16(z)}, yaw);
							TFE_System::logWrite(LOG_MSG, "Coop", "Arena approach serial=%u sector=%s", serial, name.c_str());
						}
					}
				}
				else if (configuredHost && !coopDeathmatch() && actorProbe == CoopActorProbe::Avatar && action == "avatar-observe")
				{
					auto* host = coopLivePlayer(0);
					auto* guest = coopLivePlayer(1);
					if (host && guest && coopPlaceActorProbe(host, guest, activeMission))
					{
						// Synchronize the probe camera and avatar after the opening script has finished.
						stageEnvironmentPlayer(host, host->sector, host->posWS, host->yaw);
						stageEnvironmentPlayer(guest, guest->sector, guest->posWS, guest->yaw);
						TFE_System::logWrite(LOG_MSG, "Coop", "Avatar observation fixture serial=%u sector=%d",
							serial, host->sector->index);
					}
				}
				else if (configuredHost && !coopDeathmatch() && feedbackTrace && action == "visual-sector-pose")
				{
					u32 slot = 0, sectorId = 0, yaw = 0;
					s32 x = 0, z = 0;
					if (file >> slot >> sectorId >> x >> z >> yaw && slot < MaxPlayers &&
						sectorId < s_levelState.sectorCount && yaw <= YawMask &&
						x >= -32768 && x <= 32767 && z >= -32768 && z <= 32767)
					{
						auto* sector = &s_levelState.sectors[sectorId];
						const auto position = vec3_fixed{intToFixed16(x), sector->floorHeight, intToFixed16(z)};
						if (auto* body = coopLivePlayer(u8(slot)); body &&
							sector_pointInsideDF(sector, position.x, position.z))
						{
							stageEnvironmentPlayer(body, sector, position, angle14_16(yaw));
							TFE_System::logWrite(LOG_MSG, "Coop",
								"Visual sector fixture pose serial=%u slot=%u sector=%u openHeight=%d",
								serial, slot, sectorId, sector->floorHeight - sector->ceilingHeight);
						}
					}
				}
				else if (configuredHost && !coopDeathmatch() && feedbackTrace && action == "visual-sector-screenshot")
				{
					char filename[64], path[TFE_MAX_PATH];
					std::snprintf(filename, sizeof(filename), "visual-sector-%u.png", serial);
					TFE_Paths::appendPath(PATH_USER_DOCUMENTS, filename, path);
					TFE_RenderBackend::queueScreenshot(path);
					TFE_System::logWrite(LOG_MSG, "Coop", "Visual sector fixture screenshot serial=%u %s", serial, filename);
				}
				else if (configuredHost && captureThePlans() && actorProbe == CoopActorProbe::Avatar && action == "visual-pose")
				{
					u32 slot = 0, yaw = 0;
					s32 x = 0, z = 0;
					if (file >> slot >> x >> z >> yaw && slot < MaxPlayers && yaw <= YawMask &&
						x >= -15 && x <= 15 && z >= -15 && z <= 15)
					{
						if (auto* body = coopLivePlayer(u8(slot)))
						{
							auto* sector = &s_levelState.sectors[2]; // Authored neutral room.
							stageEnvironmentPlayer(body, sector, {intToFixed16(x), sector->floorHeight, intToFixed16(z)}, angle14_16(yaw));
							TFE_System::logWrite(LOG_MSG, "Coop", "Visual fixture pose serial=%u slot=%u yaw=%u", serial, slot, yaw);
						}
					}
				}
				else if (configuredHost && coopDeathmatch() && action == "bot-encounter")
				{
					u32 slot = 0;
					if (file >> slot && slot < MaxPlayers && (session->bots() & playerBit(u8(slot))))
					{
						auto* body = coopLivePlayer(slot);
						if (body && coopLivePlayer(0) && stageMovementProbe(body))
						{
							auto& bot = players[slot];
							bot.bot = {};
							bot.momentum = {};
							bot.velocity = {};
							body->yaw = angle14_16(vec2ToAngle(s_playerObject->posWS.x - body->posWS.x,
								s_playerObject->posWS.z - body->posWS.z));
							s_playerInfo.health = 16;
							s_playerInfo.healthFract = s_playerInfo.shields = 0;
							TFE_System::logWrite(LOG_MSG, "Coop", "Bot encounter staged serial=%u slot=%u", serial, slot);
						}
					}
				}
				else if (configuredHost && coopDeathmatch() && action == "dm-shot")
				{
					s32 attacker = 0, guestSlot = 1;
					const bool hasAttacker = bool(file >> attacker);
					if (s32 candidate; file >> candidate)
						guestSlot = candidate;
					auto* guest = guestSlot > 0 && guestSlot < MaxPlayers ? coopLivePlayer(guestSlot) : nullptr;
					if (hasAttacker && (attacker == 0 || attacker == guestSlot) && guest && coopLivePlayer(0) && stageMovementProbe(guest))
					{
						const s32 victim = attacker ? 0 : guestSlot;
						auto* shooter = attacker ? guest : s_playerObject;
						auto* opponent = victim ? guest : s_playerObject;
						auto& inventory = attacker ? players[guestSlot].inventory : s_playerInfo;
						auto& target = victim ? players[guestSlot].inventory : s_playerInfo;
						target.health = 1;
						target.healthFract = target.shields = 0;
						const auto dx = opponent->posWS.x - shooter->posWS.x;
						const auto dz = opponent->posWS.z - shooter->posWS.z;
						const auto rise = shooter->posWS.y - shooter->worldHeight - (opponent->posWS.y - opponent->worldHeight / 2);
						shooter->yaw = angle14_16(vec2ToAngle(dx, dz));
						shooter->pitch = angle14_16(((vec2ToAngle(rise, vec2Length(dx, dz)) + 8192) & YawMask) - 8192);
						player_syncCoopPlacement();
						++players[guestSlot].movementEpoch;
						CoopWeaponFireState fire;
						inventory.curWeapon = WPN_PISTOL;
						const bool fired = weaponFire_coop(shooter, inventory, fire, true, false, false, u16(serial));
						TFE_System::logWrite(LOG_MSG, "Coop", "Deathmatch fixture shot attacker=%d victim=%d fired=%d",
							attacker, victim, fired);
					}
				}
				else if (configuredHost && action == "ammo")
				{
					u32 slot = 0;
					s32 ammunition = 0;
					if (file >> slot >> ammunition && slot < MaxPlayers && ammunition >= 0 && ammunition <= s_ammoEnergyMax &&
						coopLivePlayer(s32(slot)))
					{
						auto& info = slot ? players[slot].inventory : s_playerInfo;
						info.itemRifle = JTRUE;
						info.ammoEnergy = ammunition;
						TFE_System::logWrite(LOG_MSG, "Coop", "Feedback fixture ammo serial=%u slot=%u energy=%d", serial, slot, ammunition);
					}
				}
			}
		}
		const bool send = now >= nextPacket;
		// At this point INF has applied the previous frame's native delta.
		const u32 sampledSimulationTime = hostSimulationTime;
		if (configuredHost)
			hostSimulationTime += u32(delta);
		const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - missionStart).count();
		delta = bounded(delta, 0, ONE_16 / 20);
		if (send)
		{
			// Retain the 33 ms schedule across small frame-time variations.
			// Bound recovery from a late frame to one publication per game frame.
			nextPacket = std::max(nextPacket + NetworkInterval, now + NetworkInterval / 2);
		}
		if (configuredHost)
		{
			checkRecovery(now);
			if (rallyProbe && activeMission == 1 && publishTick == 1)
			{
				const bool accepted = coopBeginExtraction(nullptr, startingSector);
				TFE_System::logWrite(LOG_MSG, "Coop", "Extraction incomplete-goal attempt accepted=%d", accepted);
			}
			if (customMapIdentity && !coopDeathmatch() && (!rallyActive || rally.sector == NoWorldIndex) &&
				agent_canCompleteMission())
			{
				const auto* exit = message_getAddress("CoopExit", false);
				if (exit && exit->sector)
				{
					for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
					{
						const auto* body = coopLivePlayer(slot);
						if (body && body->sector == exit->sector)
						{
							coopBeginExtraction(nullptr, exit->sector);
							break;
						}
					}
				}
			}
			if (securityCodesReady) inf_updateSecurityCodes();
			checkRally();
			if (fallProbe && players[1].body && elapsed >= 1600)
			{
				if (!environmentProbeAi)
				{
					environmentProbeAi = s_aiActive;
					s_aiActive = JFALSE;
				}
				static constexpr s32 heights[]{8, 54, 70, 100};
				const bool water = activeMission == 3;
				const u32 stage = u32((elapsed - 1600) / 2600);
				if (stage < (water ? 1u : std::size(heights)) && stage == environmentStage)
				{
					if (!placeFallProbe(water ? 45 : heights[stage], water))
						return false;
					++environmentStage;
				}
				if (environmentStage > environmentReported && elapsed >= 1600 + s64(environmentStage - 1) * 2600 + 1800)
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Fall probe result drop=%d water=%d host=%d guest=%d shields=%d,%d",
						water ? 45 : heights[environmentReported], water, s_playerInfo.health, players[1].inventory.health,
						s_playerInfo.shields, players[1].inventory.shields);
					++environmentReported;
				}
			}
			if (sewerProbe && players[1].body)
			{
				if (elapsed >= 2000 && !environmentStage)
				{
					if (!placeSewerProbe())
						return false;
					environmentStage = 1;
				}
				if (environmentStage == 1)
				{
					if (elapsed >= 2700 && elapsed < 3400)
						TFE_Input::setKeyDown(KEY_W, false);
					else if (elapsed >= 3400 && elapsed < 3500)
						TFE_Input::setKeyUp(KEY_W);
					if (elapsed >= 3080 && elapsed < 3220)
						TFE_Input::setKeyDown(KEY_SPACE, false);
					else if (elapsed >= 3220 && elapsed < 3400)
						TFE_Input::setKeyUp(KEY_SPACE);
					if (elapsed >= 2400 && elapsed < 2700 && !environmentReported)
					{
						const auto h = s_playerObject->posWS;
						const auto j = players[1].body->posWS;
						TFE_System::logWrite(LOG_MSG, "Coop", "Sewer drift host=%d,%d guest=%d,%d",
							h.x - sewerHostStart.x, h.z - sewerHostStart.z, j.x - sewerGuestStart.x, j.z - sewerGuestStart.z);
						environmentReported = 1;
					}
					if (elapsed >= 5350)
					{
						if (!placeEyeProbe())
							TFE_System::logWrite(LOG_WARNING, "Coop", "Could not position the camera at both native signs");
						environmentStage = 2;
					}
				}
			}
			if (recoveryProbe && players[1].body)
			{
				if (!environmentReported && elapsed >= 1600)
				{
					environmentReported = 1;
					environmentProbeAi = s_aiActive;
					s_aiActive = JFALSE;
					if (!placeFallProbe(0, false) || !stageDistantRecoveryProbe())
						return false;
				}
				static constexpr s32 schedule[]{2700, 7300, 11900, 16500, 21900};
				if (environmentStage < std::size(schedule) && elapsed >= schedule[environmentStage])
				{
					const bool reverse = environmentStage == 4;
					const u8 destination = reverse ? 1 : environmentStage == 2 ? 2 : 0;
					if (reverse && !stageDistantRecoveryProbe())
						return false;
					if (requestRecovery(0, reverse ? 0 : 1, destination))
						++environmentStage;
				}
			}
			const bool interaction = interactionProbe != CoopInteractionKind::None;
			if (roomLightProbe && !lightProbePlaced && elapsed >= 1200 && players[1].body)
			{
				if (!placeLightProbe(players[1].body))
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Light probe could not find a clear dark native sector");
					return false;
				}
				lightProbePlaced = true;
			}
			if (remoteLampProbe)
			{
				if (lightProbePlaced && elapsed >= 6500 && !probeHostLampStarted)
				{
					enableHeadlamp();
					probeHostLampStarted = true;
				}
				if (probeHostLampStarted && elapsed >= 8450 && !probeHostLampEnded)
				{
					disableHeadlamp();
					probeHostLampEnded = true;
				}
			}
			else if (roomLightProbe && elapsed >= 6500 && elapsed < 6750)
				TFE_Input::setMouseButtonDown(MBUTTON_LEFT);
			else if (roomLightProbe && elapsed >= 6750 && elapsed < 6850)
				TFE_Input::setMouseButtonUp(MBUTTON_LEFT);
			if (ledgeProbeSlot >= 0 && !ledgeProbePlaced && elapsed >= 1700 && players[1].body)
			{
				ledgeProbePlaced = placeLedgeProbe();
				if (!ledgeProbePlaced)
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Ledge probe could not stage the selected native wall");
					return false;
				}
				ledgeProbeStart = now;
			}
			if (ledgeProbePlaced && ledgeProbeSlot == 0)
				applyLedgeProbeKeys(ledgeProbeControls(now));
			if ((campaignProbe && activeMission == 1) || (actorProbe == CoopActorProbe::Avatar && !captureThePlans()))
			{
				const bool fire = actorProbe == CoopActorProbe::Avatar ? (elapsed >= 1530 && elapsed < 2160) ||
					(elapsed >= 5100 && elapsed < 5850) :
					elapsed >= 600 && elapsed < 750;
				if (fire != campaignProbeHostFire)
				{
					campaignProbeHostFire = fire;
					if (fire) { TFE_Input::setMouseButtonDown(MBUTTON_LEFT); }
					else { TFE_Input::setMouseButtonUp(MBUTTON_LEFT); }
				}
			}
			if (interaction)
			{
				coopInteractionProbeHostFrame(s_playerObject, players[1].body, elapsed, send ? publishTick + 1 : 0);
			}
			if (worldProbe && !probeWorldSent && elapsed >= 2500)
			{
				probeActivateWorld();
				if (worldCheckpointCaptureProbe)
				{
					// Exercise normal native dispatch without requiring a scripted walk to the plans.
					for (const auto& reference : s_objectRefList)
					{
						auto* object = reference.object;
						if (!object || !(object->entityFlags & ETFLAG_PICKUP) || !object->logic)
							continue;
						const auto** logic = (const Logic**)allocator_getHead((Allocator*)object->logic);
						if (logic && *logic && (*logic)->type == LOGIC_PICKUP &&
							reinterpret_cast<const Pickup*>(*logic)->id == ITEM_PLANS)
						{
							void* previousEntity = s_msgEntity;
							s_msgEntity = s_playerObject;
							message_sendToObj(object, MSG_PICKUP, nullptr);
							s_msgEntity = previousEntity;
							break;
						}
					}
					// Distinct guest values catch accidental replacement with host or entry inventory.
					players[1].inventory.shields = 1;
					if (session->lobbySettings().resourceMode != ResourceMode::Original)
						pickup_checkpointProbeConsumeSupply(players[1].body);
					players[1].inventory.ammoEnergy = 37;
					players[1].inventory.itemRedKey = JTRUE;
					players[1].equipment.battery = ONE_16 / 2;
				}
			}
			if (respawnProbe && respawnProbeMoveUntil == Clock::time_point{} && players[1].body && !players[1].inventory.health)
			{
				respawnProbeMoveUntil = now + std::chrono::milliseconds(1100);
				TFE_System::logWrite(LOG_MSG, "Coop", "Respawn probe host uses movement to reach room for another player");
			}
			if (movementProbe && !movementProbePlaced && publishTick >= 35 && players[1].body)
			{
				movementProbePlaced = stageMovementProbe(players[1].body);
				if (!movementProbePlaced)
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Movement probe could not find two clear lanes");
					return false;
				}
				TFE_System::logWrite(LOG_MSG, "Coop", "Motion schedule run=%u jump=%u wall=%u end=%u",
					MotionRunStart, MotionJumpStart, MotionWallStart, MotionEnd);
				TFE_System::logWrite(LOG_MSG, "Coop", "Motion jump input=%s", movementTapProbe ? "tap" : "held");
			}
			if (movementProbePlaced)
			{
				if (publishTick == MotionWallPlace && !movementProbeWall)
				{
					movementProbeWall = stageMovementWallProbe(players[1].body);
					if (!movementProbeWall)
					{
						TFE_System::logWrite(LOG_ERROR, "Coop", "Movement probe could not find a clear solid wall");
						return false;
					}
				}
				const bool forward = motionProbeForward(publishTick);
				if (forward != probeHostForward)
				{
					probeHostForward = forward;
					if (forward)
					{
						TFE_Input::setKeyDown(KEY_LSHIFT, false);
						TFE_Input::setKeyDown(KEY_W, false);
					}
					else
					{
						TFE_Input::setKeyUp(KEY_LSHIFT);
						TFE_Input::setKeyUp(KEY_W);
					}
				}
				const bool jump = publishTick >= MotionJumpStart && publishTick < (movementTapProbe ? MotionJumpStart + 1 : MotionJumpEnd);
				if (jump != movementProbeJump)
				{
					movementProbeJump = jump;
					if (jump) { TFE_Input::setKeyDown(KEY_SPACE, false); }
					else { TFE_Input::setKeyUp(KEY_SPACE); }
				}
			}
			const bool openingDirectionSpawn = actorProbe == CoopActorProbe::EnhancedDirection && requiredPlayers == 3;
			if (respawnProbe || openingDirectionSpawn ||
				(automaticProbe && !captureThePlans() && !roomLightProbe && !fallProbe && !sewerProbe && !recoveryProbe && ledgeProbeSlot < 0 && !equipmentProbe && !movementProbe && !interaction && !combatProbe && !pickupProbe && !arsenalProbe &&
					actorProbe == CoopActorProbe::None))
			{
				// Widen the initial spawn before the probe tries to place three observers.
				const bool forward = respawnProbe ? now < respawnProbeMoveUntil :
					elapsed >= 1800 && elapsed < (requiredPlayers > 2 ? 2900 : 2350) &&
					(!openingDirectionSpawn || (!actorProbePlaced && !players[2].body));
				if (forward != probeHostForward)
				{
					probeHostForward = forward;
					if (forward) { TFE_Input::setKeyDown(KEY_W, false); }
					else { TFE_Input::setKeyUp(KEY_W); }
				}
			}
			if (send)
				++publishTick;
			else
				coopPublishObjects(*session, objectProbe, false);
			if (send)
			{
				publishWorldChanges();
				std::array<u16, MaxPlayers> occupied{};
				for (u8 slot = 0; slot < MaxPlayers; ++slot)
				{
					const SecObject* body = coopLivePlayer(slot);
					occupied[slot] = body && body->sector ? u16(body->sector->index) : NoWorldIndex;
				}
				coopWorldPublish(*session, publishTick, sampledSimulationTime, occupied.data(), occupied.size());
				pickup_updateCoopSupply();
				if (resourceAudit)
				{
					char path[TFE_MAX_PATH];
					TFE_Paths::appendPath(PATH_USER_DOCUMENTS, "ResourceProbe.txt", path);
					std::ifstream command(path);
					u32 serial = 0, slot = 0;
					s32 placement = 0;
					int fill = 0;
					if (command >> serial >> slot >> placement >> fill && serial > resourceProbeCommand && slot < MaxPlayers)
					{
						if (auto* body = coopLivePlayer(u8(slot)))
						{
							resourceProbeCommand = serial;
							pickup_probeCoopSupply(body, placement, fill, serial);
						}
					}
				}
				coopPublishObjects(*session, objectProbe, true);
                if (securityCodesReady && !securityCodesPublished)
                    securityCodesPublished = session->publishSecurityCodes(securityCodes);
                publishGoals();
				if (!coopDeathmatch() && publishedCampaignSecrets != s_secretsFound &&
					session->publishCampaignSecrets(u16(s_secretsFound)))
					publishedCampaignSecrets = s_secretsFound;
				if (campaignKillsPending && session->publishCampaignKills(campaignKills))
					campaignKillsPending = false;
			}
			if (send && !coopDedicated)
			{
				vec3_fixed velocity{};
				player_getVelocity(&velocity);
				const auto state = capturePlayer(0, s_playerObject, s_playerInfo, velocity, velocity.x || velocity.z,
					s_playerObject->worldHeight < CrouchHeight + HALF_16);
				session->publishPlayer(state);
				logLedgePose(state);
				if (campaignProbe && publishTick == 1)
				{
					logCampaignInventory("loaded", 0, s_playerInfo);
				}
				if (movementProbePlaced && publishTick <= MotionEnd)
				{
					logMovementProbe(state, probeHostForward, playerCoopTouchingWall(movementProbeWall),
						s_headwaveVerticalOffset, s_curPlayerWeapon->xWaveOffset);
				}
				if (hostRespawnProbeStaged && !hostRespawnProbeReported)
				{
					if (!(state.flags & Alive))
					{
						hostRespawnProbeSawDeath = true;
					}
					else if (hostRespawnProbeSawDeath)
					{
						hostRespawnProbeReported = true;
						pairDeathProbeAt = now + std::chrono::milliseconds(750);
						TFE_System::logWrite(LOG_MSG, "Coop",
							"Host death probe authoritative revived health=%u sector=%u flags=%u energy=%d battery=%d joinHealth=%d",
							unsigned(state.health), unsigned(state.sector), pickup_getCoopPartyFlags(), s_playerInfo.ammoEnergy,
							s_batteryPower, players[1].inventory.health);
					}
				}
				if (automaticProbe && publishTick % 25 == 0)
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Authoritative slot=0 tick=%u sector=%d x=%d y=%d z=%d",
						state.tick, state.sector, state.x, state.y, state.z);
				}
			}
			for (u8 slot = coopDedicated ? 0 : 1; slot < MaxPlayers; ++slot)
			{
				Player& player = players[slot];
				if (!(session->membership() & playerBit(slot)))
				{
					continue;
				}
				if (!player.body && campaignEliminated(slot))
				{
					auto& detached = detachedPlayers[slot];
					const auto& pose = detached->pose;
					auto* sector = pose.sector < s_levelState.sectorCount ? &s_levelState.sectors[pose.sector] : startingSector;
					if (spawnPlayer(slot, player, {sector, {pose.x, pose.y, pose.z}, angle14_16(pose.yaw)}))
					{
						player.inventory = detached->inventory;
						player.equipment = detached->equipment;
						player.confiscatedInventory = detached->confiscatedInventory;
						player.body->worldWidth = 0;
						player.body->flags &= ~OBJ_FLAG_MOVABLE;
						player.body->roll = 4096;
						obj3d_computeTransform(player.body);
						TFE_System::logWrite(LOG_MSG, "Coop", "Reconnect restored spectator slot=%u lives=%d",
							unsigned(slot), player.equipment.lives);
						joiningPlayers[slot] = false;
						detached.reset();
					}
				}
				if ((!player.body || (!player.inventory.health && TickSigned(s_curTick - player.reviveTick) >= 0))
					&& !campaignEliminated(slot) && now >= player.nextSpawnAttempt)
				{
					// Hold the landing space while the first dedicated participant falls.
					if (!player.body && dedicatedOpeningDrop < MaxCampaignPlayers)
					{
						const auto& opener = players[dedicatedOpeningDrop];
						if (opener.body && opener.inventory.health && opener.body->sector == startingSector && !opener.grounded)
							continue;
						dedicatedOpeningDrop = UnassignedSlot;
					}
					auto& detached = detachedPlayers[slot];
					if (detached && !detached->inventory.health && TickSigned(s_curTick - detached->reviveTick) < 0)
					{
						continue;
					}
					const bool firstAttempt = player.nextSpawnAttempt == Clock::time_point{};
					player.nextSpawnAttempt = now + std::chrono::milliseconds(300);
					const bool respawning = player.body != nullptr;
					const bool livingRejoin = !coopDeathmatch() && detached && detached->inventory.health > 0;
					const bool newArrival = joiningPlayers[slot];
					const bool forceEntrance = player.respawnAtEntrance;
					const char* reason = livingRejoin ? "rejoin" : newArrival ? "join-at-entrance" :
						forceEntrance ? "respawn-at-entrance" : "respawn";
					const vec3_fixed oldPosition = player.body ? player.body->posWS : startingPosition;
					const s32 oldSector = player.body ? player.body->sector->index : -1;
					SpawnPosition spot = coopDeathmatch() ? findDeathmatchPosition(slot) :
						livingRejoin ? findReconnectPosition(detached->pose, reason, motionDetail && firstAttempt) :
						detached || respawning ? findRecoveryPosition(slot, forceEntrance) :
						coopDedicated ? findDedicatedEntrance() :
						newArrival ? findSpawnPosition(startingPosition, startingSector, startingYaw, true, false, nullptr, StandHeight) :
						firstAttempt ? findSpawnPosition(startingPosition, startingSector, startingYaw, false) :
						findSpawnPosition(s_playerObject->posWS, s_playerObject->sector, s_playerObject->yaw, false);
					const bool openingPlacement = dedicatedOpeningPlacement && spot.sector && !detached && !respawning;
					// Preserve the native drop after validating its starting cylinder and landing position.
					const auto landingHeight = spot.position.y;
					if (openingPlacement && spot.sector == startingSector && startingPosition.y < landingHeight)
					{
						fixed16_16 floor, ceiling;
						sector_getObjFloorAndCeilHeight(spot.sector, startingPosition.y, &floor, &ceiling);
						if (floor == landingHeight && s64(startingPosition.y) - StandHeight - ONE_16 >= ceiling)
						{
							if (spawnClear(spot.sector, startingPosition.x, landingHeight, startingPosition.z, StandHeight) &&
								spawnClear(spot.sector, startingPosition.x, startingPosition.y, startingPosition.z, StandHeight))
								spot = {startingSector, startingPosition, startingYaw};
							else if (spawnClear(spot.sector, spot.position.x, startingPosition.y, spot.position.z, StandHeight))
								spot.position.y = startingPosition.y;
						}
					}
					if (!spot.sector && (rallyProbe || resourceAudit) && slot > 1 && !detached && !respawning)
						spot = findRallyProbePosition();
					if (detached && spot.sector && !coopDeathmatch())
						carriedInventory[slot] = detached->inventory;
					if (slot < MaxCampaignPlayers && !coopDeathmatch() && !missionEntryInventory[slot] && spot.sector)
						missionEntryInventory[slot] = carriedInventory[slot].value_or(player_startingInventory());
					const bool spawned = spawnPlayer(slot, player, spot);
					if (!spawned)
					{
						if (firstAttempt)
						{
							TFE_System::logWrite(LOG_WARNING, "Coop", "No clear placement for slot=%d. Reason=%s; retrying.", slot, reason);
						}
					}
					else
					{
						player.body->flags |= OBJ_FLAG_MOVABLE;
						if (openingPlacement)
						{
							dedicatedOpeningPlacement = false;
							if (!player.grounded)
							{
								dedicatedOpeningDrop = slot;
								TFE_System::logWrite(LOG_MSG, "Coop", "Dedicated authored entry drop slot=%u sector=%d start=%d floor=%d",
									unsigned(slot), spot.sector->index, spot.position.y, landingHeight);
							}
						}
						if (coopDeathmatch())
						{
							resetDeathmatchInventory(player.inventory);
							detached.reset();
						}
						joiningPlayers[slot] = false;
						if (detached)
						{
							player.inventory = detached->inventory;
							if (!player.inventory.health)
							{
								player.inventory.health = s_healthMax;
								player.inventory.shields = std::min(s_shieldsMax, 100);
							}
							player.equipment = detached->equipment;
							player.confiscatedInventory = detached->confiscatedInventory;
							const PlayerState& pose = detached->pose;
							if (livingRejoin)
							{
								player.body->pitch = angle14_16(pose.pitch);
								player.body->worldHeight = bounded(pose.bodyHeight, CrouchHeight, StandHeight);
								player.crouched = (pose.flags & Crouched) != 0;
								fixed16_16 ceiling;
								sector_getObjFloorAndCeilHeight(spot.sector, spot.position.y, &player.floor, &ceiling);
								player.grounded = spot.position.y >= player.floor;
								obj3d_computeTransform(player.body);
							}
							logPlacement(reason, slot, {pose.x, pose.y, pose.z}, pose.sector, player.body, pose.inputAck, pose.tick);
							detached.reset();
							TFE_System::logWrite(LOG_MSG, "Coop", "Reconnect restored slot=%u sector=%d weapon=%d energy=%d health=%d",
								unsigned(slot), player.body->sector->index, player.inventory.curWeapon,
								player.inventory.ammoEnergy, player.inventory.health);
						}
						else if (respawning || newArrival)
						{
							logPlacement(reason, slot, oldPosition, oldSector, player.body, player.inputAck, publishTick);
						}
						TFE_System::logWrite(LOG_MSG, "Coop", "Native player %s slot=%d sector=%d",
							respawning ? "respawned" : "allocated", slot, player.body->sector->index);
						if (teamMode(session->lobbySettings().mode))
							TFE_System::logWrite(LOG_MSG, "Coop", "Team spawn slot=%u team=%u nativeImperial=%d",
								unsigned(slot), unsigned(session->lobbyPlayer(slot).team),
								player.body->type == OBJ_TYPE_SPRITE && player.body->wax == imperialWax);
						if (campaignProbe && !respawning)
						{
							logCampaignInventory("loaded", slot, player.inventory);
						}
					}
				}
				if (!player.body)
				{
					continue;
				}
				if (arsenalProbe && slot == 1 && !arsenalProbeGranted)
				{
					PlayerInfo& inventory = player.inventory;
					inventory.itemPistol = inventory.itemRifle = inventory.itemAutogun = inventory.itemFusion = JTRUE;
					inventory.itemMortar = inventory.itemConcussion = inventory.itemCannon = JTRUE;
					inventory.ammoEnergy = inventory.ammoPower = inventory.ammoPlasma = 50;
					inventory.ammoDetonator = inventory.ammoShell = inventory.ammoMine = inventory.ammoMissile = 30;
					inventory.maxWeapon = WPN_CANNON;
					arsenalProbeGranted = true;
					TFE_System::logWrite(LOG_MSG, "Coop", "Native arsenal staged slot=1");
				}
				if (combatProbe && slot == 1 && !combatProbePlaced && elapsed >= 1700 && !placeCombatProbe(player))
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "No clear native actor position for the combat probe");
					return false;
				}
				if (pickupProbe && (activeMission == 1 || jabbaProbe || weaponPickupProbe || redKeyProbe || lifePickupProbe) && slot == 1 && !pickupProbePlaced && elapsed >= 1700)
				{
					if (!coopPickupProbePlace(player.body))
					{
						TFE_System::logWrite(LOG_ERROR, "Coop", "No safe staging position for the original pickup");
						return false;
					}
					pickupProbePlaced = true;
					player.floor = player.body->posWS.y;
					player.velocity = {};
					player.momentum = {};
					player.grounded = true;
				}
				if (!captureThePlans() && actorProbe != CoopActorProbe::None && actorProbe != CoopActorProbe::EnhancedDirection &&
					slot == 1 && !actorProbePlaced && elapsed >= 2200)
				{
					if (!coopPlaceActorProbe(s_playerObject, player.body, activeMission))
					{
						TFE_System::logWrite(LOG_ERROR, "Coop", "No clear position for the native actor probe");
						return false;
					}
					actorProbePlaced = true;
					player.floor = player.body->posWS.y;
					player.velocity = {};
					player.momentum = {};
					player.grounded = true;
				}
				if (equipmentProbe && slot == 1 && equipmentProbeSector < 0 && elapsed >= 900 && !stageEquipmentProbe(player))
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "Equipment probe found no clear native gas sector");
					return false;
				}
				if (session->bots() & playerBit(slot))
					moveCompetitiveBot(slot, player, delta);
				else
					applyRemoteCommands(player, delta, now);
				if (!coopDeathmatch() && player.inventory.health > 0 && player_discoverSecret(player.body->sector, false))
				{
					session->notifyCampaignSecret(slot, u16(s_secretsFound));
					if (TFE_System::multiplayerDiagnosticLogActive())
						TFE_System::logWrite(LOG_MSG, "Coop", "Native secret found slot=%u sector=%d total=%d",
							unsigned(slot), player.body->sector->index, s_secretsFound);
				}
				if ((campaignProbe || dedicatedRooftopProbe) && activeMission == 1 && slot == 1 &&
					coopCampaignProbeStageExit(player.body))
				{
					player.floor = player.body->posWS.y;
					player.velocity = {};
					player.momentum = {};
					player.grounded = true;
				}
				if (send)
				{
					const auto state = capturePlayer(slot, player.body, player.inventory, player.velocity, player.moved, player.crouched);
					if (equipmentProbe && slot == 1 && equipmentProbeSector >= 0)
					{
						const unsigned owned = unsigned((state.flags & HasGasmask) != 0) |
							(unsigned((state.flags & HasGoggles) != 0) << 1) | (unsigned((state.flags & HasCleats) != 0) << 2);
						const unsigned active = unsigned((state.flags & GasmaskOn) != 0) |
							(unsigned((state.flags & GogglesOn) != 0) << 1) | (unsigned((state.flags & CleatsOn) != 0) << 2) |
							(unsigned((state.flags & HeadlampOn) != 0) << 3);
						TFE_System::logWrite(LOG_MSG, "Coop",
							"Equipment probe authority tick=%u sector=%u health=%u battery=%d owned=%u active=%u host_battery=%d",
							state.tick, unsigned(state.sector), unsigned(state.health), state.battery, owned, active, s_batteryPower);
					}
					updateNativeAvatar(player, state);
					const bool published = session->publishPlayer(state);
					if (motionDetail && published)
						logMotionSnapshot("published", state);
					logLedgePose(state);
					if (movementProbePlaced && publishTick <= MotionEnd)
					{
						logMovementProbe(state, player.input.forward != 0, player.againstProbeWall, 0, 0);
					}
					if (automaticProbe && publishTick % 25 == 0)
					{
						TFE_System::logWrite(LOG_MSG, "Coop", "Authoritative slot=%d tick=%u sector=%d x=%d y=%d z=%d",
							slot, state.tick, state.sector, state.x, state.y, state.z);
					}
				}
			}
			if (actorProbe == CoopActorProbe::EnhancedDirection && !actorProbePlaced &&
				elapsed >= 2200 && players[1].body && (requiredPlayers == 2 || players[2].body))
			{
				if (!coopPlaceEnhancedDirectionProbe(s_playerObject, players[1].body,
					requiredPlayers == 3 ? players[2].body : nullptr, activeMission))
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "No clear native sector for the directional artwork probe");
					return false;
				}
				actorProbePlaced = true;
				// Use the target's original headlamp so dark sectors don't
				// randomly hide the front player during native target acquisition.
				player_applyCoopHeadlamp(true, s_batteryPower);
				for (u8 slot = 1; slot < requiredPlayers; ++slot)
				{
					Player& observer = players[slot];
					observer.floor = observer.body->posWS.y;
					observer.velocity = {};
					observer.momentum = {};
					observer.grounded = true;
				}
			}
			if (send && actorProbe == CoopActorProbe::EnhancedDirection && actorProbePlaced && publishTick % 12 == 0)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Directional health slot=0 health=%d shields=%d",
					s_playerInfo.health, s_playerInfo.shields);
				for (u8 slot = 1; slot < requiredPlayers; ++slot)
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Directional health slot=%d health=%d shields=%d",
						int(slot), players[slot].inventory.health, players[slot].inventory.shields);
				}
			}
			if (hostRespawnProbe && !hostRespawnProbeStaged && activeMission == 1 && !s_playerDying &&
				s_levelState.complete[COMPL_ITEM][0])
			{
				if (!stageHostDeathProbe())
				{
					TFE_System::logWrite(LOG_ERROR, "Coop", "No clear native actor position for the host death probe");
					return false;
				}
				hostRespawnProbeStaged = true;
			}
			if (hostRespawnProbeReported && players[1].body && !pairDeathProbeRevived)
			{
				if (pairDeathProbeAt != Clock::time_point{} && now >= pairDeathProbeAt &&
					s_playerInfo.health && players[1].inventory.health)
				{
					pairDeathProbeAt = {};
					TFE_System::logWrite(LOG_MSG, "Coop", "Simultaneous death probe staged same-frame lethal damage");
					player_applyDamage(FIXED(999), 0, JFALSE);
					coopDamageRemote(players[1].body, FIXED(999), 0);
				}
				if (pairDeathProbeAt == Clock::time_point{})
				{
					observePairDeathProbe(s_playerInfo.health > 0, players[1].inventory.health > 0,
						s_playerObject->sector->index, players[1].body->sector->index);
				}
			}
			if (pickupProbe && !campaignProbe && !hostRespawnProbe && !redKeyProbe && !lifePickupProbe)
			{
				coopPickupProbeOpenPda();
			}
		}
		else
		{
			const auto& local = players[session->localSlot()];
			coopWorldApply(delta, local.snapshot.tick,
				local.predictionReady && local.grounded && (local.snapshot.flags & Alive) ? s_playerObject : nullptr, motionDetail);
			applyWorldChanges(delta, local.snapshot.tick);
			coopApplyObjects(session->localSlot(), objectProbe);
			applyGoals();
			for (const SoundState& sound : receivedSounds)
			{
				sound_playCoopCue(sound.resource.data(), {sound.x, sound.y, sound.z}, sound.dialogue);
			}
			receivedSounds.clear();
			for (u8 slot = 0; slot < MaxPlayers; ++slot)
			{
				if (session->membership() & playerBit(slot))
				{
					applySnapshot(players[slot], slot, now, delta);
				}
			}
			if (hostRespawnProbeReported && !pairDeathProbeRevived && players[0].hasSnapshot && players[1].hasSnapshot)
			{
				observePairDeathProbe(players[0].snapshot.flags & Alive, players[1].snapshot.flags & Alive,
					players[0].snapshot.sector, players[1].snapshot.sector);
			}
			const u8 slot = session->localSlot();
			if (!rallyProbe && (campaignProbe || coopIsTalayProbe(interactionProbe)) && rallyActive &&
				(rally.gathered & playerBit(slot)) && !(rally.votes & playerBit(slot)))
				session->voteRally();
			if (recoveryProbe)
			{
				RecoveryState request;
				if (coopRecoveryForPlayer(request) && request.id != recoveryAnswered && (request.id <= 2 || request.id == 5))
				{
					recoveryAnswered = request.id;
					const bool accept = request.id != 1;
					session->answerRecovery(request.id, accept);
					session->answerRecovery(request.id, accept);
				}
			}
			allowInput = allowInput && !coopSpectating() && !session->restoringConnection() &&
				!session->selectingAppearance() && !session->appearancePending() && !reconnectLastPoseTick && coopSnapshotAge() < 650;
			applyLocalFeedback(players[slot].snapshot, allowInput);
			const bool stagedAvatar = actorProbe == CoopActorProbe::Avatar && captureThePlans();
			PlayerInput input = (respawnProbe || (actorProbe != CoopActorProbe::None && !stagedAvatar)) ?
				PlayerInput{} : sampleInput(delta, allowInput);
			if (actorProbe == CoopActorProbe::Avatar && !stagedAvatar)
			{
				if (elapsed >= 2850 && elapsed < 3800)
					input.forward = 8000;
				if (elapsed >= 3350 && elapsed < 4000)
					input.buttons |= Fire;
				if (elapsed >= 3800 && elapsed < 4250)
					input.strafe = 6000;
				if (elapsed >= 4250 && elapsed < 4700)
					input.forward = -6000;
				if (elapsed >= 4700 && elapsed < 5230)
				{
					input.forward = 9000;
					input.buttons |= Run;
				}
			}
			if (hostRespawnProbe && headlampProbePhase < 3 && players[1].hasSnapshot)
			{
				if (!headlampProbePhase && elapsed >= 500 && s_playerInfo.health > 0 && s_batteryPower > 64)
				{
					headlampProbePhase = 1;
					headlampProbeStartBattery = s_batteryPower;
					input.buttons |= ToggleHeadlamp;
				}
				else if (headlampProbePhase == 1 && s_headlampActive && s_batteryPower <= headlampProbeStartBattery - 64)
				{
					headlampProbePhase = 2;
					TFE_System::logWrite(LOG_MSG, "Coop", "Headlamp probe replica active=1 battery=%d light=%d hud=%d",
						s_batteryPower, s_playerLight, hud_getCurrentMessageId());
					input.buttons |= ToggleHeadlamp;
				}
				else if (headlampProbePhase == 2 && !s_headlampActive)
				{
					headlampProbePhase = 3;
					TFE_System::logWrite(LOG_MSG, "Coop", "Headlamp probe replica active=0 battery=%d light=%d hud=%d",
						s_batteryPower, s_playerLight, hud_getCurrentMessageId());
				}
			}
			if (arsenalProbe)
			{
				input = arsenalProbeInput(elapsed);
			}
			if (interactionProbe != CoopInteractionKind::None && session->localSlot() == 1)
			{
				const Player& local = players[session->localSlot()];
				coopInteractionProbeClientFrame(s_playerObject, players[0].body, local.snapshot.tick);
				coopInteractionProbeClientInput(input, s_playerObject, elapsed);
			}
			if (worldProbe && elapsed >= 1300 && elapsed < 1450)
			{
				input.buttons |= Use;
			}
			if (pickupProbe && (activeMission == 1 || jabbaProbe || weaponPickupProbe || redKeyProbe || lifePickupProbe))
			{
				if (weaponPickupProbe)
				{
					weaponPickupProbeSawRifle |= s_playerInfo.curWeapon == WPN_RIFLE;
					if (!weaponPickupProbeSawRifle)
					{
						coopPickupProbeInput(input, s_playerObject);
					}
				}
				else if (lifePickupProbe)
				{
					if (s_lifeCount == 3) { coopPickupProbeInput(input, s_playerObject); }
				}
				else if (redKeyProbe)
				{
					if (!s_playerInfo.itemRedKey) { coopPickupProbeInput(input, s_playerObject); }
				}
				else if (campaignProbe)
				{
					coopCampaignProbeInput(input, s_playerObject);
					if (elapsed >= 250 && elapsed < 850)
					{
						input.buttons |= Fire;
					}
				}
				else
				{
					if (!hostRespawnProbe && !jabbaProbe)
					{
						coopPickupProbeOpenPda();
					}
					coopPickupProbeInput(input, s_playerObject);
				}
			}
			if (sewerProbe && activeMission == 3 && animationElapsed >= 390 && animationElapsed < 490)
			{
				input.forward = 32767;
				if (animationElapsed >= 445 && animationElapsed < 465)
					input.buttons |= Jump;
			}
			if (roomLightProbe && lightProbeGuestFire != Clock::time_point{} && now >= lightProbeGuestFire &&
				now - lightProbeGuestFire < std::chrono::milliseconds(240))
			{
				if (remoteLampProbe)
				{
					input.buttons |= ToggleHeadlamp;
					if (!probeHostLampStarted)
					{
						probeHostLampStarted = true;
						lightProbeGuestFire = now + std::chrono::milliseconds(1950);
					}
					else
						lightProbeGuestFire = {};
				}
				else
					input.buttons |= Fire;
			}
			if (localWeapon.waitForRelease && allowInput)
			{
				if (input.buttons & (Fire | SecondaryFire)) { input.buttons &= ~(Fire | SecondaryFire); }
				else { localWeapon.waitForRelease = false; }
			}
			if (ledgeProbeSlot == slot)
			{
				if (players[slot].snapshot.movementEpoch > 1 && ledgeProbeStart == Clock::time_point{})
				{
					ledgeProbeStart = now;
				}
				if (ledgeProbeStyle == 4)
					applyLedgeProbeKeys(ledgeProbeControls(now));
				else
					input = ledgeProbeControls(now);
			}
			const auto probeElapsed = elapsed - 1800 - (slot - 1) * 350;
			if (movementProbe)
			{
				const u32 tick = players[slot].snapshot.tick;
				input = {};
				if (motionProbeForward(tick))
				{
					input.forward = 32767;
					input.buttons = Run;
				}
				if (tick >= MotionJumpStart && tick < (movementTapProbe ? MotionJumpStart + 1 : MotionJumpEnd))
				{
					input.buttons = Jump;
				}
			}
			if (automaticProbe && !roomLightProbe && !fallProbe && !sewerProbe && !recoveryProbe && ledgeProbeSlot < 0 && !equipmentProbe && !movementProbe && interactionProbe == CoopInteractionKind::None && !combatProbe && !pickupProbe && !arsenalProbe &&
				actorProbe == CoopActorProbe::None && probeElapsed >= 0 && probeElapsed <= 2400)
			{
				input.forward = probeElapsed < 1050 ? 32767 : -32767;
				input.strafe = probeElapsed < 1050 ? 0 : (slot % 2 ? 32767 : -32767);
			}
			if (!allowInput)
			{
				input.buttons = (input.buttons & ~(Fire | SecondaryFire)) | CancelFire;
			}
			const bool buttonsChanged = ((input.buttons ^ players[slot].input.buttons) & (Fire | SecondaryFire | Jump | Use)) != 0;
			const bool actionEdge = buttonsChanged || input.turn || input.look || (input.buttons & (Jump | Use | Fire | SecondaryFire | CancelFire | EquipmentToggles)) ||
				input.weaponRequest != NoWeaponRequest || input.weaponCycle;
			if (players[slot].predictionReady && (delta || actionEdge))
			{
				input.tick = ++sendTick;
				input.duration = u16(delta);
				input.movementEpoch = players[slot].movementEpoch;
				if (reconnectProbe && !reconnectProbeStarted && elapsed >= 1800 &&
					players[slot].hasSnapshot && session->retryConnection())
				{
					reconnectProbeStarted = true;
					return true;
				}
				if (equipmentProbe)
				{
					const auto& state = players[slot].snapshot;
					const bool masked = (state.flags & GasmaskOn) != 0;
					if (!equipmentProbeStep && (state.flags & HasGasmask) && state.health > 0 && state.health <= 98)
					{
						input.buttons |= EquipmentToggles;
						equipmentProbeStep = 1;
					}
					else if (equipmentProbeStep == 1 && masked)
					{
						equipmentProbeMaskTick = state.tick;
						equipmentProbeProtectedHealth = state.health;
						equipmentProbeStep = 2;
					}
					else if (equipmentProbeStep == 2 && state.tick - equipmentProbeMaskTick >= 16)
					{
						input.buttons |= ToggleGasmask;
						equipmentProbeStep = 3;
					}
					else if (equipmentProbeStep == 3 && !masked && state.health < equipmentProbeProtectedHealth)
					{
						input.buttons |= ToggleHeadlamp | ToggleGoggles | ToggleCleats;
						equipmentProbeStep = 4;
					}
				}
				if (reconnectProbe && elapsed >= 900 && elapsed < 1400)
				{
					input.buttons |= Fire;
				}
				if (combatProbe && !respawnProbe && s_playerObject && s_playerObject->sector)
				{
					sampleCombatProbe(input, s_playerObject, elapsed);
				}
				if (!coopSpectating() && !reconnectLastPoseTick && session->submitInput(input))
				{
					if (TFE_System::multiplayerDiagnosticLogActive())
						diagnosticInputs[input.tick % diagnosticInputs.size()] = {input.tick, now};
					Player& local = players[slot];
					local.input = input;
					if (allowInput)
					{
						predictLocalShot(local.snapshot, input);
					}
					else
					{
						localWeapon.timing.charging = false;
						localWeapon.timing.dryTrigger = 0;
					}
					if (local.commands.size() == PredictionHistoryLimit)
					{
						local.commands.pop_front();
					}
					local.commands.push_back(input);
					if ((local.snapshot.flags & Alive) && local.predictionTime + delta <= PredictionTimeLimit)
					{
						stepMovement(local, s_playerObject, input, delta, false, true);
						local.predictionTime += delta;
					}
					else if (motionDetail)
					{
						TFE_System::logWrite(LOG_MSG, "Coop", "Motion skipped stage=live slot=%u input=%u snapshot=%u ack=%u reason=%s",
							unsigned(slot), input.tick, local.snapshot.tick, local.snapshot.inputAck,
							local.snapshot.flags & Alive ? "prediction-limit" : "not-alive");
					}
					if (motionTrace)
					{
						const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
						const SecObject* body = s_playerObject;
						TFE_System::logWrite(LOG_MSG, "Coop", "Motion frame us=%lld input=%u ack=%u dt=%u forward=%d buttons=%u sector=%d x=%d y=%d z=%d pending=%u strafe=%d",
							us, input.tick, local.snapshot.inputAck, unsigned(input.duration), int(input.forward), unsigned(input.buttons),
							body->sector->index, body->posWS.x, body->posWS.y, body->posWS.z, unsigned(local.commands.size()), int(input.strafe));
					}
				}
			}
			presentLocalMovement(players[slot], now, delta);
			if (automaticProbe && send && players[slot].snapshot.tick % 25 == 0)
			{
				const PlayerState& local = players[session->localSlot()].snapshot;
				const PlayerState& host = players[0].snapshot;
				TFE_System::logWrite(LOG_MSG, "Coop", "Client sees local tick=%u x=%d y=%d z=%d host tick=%u x=%d y=%d z=%d",
					local.tick, local.x, local.y, local.z, host.tick, host.x, host.y, host.z);
			}
		}
		if (campaignProbe && activeMission == 2 && (configuredHost || players[session->localSlot()].hasSnapshot))
		{
			coopReportTalayInitialLight(configuredHost ? "host" : "join", s_playerObject);
		}
		return true;
	}

	void coopLogMultiplayerDiagnostics(bool incident)
	{
		if (!TFE_System::multiplayerDiagnosticLogActive())
			return;

		static Clock::time_point nextSample{};
		static bool inSession = false;
		static u32 episode = 0;
		if (!session)
		{
			inSession = false;
			if (incident)
			{
				const auto utc = std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::system_clock::now().time_since_epoch()).count();
				TFE_System::logWrite(LOG_MSG, "Coop", "CoopIncident utc_ms=%lld state=menu", utc);
			}
			return;
		}

		const auto now = Clock::now();
		if (!inSession)
		{
			inSession = true;
			++episode;
			nextSample = now;
		}
		if (!incident && now < nextSample)
			return;
		if (!incident)
			nextSample = now + std::chrono::seconds(1);

		const auto utc = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch()).count();
		const u8 local = session->localSlot();
		const Player* received = !configuredHost && local < MaxPlayers && players[local].hasSnapshot ? &players[local] : nullptr;
		const s64 snapshotAge = received ?
			std::chrono::duration_cast<std::chrono::milliseconds>(now - received->receivedAt).count() : -1;
		const char* role = coopDedicated ? "dedicated" : configuredHost ? "ordinary" : "guest";
		TFE_System::logWrite(LOG_MSG, "Coop",
			"%s utc_ms=%lld episode=%u role=%s slot=%u mission=%u generation=%u state=%u presentation=%u roster=%08x"
			" snapshot=%u snapshot_age_ms=%lld input=%u ack=%u ack_ms=%lld native_projectiles=%u received_projectile_updates=%u projectile_counters=mission_totals",
			incident ? "CoopIncident" : "CoopDiagnostic", utc, episode, role, unsigned(local), unsigned(session->mission()),
			unsigned(session->missionGeneration()), unsigned(session->status()), unsigned(session->presentation()),
			unsigned(session->membership()), configuredHost ? publishTick : received ? received->snapshot.tick : 0,
			snapshotAge, configuredHost ? 0u : sendTick, diagnosticAcknowledged, diagnosticAckMs,
			diagnosticProjectiles, diagnosticProjectileUpdates);
		for (const auto& link : session->linkStats())
		{
			TFE_System::logWrite(LOG_MSG, "Coop",
				"CoopDiagnosticLink utc_ms=%lld local=%u peer=%u ack=%u tx_bytes=%llu rx_bytes=%llu queue_bytes=%zu"
				" peak_queue_bytes=%zu blocked_writes=%llu rx_age_ms=%lld ping_ms=%d ping_send_queue_ms=%d deferred_records=%zu",
				utc, unsigned(local), unsigned(link.slot),
				configuredHost && link.slot < MaxPlayers ? players[link.slot].inputAck : diagnosticAcknowledged,
				static_cast<unsigned long long>(link.sentBytes), static_cast<unsigned long long>(link.receivedBytes),
				link.queuedBytes, link.peakQueuedBytes, static_cast<unsigned long long>(link.blockedWrites),
				link.receiveAgeMs, link.roundTripMs, link.pingSendQueueMs, link.deferredRecords);
		}
	}

	void coopTraceRenderedCamera(bool reticle)
	{
		if (!motionTrace || !missionLoaded || !s_playerEye) { return; }
		const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
		TFE_System::logWrite(LOG_MSG, "Coop", "Motion rendered us=%lld input=%u x=%d y=%d z=%d yaw=%d reticle=%d",
			us, sendTick, s_eyePos.x, s_eyePos.y, s_eyePos.z, s32(s_eyeYaw), reticle);
	}

	void coopUnloadMission()
	{
		campaignKills = {};
		campaignKillsPending = false;
		exploredControls.clear();
		sound_stop(plansAnnouncement);
		plansAnnouncement = 0;
		plansVerdictPending = false;
		if (session && missionLoaded && automaticProbe)
		{
			logPerformance(Clock::now());
		}
		coopWorldClear();
		coopObjectsEnd();
		coopInteractionProbeEnd();
		blastFixtureSite = {};
		coopPickupProbeEnd();
		if (campaignProbeHostFire)
		{
			TFE_Input::setMouseButtonUp(MBUTTON_LEFT);
			campaignProbeHostFire = false;
		}
		if (probeHostForward)
		{
			TFE_Input::setKeyUp(KEY_W);
			if (movementProbe) { TFE_Input::setKeyUp(KEY_LSHIFT); }
			probeHostForward = false;
		}
		if (movementProbeJump)
		{
			TFE_Input::setKeyUp(KEY_SPACE);
			movementProbeJump = false;
		}
		weaponPickupProbeSawRifle = false;
		movementProbePlaced = false;
		ledgeProbePlaced = false;
		ledgeProbeStart = {};
		movementProbeWall = nullptr;
		const bool retrying = missionLoaded && session && session->restartingMission() && session->missionGeneration() != loadedGeneration;
		const bool carrying = missionLoaded && session && session->mission() > activeMission;
		if (retrying && configuredHost)
		{
			for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
			{
				carriedInventory[slot] = missionEntryInventory[slot];
				carriedLives[slot] = 3;
			}
		}
		if (carrying && configuredHost && !coopDedicated)
		{
			carriedInventory[0] = s_playerInfo;
			player_clearMissionInventory(*carriedInventory[0]);
			if (campaignProbe)
			{
				logCampaignInventory("departure", 0, *carriedInventory[0]);
			}
		}
		for (u8 slot = 0; slot < MaxPlayers; ++slot)
		{
			Player& player = players[slot];
			if ((slot || coopDedicated) && carrying && configuredHost && (player.body || detachedPlayers[slot]))
			{
				const auto& detached = detachedPlayers[slot];
				carriedInventory[slot] = detached ? detached->inventory : player.inventory;
				carriedLives[slot] = detached ? detached->equipment.lives : player.equipment.lives;
				player_clearMissionInventory(*carriedInventory[slot]);
				if (campaignProbe)
				{
					logCampaignInventory("departure", slot, *carriedInventory[slot]);
				}
			}
			removePlayer(player);
		}
		missionLoaded = false;
		spectatorSlot = UnassignedSlot;
		retryAt.reset();
		worldCheckpointRequest = worldCheckpointCapture = WorldSaveRequest::None;
		detachedPlayers.fill(std::nullopt);
		reconnectLastPoseTick.reset();
		equipmentProbeSector = -1;
		equipmentProbeClientTick = equipmentProbeMaskTick = 0;
		equipmentProbeProtectedHealth = equipmentProbeStep = 0;
		confiscateNewPlayers = false;
		activeMission = 0;
		startingSector = nullptr;
		playerModel = nullptr;
		playerWax = imperialWax = officerWax = plansWax = nullptr;
		plansObject = nullptr;
		publishedSectors.clear();
		receivedSectors.clear();
		replicaSurfaceMotion.clear();
		replicaPlanes.clear();
		recoveryRequests.fill(std::nullopt);
		recoveryRateLimit.fill({});
		extractionSources.clear();
		rally = {};
		rallyDeadline.reset();
		rallyActive = rallyStaged = dedicatedRooftopProbe = false;
		if (preCheatAi)
		{
			s_aiActive = *preCheatAi;
			preCheatAi.reset();
		}
		if (environmentProbeAi)
		{
			s_aiActive = *environmentProbeAi;
			environmentProbeAi.reset();
		}
		animationStart.reset();
		animationElapsed = 0;
		receivedSounds.clear();
		pickupNotices.clear();
		shotNotices.clear();
		localWeapon = {};
        publishedGoals.reset();
        securityCodesReady = securityCodesPublished = false;
        inf_clearSecurityCodes();
		receivedGoals.reset();
		nextSectorIndex = 0;
		probeDoorIndex = probeLiftIndex = -1;
		probeWorldSent = combatProbePlaced = pickupProbePlaced = false;
		hostRespawnProbeStaged = hostRespawnProbeSawDeath = hostRespawnProbeReported = false;
		pairDeathProbeAt = {};
		pairDeathProbeObserved = pairDeathProbeRevived = false;
		headlampProbePhase = 0;
		headlampProbeStartBattery = 0;
		actorProbePlaced = false;
		arsenalProbeGranted = false;
		publishTick = sendTick = hostSimulationTime = 0;
		localWaveSpeed = 0;
		weapon_resetCoopView();
	}

	void coopEnd()
	{
		coopUnloadMission();
		customMapIdentity.reset();
		carriedInventory.fill(std::nullopt);
		carriedLives.fill(std::nullopt);
		checkpointIdentity.reset();
		pendingCheckpoint.reset();
		entryCheckpoint.reset();
		pendingWorldRestore.reset();
		restoreGeometryBaseline.clear();
		restorePlaneBaseline.clear();
		worldCheckpointRestoreProbe = worldCheckpointPrimed = worldCheckpointApplying = false;
		worldCheckpointRequest = worldCheckpointCapture = WorldSaveRequest::None;
		worldCheckpointNotice.clear();
		if (session)
		{
			session->stop();
			session.reset();
		}
		configuredHost = frontEndOwned = automaticProbe = missionLoaded = networkFailed = allowActiveJoins = false;
		joiningPlayers.fill(false);
		advertiseLan = false;
		requestedDeathmatch.reset();
		requestedMode = GameMode::Campaign;
		requestedTeams.reset();
		requestedBots.reset();
		requestedTeamFriendlyFire = false;
		skipPresentation = presentationProbe = false;
		reconnectProbe = reconnectProbeStarted = false;
		equipmentProbe = false;
		requestedDifficulty = 1;
		requestedCheats = false;
		requestedResources = DefaultResourceMode;
		resourceAudit = false;
		resourceProbeCommand = 0;
		worldProbe = probeWorldSent = worldCheckpointCaptureProbe = worldCheckpointInspectProbe = false;
		objectProbe = false;
		combatProbe = combatProbePlaced = false;
		movementProbe = movementTapProbe = weaponPickupProbe = false;
		redKeyProbe = lifePickupProbe = false;
		roomLightProbe = remoteLampProbe = lightProbePlaced = false;
		lampProbeCaptures = lampProbeMask = 0;
		lampProbeMaskSince = {};
		probeHostLampStarted = probeHostLampEnded = false;
		fallProbe = sewerProbe = conveyorProbe = recoveryProbe = false;
		environmentReported = environmentStage = recoveryAnswered = 0;
		eyeFrames = {-1, -1};
		eyeCaptures = 0;
		lightProbeCapture = 0;
		flashProbeFrames = 0;
		lightProbeGuestFire = lightProbeLastFlash = {};
		ledgeProbeSlot = -1;
		motionTrace = motionDetail = false;
		feedbackTrace = feedbackFixture = lifeFixtureProtect = false;
		feedbackFixtureSerial = 0;
		briefingFixtureMouseDown = false;
		respawnProbe = respawnReplicaDead = false;
		respawnProbeMoveUntil = {};
		hostRespawnProbe = false;
		pickupProbe = pickupProbePlaced = campaignProbe = rallyProbe = false;
		jabbaProbe = false;
		actorProbe = CoopActorProbe::None;
		directionProbeTarget.clear();
		directionProbeDiagonal = false;
		arsenalProbe = false;
		coopConfigureActorProbe(actorProbe);
		interactionProbe = CoopInteractionKind::None;
		cueWindow = {};
		requestedMission = 1;
		requiredPlayers = 2;
	}
}
#else
#include <cstring>
#include <TFE_System/system.h>
namespace TFE_DarkForces
{
	bool coopOpenFrontEndLobby(const TFE_Coop::Endpoint&, const TFE_Coop::LobbySettings*,
		const std::string&, const std::string&, std::string& error, bool, bool)
	{
		error = "This private multiplayer build uses Winsock on Windows.";
		return false;
	}
	std::vector<std::string> coopInstalledMaps() { return {}; }
	const std::string& coopMapSelection() { static const std::string empty; return empty; }
	bool coopSelectCustomMap(const std::string&) { return false; }
	bool coopCanRejoin() { return false; }
	bool coopSavedRejoinEndpoint(TFE_Coop::Endpoint&, std::string&) { return false; }
	bool coopRejoinLastSession(std::string&, bool, bool) { return false; }
	TFE_Coop::Session* coopFrontEndSession() { return nullptr; }
	TFE_Coop::Session* coopMissionNetworkSession() { return nullptr; }
	void coopCloseFrontEndLobby() {}
	bool coopInManualMission() { return false; }
	bool coopInRunningMission() { return false; }
	bool coopRequestFrontEnd(const char*) { return false; }
	bool coopCancelReconnect() { return false; }
	bool coopAbortActiveMission() { return false; }
	bool coopLocalAppearanceOpen() { return false; }
	bool coopEndMissionForRoster() { return false; }
	bool coopReturnLobbyFromPresentation() { return false; }
	bool coopRetainedInGameLobby() { return false; }
	bool coopUnloadingToLobby() { return false; }
	bool coopKeepLobbyOnGameExit() { return false; }
	std::string coopTakeFrontEndRequest() { return {}; }
	bool coopFriendlyFire() { return false; }
	bool coopEnemyFriendlyFire() { return true; }
	bool coopCanDamagePlayer(s32, s32) { return true; }
    s32 coopSecurityClue(s32) { return -1; }
    bool coopDeathmatch() { return false; }
	bool coopDeathmatchFinished() { return false; }
	TFE_Coop::Team coopPlansBase() { return static_cast<TFE_Coop::Team>(0); }
	bool coopDeathmatchScore(TFE_Coop::DeathmatchScore&) { return false; }
	void coopApplyEnemyDamage(SecObject*, s32& health, s32 damage, s32) { health -= damage; }
	bool coopCampaignKillCount(s32, u16&) { return false; }
	void coopRecordDeath(s32, s32) {}
	bool coopRunCheat(s32) { return false; }

	bool coopConfigure(s32 argc, const char* argv[], bool)
	{
		for (s32 i = 1; i < argc; ++i)
		{
			if (!std::strncmp(argv[i], "--coop-", 7))
			{
				TFE_System::logWrite(LOG_ERROR, "Coop", "This experimental transport is available on Windows");
				return false;
			}
		}
		return true;
	}
	void coopSetDedicatedSpawn(SecObject*) {}
	bool coopEnabled() { return false; }
	bool coopClient() { return false; }
	bool coopAuthoritative() { return false; }
	s32 coopPlayerSlot(const SecObject*) { return -1; }
	bool coopPlayerBody(const SecObject*) { return false; }
	void coopObserveAvatarView(const SecObject*, s32, bool, bool, bool) {}
	const SecObject* coopTeammate(s32) { return nullptr; }
	const SecObject* coopAutomapPlayer(s32) { return nullptr; }
	s32 coopAutomapUniform(s32) { return -1; }
	s32 coopSnapshotAge() { return -1; }
	fixed16_16 coopApplyRoomLighting(const SecObject*) { return 0; }
	void coopRestoreRoomLighting() {}
	void coopCaptureRoomFlash(s32) {}
	SecObject* coopLivePlayer(s32) { return nullptr; }
	bool coopPlayerVelocity(const SecObject*, TFE_Jedi::vec3_fixed*) { return false; }
	bool coopDamageRemote(SecObject*, s32, s32, s32) { return false; }
	void coopPlayerTeleported(SecObject*, const TFE_Jedi::vec3_fixed&, s32) {}
	void coopPushRemote(SecObject*, const TFE_Jedi::vec3_fixed&) {}
	bool coopPlaceHostForRespawn() { return false; }
	bool coopCanRequestSuicide() { return false; }
	bool coopRequestSuicide() { return false; }
	s32 coopLivesRemaining() { return -1; }
	bool coopMissionFailed() { return false; }
	bool coopRetryingMission() { return false; }
	bool coopSpectating() { return false; }
	bool coopWaitingForCampaignSpawn() { return false; }
	void coopCycleSpectator(s32) {}
	SecObject* coopSpectatorView() { return nullptr; }
	bool coopSpectatorStatus(CoopSpectatorStatus&) { return false; }
	void coopTraceProjectileHit(s32, const SecObject*) {}
	void coopNoteProjectileSpawn(s32, s32) {}
	void coopNoteHostHurt() {}
	void coopReplicateSound(const char*, s32, s32, s32, s32, bool) {}
	void coopNotifyPickup(const SecObject*, s32) {}
	void coopNotifyLocalSound(s32, const char*) {}
	bool coopTraceWeaponFeedback() { return false; }
	bool coopPollLobby(s32&) { return false; }
	bool coopShowsPresentation() { return false; }
	bool coopCampaignEnding() { return false; }
	s32 coopDifficulty() { return 1; }
	bool coopPollPresentation(TFE_Coop::Presentation&) { return false; }
	bool coopSetPresentation(TFE_Coop::Presentation, s32, u16) { return false; }
	bool coopSetPresentation(TFE_Coop::Presentation, s32, u16, TFE_Coop::PresentationAdvance) { return false; }
	u8 coopPresentationSequence() { return 0; }
	u16 coopPresentationFilm() { return 0; }
	void coopVoteToSkip(bool) {}
	bool coopLocalPresentationVote() { return false; }
	void coopSkipTally(s32& voted, s32& connected) { voted = connected = 0; }
	void coopPresentationSeen() {}
	void coopPresentationFinished() {}
	bool coopAllPresentationFinished() { return false; }
	TFE_Coop::PresentationAdvance coopPresentationAdvance() { return {}; }
	bool coopPresentationProbe() { return false; }
	s32 coopCompetitiveTransitionMission() { return 0; }
	bool coopAdvanceCampaign() { return false; }
	void coopNoteExtractionTrigger(const void*, RSector*) {}
	RSector* coopExtractionTriggerSource(const void*) { return nullptr; }
	bool coopBeginExtraction(const void*, RSector*) { return false; }
	bool coopRallyStatus(TFE_Coop::RallyState&) { return false; }
	bool coopVoteExtraction(bool) { return false; }
	bool coopRequestRecovery(u8, u8) { return false; }
	bool coopAnswerRecovery(u32, bool) { return false; }
	bool coopRecoveryForPlayer(TFE_Coop::RecoveryState&) { return false; }
	std::string coopPlayerLabel(u8) { return {}; }
	bool coopCheckpointSettings(TFE_Coop::LobbySettings&, std::string&, std::string& error, std::vector<std::string>*)
	{
		error = "Multiplayer campaign checkpoints are available on Windows.";
		return false;
	}
	bool coopPrepareCheckpointResume(std::string& error)
	{
		error = "Multiplayer campaign checkpoints are available on Windows.";
		return false;
	}
	bool coopSaveCampaignCheckpoint(std::string& error)
	{
		error = "Multiplayer campaign checkpoints are available on Windows.";
		return false;
	}
	bool coopRestoreHostInventory() { return false; }
	bool coopMissionTransitioning() { return false; }
	const char* coopMissionGeometry(const char* level) { return level; }
	bool coopLoadMission(s32) { return true; }
	void coopPrepareAvatarArtwork() {}
	void coopUnloadMission() {}
	bool coopMissionFrame(s32, bool) { return true; }
	void coopTraceRenderedCamera(bool) {}
	void coopLogMultiplayerDiagnostics(bool) {}
	void coopObserveDrawnPlayers() {}
	PlayerInfo* coopRemoteInventory(const SecObject*) { return nullptr; }
	void coopRestorePartyInventory() {}
	CoopEquipment* coopRemoteEquipment(const SecObject*) { return nullptr; }
	void coopEnd() {}
}
#endif
