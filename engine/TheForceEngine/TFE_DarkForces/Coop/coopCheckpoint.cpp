#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincrypt.h>

#ifdef _MSC_VER
#pragma comment(lib, "crypt32.lib")
#endif

#include "coopCheckpoint.h"
#include "coopDedicated.h"
#include "../../../../session/wire.h"
#include <TFE_FileSystem/paths.h>
#include <algorithm>
#include <filesystem>
#include <TFE_System/system.h>
#include <fstream>

namespace TFE_DarkForces
{
	namespace
	{
		using namespace TFE_Coop;

		constexpr char CheckpointName[] = "CoopCampaign.tfc";
		constexpr char WorldCheckpointName[] = "CoopWorld.tfc";
		constexpr u32 WorldMagic = 0x54465743; // TFWC
		constexpr u16 WorldVersion = 11;
		constexpr u16 AttachedWorldVersion = 9;
		constexpr size_t WorldHeaderSize = 4 + 2 + 4 + 32 + 1 + 4 + 4;
		constexpr size_t MaximumPartySize = 8192;
		constexpr size_t SavedPoseSize = Wire::LegacyPoseSize;
		constexpr JBool PlayerInfo::* WorldItems[] = {
			&PlayerInfo::itemPistol, &PlayerInfo::itemRifle, &PlayerInfo::itemAutogun, &PlayerInfo::itemMortar,
			&PlayerInfo::itemFusion, &PlayerInfo::itemConcussion, &PlayerInfo::itemCannon, &PlayerInfo::itemRedKey,
			&PlayerInfo::itemYellowKey, &PlayerInfo::itemBlueKey, &PlayerInfo::itemGoggles, &PlayerInfo::itemCleats,
			&PlayerInfo::itemMask, &PlayerInfo::itemPlans, &PlayerInfo::itemPhrik, &PlayerInfo::itemDatatape,
			&PlayerInfo::itemUnused, &PlayerInfo::itemNava, &PlayerInfo::itemDtWeapon,
			&PlayerInfo::itemCode1, &PlayerInfo::itemCode2, &PlayerInfo::itemCode3, &PlayerInfo::itemCode4,
			&PlayerInfo::itemCode5, &PlayerInfo::itemCode6, &PlayerInfo::itemCode7, &PlayerInfo::itemCode8, &PlayerInfo::itemCode9
		};
		constexpr s32 PlayerInfo::* WorldValues[] = {
			&PlayerInfo::ammoEnergy, &PlayerInfo::ammoPower, &PlayerInfo::ammoPlasma, &PlayerInfo::ammoDetonator,
			&PlayerInfo::ammoShell, &PlayerInfo::ammoMine, &PlayerInfo::ammoMissile, &PlayerInfo::pileSaveMarker,
			&PlayerInfo::shields, &PlayerInfo::health, &PlayerInfo::healthFract, &PlayerInfo::newWeapon,
			&PlayerInfo::curWeapon, &PlayerInfo::maxWeapon, &PlayerInfo::saveWeapon
		};
		constexpr size_t SavedInventorySize = 4 * (1 + std::size(WorldValues));
		static_assert(std::size(WorldItems) < 32);
		constexpr size_t MaximumNativeSave = 64 * 1024 * 1024;
		constexpr char RejoinName[] = "CoopLastSession.bin";
		constexpr u16 RejoinVersion = 2;
		constexpr size_t MaxProtectedTicket = 4096;
		constexpr std::array<u8, 4> Magic{ 'T', 'F', 'C', 'P' };
		constexpr u16 Version = 3;

		// Mission-local keys and goals, temporary effects, health and charge use the
		// normal native mission-entry reset. The following fields carry across missions.
		constexpr JBool PlayerInfo::* Ownership[] = {
			&PlayerInfo::itemPistol, &PlayerInfo::itemRifle, &PlayerInfo::itemAutogun,
			&PlayerInfo::itemMortar, &PlayerInfo::itemFusion, &PlayerInfo::itemConcussion,
			&PlayerInfo::itemCannon, &PlayerInfo::itemGoggles, &PlayerInfo::itemCleats, &PlayerInfo::itemMask
		};
		constexpr s32 PlayerInfo::* Counts[] = {
			&PlayerInfo::ammoEnergy, &PlayerInfo::ammoPower, &PlayerInfo::ammoPlasma,
			&PlayerInfo::ammoDetonator, &PlayerInfo::ammoShell, &PlayerInfo::ammoMine,
			&PlayerInfo::ammoMissile, &PlayerInfo::shields
		};
		static_assert(std::size(Ownership) <= 16);
		constexpr size_t PlayerSize = MaxPlayerName + 2 + 4 * std::size(Counts) + 2;
		constexpr size_t FileSize = Magic.size() + 2 + 4 + 32 + MaxServerName + 4 + MaxCampaignPlayers * PlayerSize + 4;

		bool fail(std::string& error, const char* message)
		{
			error = message;
			return false;
		}

		std::filesystem::path profilePath(const char* filename)
		{
			char path[TFE_MAX_PATH];
			TFE_Paths::appendPath(PATH_USER_DOCUMENTS, filename, path);
			return std::filesystem::u8path(path);
		}

		u32 checksum(const u8* bytes, size_t size)
		{
			// FNV-1a is used only to detect accidental corruption.
			u32 value = 2166136261u;
			for (size_t i = 0; i < size; ++i)
				value = (value ^ bytes[i]) * 16777619u;
			return value;
		}

		bool validName(const std::string& text, size_t width)
		{
			return text.size() <= width && std::all_of(text.begin(), text.end(),
				[](unsigned char c) { return c >= 32 && c <= 126; });
		}

		bool namesMatch(const std::string& first, const std::string& second)
		{
			const auto lower = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c; };
			return std::equal(first.begin(), first.end(), second.begin(), second.end(),
				[&](char a, char b) { return lower(a) == lower(b); });
		}

		bool validCheckpoint(const CoopCheckpoint& checkpoint)
		{
			const auto& config = checkpoint.settings;
			if (config.mission < 1 || config.mission > LastCampaignMission || config.difficulty > 2 ||
				config.capacity < 2 || config.capacity > MaxCampaignPlayers || config.serverName.empty() ||
				config.resourceMode > ResourceMode::Respawning ||
				!validName(config.serverName, MaxServerName) || checkpoint.players[0].name.empty())
				return false;

			for (size_t slot = 0; slot < MaxCampaignPlayers; ++slot)
			{
				const auto& entry = checkpoint.players[slot];
				if (entry.name.empty())
					continue;
				if (slot >= config.capacity || !validName(entry.name, MaxPlayerName))
					return false;
				for (size_t previous = 0; previous < slot; ++previous)
				{
					if (namesMatch(entry.name, checkpoint.players[previous].name))
						return false;
				}
				const auto& inventory = entry.inventory;
				if (inventory.curWeapon < 0 || inventory.curWeapon >= NativeWeaponCount ||
					inventory.maxWeapon < 0 || inventory.maxWeapon >= NativeWeaponCount)
					return false;
				for (auto field : Counts)
				{
					if (inventory.*field < 0 || inventory.*field > 65535)
						return false;
				}
			}
			return true;
		}

		void putName(Wire::Writer& out, const std::string& name, size_t width)
		{
			out.data.insert(out.data.end(), name.begin(), name.end());
			out.data.insert(out.data.end(), width - name.size(), 0);
		}

		bool getName(Wire::Reader& in, size_t width, std::string& name)
		{
			bool padding = false;
			for (size_t i = 0; i < width; ++i)
			{
				const u8 byte = in.u8();
				if (!byte)
					padding = true;
				else if (padding)
					return false;
				else
					name.push_back(char(byte));
			}
			return true;
		}

		void putWorldInventory(Wire::Writer& writer, const PlayerInfo& inventory)
		{
			u32 flags = 0;
			for (size_t i = 0; i < std::size(WorldItems); ++i)
				flags |= inventory.*WorldItems[i] ? (1u << i) : 0;
			writer.u32(flags);
			for (const auto member : WorldValues)
				writer.u32(u32(inventory.*member));
		}

		bool getWorldInventory(Wire::Reader& reader, PlayerInfo& inventory)
		{
			const u32 flags = reader.u32();
			for (size_t i = 0; i < std::size(WorldItems); ++i)
				inventory.*WorldItems[i] = (flags & (1u << i)) ? JTRUE : JFALSE;
			for (const auto member : WorldValues)
				inventory.*member = reader.i32();
			return !(flags >> std::size(WorldItems)) && inventory.curWeapon >= 0 &&
				inventory.curWeapon < NativeWeaponCount && inventory.maxWeapon >= 0 &&
				inventory.maxWeapon < NativeWeaponCount && inventory.health >= 0 && inventory.shields >= -1;
		}

		bool encodeWorldParty(const CoopWorldParty& party, Wire::Bytes& bytes)
		{
			const auto& config = party.settings;
			if (config.mission < 1 || config.mission > LastCampaignMission || config.difficulty > 2 ||
				config.capacity < 2 || config.capacity > MaxCampaignPlayers || (!party.dedicated && !party.players[0]) ||
				config.resourceMode > ResourceMode::Respawning || config.serverName.empty() ||
				!validName(config.serverName, MaxServerName))
				return false;
			Wire::Writer writer;
			putName(writer, config.serverName, MaxServerName);
			writer.u8(config.difficulty);
			writer.u8(config.capacity);
			writer.u8((config.allowCheats ? 1 : 0) | (config.friendlyFire ? 2 : 0) |
				(config.showPresentation ? 4 : 0) | (config.allowRecovery ? 8 : 0) | (u8(config.resourceMode) << 4) |
				(config.allowRunningJoins ? 64 : 0) | (party.dedicated ? 128 : 0));
			writer.u8((config.lives == LivesMode::ThreeLives ? 1 : 0) |
				(config.deathRespawn == DeathRespawn::MissionStart ? 2 : 0) |
                (config.randomizeSecurityCodes ? 4 : 0) | (!config.enemyFriendlyFire ? 8 : 0));
			u8 mask = 0;
			for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
				if (party.players[slot]) mask |= u8(1u << slot);
			if (!mask)
				return false;
			writer.u8(mask);
			for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
			{
				if (!party.players[slot])
					continue;
				const auto& player = *party.players[slot];
				const auto pose = Wire::encode(player.state, true);
				if (slot >= config.capacity || player.state.slot != slot || !Wire::validPlayer(player.state) ||
					pose.size() != SavedPoseSize || !validName(player.name, MaxPlayerName) || player.name.empty() ||
					(!party.dedicated && player.nativeObject == CoopWorldPlayer::DetachedObject) ||
					!characterAllowed(player.character, GameMode::Campaign, Team::Auto) ||
					!characterAllowed(player.assignedCharacter, GameMode::Campaign, Team::Auto) ||
					(player.character != Character::Auto && player.assignedCharacter != Character::Auto) ||
					!uniformAllowed(player.uniform, player.character, GameMode::Campaign))
					return false;
				putName(writer, player.name, MaxPlayerName);
				writer.u32(player.nativeObject);
				writer.u32(player.invincibleUntil);
				writer.u32(player.superchargeUntil);
				writer.u32(player.reviveTick);
				writer.data.insert(writer.data.end(), pose.begin(), pose.end());
				putWorldInventory(writer, player.inventory);
				writer.u8(u8(player.character) | (u8(player.assignedCharacter) << 4));
				writer.u8(u8(player.uniform));
				writer.u8(player.confiscated.has_value());
				if (player.confiscated)
					putWorldInventory(writer, *player.confiscated);
				writer.u8(player.entryInventory.has_value());
				if (player.entryInventory)
					putWorldInventory(writer, *player.entryInventory);
			}
			bytes = std::move(writer.data);
			return true;
		}

		bool decodeWorldParty(const Wire::Bytes& bytes, u16 version, u8 mission, CoopWorldParty& party)
		{
			const size_t partyHeader = MaxServerName + 4 + (version >= 9);
			const size_t seatSize = MaxPlayerName + 16 + SavedPoseSize + SavedInventorySize + 1 +
				(version >= 7) + (version >= 8) + (version >= 9);
			if (bytes.size() < partyHeader)
				return false;
			Wire::Reader reader(bytes);
			auto& config = party.settings;
			config.serverName.clear();
			if (!getName(reader, MaxServerName, config.serverName) || config.serverName.empty() ||
				!validName(config.serverName, MaxServerName))
				return false;
			config.mission = mission;
			config.difficulty = reader.u8();
			config.capacity = reader.u8();
			const u8 flags = reader.u8();
			const u8 rules = version >= 9 ? reader.u8() : 0;
			const u8 mask = reader.u8();
			party.dedicated = version >= 9 && (flags & 128);
			if (config.difficulty > 2 || config.capacity < 2 || config.capacity > MaxCampaignPlayers ||
				(version < 9 && flags > 127) || rules > 15 || !mask || (!party.dedicated && !(mask & 1)) ||
				(mask >> config.capacity))
				return false;
			config.allowCheats = flags & 1;
			config.friendlyFire = flags & 2;
			config.showPresentation = flags & 4;
			config.allowRecovery = flags & 8;
			config.resourceMode = static_cast<ResourceMode>((flags >> 4) & 3);
			config.allowRunningJoins = flags & 64;
			config.lives = rules & 1 ? LivesMode::ThreeLives : LivesMode::Unlimited;
			config.deathRespawn = rules & 2 ? DeathRespawn::MissionStart : DeathRespawn::NearestLivingTeammate;
            config.randomizeSecurityCodes = (rules & 4) != 0;
			config.enemyFriendlyFire = (rules & 8) == 0;
			size_t remaining = bytes.size() - partyHeader;
			for (u8 slot = 0; slot < config.capacity; ++slot)
			{
				if (!(mask & (1u << slot)))
					continue;
				if (remaining < seatSize)
					return false;
				remaining -= seatSize;
				auto& player = party.players[slot].emplace();
				if (!getName(reader, MaxPlayerName, player.name) || player.name.empty() ||
					!validName(player.name, MaxPlayerName))
					return false;
				player.nativeObject = reader.u32();
				if (player.nativeObject == CoopWorldPlayer::DetachedObject && (version < 10 || !party.dedicated))
					return false;
				player.invincibleUntil = reader.u32();
				player.superchargeUntil = reader.u32();
				player.reviveTick = reader.u32();
				Wire::Bytes pose(SavedPoseSize);
				for (auto& byte : pose) byte = reader.u8();
				if (!Wire::decode(pose, player.state, true) || player.state.slot != slot ||
					!getWorldInventory(reader, player.inventory))
					return false;
				if (version >= 7)
				{
					const auto choice = reader.u8();
					player.character = static_cast<Character>(version >= 11 ? choice & 15 : choice);
					player.assignedCharacter = static_cast<Character>(version >= 11 ? choice >> 4 : 0);
					if (!characterAllowed(player.character, GameMode::Campaign, Team::Auto) ||
						!characterAllowed(player.assignedCharacter, GameMode::Campaign, Team::Auto) ||
						(player.character != Character::Auto && player.assignedCharacter != Character::Auto))
						return false;
				}
				if (version >= 8)
				{
					player.uniform = static_cast<UniformColor>(reader.u8());
					if (!uniformAllowed(player.uniform, player.character, GameMode::Campaign))
						return false;
				}
				party.seats[slot].character = player.character;
				party.seats[slot].uniform = player.uniform;
				party.seats[slot].assignedCharacter = player.assignedCharacter;
				const u8 hasConfiscated = reader.u8();
				if (hasConfiscated)
				{
					if (hasConfiscated != 1 || remaining < SavedInventorySize ||
						!getWorldInventory(reader, player.confiscated.emplace()))
						return false;
					remaining -= SavedInventorySize;
				}
				if (version >= 9)
				{
					const u8 hasEntry = reader.u8();
					if (hasEntry)
					{
						if (hasEntry != 1 || remaining < SavedInventorySize ||
							!getWorldInventory(reader, player.entryInventory.emplace()))
							return false;
						remaining -= SavedInventorySize;
					}
				}
				for (u8 prior = 0; prior < slot; ++prior)
				{
					if (party.players[prior] && (namesMatch(party.players[prior]->name, player.name) ||
						(player.nativeObject != CoopWorldPlayer::DetachedObject &&
							party.players[prior]->nativeObject == player.nativeObject)))
						return false;
				}
			}
			return remaining == 0;
		}

		bool atomicReplace(const std::filesystem::path& target, const Wire::Bytes& bytes, std::string& error)
		{
			wchar_t temporary[MAX_PATH];
			if (!GetTempFileNameW(target.parent_path().c_str(), L"TFC", 0, temporary))
				return fail(error, "Could not create a temporary checkpoint file in the local TFE profile.");

			const HANDLE output = CreateFileW(temporary, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
				FILE_ATTRIBUTE_NORMAL, nullptr);
			DWORD written = 0;
			const bool flushed = output != INVALID_HANDLE_VALUE &&
				WriteFile(output, bytes.data(), DWORD(bytes.size()), &written, nullptr) &&
				written == bytes.size() && FlushFileBuffers(output);
			if (output != INVALID_HANDLE_VALUE)
				CloseHandle(output);
			if (flushed && MoveFileExW(temporary, target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				return true;

			DeleteFileW(temporary);
			return fail(error, "Could not write and replace the checkpoint. The previous checkpoint was retained.");
		}

		bool protectCredentials(Wire::Bytes& data, const wchar_t* label, Wire::Bytes& result)
		{
			DATA_BLOB plain{DWORD(data.size()), data.data()}, protectedData{};
			const bool ok = CryptProtectData(&plain, label, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &protectedData);
			const DWORD failure = ok ? ERROR_SUCCESS : GetLastError();
			SecureZeroMemory(plain.pbData, plain.cbData);
			if (!ok)
			{
				TFE_System::logWrite(LOG_WARNING, "Coop", "Windows protection failed (error %lu). Run under your usual Windows profile.",
					static_cast<unsigned long>(failure));
				return false;
			}
			result.assign(protectedData.pbData, protectedData.pbData + protectedData.cbData);
			LocalFree(protectedData.pbData);
			return true;
		}

		bool openCredentials(Wire::Bytes& encrypted, Wire::Bytes& data)
		{
			DATA_BLOB input{DWORD(encrypted.size()), encrypted.data()}, plain{};
			if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain))
			{
				const DWORD failure = GetLastError();
				TFE_System::logWrite(LOG_WARNING, "Coop", "Windows could not open saved credentials (error %lu). Use the original Windows profile.",
					static_cast<unsigned long>(failure));
				return false;
			}
			data.assign(plain.pbData, plain.pbData + plain.cbData);
			SecureZeroMemory(plain.pbData, plain.cbData);
			LocalFree(plain.pbData);
			return true;
		}

		bool encodeCheckpointSeats(const CoopWorldParty& party, Wire::Bytes& result)
		{
			if (!party.port)
				return false;
			Wire::Writer data;
			data.u16(party.port);
			for (u8 slot = party.dedicated ? 0 : 1; slot < MaxCampaignPlayers; ++slot)
			{
				const auto& credential = party.seats[slot].credential;
				if (party.players[slot].has_value() != (credential != decltype(SavedSeat::credential){}))
					return false;
				data.data.insert(data.data.end(), credential.begin(), credential.end());
			}
			return protectCredentials(data.data, L"TFE Cooperative Checkpoint Seats", result);
		}

		bool decodeCheckpointSeats(Wire::Bytes& protectedSeats, CoopWorldParty& party)
		{
			Wire::Bytes data;
			if (!openCredentials(protectedSeats, data))
				return false;
			Wire::Reader reader(data);
			bool valid = data.size() == 2 + (MaxCampaignPlayers - (party.dedicated ? 0 : 1)) * sizeof(SavedSeat::credential);
			if (valid)
			{
				party.port = reader.u16();
				valid = party.port != 0;
				for (u8 slot = party.dedicated ? 0 : 1; slot < MaxCampaignPlayers; ++slot)
				{
					auto& seat = party.seats[slot];
					for (auto& byte : seat.credential) byte = reader.u8();
					const auto& player = party.players[slot];
					valid &= player.has_value() == (seat.credential != decltype(SavedSeat::credential){});
					if (player)
						seat.name = player->name;
				}
			}
			SecureZeroMemory(data.data(), data.size());
			return valid;
		}
	}

	bool coopWriteWorldCheckpoint(const TFE_Coop::Compatibility& identity, const CoopWorldParty& party,
		const void* native, size_t size, std::string& error)
	{
		using namespace TFE_Coop;
		Wire::Bytes partyBytes;
		if (!native || !size || size > MaximumNativeSave || !encodeWorldParty(party, partyBytes))
			return fail(error, "The native world checkpoint has invalid world or party data.");
		Wire::Bytes seats;
		if (!encodeCheckpointSeats(party, seats) || seats.size() > MaxProtectedTicket)
			return fail(error, "Windows could not protect the saved party credentials. Run under your usual Windows profile.");
		partyBytes.insert(partyBytes.end(), seats.begin(), seats.end());
		partyBytes.push_back(u8(seats.size() >> 8));
		partyBytes.push_back(u8(seats.size()));
		Wire::Writer out;
		out.data.reserve(WorldHeaderSize + partyBytes.size() + size + 4);
		out.u32(WorldMagic);
		const bool hasDetachedPlayers = std::any_of(party.players.begin(), party.players.end(), [](const auto& player)
		{
			return player && player->nativeObject == CoopWorldPlayer::DetachedObject;
		});
		out.u16(hasDetachedPlayers ? WorldVersion : AttachedWorldVersion);
		out.u32(identity.build);
		out.data.insert(out.data.end(), identity.gameData.begin(), identity.gameData.end());
		out.u8(party.settings.mission);
		out.u32(u32(size));
		out.u32(u32(partyBytes.size()));
		out.data.insert(out.data.end(), partyBytes.begin(), partyBytes.end());
		const auto* bytes = static_cast<const u8*>(native);
		out.data.insert(out.data.end(), bytes, bytes + size);
		out.u32(checksum(out.data.data(), out.data.size()));
		return atomicReplace(profilePath(coopDedicated ? coopDedicatedSettings.checkpointFile.c_str() : WorldCheckpointName), out.data, error);
	}

	bool coopReadWorldCheckpoint(const TFE_Coop::Compatibility& identity, CoopWorldCheckpoint& checkpoint, std::string& error)
	{
		using namespace TFE_Coop;
		std::ifstream file(profilePath(coopDedicated ? coopDedicatedSettings.checkpointFile.c_str() : WorldCheckpointName), std::ios::binary | std::ios::ate);
		if (!file)
			return fail(error, "Could not open the native world checkpoint in this host profile.");
		const auto size = file.tellg();
		if (size <= std::streamoff(WorldHeaderSize + 4) || size > std::streamoff(WorldHeaderSize + MaximumNativeSave + MaximumPartySize + 4))
			return fail(error, "The native world checkpoint has an invalid length.");
		Wire::Bytes bytes(static_cast<size_t>(size));
		file.seekg(0);
		if (!file.read(reinterpret_cast<char*>(bytes.data()), size) || file.peek() != std::char_traits<char>::eof() || file.bad())
			return fail(error, "The native world checkpoint could not be read completely.");
		Wire::Reader in(bytes);
		const u32 magic = in.u32();
		const u16 version = in.u16();
		if (magic != WorldMagic || version < 4 || version > WorldVersion)
			return fail(error, "Unknown native world checkpoint format.");
		if (in.u32() != identity.build)
			return fail(error, "The native world checkpoint belongs to another engine build.");
		for (u8 byte : identity.gameData)
		{
			if (in.u8() != byte)
				return fail(error, "The native world checkpoint requires the host's original game data.");
		}
		const u8 mission = in.u8();
		const size_t worldSize = in.u32();
		const size_t partySize = in.u32();
		if (mission < 1 || mission > LastCampaignMission || !worldSize || worldSize > MaximumNativeSave ||
			!partySize || partySize > MaximumPartySize || worldSize + partySize != bytes.size() - WorldHeaderSize - 4)
			return fail(error, "The native world checkpoint has invalid mission or payload metadata.");
		const size_t end = bytes.size() - 4;
		const u32 expected = (u32(bytes[end]) << 24) | (u32(bytes[end + 1]) << 16) |
			(u32(bytes[end + 2]) << 8) | bytes[end + 3];
		if (expected != checksum(bytes.data(), end))
			return fail(error, "The native world checkpoint failed its integrity check.");
		const auto partyStart = bytes.begin() + WorldHeaderSize;
		const auto nativeStart = partyStart + partySize;
		CoopWorldCheckpoint result;
		auto partyEnd = nativeStart;
		if (version >= 5)
		{
			if (partySize < 2)
				return fail(error, "The native world checkpoint is missing saved credentials.");
			const size_t protectedSize = (size_t(nativeStart[-2]) << 8) | nativeStart[-1];
			if (!protectedSize || protectedSize > MaxProtectedTicket || protectedSize > partySize - 2)
				return fail(error, "The native world checkpoint has invalid saved credentials.");
			partyEnd = nativeStart - 2 - protectedSize;
		}
		if (!decodeWorldParty({partyStart, partyEnd}, version, mission, result.party))
			return fail(error, "The native world checkpoint contains invalid party state.");
		if (version >= 5)
		{
			Wire::Bytes protectedSeats(partyEnd, nativeStart - 2);
			if (!decodeCheckpointSeats(protectedSeats, result.party))
				return fail(error, "Could not open the saved party credentials. Use the original Windows host profile.");
		}
		result.mission = mission;
		result.native.assign(nativeStart, bytes.begin() + end);
		checkpoint = std::move(result);
		return true;
	}

	void coopDescribeWorldCheckpointPlayer(const char* phase, const CoopWorldPlayer& player)
	{
		const auto& pose = player.state;
		TFE_System::logWrite(LOG_MSG, "Coop", "World checkpoint seat %s slot=%u object=%u sector=%u pos=%d,%d,%d "
			"yaw=%d pitch=%d energy=%d battery=%d key=%d lives=%u alive=%d",
			phase, unsigned(pose.slot), player.nativeObject, unsigned(pose.sector), pose.x, pose.y, pose.z,
			pose.yaw, pose.pitch, player.inventory.ammoEnergy, pose.battery, int(player.inventory.itemRedKey != 0),
			unsigned(pose.lives), (pose.flags & TFE_Coop::Alive) != 0);
	}

	bool coopHasRejoinTicket()
	{
		std::error_code error;
		return std::filesystem::is_regular_file(profilePath(RejoinName), error);
	}

	bool coopWriteRejoinTicket(const TFE_Coop::RejoinTicket& ticket)
	{
		Wire::Writer data;
		data.u16(RejoinVersion);
		data.u16(Wire::ProtocolVersion);
		data.u8(ticket.slot);
		data.u8(ticket.mission);
		data.u16(ticket.endpoint.port);
		data.data.insert(data.data.end(), ticket.credential.begin(), ticket.credential.end());
		data.data.insert(data.data.end(), ticket.endpoint.address.begin(), ticket.endpoint.address.end());
		data.u8(0);
		data.data.insert(data.data.end(), ticket.name.begin(), ticket.name.end());
		Wire::Bytes bytes;
		if (!protectCredentials(data.data, L"TFE Cooperative Session", bytes))
			return false;
		std::string error;
		if (atomicReplace(profilePath(RejoinName), bytes, error))
			return true;
		TFE_System::logWrite(LOG_WARNING, "Coop", "%s", error.c_str());
		return false;
	}

	bool coopReadRejoinTicket(TFE_Coop::RejoinTicket& ticket, std::string& error)
	{
		std::ifstream file(profilePath(RejoinName), std::ios::binary | std::ios::ate);
		const auto length = file ? file.tellg() : std::streampos(-1);
		if (!file)
			return fail(error, "This game profile does not have a saved multiplayer session.");
		if (length <= 0 || length > std::streamoff(MaxProtectedTicket))
			return fail(error, "The saved multiplayer session has an invalid length.");
		Wire::Bytes bytes(static_cast<size_t>(length));
		file.seekg(0);
		if (!file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
			return fail(error, "Could not read the saved multiplayer session.");
		Wire::Bytes data;
		if (!openCredentials(bytes, data))
			return fail(error, "Windows could not open the saved session. Start the game under the Windows account that joined it.");
		constexpr size_t header = 8;
		const size_t addressOffset = header + ticket.credential.size();
		if (data.size() <= addressOffset || data.size() > addressOffset + 16 + TFE_Coop::MaxPlayerName)
			error = "The protected multiplayer session has an invalid record.";
		else
		{
			Wire::Reader reader(data);
			const u16 version = reader.u16();
			const u16 protocol = reader.u16();
			// Protocol 19 introduced protected checkpoint seats. Later releases can
			// reuse those tickets while always negotiating their own current wire version.
			if ((version != 1 && version != RejoinVersion) || protocol < 19 || protocol > Wire::ProtocolVersion)
				error = "The saved multiplayer session uses a different network protocol.";
			else
			{
				ticket.slot = reader.u8();
				ticket.mission = reader.u8();
				ticket.endpoint.port = reader.u16();
				const auto start = data.begin() + addressOffset;
				const auto end = version == 1 ? data.end() : std::find(start, data.end(), 0);
				if (end == start || end - start > 15 || (version > 1 && end == data.end()))
					error = "The protected multiplayer session has an invalid address.";
				else
				{
					std::copy_n(data.begin() + header, ticket.credential.size(), ticket.credential.begin());
					ticket.endpoint.address.assign(start, end);
					ticket.name = end == data.end() ? std::string{} : std::string(end + 1, data.end());
				}
			}
		}
		SecureZeroMemory(data.data(), data.size());
		return error.empty();
	}

	const PlayerInfo* coopSavedPlayerInventory(const CoopCheckpoint& checkpoint, const std::string& name, bool host)
	{
		if (name.empty())
			return nullptr;
		if (host)
			return namesMatch(checkpoint.players[0].name, name) ? &checkpoint.players[0].inventory : nullptr;
		for (size_t slot = 1; slot < checkpoint.players.size(); ++slot)
		{
			const auto& candidate = checkpoint.players[slot];
			if (namesMatch(candidate.name, name))
				return &candidate.inventory;
		}
		return nullptr;
	}

	bool coopWriteCheckpoint(const TFE_Coop::Compatibility& identity, const CoopCheckpoint& checkpoint, std::string& error)
	{
		if (!validCheckpoint(checkpoint))
			return fail(error, "The mission-entry checkpoint has invalid campaign or player data.");

		using namespace TFE_Coop;
		Wire::Writer out;
		out.data.reserve(FileSize);
		out.data.insert(out.data.end(), Magic.begin(), Magic.end());
		out.u16(Version);
		out.u32(identity.build);
		out.data.insert(out.data.end(), identity.gameData.begin(), identity.gameData.end());
		const auto& config = checkpoint.settings;
		putName(out, config.serverName, MaxServerName);
		out.u8(config.mission);
		out.u8(config.difficulty);
		out.u8(config.capacity);
		out.u8((config.allowCheats ? 1 : 0) | (config.friendlyFire ? 2 : 0) | (config.showPresentation ? 4 : 0) | (config.allowRecovery ? 8 : 0) |
			(u8(config.resourceMode) << 4) | (config.lives == LivesMode::ThreeLives ? 64 : 0) |
			(config.deathRespawn == DeathRespawn::MissionStart ? 128 : 0));
		for (const auto& entry : checkpoint.players)
		{
			putName(out, entry.name, MaxPlayerName);
			const auto& inventory = entry.inventory;
			u16 owned = 0;
			for (size_t i = 0; i < std::size(Ownership); ++i)
			{
				if (inventory.*Ownership[i])
					owned |= u16(1u << i);
			}
			out.u16(owned);
			for (auto field : Counts)
				out.u32(u32(inventory.*field));
			out.u8(u8(inventory.curWeapon));
			out.u8(u8(inventory.maxWeapon));
		}
		out.u32(checksum(out.data.data(), out.data.size()));
		return atomicReplace(profilePath(CheckpointName), out.data, error);
	}

	bool coopReadCheckpoint(const TFE_Coop::Compatibility& identity, CoopCheckpoint& checkpoint, std::string& error)
	{
		using namespace TFE_Coop;
		const auto path = profilePath(CheckpointName);
		std::ifstream file(path, std::ios::binary);
		if (!file)
		{
			std::error_code status;
			const bool exists = std::filesystem::exists(path, status);
			return fail(error, exists || status ? "Could not open the local campaign checkpoint." :
				"No multiplayer campaign checkpoint has been saved in this TFE profile.");
		}

		Wire::Bytes bytes(FileSize + 1);
		file.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
		const std::streamsize size = file.gcount();
		if (file.bad() || size < std::streamsize(Magic.size() + 2) || !std::equal(Magic.begin(), Magic.end(), bytes.begin()))
			return fail(error, "The local campaign checkpoint is truncated or invalid.");

		Wire::Reader in(bytes);
		in.u32(); // File magic was verified above.
		const u16 version = in.u16();
		if (version != 2 && version != Version)
			return fail(error, "This campaign checkpoint requires a different cooperative save format.");
		if (size != FileSize)
			return fail(error, "The local campaign checkpoint has an invalid length.");
		const size_t bodySize = FileSize - 4;
		const u32 expected = (u32(bytes[bodySize]) << 24) | (u32(bytes[bodySize + 1]) << 16) |
			(u32(bytes[bodySize + 2]) << 8) | bytes[bodySize + 3];
		if (checksum(bytes.data(), bodySize) != expected)
			return fail(error, "The local campaign checkpoint failed its integrity check.");
		if (in.u32() != identity.build)
			return fail(error, "The campaign checkpoint was created by an incompatible engine build.");
		for (u8 byte : identity.gameData)
		{
			if (in.u8() != byte)
				return fail(error, "The campaign checkpoint requires the original game data used by its host.");
		}

		CoopCheckpoint result;
		auto& config = result.settings;
		config.serverName.clear();
		if (!getName(in, MaxServerName, config.serverName))
			return fail(error, "The local campaign checkpoint contains an invalid server name.");
		config.mission = in.u8();
		config.difficulty = in.u8();
		config.capacity = in.u8();
		const u8 flags = in.u8();
		if (version == 2 && (flags & ~63))
			return fail(error, "The local campaign checkpoint contains unsupported session settings.");
		config.allowCheats = (flags & 1) != 0;
		config.friendlyFire = (flags & 2) != 0;
		config.showPresentation = (flags & 4) != 0;
		config.allowRecovery = (flags & 8) != 0;
		config.resourceMode = static_cast<ResourceMode>((flags >> 4) & 3);
		config.lives = flags & 64 ? LivesMode::ThreeLives : LivesMode::Unlimited;
		config.deathRespawn = flags & 128 ? DeathRespawn::MissionStart : DeathRespawn::NearestLivingTeammate;
		for (auto& entry : result.players)
		{
			if (!getName(in, MaxPlayerName, entry.name))
				return fail(error, "The local campaign checkpoint contains an invalid player name.");
			auto& inventory = entry.inventory;
			const u16 owned = in.u16();
			if (owned >> std::size(Ownership))
				return fail(error, "The local campaign checkpoint contains unsupported equipment.");
			for (size_t i = 0; i < std::size(Ownership); ++i)
				inventory.*Ownership[i] = (owned & (1u << i)) ? JTRUE : JFALSE;
			for (auto field : Counts)
				inventory.*field = in.i32();
			inventory.curWeapon = in.u8();
			inventory.maxWeapon = in.u8();
			inventory.newWeapon = -1;
		}
		if (!validCheckpoint(result))
			return fail(error, "The local campaign checkpoint contains invalid campaign or player data.");

		checkpoint = std::move(result);
		return true;
	}
}
#endif
