#pragma once

#ifdef _WIN32
#include "../../../../session/session.h"
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <map>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace TFE_DarkForces
{
	inline bool coopValidMapDirectory(std::string_view name)
	{
		return !name.empty() && name.size() <= 48 &&
			name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == name.npos;
	}

	struct CoopDedicatedSettings
	{
		TFE_Coop::Endpoint endpoint{"127.0.0.1", 33101};
		TFE_Coop::LobbySettings lobby;
		std::string password;
		std::string customMap;
		std::string checkpointFile = "CoopDedicatedWorld.tfc";
		bool restoreCheckpoint = false;
		bool autosaveOnEmpty = false;
		std::vector<std::uint8_t> rotation;
		std::uint8_t rebels = 0;
		std::uint8_t imperials = 0;
		std::uint8_t minimum = 1;
		std::uint8_t intermission = 5;
		bool advertise = false;
		bool botOnly = false;
		bool metrics = false;
	};

	inline CoopDedicatedSettings coopDedicatedSettings;
	inline bool coopDedicated = false;
	inline bool coopDedicatedRestart = false;
	inline bool coopDedicatedFeedbackFixture = false;
	inline bool coopDedicatedRestoreRequested = false;

	inline std::string_view dedicatedTrim(std::string_view text)
	{
		const auto start = text.find_first_not_of(" \t\r");
		if (start == text.npos)
			return {};
		return text.substr(start, text.find_last_not_of(" \t\r") - start + 1);
	}

	inline bool dedicatedNumber(std::string_view text, int low, int high, int& value)
	{
		if (text.empty())
			return false;
		const auto converted = std::from_chars(text.data(), text.data() + text.size(), value);
		return converted.ec == std::errc{} && converted.ptr == text.data() + text.size() && value >= low && value <= high;
	}

	inline bool coopParseDedicatedSettings(std::istream& file, CoopDedicatedSettings& parsedSettings, std::string& error)
	{
		using namespace TFE_Coop;
		CoopDedicatedSettings settings;
		settings.lobby.showPresentation = false;
		settings.lobby.allowRunningJoins = true;
		std::map<std::string, std::string> values;
		std::string line;
		for (std::size_t number = 1; std::getline(file, line); ++number)
		{
			// Windows editors may place a UTF-8 byte order mark at the start of the file.
			if (number == 1 && line.compare(0, 3, "\xEF\xBB\xBF") == 0)
				line.erase(0, 3);
			const auto text = dedicatedTrim(line);
			if (text.empty() || text.front() == '#')
				continue;
			const auto equals = text.find('=');
			if (number > 128 || line.size() > 512 || equals == text.npos || equals == 0 ||
				!values.emplace(dedicatedTrim(text.substr(0, equals)), dedicatedTrim(text.substr(equals + 1))).second)
			{
				error = "Invalid or repeated setting on line " + std::to_string(number) + ".";
				return false;
			}
		}

		const auto take = [&](const char* key, auto&& apply)
		{
			const auto entry = values.find(key);
			if (entry == values.end())
				return true;
			if (!apply(entry->second))
			{
				error = std::string("Invalid value for ") + key + ".";
				return false;
			}
			values.erase(entry);
			return true;
		};
		const auto number = [&](const char* key, int low, int high, auto& dest)
		{
			return take(key, [&](std::string_view value)
			{
				int parsed = 0;
				if (!dedicatedNumber(value, low, high, parsed))
					return false;
				dest = static_cast<std::decay_t<decltype(dest)>>(parsed);
				return true;
			});
		};
		const auto string = [&](const char* key, std::size_t limit, std::string& dest)
		{
			return take(key, [&](const std::string& value)
			{
				if (value.size() > limit || std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 0x20; }))
					return false;
				dest = value;
				return true;
			});
		};

		auto& lobby = settings.lobby;
		if (!take("mode", [&](std::string_view value)
		{
			if (value == "campaign") lobby.mode = GameMode::Campaign;
			else if (value == "deathmatch") lobby.mode = GameMode::Deathmatch;
			else if (value == "team-deathmatch") lobby.mode = GameMode::TeamDeathmatch;
			else if (value == "capture-the-plans") lobby.mode = GameMode::CaptureThePlans;
			else return false;
			return true;
		}))
			return false;
		const bool match = competitive(lobby.mode);
		const int maxMission = lobby.mode == GameMode::CaptureThePlans ? 2 : LastCampaignMission;
		lobby.allowRecovery = !match;
		lobby.allowRunningJoins = !match;
		bool friendlyFire = false;
		if (!string("name", MaxServerName, lobby.serverName) || !string("bind", 15, settings.endpoint.address) ||
			!string("password", MaxLobbyPassword, settings.password) ||
			!number("port", 1, 65535, settings.endpoint.port) ||
			!number("players", 2, match ? MaxPlayers : MaxCampaignPlayers, lobby.capacity) ||
			!number("mission", 1, maxMission, lobby.mission) ||
			!number("difficulty", 0, 2, lobby.difficulty) ||
			!number("minimum_players", 1, lobby.capacity, settings.minimum) ||
			!number("rebel_bots", 0, lobby.capacity, settings.rebels) ||
			!number("imperial_bots", 0, lobby.capacity, settings.imperials) ||
			!number("friendly_fire", 0, 1, friendlyFire) ||
			!number("score_limit", 1, 50, lobby.deathmatch.fragLimit) ||
			!number("time_limit", 15, 3600, lobby.deathmatch.seconds) ||
			!number("intermission_seconds", 1, 120, settings.intermission) ||
			!number("plans_return", 5, 120, lobby.deathmatch.plansReturnSeconds) ||
			!number("crouch_animations", match ? 0 : 1, 1, lobby.competitiveCrouchAnimations) ||
			!number("advertise_lan", 0, 1, settings.advertise) ||
			!number("bot_only", 0, 1, settings.botOnly) ||
			!number("metrics", 0, 1, settings.metrics))
			return false;
		if (!number("show_briefings", 0, match ? 0 : 1, lobby.showPresentation) ||
            !number("randomize_security_codes", 0, match ? 0 : 1, lobby.randomizeSecurityCodes) ||
			!number("enemy_friendly_fire", match ? 1 : 0, 1, lobby.enemyFriendlyFire) ||
			!number("allow_recovery", 0, match ? 0 : 1, lobby.allowRecovery) ||
			!number("allow_cheats", 0, match ? 0 : 1, lobby.allowCheats) ||
			!number("allow_running_joins", 0, 1, lobby.allowRunningJoins) ||
			!number("resource_mode", 0, match ? 0 : int(ResourceMode::Respawning), lobby.resourceMode))
			return false;
		if (!take("lives", [&](std::string_view value)
		{
			if (match) return false;
			if (value == "unlimited") lobby.lives = LivesMode::Unlimited;
			else if (value == "three") lobby.lives = LivesMode::ThreeLives;
			else return false;
			return true;
		}) || !take("death_respawn", [&](std::string_view value)
		{
			if (match) return false;
			if (value == "nearest-teammate") lobby.deathRespawn = DeathRespawn::NearestLivingTeammate;
			else if (value == "mission-start") lobby.deathRespawn = DeathRespawn::MissionStart;
			else return false;
			return true;
		}))
			return false;
		if (!take("checkpoint_file", [&](const std::string& value)
		{
			if (match || value.size() < 5 || value.size() > 80 || value.substr(value.size() - 4) != ".tfc" ||
				value.front() == '.' || value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") != value.npos)
				return false;
			settings.checkpointFile = value;
			return true;
		}) || !number("restore_checkpoint", 0, match ? 0 : 1, settings.restoreCheckpoint) ||
			!number("autosave_on_empty", 0, match ? 0 : 1, settings.autosaveOnEmpty))
			return false;
		if (!take("custom_map", [&](const std::string& value)
		{
			if (!coopValidMapDirectory(value))
				return false;
			settings.customMap = value;
			return true;
		}))
			return false;
		if (!take("rotation", [&](std::string_view value)
		{
			if (!match)
				return false;
			while (true)
			{
				const auto comma = value.find(',');
				int mission = 0;
				if (settings.rotation.size() >= 32 || !dedicatedNumber(dedicatedTrim(value.substr(0, comma)), 1, maxMission, mission))
					return false;
				settings.rotation.push_back(static_cast<std::uint8_t>(mission));
				if (comma == value.npos)
					break;
				value.remove_prefix(comma + 1);
			}
			return true;
		}))
			return false;
		if (file.bad())
		{
			error = "Cannot read the dedicated server configuration.";
			return false;
		}
		if (!values.empty())
		{
			error = "Unknown dedicated server configuration key.";
			return false;
		}
		const int bots = settings.rebels + settings.imperials;
		if ((!match && bots) || bots + (settings.botOnly ? 0 : settings.minimum) > lobby.capacity ||
			(settings.botOnly && bots < 2) || (settings.botOnly && teamMode(lobby.mode) && (!settings.rebels || !settings.imperials)))
		{
			error = "Bot counts and minimum players must fit the selected mode and capacity.";
			return false;
		}
		if (match)
			lobby.competitiveFriendlyFire = friendlyFire;
		else
			lobby.friendlyFire = friendlyFire;
		if (lobby.serverName.empty())
		{
			error = "Enter a dedicated server name.";
			return false;
		}
		auto address = std::string_view(settings.endpoint.address);
		for (int part = 0; part < 4; ++part)
		{
			const auto dot = address.find('.');
			int octet;
			if ((part < 3) != (dot != address.npos) || !dedicatedNumber(address.substr(0, dot), 0, 255, octet))
			{
				error = "Enter a literal IPv4 bind address.";
				return false;
			}
			if (dot != address.npos)
				address.remove_prefix(dot + 1);
		}
		parsedSettings = std::move(settings);
		return true;
	}

	inline bool coopReadDedicatedSettings(const std::filesystem::path& path, std::string& error)
	{
		std::ifstream file(path);
		if (!file)
		{
			error = "Cannot open the dedicated server configuration.";
			return false;
		}
		if (!coopParseDedicatedSettings(file, coopDedicatedSettings, error))
			return false;
		coopDedicatedRestoreRequested = coopDedicatedSettings.restoreCheckpoint;
		return true;
	}
}
#else
namespace TFE_DarkForces { inline constexpr bool coopDedicated = false; }
#endif

