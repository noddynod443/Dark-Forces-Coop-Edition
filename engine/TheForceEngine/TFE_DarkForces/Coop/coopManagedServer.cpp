#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "coopManagedServer.h"
#include <TFE_FileSystem/paths.h>
#include <bitset>
#include <filesystem>
#include <iomanip>
#include <sstream>

namespace TFE_DarkForces
{
	using namespace TFE_Coop;
	namespace
	{
		namespace fs = std::filesystem;

		struct Handle
		{
			HANDLE value = nullptr;
			explicit Handle(HANDLE handle = nullptr) : value(handle) {}
			~Handle() { if (value) CloseHandle(value); }
			Handle(const Handle&) = delete;
			Handle& operator=(const Handle&) = delete;
		};

		struct ProcessIdentity
		{
			DWORD pid = 0;
			u64 created = 0;
		};

		fs::path localProfile;
		Handle listenerMarker;
		ProcessIdentity localProcess;
		std::string lastStatus;

		fs::path profiles()
		{
			return fs::u8path(TFE_Paths::getPath(PATH_USER_DOCUMENTS)) / "DedicatedServers";
		}

		fs::path profile(u16 port)
		{
			return profiles() / std::to_string(port);
		}

		std::wstring mutexName(u16 port, const wchar_t* operation)
		{
			return std::wstring(L"Local\\TFE.Dedicated.") + operation + L"." + std::to_wstring(port);
		}

		u64 processCreation(HANDLE process)
		{
			FILETIME created{}, ended{}, kernel{}, user{};
			return process && GetProcessTimes(process, &created, &ended, &kernel, &user) ?
				(u64(created.dwHighDateTime) << 32) | created.dwLowDateTime : 0;
		}

		std::wstring executablePath(HANDLE process)
		{
			wchar_t path[TFE_MAX_PATH]{};
			DWORD length = TFE_MAX_PATH;
			return QueryFullProcessImageNameW(process, 0, path, &length) ? std::wstring(path, length) : L"";
		}

		bool running(ProcessIdentity identity)
		{
			if (!identity.pid || !identity.created)
				return false;
			const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, identity.pid));
			if (!process.value || WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT ||
				processCreation(process.value) != identity.created)
				return false;
			const auto actual = executablePath(process.value);
			const auto expected = executablePath(GetCurrentProcess());
			return !actual.empty() && !expected.empty() &&
				CompareStringOrdinal(actual.c_str(), -1, expected.c_str(), -1, TRUE) == CSTR_EQUAL;
		}

		bool replaceText(const fs::path& destination, const std::string& body)
		{
			auto temporary = destination;
			temporary += L".tmp." + std::to_wstring(GetCurrentProcessId());
			{
				std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
				stream << body;
				stream.close();
				if (!stream)
				{
					std::error_code ignored;
					fs::remove(temporary, ignored);
					return false;
				}
			}
			if (MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING))
				return true;
			std::error_code ignored;
			fs::remove(temporary, ignored);
			return false;
		}

		ProcessIdentity launchedProcess(const fs::path& directory)
		{
			ProcessIdentity identity;
			std::ifstream file(directory / "ManagedLaunch.txt");
			file >> identity.pid >> identity.created;
			return identity;
		}

		void writeSettings(std::ostream& stream, const CoopDedicatedSettings& settings)
		{
			const auto& lobby = settings.lobby;
			const char* mode = lobby.mode == GameMode::Campaign ? "campaign" : lobby.mode == GameMode::Deathmatch ?
				"deathmatch" : lobby.mode == GameMode::TeamDeathmatch ? "team-deathmatch" : "capture-the-plans";
			stream << "name=" << lobby.serverName << '\n'
				<< "mode=" << mode << '\n'
				<< "bind=" << settings.endpoint.address << '\n'
				<< "port=" << settings.endpoint.port << '\n'
				<< "password=" << settings.password << '\n'
				<< "players=" << unsigned(lobby.capacity) << '\n'
				<< "minimum_players=" << unsigned(settings.minimum) << '\n'
				<< "mission=" << unsigned(lobby.mission) << '\n'
				<< "advertise_lan=" << settings.advertise << '\n'
				<< "allow_running_joins=" << lobby.allowRunningJoins << '\n'
				<< "metrics=" << settings.metrics << '\n';
			if (!settings.customMap.empty())
				stream << "custom_map=" << settings.customMap << '\n';
			if (lobby.mode == GameMode::Campaign)
			{
				stream << "difficulty=" << unsigned(lobby.difficulty) << '\n'
					<< "resource_mode=" << int(lobby.resourceMode) << '\n'
					<< "friendly_fire=" << lobby.friendlyFire << '\n'
					<< "allow_cheats=" << lobby.allowCheats << '\n'
					<< "allow_recovery=" << lobby.allowRecovery << '\n'
					<< "show_briefings=" << lobby.showPresentation << '\n'
                    << "randomize_security_codes=" << lobby.randomizeSecurityCodes << '\n'
					<< "enemy_friendly_fire=" << lobby.enemyFriendlyFire << '\n'
					<< "lives=" << (lobby.lives == LivesMode::ThreeLives ? "three" : "unlimited") << '\n'
					<< "death_respawn=" << (lobby.deathRespawn == DeathRespawn::MissionStart ? "mission-start" : "nearest-teammate") << '\n'
					<< "checkpoint_file=" << settings.checkpointFile << '\n'
					<< "restore_checkpoint=" << settings.restoreCheckpoint << '\n'
					<< "autosave_on_empty=" << settings.autosaveOnEmpty << '\n';
				return;
			}
			stream << "friendly_fire=" << lobby.competitiveFriendlyFire << '\n'
				<< "rebel_bots=" << unsigned(settings.rebels) << '\n'
				<< "imperial_bots=" << unsigned(settings.imperials) << '\n'
				<< "score_limit=" << unsigned(lobby.deathmatch.fragLimit) << '\n'
				<< "time_limit=" << unsigned(lobby.deathmatch.seconds) << '\n'
				<< "plans_return=" << unsigned(lobby.deathmatch.plansReturnSeconds) << '\n'
				<< "crouch_animations=" << lobby.competitiveCrouchAnimations << '\n'
				<< "intermission_seconds=" << unsigned(settings.intermission) << '\n'
				<< "bot_only=" << settings.botOnly << '\n';
			if (!settings.rotation.empty())
			{
				stream << "rotation=" << unsigned(settings.rotation.front());
				for (size_t index = 1; index < settings.rotation.size(); ++index)
					stream << ',' << unsigned(settings.rotation[index]);
				stream << '\n';
			}
		}

		unsigned count(PlayerMask seats)
		{
			return unsigned(std::bitset<MaxPlayers>(seats).count());
		}
	}

	ManagedDedicatedStart configureManagedDedicated(int argc, char* argv[], std::string& error)
	{
		for (int index = 1; index < argc; ++index)
		{
			if (std::string_view(argv[index]) != "--coop-managed-server")
				continue;
			int port;
			if (index + 2 >= argc || !dedicatedNumber(argv[index + 1], 1, 65535, port))
			{
				error = "Invalid managed dedicated server arguments.";
				return ManagedDedicatedStart::Failed;
			}
			const std::string request = argv[index + 2];
			if (request.empty() || request.size() > 45 || request.find_first_not_of("0123456789-") != request.npos)
			{
				error = "Invalid managed dedicated server request.";
				return ManagedDedicatedStart::Failed;
			}
			const auto directory = profile(u16(port));
			const auto markerName = mutexName(u16(port), L"Server");
			listenerMarker.value = CreateMutexW(nullptr, FALSE, markerName.c_str());
			const auto markerError = GetLastError();
			if (!listenerMarker.value || markerError == ERROR_ALREADY_EXISTS)
			{
				error = "A managed dedicated server is already using this port.";
				return ManagedDedicatedStart::Failed;
			}
			localProfile = directory;
			localProcess = {GetCurrentProcessId(), processCreation(GetCurrentProcess())};
			coopDedicatedSettings.endpoint.port = u16(port);
			const auto config = localProfile / ("start-" + request + ".cfg");
			const bool parsed = coopReadDedicatedSettings(config, error);
			// The launch request is single-use, including any lobby password it carried.
			std::error_code ignored;
			fs::remove(config, ignored);
			if (!parsed || coopDedicatedSettings.endpoint.port != port)
			{
				if (error.empty())
					error = "The dedicated configuration port changed during startup.";
				publishManagedDedicatedStatus(nullptr, error);
				return ManagedDedicatedStart::Failed;
			}
			const auto path = localProfile.generic_u8string() + "/";
			TFE_Paths::setPath(PATH_USER_DOCUMENTS, path.c_str());
			TFE_Paths::setPath(PATH_PROGRAM_DATA, path.c_str());
			return ManagedDedicatedStart::Started;
		}
		return ManagedDedicatedStart::Unrequested;
	}

	void publishManagedDedicatedStatus(const Session* session, const std::string& error)
	{
		if (localProfile.empty())
			return;
		const auto& config = coopDedicatedSettings;
		const auto& lobby = session ? session->lobbySettings() : config.lobby;
		const auto membership = session ? session->membership() : 0;
		const auto bots = session ? session->bots() : 0;
		const auto reserved = session ? session->reservedSlots() : 0;
		int total = 0, samples = 0;
		if (session)
			for (u8 slot = 0; slot < lobby.capacity; ++slot)
			{
				const auto ping = session->lobbyPlayer(slot).pingMs;
				if ((membership & ~bots & playerBit(slot)) && ping >= 0)
				{
					total += ping;
					++samples;
				}
			}
		std::ostringstream status;
		status << localProcess.pid << ' ' << localProcess.created << ' '
			<< std::quoted(config.endpoint.address) << ' ' << config.endpoint.port << ' '
			<< std::quoted(lobby.serverName) << ' ' << int(lobby.mode) << ' '
			<< int(session ? session->status() : SessionStatus::Failed) << ' '
			<< unsigned(session && session->mission() ? session->mission() : lobby.mission) << ' '
			<< count(membership & ~bots) << ' ' << count(bots) << ' '
			<< (int(lobby.capacity) - int(count(membership | reserved))) << ' '
			<< (samples ? total / samples : -1) << ' ' << std::quoted(error) << '\n';
		const auto message = status.str();
		if (lastStatus != message && replaceText(localProfile / "ManagedStatus.txt", message))
			lastStatus = message;
	}

	bool launchManagedDedicated(const CoopDedicatedSettings& settings, std::string& error)
	{
		if (!settings.endpoint.port ||
			settings.lobby.serverName.find_first_of("\r\n") != std::string::npos ||
			settings.endpoint.address.find_first_of("\r\n") != std::string::npos ||
			settings.password.find_first_of("\r\n") != std::string::npos ||
			settings.checkpointFile.find_first_of("\r\n") != std::string::npos)
		{
			error = "The dedicated configuration contains an invalid field.";
			return false;
		}
		std::ostringstream generated;
		writeSettings(generated, settings);
		std::istringstream input(generated.str());
		CoopDedicatedSettings validated;
		if (!coopParseDedicatedSettings(input, validated, error))
			return false;

		const auto port = settings.endpoint.port;
		const Handle launchLock(CreateMutexW(nullptr, FALSE, mutexName(port, L"Launch").c_str()));
		const auto lockResult = launchLock.value ? WaitForSingleObject(launchLock.value, 0) : WAIT_FAILED;
		if (lockResult != WAIT_OBJECT_0 && lockResult != WAIT_ABANDONED)
		{
			error = "Another client is starting this dedicated server.";
			return false;
		}
		struct ReleaseOnExit
		{
			HANDLE mutex;
			~ReleaseOnExit() { ReleaseMutex(mutex); }
		} unlock{launchLock.value};
		const auto directory = profile(port);
		const Handle active(OpenMutexW(SYNCHRONIZE, FALSE, mutexName(port, L"Server").c_str()));
		if (active.value || running(launchedProcess(directory)))
		{
			error = "A local dedicated server already uses this port.";
			return false;
		}

		const std::string source = TFE_Paths::getPath(PATH_SOURCE_DATA);
		std::error_code filesystemError;
		if (source.empty() || source.find_first_of("\"\r\n") != source.npos)
		{
			error = "Select your installed Dark Forces game data in Settings.";
			return false;
		}
		const auto game = fs::u8path(source);
		for (const auto* archive : {"DARK.GOB", "SPRITES.GOB", "TEXTURES.GOB", "SOUNDS.GOB"})
			if (!fs::is_regular_file(game / archive, filesystemError))
			{
				error = std::string("The Dark Forces data folder is missing ") + archive + ".";
				return false;
			}
		if (settings.restoreCheckpoint && !fs::is_regular_file(directory / validated.checkpointFile, filesystemError))
		{
			error = "There is no saved dedicated checkpoint for this port and filename.";
			return false;
		}
		fs::create_directories(directory, filesystemError);
		const auto request = std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64());
		const auto config = directory / ("start-" + request + ".cfg");
		if (filesystemError || !replaceText(directory / "settings.ini", "[Dark_Forces]\nsourcePath=\"" + source + "\"\n") ||
			!replaceText(config, generated.str()))
		{
			error = "Could not open the local dedicated server profile for writing.";
			return false;
		}
		const auto executable = executablePath(GetCurrentProcess());
		const auto workingDirectory = fs::u8path(TFE_Paths::getPath(PATH_PROGRAM));
		std::wstring command = L"\"" + executable + L"\" --coop-managed-server " + std::to_wstring(port) + L" " +
			std::wstring(request.begin(), request.end());
		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		startup.dwFlags = STARTF_USESHOWWINDOW;
		startup.wShowWindow = SW_HIDE;
		PROCESS_INFORMATION process{};
		if (executable.empty() ||
			!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
				nullptr, workingDirectory.c_str(), &startup, &process))
		{
			const auto code = GetLastError();
			fs::remove(config, filesystemError);
			error = "Windows could not launch the headless server (error " + std::to_string(code) + ").";
			return false;
		}
		const Handle child(process.hProcess), thread(process.hThread);
		replaceText(directory / "ManagedLaunch.txt",
			std::to_string(process.dwProcessId) + " " + std::to_string(processCreation(child.value)) + "\n");
		error.clear();
		return true;
	}

	std::vector<u16> managedDedicatedPorts()
	{
		std::vector<u16> ports;
		std::error_code error;
		for (fs::directory_iterator it(profiles(), error), end; !error && it != end; it.increment(error))
		{
			int port;
			if (dedicatedNumber(it->path().filename().u8string(), 1, 65535, port) &&
				fs::is_regular_file(it->path() / "ManagedLaunch.txt", error))
				ports.push_back(u16(port));
			error.clear();
		}
		std::sort(ports.begin(), ports.end());
		return ports;
	}

	ManagedDedicatedStatus managedDedicatedStatus(u16 port)
	{
		ManagedDedicatedStatus result;
		result.endpoint.port = port;
		const auto directory = profile(port);
		const auto launch = launchedProcess(directory);
		ProcessIdentity reported;
		int mode = 0, state = 0;
		std::ifstream file(directory / "ManagedStatus.txt");
		if (!(file >> reported.pid >> reported.created >> std::quoted(result.endpoint.address) >> result.endpoint.port >>
			std::quoted(result.name) >> mode >> state >> result.mission >> result.humans >> result.bots >>
			result.freeSlots >> result.averagePing >> std::quoted(result.error)) ||
			reported.pid != launch.pid || reported.created != launch.created || result.endpoint.port != port)
		{
			result = {};
			result.endpoint.port = port;
			result.running = running(launch);
			if (launch.pid && !result.running)
				result.error = "The server exited before opening its listener. See the server profile log.";
			return result;
		}
		result.mode = GameMode(mode);
		result.state = SessionStatus(state);
		result.running = running(reported);
		result.ready = result.running && result.error.empty() && result.state != SessionStatus::Failed;
		return result;
	}

	bool sendManagedDedicatedCommand(u16 port, const std::string& command, std::string& error)
	{
		if (!managedDedicatedStatus(port).ready)
		{
			error = "This local dedicated server is no longer ready.";
			return false;
		}
		const auto path = profile(port) / "ServerAdmin.txt";
		u32 serial = 0;
		{
			std::ifstream previous(path);
			previous >> serial;
		}
		if (serial == UINT32_MAX || !replaceText(path, std::to_string(serial + 1) + ' ' + command + '\n'))
		{
			error = "Could not write to the local dedicated administration file.";
			return false;
		}
		error.clear();
		return true;
	}
}
#endif
