#pragma once

#include "../player.h"
#include <vector>
#include <optional>
#include "../../../../session/session.h"

namespace TFE_DarkForces
{
	struct CoopCheckpointPlayer
	{
		std::string name;
		PlayerInfo inventory{};
	};

	struct CoopCheckpoint
	{
		TFE_Coop::LobbySettings settings;
		std::array<CoopCheckpointPlayer, TFE_Coop::MaxCampaignPlayers> players;
	};

	struct CoopWorldPlayer
	{
		static constexpr u32 DetachedObject = ~u32(0);
		u32 nativeObject = 0;
		std::string name;
		PlayerInfo inventory{};
		TFE_Coop::PlayerState state{};
		TFE_Coop::Character character = TFE_Coop::Character::Auto;
		TFE_Coop::Character assignedCharacter = TFE_Coop::Character::Auto;
		TFE_Coop::UniformColor uniform = TFE_Coop::UniformColor::Green;
		u32 invincibleUntil = 0;
		u32 superchargeUntil = 0;
		u32 reviveTick = 0;
		std::optional<PlayerInfo> confiscated;
		std::optional<PlayerInfo> entryInventory;
	};
	struct CoopWorldParty
	{
		TFE_Coop::LobbySettings settings;
		std::array<std::optional<CoopWorldPlayer>, TFE_Coop::MaxCampaignPlayers> players;
		std::array<TFE_Coop::SavedSeat, TFE_Coop::MaxCampaignPlayers> seats;
		u16 port = 0;
		bool dedicated = false;
	};

	// Native save payloads are local to the host profile and are never sent to peers.
	struct CoopWorldCheckpoint
	{
		u8 mission = 0;
		std::vector<u8> native;
		CoopWorldParty party;
	};
	bool coopReadWorldCheckpoint(const TFE_Coop::Compatibility& identity, CoopWorldCheckpoint& checkpoint, std::string& error);
	bool coopWriteWorldCheckpoint(const TFE_Coop::Compatibility& identity, const CoopWorldParty& party,
		const void* native, size_t size, std::string& error);

	void coopDescribeWorldCheckpointPlayer(const char* phase, const CoopWorldPlayer& player);
	bool coopHasRejoinTicket();
	bool coopWriteRejoinTicket(const TFE_Coop::RejoinTicket& ticket);
	bool coopReadRejoinTicket(TFE_Coop::RejoinTicket& ticket, std::string& error);
	bool coopReadCheckpoint(const TFE_Coop::Compatibility& identity, CoopCheckpoint& checkpoint, std::string& error);
	bool coopWriteCheckpoint(const TFE_Coop::Compatibility& identity, const CoopCheckpoint& checkpoint, std::string& error);
	const PlayerInfo* coopSavedPlayerInventory(const CoopCheckpoint& checkpoint, const std::string& name, bool host);
}
