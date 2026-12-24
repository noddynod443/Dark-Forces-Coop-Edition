#pragma once

#include "session.h"

#include <algorithm>
#include <charconv>
#include <sstream>
#include <string_view>

namespace TFE_Coop
{

enum class DedicatedAdminAction
{
    Invalid, Status, Players, Bots, BotPopulation, AddBots, RemoveBot, BotModel, CrouchAnimations,
    Kick, Map, Restart, EndMission, Start, CheckpointSave, CheckpointLoad, Shutdown
};

struct DedicatedAdminCommand
{
    std::uint32_t serial = 0;
    DedicatedAdminAction action = DedicatedAdminAction::Invalid;
    int first = 0;
    int second = 0;
    Team faction = Team::Auto;
    Character model = Character::Auto;
};

inline bool parseAdminBotModel(std::string_view input, Character& character)
{
    constexpr std::array<std::string_view, 7> names{"auto", "kyle", "rebel", "stormtrooper", "commando", "officer", "jan"};
    const auto match = std::find(names.begin(), names.end(), input);
    if (match == names.end())
        return false;
    character = static_cast<Character>(match - names.begin());
    return true;
}

inline DedicatedAdminCommand parseDedicatedAdminCommand(std::string_view line)
{
    DedicatedAdminCommand command;
    if (line.size() > 160)
        return command;
    std::istringstream input{std::string(line)};
    std::string serial, action, extra;
    if (!(input >> serial))
        return command;
    const auto parsed = std::from_chars(serial.data(), serial.data() + serial.size(), command.serial);
    if (parsed.ec != std::errc{} || parsed.ptr != serial.data() + serial.size() || !command.serial)
        return {};
    if (!(input >> action))
        return command;

    using Action = DedicatedAdminAction;
    Action parsedAction = Action::Invalid;
    if (action == "status") parsedAction = Action::Status;
    else if (action == "players") parsedAction = Action::Players;
    else if (action == "restart") parsedAction = Action::Restart;
    else if (action == "end-mission") parsedAction = Action::EndMission;
    else if (action == "start") parsedAction = Action::Start;
    else if (action == "shutdown") parsedAction = Action::Shutdown;
    else if (action == "checkpoint-save") parsedAction = Action::CheckpointSave;
    else if (action == "checkpoint-load") parsedAction = Action::CheckpointLoad;
    else if (action == "kick" && input >> command.first && command.first >= 1 && command.first <= MaxPlayers)
        parsedAction = Action::Kick;
    else if (action == "map" && input >> command.first && command.first >= 1 && command.first <= LastCampaignMission)
        parsedAction = Action::Map;
    else if (action == "bot-remove" && input >> command.first && command.first >= 1 && command.first <= MaxPlayers)
        parsedAction = Action::RemoveBot;
    else if (action == "crouch-animations" && input >> command.first && command.first >= 0 && command.first <= 1)
        parsedAction = Action::CrouchAnimations;
    else if (action == "bot-add")
    {
        std::string faction, model;
        if (input >> command.first >> faction >> model && command.first >= 1 && command.first <= MaxPlayers &&
            parseAdminBotModel(model, command.model))
        {
            if (faction == "auto" || faction == "rebels" || faction == "imperials")
            {
                command.faction = faction == "rebels" ? Team::Rebels : faction == "imperials" ? Team::Imperials : Team::Auto;
                parsedAction = Action::AddBots;
            }
        }
    }
    else if (action == "bot-model")
    {
        std::string model;
        if (input >> command.first >> model && command.first >= 1 && command.first <= MaxPlayers &&
            parseAdminBotModel(model, command.model))
            parsedAction = Action::BotModel;
    }
    else if (action == "bots")
    {
        input >> std::ws;
        if (input.eof())
            parsedAction = Action::Bots;
        else if (input >> command.first >> command.second && command.first >= 0 && command.second >= 0 &&
                 command.first <= MaxPlayers && command.second <= MaxPlayers &&
                 command.first + command.second <= MaxPlayers)
            parsedAction = Action::BotPopulation;
    }
    if (!(input >> extra))
        command.action = parsedAction;
    return command;
}

} // namespace TFE_Coop
