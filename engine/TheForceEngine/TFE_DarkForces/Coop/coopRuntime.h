#pragma once

#include <TFE_System/types.h>
#include <string>
#include <vector>

struct SecObject;
struct RSector;
namespace TFE_Jedi { struct vec3_fixed; }

namespace TFE_Coop { enum class Presentation : u8; enum class PresentationAdvance : u8; class Session; struct Endpoint; struct LobbySettings; struct RecoveryState; struct RallyState; struct DeathmatchScore; enum class Team : u8; }

namespace TFE_DarkForces
{
	struct CoopWorldCheckpoint;
	struct PlayerInfo;
	struct CoopEquipment;

	bool coopConfigure(s32 argc, const char* argv[], bool loadingSave);
	bool coopOpenFrontEndLobby(const TFE_Coop::Endpoint& endpoint, const TFE_Coop::LobbySettings* hostSettings,
		const std::string& name, const std::string& password, std::string& error, bool restoreWorld = false, bool joinAsNew = false);
	std::vector<std::string> coopInstalledMaps();
	const std::string& coopMapSelection();
	bool coopSelectCustomMap(const std::string& name);
	bool coopCanRejoin();
	bool coopSavedRejoinEndpoint(TFE_Coop::Endpoint& endpoint, std::string& error);
	bool coopRejoinLastSession(std::string& error, bool readyProbe = false, bool interactive = false);
	TFE_Coop::Session* coopFrontEndSession();
	TFE_Coop::Session* coopMissionNetworkSession();
	void coopCloseFrontEndLobby();
	bool coopInManualMission();
	bool coopInRunningMission();
	bool coopRequestFrontEnd(const char* message);
	bool coopCancelReconnect();
	bool coopAbortActiveMission();
	bool coopLocalAppearanceOpen();
	bool coopEndMissionForRoster();
	bool coopReturnLobbyFromPresentation();
	bool coopRetainedInGameLobby();
	bool coopUnloadingToLobby();
	bool coopKeepLobbyOnGameExit();
	std::string coopTakeFrontEndRequest();
	bool coopFriendlyFire();
	bool coopEnemyFriendlyFire();
	bool coopCanDamagePlayer(s32 attacker, s32 victim);
	bool coopDeathmatch();
	s32 coopSecurityClue(s32 inventoryFrame);
	bool coopDeathmatchFinished();
	TFE_Coop::Team coopPlansBase();
	bool coopDeathmatchScore(TFE_Coop::DeathmatchScore& score);
	void coopApplyEnemyDamage(SecObject* enemy, s32& health, s32 damage, s32 attacker);
	bool coopCampaignKillCount(s32 slot, u16& count);
	void coopRecordDeath(s32 victim, s32 attacker);
	bool coopRunCheat(s32 cheat);
	bool coopEnabled();
	void coopSetDedicatedSpawn(SecObject* marker);
	bool coopClient();
	bool coopAuthoritative();
	s32 coopPlayerSlot(const SecObject* body);
	bool coopPlayerBody(const SecObject* body);
	void coopObserveAvatarView(const SecObject* body, s32 view, bool enhanced, bool hd, bool avatarPose);
	const SecObject* coopTeammate(s32 slot);
	const SecObject* coopAutomapPlayer(s32 slot);
	s32 coopAutomapUniform(s32 slot);
	s32 coopSnapshotAge();
	s32 coopApplyRoomLighting(const SecObject* eye);
	void coopRestoreRoomLighting();
	void coopCaptureRoomFlash(s32 flash);
	SecObject* coopLivePlayer(s32 slot);
	bool coopPlayerVelocity(const SecObject* player, TFE_Jedi::vec3_fixed* velocity);
	bool coopDamageRemote(SecObject* body, s32 healthDamage, s32 shieldDamage, s32 attacker = -1);
	void coopPlayerTeleported(SecObject* body, const TFE_Jedi::vec3_fixed& previous, s32 sector);
	void coopPushRemote(SecObject* body, const TFE_Jedi::vec3_fixed& impulse);
	bool coopPlaceHostForRespawn();
	bool coopCanRequestSuicide();
	bool coopRequestSuicide();
	s32 coopLivesRemaining();
	bool coopMissionFailed();
	bool coopRetryingMission();
	s32 coopCompetitiveTransitionMission();
	struct CoopSpectatorStatus
	{
		u8 target = 255;
		s32 health = 0, shields = 0, ammo = 0, weapon = 0;
		s32 weaponFrame = 0, weaponLight = 0, pitch = 0;
		s32 headwaveSpeed = 0;
		bool waterMotion = false;
	};
	bool coopSpectating();
	bool coopWaitingForCampaignSpawn();
	void coopCycleSpectator(s32 direction);
	SecObject* coopSpectatorView();
	bool coopSpectatorStatus(CoopSpectatorStatus& status);
	void coopTraceProjectileHit(s32 ownerSlot, const SecObject* target);
	void coopNoteProjectileSpawn(s32 ownerSlot, s32 projectileType);
	void coopNoteHostHurt();
	void coopReplicateSound(const char* resource, s32 x, s32 y, s32 z, s32 exceptSlot = -1, bool dialogue = false);
	void coopNotifyPickup(const SecObject* player, s32 message);
	void coopNotifyLocalSound(s32 slot, const char* resource);
	bool coopTraceWeaponFeedback();
	bool coopPollLobby(s32& mission);
	bool coopCheckpointSettings(TFE_Coop::LobbySettings& settings, std::string& hostName, std::string& error,
		std::vector<std::string>* savedPlayers = nullptr);
	bool coopPrepareCheckpointResume(std::string& error);
	bool coopSaveCampaignCheckpoint(std::string& error);
	bool coopShowsPresentation();
	bool coopCampaignEnding();
	s32 coopDifficulty();
	bool coopPollPresentation(TFE_Coop::Presentation& step);
	bool coopSetPresentation(TFE_Coop::Presentation step, s32 skill, u16 film = 0);
	bool coopSetPresentation(TFE_Coop::Presentation step, s32 skill, u16 film, TFE_Coop::PresentationAdvance advance);
	u8 coopPresentationSequence();
	u16 coopPresentationFilm();
	void coopVoteToSkip(bool briefingConfirmation = false);
	bool coopLocalPresentationVote();
	void coopSkipTally(s32& voted, s32& connected);
	void coopPresentationSeen();
	void coopPresentationFinished();
	bool coopAllPresentationFinished();
	TFE_Coop::PresentationAdvance coopPresentationAdvance();
	bool coopPresentationProbe();
	bool coopAdvanceCampaign();
	void coopNoteExtractionTrigger(const void* mechanism, RSector* source);
	RSector* coopExtractionTriggerSource(const void* mechanism);
	bool coopBeginExtraction(const void* mechanism, RSector* completionSector);
	bool coopRallyStatus(TFE_Coop::RallyState& status);
	bool coopVoteExtraction(bool yes = true);
	bool coopRequestRecovery(u8 subject, u8 destination);
	bool coopAnswerRecovery(u32 id, bool accept);
	bool coopRecoveryForPlayer(TFE_Coop::RecoveryState& request);
	std::string coopPlayerLabel(u8 slot);
	bool coopRestoreHostInventory();
	bool coopMissionTransitioning();
	const char* coopMissionGeometry(const char* campaignLevel);
	bool coopLoadMission(s32 mission);
	void coopPrepareAvatarArtwork();
	void coopUnloadMission();
	bool coopMissionFrame(s32 delta, bool allowInput);
#ifdef _WIN32
	bool coopWorldCheckpointSettings(TFE_Coop::LobbySettings& settings, std::string& hostName,
		std::vector<std::string>& players, u16& port, std::string& error);
	bool coopPrepareWorldCheckpointResume(std::string& error);
	bool coopRequestWorldCheckpointSave(std::string& error);
	bool coopTakeWorldCheckpointSave();
	void coopSetWorldCheckpointNotice(std::string notice);
	std::string coopTakeWorldCheckpointNotice();
	bool coopTakeWorldCheckpointInspectProbe();
	const CoopWorldCheckpoint* coopTakeWorldCheckpointRestoreProbe();
	bool coopTakeWorldCheckpointCaptureProbe();
	bool coopReadWorldCheckpointProbe(CoopWorldCheckpoint& checkpoint, std::string& error);
	bool coopWriteWorldCheckpointProbe(const void* state, size_t size, std::string& error);
#endif
	void coopTraceRenderedCamera(bool reticle);
	void coopLogMultiplayerDiagnostics(bool incident = false);
	void coopObserveDrawnPlayers();
	PlayerInfo* coopRemoteInventory(const SecObject* body);
	void coopRestorePartyInventory();
	void coopEnd();
}
