#include "coopMenu.h"
#include "frontEndUi.h"
#include <TFE_Asset/directionalSprites.h>

#ifdef _WIN32
#include <TFE_DarkForces/Coop/coopManagedServer.h>
#include <TFE_Asset/assetSystem.h>
#include <TFE_Jedi/Renderer/rcommon.h>
#include <TFE_DarkForces/Coop/coopRuntime.h>
#include <TFE_RenderBackend/renderBackend.h>
#include <TFE_DarkForces/mission.h>
#include <TFE_DarkForces/weapon.h>
#include <TFE_Input/input.h>
#include <TFE_Settings/settings.h>
#include <TFE_System/system.h>
#include <TFE_Ui/ui.h>
#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include "../../../session/session.h"
#include "../../../session/dedicated_admin.h"

namespace TFE_FrontEndUI
{
	using namespace TFE_Coop;
	using namespace TFE_DarkForces;

	namespace
	{
		enum class Page { Home, Host, Join, Rejoin, Settings, Lobby, Browser, Dedicated };
		constexpr const char* missions[] = {
			"Secret Base", "Talay", "Anoat City", "Research Facility", "Gromas Mines", "Detention Center", "Ramsees Hed",
			"Robotics Facility", "Nar Shaddaa", "Jabba’s Ship", "Imperial City", "Fuel Station", "Executor", "Arc Hammer"
		};
		constexpr const char* difficulties[] = {"Easy", "Medium", "Hard"};
		Page page = Page::Home;
		std::array<char, MaxPlayerName + 1> name{"Player"};
		std::array<char, MaxServerName + 1> serverName{"Dark Forces Co-op"};
		std::array<char, MaxLobbyPassword + 1> password{};
		std::array<char, 32> bindAddress{"127.0.0.1"};
		std::array<char, 32> hostAddress{"127.0.0.1"};
		int hostPort = 33101;
		int joinPort = 33101;
		Endpoint savedEndpoint;
		Page connectionReturn = Page::Join;
		bool joinAsNew = false;
		bool savedJoinAvailable = false;
		LobbySettings hostSettings;
		GameMode hostMode = GameMode::Campaign;
		bool dedicatedHosting = false, advertiseDedicated = false, dedicatedBotOnly = false;
		bool dedicatedRestore = false, dedicatedAutosave = false;
		int dedicatedMinimum = 2, dedicatedRebels = 0, dedicatedImperials = 0, dedicatedIntermission = 5;
		std::array<char, 100> dedicatedRotation{};
		std::array<char, 81> dedicatedCheckpoint{"CoopDedicatedWorld.tfc"};
		u16 managedPort = 0;
		int managedMap = 1;
		std::array<char, 115> managedCommand{};
		ManagedDedicatedStatus managedStatus;
		std::vector<u16> managedPorts;
		std::chrono::steady_clock::time_point refreshManaged{};
		LanBrowser lanBrowser;

		const char* matchName(GameMode mode)
		{
			switch (mode)
			{
				case GameMode::CaptureThePlans: return "Capture the Plans";
				case GameMode::TeamDeathmatch: return "Team Deathmatch";
				default: return "Deathmatch";
			}
		}
		constexpr const char* characterNames[] = {
			"", "Kyle Katarn", "Rebel Fleet Trooper", "Imperial Stormtrooper", "Imperial Commando",
			"Imperial Officer", "Jan Ors (experimental)"
		};
		constexpr const char* uniformNames[] = {"Green", "Orange", "Red", "Blue", "Yellow", "Purple", "Silver"};
		constexpr const char* janUniformNames[] = {"Original Tan", "Orange", "Red", "Blue", "Yellow", "Purple", "Silver"};
		static_assert(IM_ARRAYSIZE(characterNames) == int(Character::Jan) + 1);
		static_assert(IM_ARRAYSIZE(uniformNames) == int(UniformColor::Silver) + 1);
		static_assert(IM_ARRAYSIZE(janUniformNames) == IM_ARRAYSIZE(uniformNames));
		bool appliedCharacterPreference = false;
		bool janInstalled = false;
		bool uniformInstalled = false;
		bool janUniformInstalled = false;
		TextureGpu* characterImage = nullptr;
		Character previewCharacter = Character::Auto;
		UniformColor previewUniform = UniformColor::Green;
		ImVec2 characterImageSize;
		bool hosting = false;
		bool resuming = false;
		bool resumingWorld = false;
		std::vector<std::string> savedPlayers;
		std::string status;
		bool gamePanel = false;
		bool appearancePanel = false;
		bool restoreAppearanceMouse = false;
		bool returnedLobby = false;
		LobbyPlayer appearanceDraft;
		bool restoreRelativeMode = false;
		u8 recoverySubject = UnassignedSlot;
		u8 recoveryDestination = UnassignedSlot;

		void setPage(Page next)
		{
			page = next;
			status.clear();
			password.fill(0);
			appliedCharacterPreference = false;
			previewCharacter = Character::Auto;
			if (next == Page::Dedicated)
				refreshManaged = {};
		}

		const char* plansArenas[] = { "Security Circuit", "Imperial Data Complex" };

		const char* resourceModes[] = { "Original", "Balanced Cooperative", "Generous Cooperative", "Respawning Pickups" };
		const char* livesModes[] = { "Unlimited Respawns", "Three Lives" };
		const char* deathRespawnModes[] = { "Nearest Living Teammate", "Mission Start" };

		bool missionOptions(LobbySettings& settings)
		{
			int mission = settings.mission - 1;
			int difficulty = settings.difficulty;
			bool changed = ImGui::Combo("Mission", &mission, missions, IM_ARRAYSIZE(missions));
			changed |= ImGui::Combo("Difficulty", &difficulty, difficulties, IM_ARRAYSIZE(difficulties));
			int resourceMode = static_cast<int>(settings.resourceMode);
			changed |= ImGui::Combo("Cooperative Resource Mode", &resourceMode, resourceModes, IM_ARRAYSIZE(resourceModes));
			settings.resourceMode = static_cast<ResourceMode>(resourceMode);
			int lives = int(settings.lives);
			int deathRespawn = int(settings.deathRespawn);
			changed |= ImGui::Combo("Lives", &lives, livesModes, IM_ARRAYSIZE(livesModes));
			changed |= ImGui::Combo("Death Respawn", &deathRespawn, deathRespawnModes, IM_ARRAYSIZE(deathRespawnModes));
			settings.lives = static_cast<LivesMode>(lives);
			settings.deathRespawn = static_cast<DeathRespawn>(deathRespawn);
            changed |= ImGui::Checkbox("Randomize Security Codes", &settings.randomizeSecurityCodes);
			changed |= ImGui::Checkbox("Enemy Friendly Fire", &settings.enemyFriendlyFire);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Disable to let enemy projectiles pass through allied enemies.");
			settings.mission = std::uint8_t(mission + 1);
			settings.difficulty = std::uint8_t(difficulty);
			return changed;
		}

		void useGraphicsPreset(bool lightweight)
		{
			auto* graphics = TFE_Settings::getGraphicsSettings();
			graphics->gameResolution = lightweight ? Vec2i{320, 200} : Vec2i{1280, 720};
			graphics->rendererIndex = lightweight ? 0 : 1;
			graphics->widescreen = !lightweight;
			graphics->colorCorrection = true;
			graphics->brightness = graphics->gamma = 1.15f;
			graphics->contrast = graphics->saturation = 1.0f;
			graphics->overrideLighting = false;
			graphics->colorMode = COLORMODE_8BIT;
			graphics->showFps = true;
			graphics->frameRateLimit = 60;
			TFE_Settings::writeToDisk();
			status = lightweight ? "Lightweight graphics selected." : "Normal graphics selected.";
		}

		void endpointFields(bool host)
		{
			auto& address = host ? bindAddress : hostAddress;
			ImGui::InputText(host ? "Bind IPv4 address" : "Host IPv4 address", address.data(), address.size());
			ImGui::InputInt("Port", host ? &hostPort : &joinPort, 0);
		}

		u16 savedWorldPort = 0;

		LobbySettings hostingSettings()
		{
			auto setup = hostSettings;
			setup.serverName = serverName.data();
			setup.mode = hostMode;
			if (competitive(hostMode))
			{
				setup.mode = hostMode;
				if (hostMode == GameMode::CaptureThePlans)
					setup.mission = std::clamp<u8>(setup.mission, 1, 2);
				setup.allowCheats = setup.allowRecovery = setup.friendlyFire = setup.showPresentation = false;
				setup.resourceMode = ResourceMode::Original;
				setup.lives = LivesMode::Unlimited;
				setup.deathRespawn = DeathRespawn::NearestLivingTeammate;
                setup.randomizeSecurityCodes = false;
				setup.enemyFriendlyFire = true;
			}
			return setup;
		}

		bool openLobby(bool host)
		{
			const int port = host ? hostPort : joinPort;
			if (port < 1 || port > 65535)
			{
				status = "Enter a port between 1 and 65535.";
				return false;
			}
			const auto setup = hostingSettings();
			const auto& address = host ? bindAddress : hostAddress;
			const bool opened = coopOpenFrontEndLobby({address.data(), std::uint16_t(port)}, host ? &setup : nullptr,
				name.data(), password.data(), status, host && resuming && resumingWorld, joinAsNew);
			if (opened)
			{
				TFE_System::logWrite(LOG_MSG, "Coop", "Frontend %s opened", host ? "host lobby" : "join connection");
				hosting = host;
				returnedLobby = false;
				connectionReturn = host ? Page::Host : Page::Join;
				setPage(Page::Lobby);
			}
			else
			{
				password.fill(0);
			}
			return opened;
		}

		void dedicatedOptions(int capacity)
		{
			if (!ImGui::CollapsingHeader("Dedicated server options", ImGuiTreeNodeFlags_DefaultOpen))
				return;
			dedicatedMinimum = std::clamp(dedicatedMinimum, 1, capacity);
			ImGui::SliderInt("Minimum humans to start", &dedicatedMinimum, 1, capacity);
			ImGui::Checkbox("Advertise on LAN", &advertiseDedicated);
			if (hostMode == GameMode::Campaign)
			{
				ImGui::InputText("Checkpoint filename", dedicatedCheckpoint.data(), dedicatedCheckpoint.size());
				ImGui::Checkbox("Restore checkpoint at startup", &dedicatedRestore);
				ImGui::Checkbox("Save when the last player leaves", &dedicatedAutosave);
				return;
			}
			dedicatedRebels = std::clamp(dedicatedRebels, 0, capacity);
			dedicatedImperials = std::clamp(dedicatedImperials, 0, capacity);
			ImGui::SliderInt("Rebel bots", &dedicatedRebels, 0, capacity);
			ImGui::SliderInt("Imperial bots", &dedicatedImperials, 0, capacity);
			ImGui::Checkbox("Bot-only operation", &dedicatedBotOnly);
			if (teamMode(hostMode))
				ImGui::TextUnformatted("Human players choose a team in the lobby.");
			ImGui::InputTextWithHint("Map rotation", "Map numbers, e.g. 2,1", dedicatedRotation.data(), dedicatedRotation.size());
			ImGui::SliderInt("Intermission (seconds)", &dedicatedIntermission, 1, 120);
		}

		void startDedicated()
		{
			if (hostPort < 1 || hostPort > 65535)
			{
				status = "Enter a port between 1 and 65535.";
				return;
			}
			CoopDedicatedSettings settings;
			settings.endpoint = {bindAddress.data(), u16(hostPort)};
			settings.lobby = hostingSettings();
			settings.lobby.allowRunningJoins = hostSettings.allowRunningJoins;
			settings.lobby.competitiveCrouchAnimations = hostSettings.competitiveCrouchAnimations;
			settings.password = password.data();
			settings.customMap = coopMapSelection();
			settings.minimum = u8(dedicatedMinimum);
			settings.advertise = advertiseDedicated;
			if (hostMode == GameMode::Campaign)
			{
				settings.checkpointFile = dedicatedCheckpoint.data();
				settings.restoreCheckpoint = dedicatedRestore;
				settings.autosaveOnEmpty = dedicatedAutosave;
			}
			else
			{
				settings.rebels = u8(dedicatedRebels);
				settings.imperials = u8(dedicatedImperials);
				settings.botOnly = dedicatedBotOnly;
				settings.intermission = u8(dedicatedIntermission);
				auto rotation = dedicatedTrim(dedicatedRotation.data());
				while (!rotation.empty())
				{
					const auto comma = rotation.find(',');
					int mission;
					if (settings.rotation.size() >= 32 || comma == rotation.size() - 1 ||
						!dedicatedNumber(dedicatedTrim(rotation.substr(0, comma)), 1,
							hostMode == GameMode::CaptureThePlans ? 2 : LastCampaignMission, mission))
					{
						status = "Enter a comma-separated list of valid map numbers.";
						return;
					}
					settings.rotation.push_back(u8(mission));
					if (comma == rotation.npos)
						break;
					rotation.remove_prefix(comma + 1);
				}
			}
			if (launchManagedDedicated(settings, status))
			{
				managedPort = settings.endpoint.port;
				managedMap = settings.lobby.mission;
				setPage(Page::Dedicated);
			}
		}

		void displayDedicatedManagement()
		{
			const auto now = std::chrono::steady_clock::now();
			if (now >= refreshManaged)
			{
				managedPorts = managedDedicatedPorts();
				if (!managedPort && !managedPorts.empty())
					managedPort = managedPorts.front();
				managedStatus = managedPort ? managedDedicatedStatus(managedPort) : ManagedDedicatedStatus{};
				refreshManaged = now + std::chrono::milliseconds(500);
			}
			const std::string portLabel = managedPort ? std::to_string(managedPort) : "No local server";
			if (ImGui::BeginCombo("Local dedicated server", portLabel.c_str()))
			{
				for (const u16 port : managedPorts)
					if (ImGui::Selectable(std::to_string(port).c_str(), port == managedPort))
					{
						managedPort = port;
						managedStatus = managedDedicatedStatus(port);
						managedMap = std::max(1, managedStatus.mission);
						status.clear();
					}
				ImGui::EndCombo();
			}
			if (!managedPort)
			{
				ImGui::TextWrapped("Choose Dedicated Server when opening a multiplayer host menu.");
				if (ImGui::Button("Back"))
					setPage(Page::Home);
				return;
			}
			const auto& info = managedStatus;
			if (!info.name.empty())
				ImGui::Text("%s · %s", info.name.c_str(), info.mode == GameMode::Campaign ? "Cooperative Campaign" : matchName(info.mode));
			const bool localOnly = info.endpoint.address.rfind("127.", 0) == 0;
			const bool wildcard = info.endpoint.address == "0.0.0.0";
			const std::string joinAddress = wildcard ? "127.0.0.1" : info.endpoint.address;
			if (info.ready)
			{
				const char* matchState = info.state == SessionStatus::Lobby ? "Waiting in lobby" :
					info.state == SessionStatus::Running ? "In progress" : info.state == SessionStatus::Failing ?
					"Restarting mission" : "Changing mission or presentation";
				ImGui::Text("%s   %s:%u", matchState, info.endpoint.address.c_str(), unsigned(managedPort));
				ImGui::Text("Humans %d   Bots %d   Open slots %d", info.humans, info.bots, info.freeSlots);
				if (info.averagePing >= 0)
					ImGui::Text("Average player latency %d ms", info.averagePing);
				const char* const* maps = info.mode == GameMode::CaptureThePlans ? plansArenas : missions;
				const int mapCount = info.mode == GameMode::CaptureThePlans ? IM_ARRAYSIZE(plansArenas) : IM_ARRAYSIZE(missions);
				if (info.mission >= 1 && info.mission <= mapCount)
					ImGui::Text("Current map  %s", maps[info.mission - 1]);
				ImGui::TextWrapped("%s", localOnly ?
					"Loopback accepts players on this computer." : wildcard ?
					"Listening on all IPv4 interfaces. For LAN or VPN play, share the address of that interface and this port." :
					"Share this address with players on a network that can reach it. Internet connections may require firewall, router, VPN, or hosting setup.");
			}
			else
				ImGui::TextUnformatted(info.running ? "Starting the headless server…" : "Server stopped");
			if (!info.error.empty())
				ImGui::TextWrapped("%s", info.error.c_str());

			ImGui::BeginDisabled(!info.ready);
			if (ImGui::Button("Join Server"))
			{
				std::snprintf(hostAddress.data(), hostAddress.size(), "%s", joinAddress.c_str());
				joinPort = managedPort;
				setPage(Page::Join);
			}
			ImGui::SameLine();
			if (ImGui::Button(wildcard ? "Copy local address" : "Copy connection address"))
				ImGui::SetClipboardText((joinAddress + ":" + std::to_string(managedPort)).c_str());
			if (ImGui::Button("View Status"))
			{
				if (sendManagedDedicatedCommand(managedPort, "status", status))
					status = "Detailed status requested in the dedicated server log.";
			}
			ImGui::SameLine();
			if (ImGui::Button("Restart"))
				sendManagedDedicatedCommand(managedPort, "restart", status);
			const bool plans = info.mode == GameMode::CaptureThePlans;
			const int mapCount = plans ? IM_ARRAYSIZE(plansArenas) : IM_ARRAYSIZE(missions);
			int nextMap = std::clamp(managedMap - 1, 0, mapCount - 1);
			if (ImGui::Combo("Next map", &nextMap, plans ? plansArenas : missions, mapCount))
				managedMap = nextMap + 1;
			ImGui::SameLine();
			if (ImGui::Button("Change Map"))
				sendManagedDedicatedCommand(managedPort, "map " + std::to_string(nextMap + 1), status);
			if (info.mode == GameMode::Campaign)
			{
				ImGui::BeginDisabled(info.state != SessionStatus::Running);
				if (ImGui::Button("Save Cooperative Checkpoint") &&
					sendManagedDedicatedCommand(managedPort, "checkpoint-save", status))
					status = "Checkpoint save requested. Check the dedicated server log for the result.";
				ImGui::EndDisabled();
				ImGui::SameLine();
				if (ImGui::Button("Load Cooperative Checkpoint") &&
					sendManagedDedicatedCommand(managedPort, "checkpoint-load", status))
					status = "Checkpoint load requested. Saved players can rejoin after the lobby reopens.";
			}
			if (ImGui::CollapsingHeader("Administration"))
			{
				ImGui::InputText("Command", managedCommand.data(), managedCommand.size());
				if (ImGui::Button("Review command"))
					ImGui::OpenPopup("Send local administration command?");
				if (ImGui::BeginPopupModal("Send local administration command?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
				{
					ImGui::TextUnformatted(managedCommand.data());
					if (ImGui::Button("Send"))
					{
						const std::string command = managedCommand.data();
						if (parseDedicatedAdminCommand("1 " + command).action == DedicatedAdminAction::Invalid)
							status = "Invalid administration command.";
						else if (sendManagedDedicatedCommand(managedPort, command, status))
							status = "Command sent. Check the dedicated server log for the result.";
						ImGui::CloseCurrentPopup();
					}
					ImGui::SameLine();
					if (ImGui::Button("Cancel"))
						ImGui::CloseCurrentPopup();
					ImGui::EndPopup();
				}
			}
			if (ImGui::Button("Stop Server"))
				ImGui::OpenPopup("Stop local dedicated server?");
			ImGui::EndDisabled();
			if (ImGui::BeginPopupModal("Stop local dedicated server?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
			{
				ImGui::Text("Connected human players  %d", info.humans);
				if (ImGui::Button("Stop Dedicated Server"))
				{
					sendManagedDedicatedCommand(managedPort, "shutdown", status);
					ImGui::CloseCurrentPopup();
				}
				ImGui::SameLine();
				if (ImGui::Button("Cancel"))
					ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
			}
			if (ImGui::Button("Back"))
				setPage(Page::Home);
		}

		bool readNativeCharacterPreview(Character character, std::vector<u32>& rgba, s32& width, s32& height)
		{
			const char* name = character == Character::Stormtrooper ? "STORMFIN.WAX" :
				character == Character::Officer ? "OFFCFIN.WAX" : "COMMANDO.WAX";
			std::vector<u8> bytes, palette;
			if (!TFE_AssetSystem::readAssetFromArchive("SPRITES.GOB", ARCHIVE_GOB, name, bytes) || bytes.size() < sizeof(Wax) ||
				!TFE_AssetSystem::readAssetFromArchive("DARK.GOB", ARCHIVE_GOB, "SECBASE.PAL", palette) || palette.size() != 768)
				return false;
			const std::unique_ptr<JediWax, decltype(&std::free)> storage(
				TFE_Sprite_Jedi::loadWaxFromMemory(bytes.data(), bytes.size(), false), &std::free);
			const auto* sprite = storage.get();
			const auto* idle = sprite ? WAX_AnimPtr(sprite, 5) : nullptr;
			const auto* view = idle ? WAX_ViewPtr(sprite, idle, 0) : nullptr;
			const auto* frame = view ? WAX_FramePtr(sprite, view, 0) : nullptr;
			const auto* cell = frame ? WAX_CellPtr(sprite, frame) : nullptr;
			if (!cell || cell->sizeX <= 0 || cell->sizeY <= 0 || cell->sizeX > 288 || cell->sizeY > 256)
				return false;
			width = cell->sizeX;
			height = cell->sizeY;
			rgba.resize(size_t(width) * height);
			const auto* columns = reinterpret_cast<const u32*>(reinterpret_cast<const u8*>(sprite) + cell->columnOffset);
			const auto* base = reinterpret_cast<const u8*>(cell) + (cell->compressed ? 0 : sizeof(WaxCell));
			std::array<u8, 256> decoded{};
			for (s32 x = 0; x < width; ++x)
			{
				const auto* column = base + columns[frame->flip ? width - 1 - x : x];
				if (cell->compressed)
					TFE_Jedi::sprite_decompressColumn(column, decoded.data(), height);
				for (s32 y = 0; y < height; ++y)
				{
					// Native WAX columns start at the foot of the sprite.
					const s32 nativeY = height - 1 - y;
					const auto color = cell->compressed ? decoded[nativeY] : column[nativeY];
					const auto channel = [&](s32 i)
					{
						const u32 component = std::min<u32>(63, palette[color * 3 + i]);
						return (component << 2) | (component >> 4);
					};
					rgba[y * width + x] = color ? 0xff000000u | (channel(2) << 16) | (channel(1) << 8) | channel(0) : 0;
				}
			}
			return true;
		}

		void showCharacterSelection(Session& session, LobbyPlayer* draft = nullptr)
		{
			const auto slot = session.localSlot();
			const auto& player = draft ? *draft : session.lobbyPlayer(slot);
			const auto select = [&](Character character, UniformColor uniform)
			{
				if (!draft)
					return session.setLobbyAppearance(character, uniform);
				draft->character = character;
				draft->uniform = uniform;
				return true;
			};
			if (player.name.empty())
				return;
			const auto mode = session.lobbySettings().mode;
			auto* localSettings = TFE_Settings::getGameSettings();
			const bool locked = !draft && session.lobbyCharacterLocked();
			const auto hasUniform = [&](Character character)
			{
				return character == Character::Jan ? janUniformInstalled : uniformInstalled;
			};
			const auto savedUniform = [&](Character character)
			{
				const auto color = static_cast<UniformColor>(character == Character::Jan ?
					localSettings->df_coopJanUniform : localSettings->df_coopUniform);
				return hasUniform(character) && uniformAllowed(color, character, mode) ? color : UniformColor::Green;
			};
			if (!appliedCharacterPreference)
			{
				appliedCharacterPreference = true;
				janInstalled = TFE_Sprite_Jedi::hasCoopJanPack();
				uniformInstalled = mode == GameMode::Campaign && TFE_Sprite_Jedi::hasCoopUniformColors();
				janUniformInstalled = mode == GameMode::Campaign && janInstalled && TFE_Sprite_Jedi::hasCoopJanUniformColors();
				auto preferred = static_cast<Character>(localSettings->df_coopCharacter);
				if (preferred == Character::Auto || (preferred == Character::Jan && !janInstalled) ||
					!characterAllowed(preferred, mode, player.team))
					preferred = defaultCharacter(slot, mode, player.team);
				if (!locked && (!draft || player.character == Character::Auto))
					select(preferred, savedUniform(preferred));
			}
			const auto selected = player.character != Character::Auto ? player.character :
				player.assignedCharacter != Character::Auto ? player.assignedCharacter : defaultCharacter(slot, mode, player.team);
			ImGui::BeginDisabled(locked);
			if (ImGui::BeginCombo("Character", characterNames[int(selected)]))
			{
				for (int index = 1; index < IM_ARRAYSIZE(characterNames); ++index)
				{
					const auto choice = static_cast<Character>(index);
					const auto uniform = savedUniform(choice);
					if ((choice != Character::Jan || janInstalled) && characterAllowed(choice, mode, player.team) &&
						ImGui::Selectable(characterNames[index], choice == selected) && select(choice, uniform))
					{
						if (!draft)
						{
							localSettings->df_coopCharacter = index;
							TFE_Settings::writeToDisk();
						}
					}
				}
				ImGui::EndCombo();
			}
			if (hasUniform(selected) && uniformAllowed(UniformColor::Orange, selected, mode))
			{
				int selectedColor = int(player.uniform);
				const bool jan = selected == Character::Jan;
				const auto* names = jan ? janUniformNames : uniformNames;
				if (ImGui::Combo("Uniform", &selectedColor, names, IM_ARRAYSIZE(uniformNames)) &&
					select(selected, static_cast<UniformColor>(selectedColor)))
				{
					if (!draft)
					{
						(jan ? localSettings->df_coopJanUniform : localSettings->df_coopUniform) = selectedColor;
						TFE_Settings::writeToDisk();
					}
				}
			}
			ImGui::EndDisabled();

			if (selected != previewCharacter || player.uniform != previewUniform)
			{
				previewCharacter = selected;
				previewUniform = player.uniform;
				if (characterImage)
				{
					TFE_RenderBackend::freeTexture(characterImage);
					characterImage = nullptr;
				}
				std::vector<u32> pixels;
				s32 width = 0, height = 0;
				const char* supplemental = selected == Character::Kyle ? "KYLE.WAX" :
					selected == Character::Rebel ? "REBEL.WAX" : selected == Character::Jan ? "JANCOOP.WAX" : nullptr;
				const bool ok = supplemental ?
					TFE_Sprite_Jedi::readCoopAvatarPreview(supplemental, pixels, width, height, u8(player.uniform)) :
					readNativeCharacterPreview(selected, pixels, width, height);
				if (ok)
				{
					characterImage = TFE_RenderBackend::createTexture(width, height, pixels.data(), MAG_FILTER_NONE);
					const float scale = std::min(2.0f, 100.0f / std::max(width, height));
					characterImageSize = ImVec2(width * scale, height * scale);
				}
			}
			ImGui::TextUnformatted(characterNames[int(selected)]);
			if (characterImage)
				ImGui::Image(TFE_RenderBackend::getGpuPtr(characterImage), characterImageSize);
			else
				ImGui::TextUnformatted("Local sprite preview unavailable.");
			if (locked)
				ImGui::TextUnformatted("Character restored from the checkpoint.");
		}

		void showRoster(Session& session)
		{
			const auto rows = std::min<std::size_t>(8, std::bitset<MaxPlayers>(session.membership()).count());
			const float height = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() * rows;
			if (ImGui::BeginTable("Lobby players", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
				ImGuiTableFlags_ScrollY, ImVec2(0.0f, height)))
			{
				ImGui::TableSetupColumn("Slot");
				ImGui::TableSetupColumn("Name");
				ImGui::TableSetupColumn("Status");
				ImGui::TableSetupColumn("Ping");
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableHeadersRow();
				for (std::uint8_t slot = 0; slot < MaxPlayers; ++slot)
				{
					if (!(session.membership() & playerBit(slot)))
						continue;
					const auto& player = session.lobbyPlayer(slot);
					ImGui::TableNextRow();
					ImGui::TableSetColumnIndex(0);
					ImGui::Text("%u", unsigned(slot + 1));
					ImGui::TableSetColumnIndex(1);
					if (teamMode(session.lobbySettings().mode))
						ImGui::Text("%s [%s]", player.name.c_str(), player.team == Team::Rebels ? "Rebels" : "Imperials");
					else
						ImGui::TextUnformatted(player.name.c_str());
					ImGui::TableSetColumnIndex(2);
					ImGui::TextUnformatted(slot == 0 && !session.dedicatedAuthority() ? "Host" : player.bot ? "Bot" : player.ready ? "Ready" : "Waiting");
					ImGui::TableSetColumnIndex(3);
					if (player.pingMs >= 0)
						ImGui::Text("%d ms", player.pingMs);
					else
						ImGui::TextUnformatted("—");
				}
				ImGui::EndTable();
			}
		}

		void showBots(Session& session, const LobbySettings& settings)
		{
			int rebels = 0, imperials = 0, humans = 0;
			for (u8 slot = 0; slot < MaxPlayers; ++slot)
			{
				if (!(session.membership() & playerBit(slot)))
					continue;
				const auto& player = session.lobbyPlayer(slot);
				if (!player.bot)
					++humans;
				else if (player.team == Team::Rebels || (player.team == Team::Auto &&
					characterAllowed(player.character, GameMode::TeamDeathmatch, Team::Rebels)))
					++rebels;
				else
					++imperials;
			}
			const int held = int(std::bitset<MaxPlayers>(session.reservedSlots() | session.pendingAdmissionSlots()).count());
			const int available = std::max(0, int(settings.capacity) - humans - held);
			bool changed = ImGui::SliderInt("Rebel bots", &rebels, 0, std::max(0, available - imperials));
			changed |= ImGui::SliderInt("Imperial bots", &imperials, 0, std::max(0, available - rebels));
			if (changed && !session.setBotPopulation(u8(rebels), u8(imperials)))
				status = "The current session could not apply those bot counts.";
		}

		void editReturnedLobby(Session& session)
		{
			auto settings = session.lobbySettings();
			const char* modes[] = {"Cooperative Campaign", "Deathmatch", "Team Deathmatch", "Capture the Plans"};
			int mode = int(settings.mode);
			bool changed = ImGui::Combo("Mode", &mode, modes, IM_ARRAYSIZE(modes));
			if (mode != int(settings.mode))
			{
				settings.mode = static_cast<GameMode>(mode);
				settings.mission = 1;
				if (competitive(settings.mode))
				{
					settings.allowCheats = settings.allowRecovery = settings.friendlyFire = settings.showPresentation = false;
					settings.resourceMode = ResourceMode::Original;
					settings.lives = LivesMode::Unlimited;
					settings.deathRespawn = DeathRespawn::NearestLivingTeammate;
                    settings.randomizeSecurityCodes = false;
					settings.enemyFriendlyFire = true;
				}
			}
			const bool match = competitive(settings.mode);
			const int capacityLimit = match ? MaxPlayers : MaxCampaignPlayers;
			int capacity = std::clamp(int(settings.capacity), 2, capacityLimit);
			changed |= ImGui::SliderInt("Capacity", &capacity, 2, capacityLimit);
			settings.capacity = u8(capacity);
			if (match)
			{
				int score = settings.deathmatch.fragLimit;
				int seconds = settings.deathmatch.seconds;
				changed |= ImGui::SliderInt("Score limit", &score, 1, 50);
				changed |= ImGui::InputInt("Match seconds", &seconds, 15);
				settings.deathmatch.fragLimit = u8(score);
				settings.deathmatch.seconds = u16(std::clamp(seconds, 15, 3600));
				if (teamMode(settings.mode))
					changed |= ImGui::Checkbox("Team friendly fire", &settings.competitiveFriendlyFire);
				changed |= ImGui::Checkbox("Competitive crouching artwork", &settings.competitiveCrouchAnimations);
				if (settings.mode == GameMode::CaptureThePlans)
				{
					int returnSeconds = settings.deathmatch.plansReturnSeconds;
					changed |= ImGui::InputInt("Dropped plans return (seconds)", &returnSeconds, 5);
					settings.deathmatch.plansReturnSeconds = u8(std::clamp(returnSeconds, 5, 120));
				}
			}
			else
			{
				changed |= ImGui::Checkbox("Allow Cheats", &settings.allowCheats);
				changed |= ImGui::Checkbox("Friendly fire", &settings.friendlyFire);
				changed |= ImGui::Checkbox("Show cinematics and briefings", &settings.showPresentation);
			}
			changed |= ImGui::Checkbox("Allow active joins", &settings.allowRunningJoins);
			if (changed)
			{
				status.clear();
				if (!session.updateLobby(settings))
					status = "These settings conflict with the occupied seats or bots. Keep their assigned slots available.";
			}
		}

		bool adminBotModelCombo(const char* label, Character& model, GameMode mode, Team team)
		{
			bool changed = false;
			if (ImGui::BeginCombo(label, characterNames[int(model)]))
			{
				for (int index = 1; index < IM_ARRAYSIZE(characterNames); ++index)
				{
					const auto candidate = static_cast<Character>(index);
					const bool eligible = team == Team::Auto && teamMode(mode) ?
						characterAllowed(candidate, mode, Team::Rebels) || characterAllowed(candidate, mode, Team::Imperials) :
						characterAllowed(candidate, mode, team);
					if ((candidate != Character::Jan || janInstalled) && eligible &&
						ImGui::Selectable(characterNames[index], candidate == model))
					{
						model = candidate;
						changed = true;
					}
				}
				ImGui::EndCombo();
			}
			return changed;
		}

		void showHostAdministration(Session& session)
		{
			if (!session.isHost() || !ImGui::CollapsingHeader("Host administration"))
				return;

			const auto mode = session.lobbySettings().mode;
			const auto players = session.removablePlayers();
			const auto bots = session.bots();
			const auto choices = players | bots;
			static u8 selected = UnassignedSlot;
			static u8 removalSlot = UnassignedSlot;
			static std::string removalName;
			static bool removalBot = false;
			if (selected >= MaxPlayers || !(choices & playerBit(selected)))
				selected = UnassignedSlot;
			if (ImGui::BeginCombo("Participant", selected == UnassignedSlot ? "Choose a participant" : session.lobbyPlayer(selected).name.c_str()))
			{
				for (u8 slot = 0; slot < MaxPlayers; ++slot)
				{
					const auto bit = playerBit(slot);
					if (!(choices & bit))
						continue;
					const auto& player = session.lobbyPlayer(slot);
					const char* kind = bots & bit ? "Bot" : session.pendingAdmissionSlots() & bit ? "Choosing" :
						session.reservedSlots() & bit ? "Reserved" : "Player";
					const char* team = player.team == Team::Rebels ? "Rebels" : player.team == Team::Imperials ? "Imperials" : "";
					char label[128];
					std::snprintf(label, sizeof(label), "%u  %s  [%s]  %s  %s", unsigned(slot + 1),
						player.name.c_str(), kind, team, characterNames[int(player.character == Character::Auto ?
							defaultCharacter(slot, mode, player.team) : player.character)]);
					ImGui::PushID(slot);
					if (ImGui::Selectable(label, selected == slot))
						selected = slot;
					ImGui::PopID();
				}
				ImGui::EndCombo();
			}
			if (selected != UnassignedSlot)
			{
				const bool bot = (bots & playerBit(selected)) != 0;
				const auto& player = session.lobbyPlayer(selected);
				if (bot && session.status() == SessionStatus::Lobby)
				{
					Character model = player.character;
					if (adminBotModelCombo("Selected bot model", model, mode, player.team) && !session.setLobbyBotModel(selected, model))
						status = "The selected bot could not use that model.";
				}
				if (ImGui::Button(bot ? "Remove selected bot" : "Remove selected player"))
				{
					removalSlot = selected;
					removalName = player.name;
					removalBot = bot;
					ImGui::OpenPopup("Confirm participant removal");
				}
			}

			if (ImGui::BeginPopupModal("Confirm participant removal", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
			{
				ImGui::Text("Remove %s?", removalName.c_str());
				if (ImGui::Button("Confirm removal"))
				{
					const auto bit = playerBit(removalSlot);
					const bool available = (removalBot ? session.bots() : session.removablePlayers()) & bit;
					if (available && session.lobbyPlayer(removalSlot).name == removalName &&
						(removalBot ? session.removeBot(removalSlot) : session.removePlayer(removalSlot)))
					{
						status = "Participant removed.";
						TFE_System::logWrite(LOG_MSG, "Coop", "Host removed %s slot=%u",
							removalBot ? "bot" : "human", unsigned(removalSlot));
					}
					else
						status = "The selected participant is no longer available.";
					ImGui::CloseCurrentPopup();
				}
				ImGui::SameLine();
				if (ImGui::Button("Cancel"))
					ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
			}

			if (!competitive(mode))
				return;
			if (session.status() == SessionStatus::Running)
				showBots(session, session.lobbySettings());
			static int number = 1;
			static int faction = int(Team::Auto);
			static Character model = Character::Rebel;
			ImGui::InputInt("Bots to add", &number);
			number = std::clamp(number, 1, int(MaxPlayers));
			const char* teams[] = {"Automatic", "Rebels", "Imperials"};
			if (teamMode(mode))
				ImGui::Combo("Bot team", &faction, teams, IM_ARRAYSIZE(teams));
			const auto team = teamMode(mode) ? static_cast<Team>(faction) : Team::Auto;
			if (team != Team::Auto && !characterAllowed(model, mode, team))
				model = defaultCharacter(1, mode, team);
			adminBotModelCombo("New bot model", model, mode, team);
			if (ImGui::Button("Add bots") && !session.addBots(u8(number), team, model))
				status = "The roster or team cannot accept those bots.";
		}

		CoopMenuAction drawLobby()
		{
			Session* session = coopFrontEndSession();
			if (!session)
			{
				setPage(Page::Home);
				return CoopMenuAction::None;
			}
			session->poll();
			const auto state = session->status();
			if (session->choosingActiveAppearance())
			{
				const auto slot = session->localSlot();
				const auto& player = session->lobbyPlayer(slot);
				ImGui::TextUnformatted(session->lobbySettings().serverName.c_str());
				ImGui::TextUnformatted("Choose your character before entering the active session.");
				if (teamMode(session->lobbySettings().mode) && !player.name.empty())
				{
					const char* choices[] = {"Auto", "Rebels", "Imperials"};
					int chosen = int(player.team);
					if (ImGui::Combo("Team", &chosen, choices, IM_ARRAYSIZE(choices)))
						session->setLobbyTeam(static_cast<Team>(chosen));
				}
				if (!appliedCharacterPreference && !player.name.empty())
					TFE_System::logWrite(LOG_MSG, "Coop", "Frontend active appearance selection slot=%u", unsigned(slot));
				showCharacterSelection(*session);
				ImGui::BeginDisabled(player.name.empty());
				const bool confirm = ImGui::Button("Ready to Join");
				ImGui::EndDisabled();
				if (confirm && session->confirmActiveAppearance())
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Frontend active appearance confirmed slot=%u character=%u uniform=%u team=%u",
						unsigned(slot), unsigned(player.character), unsigned(player.uniform), unsigned(player.team));
					return CoopMenuAction::Launch;
				}
				ImGui::SameLine();
				if (ImGui::Button("Cancel") || TFE_Input::keyPressed(KEY_ESCAPE))
				{
					TFE_System::logWrite(LOG_MSG, "Coop", "Frontend active appearance selection cancelled");
					coopCloseFrontEndLobby();
					setPage(connectionReturn);
				}
				return CoopMenuAction::None;
			}
			if (state == SessionStatus::Running || state == SessionStatus::Transitioning)
				return CoopMenuAction::Launch;
			session->takeEvents();
			if (state == SessionStatus::Failed || state == SessionStatus::Stopped)
			{
				const auto error = session->error();
				TFE_System::logWrite(LOG_WARNING, "Coop", "Frontend connection ended: %s",
					error.empty() ? "connection closed" : error.c_str());
				coopCloseFrontEndLobby();
				setPage(connectionReturn);
				status = error.empty() ? "The connection ended." : error;
				return CoopMenuAction::None;
			}
			if (state == SessionStatus::Reconnecting)
			{
				const auto endpoint = connectionReturn == Page::Rejoin ? savedEndpoint : Endpoint{hostAddress.data(), u16(joinPort)};
				ImGui::Text("Reconnecting to %s:%u…", endpoint.address.c_str(), unsigned(endpoint.port));
			}
			else if (state == SessionStatus::Connecting)
			{
				ImGui::TextUnformatted(session->waitingToJoinMission() ? "Waiting for the next mission…" : "Connecting…");
			}
			else if (state == SessionStatus::Lobby)
			{
				if (hosting && returnedLobby && ImGui::CollapsingHeader("Host settings"))
					editReturnedLobby(*session);
				auto settings = session->lobbySettings();
				ImGui::TextUnformatted(settings.serverName.c_str());
				const auto& address = hosting ? bindAddress : hostAddress;
				ImGui::Text("%s:%d", address.data(), hosting ? int(session->boundPort()) : joinPort);
				if (competitive(settings.mode))
				{
					ImGui::Text("%s · Capacity %u · Limit %u · %u seconds", matchName(settings.mode),
						unsigned(settings.capacity), unsigned(settings.deathmatch.fragLimit), unsigned(settings.deathmatch.seconds));
					{
						const bool plans = settings.mode == GameMode::CaptureThePlans;
						const char* const* maps = plans ? plansArenas : missions;
						const int count = plans ? IM_ARRAYSIZE(plansArenas) : IM_ARRAYSIZE(missions);
						int map = settings.mission - 1;
						if (hosting && ImGui::Combo("Map", &map, maps, count))
						{
							settings.mission = u8(map + 1);
							if (!session->updateLobby(settings))
								status = session->bots() ? "This map does not support the current bots." :
									"The map could not be changed.";
						}
						else if (!hosting)
							ImGui::TextUnformatted(maps[map]);
					}
				}
				else
					ImGui::Text("%s · Capacity %u · Friendly fire %s · Cheats %s · Presentation %s",
					hosting ? "Lobby open" : "Connected · Waiting for host", unsigned(settings.capacity),
					settings.friendlyFire ? "on" : "off", settings.allowCheats ? "on" : "off", settings.showPresentation ? "on" : "off");
				if (hosting && !resuming && settings.mode == GameMode::Campaign)
				{
					bool changed = missionOptions(settings);
					changed |= ImGui::Checkbox("Allow recovery teleports", &settings.allowRecovery);
					changed |= ImGui::Checkbox("Allow joining during missions", &settings.allowRunningJoins);
					if (changed && !session->updateLobby(settings))
						status = "The lobby settings could not be updated.";
				}
				else if (settings.mode == GameMode::Campaign)
				{
					ImGui::Text("%s · %s", missions[settings.mission - 1], difficulties[settings.difficulty]);
					ImGui::Text("Resources: %s", resourceModes[static_cast<int>(settings.resourceMode)]);
					ImGui::Text("Lives: %s. Death respawn: %s.", livesModes[int(settings.lives)],
						deathRespawnModes[int(settings.deathRespawn)]);
				}
				if (const char* warning = TFE_Sprite_Jedi::directionalPackWarning())
					ImGui::TextWrapped("%s", warning);
				if (hosting && competitive(settings.mode))
				{
					if (ImGui::Checkbox("Crouching Animations", &settings.competitiveCrouchAnimations) && !session->updateLobby(settings))
						status = "The lobby refused the crouching artwork setting.";
					showBots(*session, settings);
				}
				if (hosting && !resuming)
				{
					bool advertised = session->lanAdvertised();
					if (ImGui::Checkbox("Advertise on LAN", &advertised))
					{
						status.clear();
						session->setLanAdvertised(advertised, status);
					}
				}
				if (teamMode(settings.mode))
				{
					const char* choices[] = {"Auto", "Rebels", "Imperials"};
					int chosen = int(session->lobbyPlayer(session->localSlot()).team);
					if (ImGui::Combo("Team", &chosen, choices, 3))
						session->setLobbyTeam(static_cast<Team>(chosen));
				}
				showCharacterSelection(*session);
				if (hosting)
				{
					ImGui::BeginDisabled(!session->canStartLobby());
					if (ImGui::Button(resuming ? "Resume Campaign" : competitive(settings.mode) ? "Start Match" : "Start Game"))
					{
						status.clear();
						const bool ready = !resuming || (resumingWorld ?
							coopPrepareWorldCheckpointResume(status) : coopPrepareCheckpointResume(status));
						if (ready && !session->startLobby())
							status = "The lobby could not start. Check player readiness.";
					}
					ImGui::EndDisabled();
				}
				else
				{
					const bool ready = session->lobbyPlayer(session->localSlot()).ready;
					if (ImGui::Button(ready ? "Not Ready" : "Ready"))
						session->setLobbyReady(!ready);
				}
				ImGui::SameLine();
			}
			const bool connecting = state == SessionStatus::Connecting || state == SessionStatus::Reconnecting;
			if (ImGui::Button(connecting ? "Cancel" : "Leave Lobby") || (connecting && TFE_Input::keyPressed(KEY_ESCAPE)))
			{
				if (connecting)
					TFE_System::logWrite(LOG_MSG, "Coop", "Frontend connection cancelled");
				coopCloseFrontEndLobby();
				setPage(connecting ? connectionReturn : Page::Home);
				return CoopMenuAction::None;
			}
			if (state == SessionStatus::Lobby)
			{
				showHostAdministration(*session);
				showRoster(*session);
			}
			return CoopMenuAction::None;
		}
	}

	void resetCoopMenu(const std::string& message)
	{
		lanBrowser.stop();
		auto* session = coopFrontEndSession();
		returnedLobby = session && session->status() == SessionStatus::Lobby;
		setPage(returnedLobby ? Page::Lobby : Page::Home);
		if (returnedLobby)
		{
			hosting = session->isHost();
			connectionReturn = hosting ? Page::Host : Page::Join;
		}
		appearancePanel = false;
		status = message;
		resuming = false;
		savedPlayers.clear();
		gamePanel = false;
	}

	CoopMenuAction drawCoopMenu()
	{
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		ImGui::SetNextWindowPos(ImVec2(size.x * 0.5f, size.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
		ImGui::SetNextWindowSize(ImVec2(std::min(740.0f, size.x - 16.0f), std::min(490.0f, size.y - 16.0f)));
		ImGui::Begin("Multiplayer · Public Beta", nullptr,
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
		CoopMenuAction action = CoopMenuAction::None;
		if (!coopFrontEndSession() && (page == Page::Host || page == Page::Join || page == Page::Rejoin))
		{
			const auto& map = coopMapSelection();
			const auto label = map.empty() ? "Local custom map" : map == "-" ? "Original Game Maps" : map.c_str();
			if (ImGui::BeginCombo("Installed map", label))
			{
				if (ImGui::Selectable("Local custom map", map.empty()))
					coopSelectCustomMap({});
				if (ImGui::Selectable("Original Game Maps", map == "-"))
					coopSelectCustomMap("-");
				for (const auto& name : coopInstalledMaps())
					if (ImGui::Selectable(name.c_str(), map == name))
						coopSelectCustomMap(name);
				ImGui::EndCombo();
			}
		}
		switch (page)
		{
			case Page::Home:
				if (ImGui::Button("Host Cooperative Campaign"))
				{
					resuming = false;
					hostMode = GameMode::Campaign;
					hostSettings.allowRunningJoins = true;
					setPage(Page::Host);
				}
				if (ImGui::Button("Host Deathmatch"))
				{
					resuming = false;
					hostMode = GameMode::Deathmatch;
					hostSettings.allowRunningJoins = false;
					setPage(Page::Host);
				}
				if (ImGui::Button("Host Team Deathmatch"))
				{
					resuming = false;
					hostMode = GameMode::TeamDeathmatch;
					hostSettings.allowRunningJoins = false;
					setPage(Page::Host);
				}
				if (ImGui::Button("Host Capture the Plans"))
				{
					resuming = false;
					hostMode = GameMode::CaptureThePlans;
					hostSettings.allowRunningJoins = false;
					setPage(Page::Host);
				}
				if (ImGui::Button("Join Game"))
				{
					resuming = joinAsNew = false;
					std::string savedError;
					savedJoinAvailable = coopSavedRejoinEndpoint(savedEndpoint, savedError);
					setPage(Page::Join);
				}
				if (ImGui::Button("Find LAN Games"))
				{
					resuming = joinAsNew = false;
					setPage(Page::Browser);
					lanBrowser.refresh(status);
				}
				if (coopCanRejoin() && ImGui::Button("Rejoin Last Session"))
				{
					if (coopSavedRejoinEndpoint(savedEndpoint, status))
						setPage(Page::Rejoin);
				}
				if (ImGui::Button("Restore World Checkpoint"))
				{
					std::string savedHost;
					if (coopWorldCheckpointSettings(hostSettings, savedHost, savedPlayers, savedWorldPort, status))
					{
						if (savedWorldPort)
							hostPort = savedWorldPort;
						std::snprintf(name.data(), name.size(), "%s", savedHost.c_str());
						std::snprintf(serverName.data(), serverName.size(), "%s", hostSettings.serverName.c_str());
						hostMode = GameMode::Campaign;
						resuming = resumingWorld = true;
						setPage(Page::Host);
					}
				}
				if (ImGui::Button("Resume from Mission Entry"))
				{
					std::string savedHost;
					savedPlayers.clear();
					if (coopCheckpointSettings(hostSettings, savedHost, status, &savedPlayers))
					{
						std::snprintf(name.data(), name.size(), "%s", savedHost.c_str());
						std::snprintf(serverName.data(), serverName.size(), "%s", hostSettings.serverName.c_str());
						resuming = true;
						resumingWorld = false;
						hostMode = GameMode::Campaign;
						setPage(Page::Host);
					}
				}
				if (ImGui::Button("Manage Local Dedicated Servers"))
					setPage(Page::Dedicated);
				if (ImGui::Button("Multiplayer Settings"))
					setPage(Page::Settings);
				if (ImGui::Button("Back"))
					action = CoopMenuAction::Back;
				break;
			case Page::Dedicated:
				displayDedicatedManagement();
				break;
			case Page::Host:
			{
				const bool useDedicated = !resuming && dedicatedHosting;
				if (!resuming)
				{
					const char* types[] = {"Player Hosted", "Dedicated Server"};
					int selected = useDedicated ? 1 : 0;
					if (ImGui::Combo("Hosting Type", &selected, types, IM_ARRAYSIZE(types)))
					{
						dedicatedHosting = selected != 0;
						break;
					}
				}
				if (resuming)
				{
					ImGui::Text("%s · %s · %s", resumingWorld ? "World checkpoint" : "Mission-entry checkpoint",
						missions[hostSettings.mission - 1], difficulties[hostSettings.difficulty]);
					if (resumingWorld)
						ImGui::TextWrapped("%s", savedWorldPort ? "Keep the same reachable host address. Saved guests use Rejoin Last Session." :
							"This older checkpoint requires the original player names and join order. Restore it with your trusted party.");
					else
						ImGui::TextWrapped("Use the saved player names to recover their individual inventories.");
					for (const auto& player : savedPlayers)
						ImGui::BulletText("%s", player.c_str());
				}
				ImGui::InputText("Server name", serverName.data(), serverName.size());
				ImGui::BeginDisabled(resuming);
				if (!useDedicated)
					ImGui::InputText("Host player name", name.data(), name.size());
				if (!resuming)
				{
					if (competitive(hostMode))
					{
						ImGui::TextUnformatted(matchName(hostMode));
						const bool plans = hostMode == GameMode::CaptureThePlans;
						const char* const* maps = plans ? plansArenas : missions;
						const int count = plans ? IM_ARRAYSIZE(plansArenas) : IM_ARRAYSIZE(missions);
						int map = std::clamp(int(hostSettings.mission) - 1, 0, count - 1);
						if (ImGui::Combo("Map", &map, maps, count))
							hostSettings.mission = u8(map + 1);
						if (teamMode(hostMode))
							ImGui::Checkbox("Team friendly fire", &hostSettings.competitiveFriendlyFire);
						int frags = hostSettings.deathmatch.fragLimit;
						int seconds = hostSettings.deathmatch.seconds;
						if (ImGui::SliderInt(hostMode == GameMode::CaptureThePlans ? "Delivery limit" : "Frag limit", &frags, 1, 50))
							hostSettings.deathmatch.fragLimit = u8(frags);
						if (ImGui::InputInt("Time limit (seconds)", &seconds, 15))
							hostSettings.deathmatch.seconds = u16(std::clamp(seconds, 15, 3600));
						if (hostMode == GameMode::CaptureThePlans)
						{
							int returnSeconds = hostSettings.deathmatch.plansReturnSeconds;
							if (ImGui::InputInt("Dropped plans return (seconds)", &returnSeconds, 5))
								hostSettings.deathmatch.plansReturnSeconds = u8(std::clamp(returnSeconds, 5, 120));
						}
					}
					else
						missionOptions(hostSettings);
					const int maxCapacity = competitive(hostMode) ? MaxPlayers : MaxCampaignPlayers;
					int capacity = std::clamp(int(hostSettings.capacity), 2, maxCapacity);
					ImGui::SliderInt("Maximum players", &capacity, 2, maxCapacity);
					hostSettings.capacity = u8(capacity);
					if (hostMode == GameMode::Campaign)
					{
						ImGui::Checkbox("Allow Cheats", &hostSettings.allowCheats);
						ImGui::Checkbox("Friendly fire", &hostSettings.friendlyFire);
						ImGui::Checkbox("Allow recovery teleports", &hostSettings.allowRecovery);
						ImGui::Checkbox("Allow joining during missions", &hostSettings.allowRunningJoins);
						ImGui::Checkbox(useDedicated ? "Show mission briefings on clients" : "Show cinematics and briefings",
							&hostSettings.showPresentation);
					}
					else
					{
						ImGui::Checkbox("Allow joining during matches", &hostSettings.allowRunningJoins);
						ImGui::Checkbox("Crouching Animations", &hostSettings.competitiveCrouchAnimations);
					}
					if (useDedicated)
						dedicatedOptions(capacity);
				}
				ImGui::EndDisabled();
				endpointFields(true);
				ImGui::InputText("Password (optional)", password.data(), password.size(), ImGuiInputTextFlags_Password);
				if (ImGui::Button(useDedicated ? "Start Dedicated Server" : "Open Lobby"))
				{
					if (useDedicated)
						startDedicated();
					else
						openLobby(true);
				}
				ImGui::SameLine();
				if (ImGui::Button("Back"))
					setPage(Page::Home);
				break;
			}
			case Page::Rejoin:
				ImGui::Text("Saved session at %s:%u", savedEndpoint.address.c_str(), unsigned(savedEndpoint.port));
				if (ImGui::Button("Reconnect") && coopRejoinLastSession(status, false, true))
				{
					hosting = resuming = false;
					connectionReturn = Page::Rejoin;
					setPage(Page::Lobby);
				}
				ImGui::SameLine();
				if (ImGui::Button("Use another address"))
				{
					std::snprintf(hostAddress.data(), hostAddress.size(), "%s", savedEndpoint.address.c_str());
					joinPort = savedEndpoint.port;
					savedJoinAvailable = true;
					joinAsNew = false;
					setPage(Page::Join);
				}
				ImGui::SameLine();
				if (ImGui::Button("Back"))
					setPage(Page::Home);
				break;
			case Page::Join:
				ImGui::InputText("Player name", name.data(), name.size());
				endpointFields(false);
				ImGui::InputText("Password (optional)", password.data(), password.size(), ImGuiInputTextFlags_Password);
				if (savedJoinAvailable && savedEndpoint.address == hostAddress.data() && savedEndpoint.port == joinPort)
					ImGui::Checkbox("Join as a new player", &joinAsNew);
				else
					joinAsNew = false;
				if (ImGui::Button("Connect"))
					openLobby(false);
				ImGui::SameLine();
				if (ImGui::Button("Back"))
					setPage(Page::Home);
				break;
			case Page::Browser:
			{
				lanBrowser.poll();
				const auto& offers = lanBrowser.offers();
				if (offers.empty())
					ImGui::TextUnformatted(lanBrowser.scanning() ? "Searching local networks…" : "No LAN games found.");
				if (!offers.empty() && ImGui::BeginTable("LAN games", 5, ImGuiTableFlags_RowBg |
					ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY, ImVec2(0.0f, 240.0f)))
				{
					ImGui::TableSetupColumn("Server");
					ImGui::TableSetupColumn("Mode");
					ImGui::TableSetupColumn("Players");
					ImGui::TableSetupColumn("Address");
					ImGui::TableSetupColumn("Join");
					ImGui::TableHeadersRow();
					for (size_t index = 0; index < offers.size(); ++index)
					{
						const auto& game = offers[index];
						ImGui::PushID(int(index));
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(game.serverName.c_str());
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(game.mode == GameMode::Campaign ? "Campaign" : matchName(game.mode));
						ImGui::TableNextColumn();
						ImGui::Text("%u/%u%s", unsigned(game.players), unsigned(game.capacity),
							game.running ? " active" : "");
						ImGui::TableNextColumn();
						ImGui::Text("%s:%u", game.endpoint.address.c_str(), unsigned(game.endpoint.port));
						ImGui::TableNextColumn();
						const bool full = game.players == game.capacity;
						ImGui::BeginDisabled(!game.compatible || full);
						const bool selected = ImGui::SmallButton(full ? "Full" : game.password ? "Password" : "Select");
						ImGui::EndDisabled();
						if (!game.compatible)
							ImGui::Text("Protocol %u", unsigned(game.protocol));
						else if (selected)
						{
							std::snprintf(hostAddress.data(), hostAddress.size(), "%s", game.endpoint.address.c_str());
							joinPort = game.endpoint.port;
							setPage(Page::Join);
						}
						ImGui::PopID();
						if (page != Page::Browser)
							break;
					}
					ImGui::EndTable();
				}
				if (page != Page::Browser)
				{
					lanBrowser.stop();
					break;
				}
				if (ImGui::Button("Refresh LAN"))
					lanBrowser.refresh(status);
				ImGui::SameLine();
				if (ImGui::Button("Join by IPv4 address"))
				{
					lanBrowser.stop();
					setPage(Page::Join);
				}
				ImGui::SameLine();
				if (ImGui::Button("Back"))
				{
					lanBrowser.stop();
					setPage(Page::Home);
				}
				break;
			}
			case Page::Settings:
				ImGui::InputText("Player name", name.data(), name.size());
				ImGui::PushID("host defaults");
				endpointFields(true);
				ImGui::PopID();
				ImGui::Separator();
				ImGui::PushID("join defaults");
				endpointFields(false);
				ImGui::PopID();
				ImGui::TextWrapped("The host opens a lobby on its chosen IPv4 interface. Joiners enter that address and port.");
				ImGui::Separator();
				if (ImGui::Button("Normal Graphics"))
					useGraphicsPreset(false);
				ImGui::SameLine();
				if (ImGui::Button("Lightweight Graphics"))
					useGraphicsPreset(true);
				ImGui::Separator();
				if (ImGui::Checkbox("In-game network status", &TFE_Settings::getGraphicsSettings()->showCoopNetwork))
				{
					TFE_Settings::writeToDisk();
				}
				drawEnemyDirectionalSettings();
				if (ImGui::Button("Back"))
					setPage(Page::Home);
				break;
			case Page::Lobby:
				action = drawLobby();
				break;
		}
		if (!status.empty())
		{
			ImGui::Separator();
			ImGui::TextWrapped("%s", status.c_str());
		}
		ImGui::End();
		return action;
	}

	bool coopGamePanelOpen() { return gamePanel || appearancePanel; }

	void toggleCoopGamePanel()
	{
		if (appearancePanel || (!gamePanel && !coopInRunningMission()))
			return;
		gamePanel = !gamePanel;
		if (gamePanel)
		{
			restoreRelativeMode = TFE_Input::relativeModeEnabled();
			recoverySubject = coopMissionNetworkSession()->localSlot();
			recoveryDestination = UnassignedSlot;
			status.clear();
		}
		TFE_Input::enableRelativeMode(gamePanel ? false : restoreRelativeMode);
		TFE_Input::clearMouseButtonPressed(MBUTTON_LEFT);
		mission_pause(gamePanel ? JTRUE : JFALSE);
	}

	static void recoverySlotCombo(const Session& session, const char* title, u8& selected)
	{
		const std::string preview = selected < MaxPlayers && (session.membership() & playerBit(selected)) ?
			coopPlayerLabel(selected) : "Select a player";
		if (!ImGui::BeginCombo(title, preview.c_str()))
			return;
		for (u8 slot = 0; slot < MaxPlayers; ++slot)
		{
			if (session.membership() & playerBit(slot))
			{
				ImGui::PushID(slot);
				if (ImGui::Selectable(coopPlayerLabel(slot).c_str(), selected == slot))
					selected = slot;
				ImGui::PopID();
			}
		}
		ImGui::EndCombo();
	}

	void drawCoopGamePanel()
	{
		Session* session = coopMissionNetworkSession();
		if (!session)
		{
			appearancePanel = false;
			if (gamePanel)
			{
				gamePanel = false;
				TFE_Input::enableRelativeMode(restoreRelativeMode);
			}
			return;
		}
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const bool choosingAppearance = session->selectingAppearance();
		if (choosingAppearance && !appearancePanel)
		{
			restoreAppearanceMouse = TFE_Input::relativeModeEnabled();
			TFE_Input::enableRelativeMode(false);
			TFE_Input::clearMouseButtonPressed(MBUTTON_LEFT);
			appearanceDraft = session->lobbyPlayer(session->localSlot());
			appliedCharacterPreference = false;
			appearancePanel = true;
		}
		else if (!choosingAppearance && appearancePanel)
		{
			TFE_Input::enableRelativeMode(restoreAppearanceMouse);
			TFE_Input::clearMouseButtonPressed(MBUTTON_LEFT);
			appearancePanel = false;
		}
		if (choosingAppearance)
		{
			ImGui::SetNextWindowPos(ImVec2(size.x * 0.5f, size.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
			ImGui::SetNextWindowSize(ImVec2(std::min(480.0f, size.x - 16.0f), 0.0f));
			ImGui::Begin("Change Multiplayer Appearance", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
			ImGui::TextWrapped("The mission continues. Your player state is retained.");
			ImGui::BeginDisabled(session->appearancePending());
			showCharacterSelection(*session, &appearanceDraft);
			if (ImGui::Button("Ready to Return") &&
				session->confirmAppearanceSelection(appearanceDraft.character, appearanceDraft.uniform))
			{
				auto* saved = TFE_Settings::getGameSettings();
				saved->df_coopCharacter = int(appearanceDraft.character);
				(appearanceDraft.character == Character::Jan ? saved->df_coopJanUniform : saved->df_coopUniform) =
					int(appearanceDraft.uniform);
				TFE_Settings::writeToDisk();
			}
			ImGui::SameLine();
			const auto& current = session->lobbyPlayer(session->localSlot());
			if (ImGui::Button("Cancel") || (!session->appearancePending() && TFE_Input::keyPressed(KEY_ESCAPE)))
				session->confirmAppearanceSelection(current.character, current.uniform);
			ImGui::EndDisabled();
			if (session->isHost())
			{
				ImGui::Separator();
				if (ImGui::Button("End Mission"))
					ImGui::OpenPopup("End Mission for Everyone?");
				if (ImGui::BeginPopupModal("End Mission for Everyone?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
				{
					ImGui::TextUnformatted("Return the connected players to the host lobby.");
					if (ImGui::Button("End Mission and Return to Lobby") && coopEndMissionForRoster())
						ImGui::CloseCurrentPopup();
					ImGui::SameLine();
					if (ImGui::Button("Keep Playing"))
						ImGui::CloseCurrentPopup();
					ImGui::EndPopup();
				}
			}
			ImGui::End();
			return;
		}
		if (session->presentation() == Presentation::Briefing)
			return;
		RallyState rally;
		const bool extracting = coopRallyStatus(rally);
		const u8 own = u8(playerBit(session->localSlot()));
		if (coopMissionFailed())
		{
			auto* draw = ImGui::GetForegroundDrawList();
			const char* title = "MISSION FAILED";
			const char* detail = "All players have exhausted their lives. Restarting this mission...";
			const float y = size.y * 0.38f;
			const float titleWidth = ImGui::CalcTextSize(title).x;
			const float detailWidth = ImGui::CalcTextSize(detail).x;
			draw->AddRectFilled(ImVec2((size.x - detailWidth) * 0.5f - 12.0f, y - 8.0f),
				ImVec2((size.x + detailWidth) * 0.5f + 12.0f, y + 54.0f), IM_COL32(0, 0, 0, 210));
			draw->AddText(ImVec2((size.x - titleWidth) * 0.5f, y), IM_COL32(255, 104, 88, 255), title);
			draw->AddText(ImVec2((size.x - detailWidth) * 0.5f, y + 25.0f), IM_COL32(240, 240, 255, 255), detail);
			return;
		}
		if (!gamePanel)
		{
			CoopSpectatorStatus spectator;
			if (coopWaitingForCampaignSpawn())
				ImGui::GetForegroundDrawList()->AddText(ImVec2(10.0f, 9.0f), IM_COL32(240, 240, 255, 255),
					"Waiting for a clear cooperative spawn.");
			else if (coopSpectating())
			{
				if (TFE_Input::keyPressed(KEY_LEFTBRACKET))
					coopCycleSpectator(-1);
				if (TFE_Input::keyPressed(KEY_RIGHTBRACKET))
					coopCycleSpectator(1);
				coopSpectatorStatus(spectator);
				char label[192];
				constexpr const char* weapons[] = {"Fists", "Bryar pistol", "Blaster rifle", "Thermal detonators",
					"Repeater", "Fusion cutter", "Mortar", "Mines", "Concussion rifle", "Assault cannon"};
				static_assert(IM_ARRAYSIZE(weapons) == WPN_COUNT);
				if (spectator.target < MaxCampaignPlayers)
				{
					const char* weapon = spectator.weapon >= 0 && spectator.weapon < WPN_COUNT ? weapons[spectator.weapon] : "Weapon";
					std::snprintf(label, sizeof(label), "Spectating %s  |  %s  |  Health %d  Shields %d  Ammo %d",
						coopPlayerLabel(spectator.target).c_str(), weapon, spectator.health, spectator.shields, spectator.ammo);
				}
				else
					std::snprintf(label, sizeof(label), "Waiting for a teammate to respawn");
				auto* draw = ImGui::GetForegroundDrawList();
				draw->AddText(ImVec2(10.0f, size.y - 53.0f), IM_COL32(255, 197, 120, 255), label);
				draw->AddText(ImVec2(10.0f, size.y - 33.0f), IM_COL32(240, 240, 255, 255),
					session->isHost() ? "No lives left  |  [ / ] Cycle teammates  |  Alt+F1 Multiplayer Session" :
						"No lives left  |  [ / ] Cycle teammates  |  Alt+F1 Multiplayer Session");
			}
			if (extracting)
			{
				char label[120];
				std::snprintf(label, sizeof(label), "%s  At extraction: %u/%u  Yes: %u/%u  Y/N or Alt+F1",
					rally.majority ? "Majority vote" : "Unanimous vote",
					RallyState::count(rally.gathered), RallyState::count(rally.living), RallyState::count(rally.votes), rally.threshold());
				auto* draw = ImGui::GetForegroundDrawList();
				if (rally.countdown)
					std::snprintf(label, sizeof(label), "Extraction in %u s  Yes: %u/%u  N to withdraw",
						unsigned(rally.countdown), RallyState::count(rally.votes), rally.threshold());
				const auto extent = ImGui::CalcTextSize(label);
				const ImVec2 position(10.0f, size.y * 0.135f);
				draw->AddRectFilled(ImVec2(6.0f, 26.0f), ImVec2(position.x + extent.x + 4.0f, position.y + extent.y + 2.0f),
					IM_COL32(0, 0, 0, 165));
				draw->AddText(position, IM_COL32(240, 240, 255, 255), label);
			}
			DeathmatchScore match;
			if (coopDeathmatchScore(match))
			{
				char label[128];
				const auto slot = session->localSlot();
				if (match.finished)
					std::snprintf(label, sizeof(label), "Match complete · Alt+F1 for scores");
				else if (match.plans.phase == PlansPhase::Carried && match.plans.carrier == slot)
					std::snprintf(label, sizeof(label), "You have the plans · return to %s Base",
						session->lobbyPlayer(slot).team == Team::Rebels ? "Rebel" : "Imperial");
				else if (match.plans.phase == PlansPhase::Carried)
					std::snprintf(label, sizeof(label), "Plans carried by %s  ·  Rebels %d / Imperials %d",
						coopPlayerLabel(match.plans.carrier).c_str(), match.teamFrags[0], match.teamFrags[1]);
				else if (match.plans.phase == PlansPhase::Dropped)
					std::snprintf(label, sizeof(label), "Plans dropped  ·  Returning in %u s", unsigned(match.plans.secondsToReturn));
				else if (match.plans.phase == PlansPhase::Central)
					std::snprintf(label, sizeof(label), "Plans at center  ·  Rebels %d / Imperials %d", match.teamFrags[0], match.teamFrags[1]);
				else
					std::snprintf(label, sizeof(label), "%s  %u:%02u  Frags %d/%u  Alt+F1",
						matchName(session->lobbySettings().mode), unsigned(match.remaining / 60), unsigned(match.remaining % 60), match.frags[slot],
						unsigned(session->lobbySettings().deathmatch.fragLimit));
				auto* draw = ImGui::GetForegroundDrawList();
				draw->AddText(ImVec2(10.0f, 10.0f), IM_COL32(240, 240, 255, 255), label);
				const auto base = coopPlansBase();
				if (base != Team::Auto)
					draw->AddText(ImVec2(10.0f, 27.0f), IM_COL32(240, 240, 255, 255),
						base == Team::Rebels ? "Rebel Base" : "Imperial Base");
			}
			const auto state = session->status();
			const bool recovering = state == SessionStatus::Reconnecting || session->restoringConnection();
			if ((state == SessionStatus::Running || recovering) &&
				(recovering || TFE_Settings::getGraphicsSettings()->showCoopNetwork))
			{
				const auto timing = session->networkTiming();
				const s32 age = coopSnapshotAge();
				const char* stateText = recovering ? "Reconnecting - Esc to cancel" :
					age >= 500 ? "Updates delayed" : session->localSlot() == 0 ? "Host" : "Connected";
				char label[160];
				int used = timing.roundTripMs < 0 || recovering ?
					std::snprintf(label, sizeof(label), "%s", stateText) :
					std::snprintf(label, sizeof(label), "%s  %d ms  avg %d  jitter %d", stateText,
						timing.roundTripMs, timing.averageMs, timing.variationMs);
				if (age >= 0 && used > 0 && used < int(sizeof(label)))
					std::snprintf(label + used, sizeof(label) - used, "  update %d ms", age);
				const ImVec2 extent = ImGui::CalcTextSize(label);
				const ImVec2 left(size.x - extent.x - 12.0f, 8.0f);
				auto* draw = ImGui::GetForegroundDrawList();
				draw->AddRectFilled(ImVec2(left.x - 4.0f, left.y - 2.0f),
					ImVec2(size.x - 8.0f, left.y + extent.y + 2.0f), IM_COL32(0, 0, 0, 165));
				draw->AddText(left, IM_COL32(240, 240, 240, 255), label);
			}
			return;
		}
		ImGui::SetNextWindowPos(ImVec2(size.x * 0.5f, size.y * 0.45f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
		ImGui::SetNextWindowSize(ImVec2(std::min(520.0f, size.x - 16.0f), 0.0f));
		ImGui::Begin("Multiplayer Session", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
		ImGui::TextUnformatted(session->lobbySettings().serverName.c_str());
		ImGui::TextUnformatted(session->status() == SessionStatus::Reconnecting ? "Reconnecting" : "Connected");
		DeathmatchScore score;
		const bool competitive = coopDeathmatchScore(score);
		if (competitive)
		{
			const auto mode = session->lobbySettings().mode;
			const bool teamMatch = teamMode(mode);
			ImGui::Text("%s · %u:%02u · %s limit %u", matchName(mode), unsigned(score.remaining / 60),
				unsigned(score.remaining % 60), mode == GameMode::CaptureThePlans ? "Delivery" : "Frag",
				unsigned(session->lobbySettings().deathmatch.fragLimit));
			if (teamMatch)
				ImGui::Text("Rebels %d · Imperials %d", score.teamFrags[0], score.teamFrags[1]);
			const bool tied = teamMatch ? score.teamFrags[0] == score.teamFrags[1] : (score.winners & (score.winners - 1)) != 0;
			if (score.finished)
				ImGui::TextUnformatted(tied ? "Match tied" : "Match complete");
			if (ImGui::BeginTable("Deathmatch scores", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInner |
				ImGuiTableFlags_ScrollY, ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * 10)))
			{
				ImGui::TableSetupColumn("Player");
				ImGui::TableSetupColumn("Frags");
				ImGui::TableSetupColumn("Deaths");
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableHeadersRow();
				for (u8 slot = 0; slot < MaxPlayers; ++slot)
				{
					if (!(session->membership() & playerBit(slot)) && !score.deaths[slot] && !score.frags[slot])
						continue;
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					const char* teamLabel = teamMatch ?
						(session->lobbyPlayer(slot).team == Team::Rebels ? " [Rebels]" : " [Imperials]") : "";
					ImGui::Text("%s%s%s", coopPlayerLabel(slot).c_str(), teamLabel,
						(score.winners & playerBit(slot)) && !tied ? " · Winner" : "");
					ImGui::TableNextColumn();
					ImGui::Text("%d", score.frags[slot]);
					ImGui::TableNextColumn();
					ImGui::Text("%u", unsigned(score.deaths[slot]));
				}
				ImGui::EndTable();
			}
		}
		else
		{
			showRoster(*session);
			if (ImGui::CollapsingHeader("Mission kills", ImGuiTreeNodeFlags_DefaultOpen) &&
				ImGui::BeginTable("Campaign kill totals", 2, ImGuiTableFlags_RowBg))
			{
				ImGui::TableSetupColumn("Player");
				ImGui::TableSetupColumn("Enemy kills");
				ImGui::TableHeadersRow();
				for (u8 slot = 0; slot < MaxCampaignPlayers; ++slot)
				{
					u16 kills = 0;
					if (!(session->membership() & playerBit(slot)) || !coopCampaignKillCount(slot, kills))
						continue;
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(coopPlayerLabel(slot).c_str());
					ImGui::TableNextColumn();
					ImGui::Text("%u", unsigned(kills));
				}
				ImGui::EndTable();
			}
		}
		if (extracting)
		{
			ImGui::Text("Players at extraction: %u/%u  Yes: %u/%u", RallyState::count(rally.gathered),
				RallyState::count(rally.living), RallyState::count(rally.votes), rally.threshold());
			if (rally.countdown)
				ImGui::Text("Extraction in %u seconds", unsigned(rally.countdown));
			ImGui::BeginDisabled(!(rally.voters() & own));
			const bool yes = ImGui::Button("End mission (Yes)");
			ImGui::SameLine();
			const bool no = ImGui::Button("Keep playing (No)");
			if ((yes || no) && coopVoteExtraction(yes))
				toggleCoopGamePanel();
			ImGui::EndDisabled();
		}
		showHostAdministration(*session);
		RecoveryState recovery;
		if (coopRecoveryForPlayer(recovery))
		{
			ImGui::TextWrapped("%s requests moving %s to %s.", coopPlayerLabel(recovery.requester).c_str(),
				coopPlayerLabel(recovery.subject).c_str(), coopPlayerLabel(recovery.destination).c_str());
			if (ImGui::Button("Accept recovery"))
				coopAnswerRecovery(recovery.id, true);
			ImGui::SameLine();
			if (ImGui::Button("Decline recovery"))
				coopAnswerRecovery(recovery.id, false);
		}
		if (session->lobbySettings().allowRecovery && ImGui::CollapsingHeader("Player Recovery / Teleport Request"))
		{
			recoverySlotCombo(*session, "Player to move", recoverySubject);
			recoverySlotCombo(*session, "Destination teammate", recoveryDestination);
			ImGui::BeginDisabled(recoverySubject == recoveryDestination || recoverySubject >= MaxPlayers ||
				recoveryDestination >= MaxPlayers);
			if (ImGui::Button(recoverySubject == session->localSlot() ? "Confirm recovery request" : "Send recovery request"))
			{
				status = coopRequestRecovery(recoverySubject, recoveryDestination) ?
					"Recovery request submitted. Waiting for consent." : "Recovery request unavailable. Wait before retrying.";
			}
			ImGui::EndDisabled();
		}
		if (!competitive && session->localSlot() == 0 && coopInManualMission())
		{
			if (auto notice = coopTakeWorldCheckpointNotice(); !notice.empty())
				status = std::move(notice);
			if (ImGui::Button("Save World Checkpoint"))
			{
				status.clear();
				if (coopRequestWorldCheckpointSave(status))
					status = "Saving current world and player progress.";
			}
			if (ImGui::Button("Save Mission-Entry Checkpoint"))
			{
				status.clear();
				if (coopSaveCampaignCheckpoint(status))
					status = "Checkpoint saved. Resume starts at the entrance to this mission.";
			}
			ImGui::TextWrapped("The checkpoint restores entry inventory and settings. The mission restarts from its entrance.");
		}
		if (!competitive)
		{
			ImGui::BeginDisabled(!coopCanRequestSuicide());
			if (ImGui::Button("Suicide"))
				ImGui::OpenPopup("Suicide — Respawn at Mission Start");
			ImGui::EndDisabled();
			if (ImGui::BeginPopupModal("Suicide — Respawn at Mission Start", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
			{
				const int lives = coopLivesRemaining();
				ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 325.0f);
				if (lives == 1)
					ImGui::TextUnformatted("This uses your final life. You will spectate, or the mission will restart if your team has no lives left.");
				else if (lives > 1)
					ImGui::TextUnformatted("Die, use one life, and respawn at the current recovery location.");
				else
					ImGui::TextUnformatted("Die and respawn at the current recovery location.");
				ImGui::PopTextWrapPos();
				if (ImGui::Button("Confirm suicide"))
				{
					ImGui::CloseCurrentPopup();
					if (coopRequestSuicide())
						toggleCoopGamePanel();
				}
				ImGui::SameLine();
				if (ImGui::Button("Cancel"))
					ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
			}
		}
		if (ImGui::Button("Return to Game"))
			toggleCoopGamePanel();
		if (coopFrontEndSession())
		{
			ImGui::SameLine();
			if (ImGui::Button(competitive ? "Return to Multiplayer" : "Disconnect"))
				coopRequestFrontEnd(competitive ? "Open a new match lobby to play again." :
					"Disconnected. The host can open a lobby from a saved campaign checkpoint.");
		}
		if (!status.empty())
			ImGui::TextWrapped("%s", status.c_str());
		ImGui::End();
	}
}
#else
namespace TFE_FrontEndUI
{
	CoopMenuAction drawCoopMenu() { return CoopMenuAction::Back; }
	void resetCoopMenu(const std::string&) {}
	void toggleCoopGamePanel() {}
	bool coopGamePanelOpen() { return false; }
	void drawCoopGamePanel() {}
}
#endif
