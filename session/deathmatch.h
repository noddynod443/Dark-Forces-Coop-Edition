#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace TFE_Coop
{
using PlayerMask = std::uint32_t;
constexpr std::uint8_t MaxPlayers = std::numeric_limits<PlayerMask>::digits;
constexpr std::uint8_t MaxCampaignPlayers = 8;

constexpr PlayerMask playerBit(std::size_t slot)
{
    return slot < MaxPlayers ? PlayerMask{1} << slot : PlayerMask{0};
}

constexpr PlayerMask playersMask(std::size_t count)
{
    return count < MaxPlayers ? playerBit(count) - 1 : std::numeric_limits<PlayerMask>::max();
}

enum class GameMode : std::uint8_t { Campaign, Deathmatch, TeamDeathmatch, CaptureThePlans };
enum class Team : std::uint8_t { Auto, Rebels, Imperials };

constexpr bool teamMode(GameMode mode)
{
    return mode == GameMode::TeamDeathmatch || mode == GameMode::CaptureThePlans;
}

constexpr bool competitive(GameMode mode)
{
    return mode == GameMode::Deathmatch || teamMode(mode);
}

enum class PlansPhase : std::uint8_t { Inactive, Central, Carried, Dropped };
constexpr std::uint8_t NoCarrier = 255;

struct PlansStatus
{
    PlansPhase phase = PlansPhase::Inactive;
    std::uint8_t carrier = NoCarrier;
    std::uint8_t secondsToReturn = 0;
};

class NeutralPlans
{
public:
    void begin(std::uint8_t returnSeconds)
    {
        m_returnSeconds = returnSeconds;
        reset();
    }

    bool take(std::uint8_t slot)
    {
        if (slot >= MaxPlayers || (m_status.phase != PlansPhase::Central && m_status.phase != PlansPhase::Dropped))
            return false;
        m_status = {PlansPhase::Carried, slot, 0};
        return true;
    }

    bool drop(std::uint8_t slot, std::uint32_t now)
    {
        if (m_status.phase != PlansPhase::Carried || m_status.carrier != slot)
            return false;
        m_deadline = now + m_returnSeconds;
        m_status = {PlansPhase::Dropped, NoCarrier, m_returnSeconds};
        return true;
    }

    bool deliver(std::uint8_t slot)
    {
        if (m_status.phase != PlansPhase::Carried || m_status.carrier != slot)
            return false;
        reset();
        return true;
    }

    bool time(std::uint32_t now)
    {
        if (m_status.phase != PlansPhase::Dropped)
            return false;
        if (now >= m_deadline)
        {
            reset();
            return true;
        }
        m_status.secondsToReturn = std::uint8_t(m_deadline - now);
        return false;
    }

    void reset() { m_status = {PlansPhase::Central, NoCarrier, 0}; }
    const PlansStatus& status() const { return m_status; }

private:
    PlansStatus m_status;
    std::uint32_t m_deadline = 0;
    std::uint8_t m_returnSeconds = 30;
};

struct DeathmatchSettings
{
    std::uint8_t fragLimit = 10;
    std::uint16_t seconds = 600;
    std::uint8_t plansReturnSeconds = 30;
};

constexpr bool validDeathmatch(DeathmatchSettings settings)
{
    return settings.fragLimit >= 1 && settings.fragLimit <= 50 &&
           settings.seconds >= 15 && settings.seconds <= 3600 &&
           settings.plansReturnSeconds >= 5 && settings.plansReturnSeconds <= 120;
}

struct DeathmatchScore
{
    static constexpr std::size_t Seats = MaxPlayers;
    std::array<std::int16_t, Seats> frags{};
    std::array<std::uint16_t, Seats> deaths{};
    std::array<std::int16_t, 2> teamFrags{};
    std::uint16_t remaining = 0;
    PlayerMask winners = 0;
    bool finished = false;
    PlansStatus plans;
};

class Deathmatch
{
public:
    void begin(DeathmatchSettings settings, const std::array<Team, DeathmatchScore::Seats>& teams = {}, bool capture = false)
    {
        m_settings = settings;
        m_teams = teams;
        m_capture = capture;
        m_teamMatch = std::any_of(teams.begin(), teams.end(), [](Team team) { return team != Team::Auto; });
        m_score = {};
        m_score.remaining = settings.seconds;
    }

    bool death(std::uint8_t victim, int attacker, PlayerMask roster)
    {
        if (m_score.finished || victim >= m_score.Seats || !(roster & playerBit(victim)))
            return false;
        if (m_score.deaths[victim] != std::numeric_limits<std::uint16_t>::max())
            ++m_score.deaths[victim];
        const bool hasAttacker = attacker >= 0 && attacker < int(m_score.Seats) && (roster & playerBit(attacker));
        const bool opposing = hasAttacker && attacker != victim && (!m_teamMatch || m_teams[attacker] != m_teams[victim]);
        const auto credited = hasAttacker ? std::uint8_t(attacker) : victim;
        auto& frags = m_score.frags[credited];
        if (opposing)
            ++frags;
        else if (frags != std::numeric_limits<std::int16_t>::min())
            --frags;
        if (m_capture)
            return true;
        const auto team = m_teams[credited];
        if (m_teamMatch && team != Team::Auto)
        {
            auto& score = m_score.teamFrags[std::uint8_t(team) - 1];
            if (opposing)
                ++score;
            else if (score != std::numeric_limits<std::int16_t>::min())
                --score;
            if (score >= m_settings.fragLimit)
                finish(roster);
        }
        else if (frags >= m_settings.fragLimit)
            finish(roster);
        return true;
    }

    bool time(std::uint32_t elapsedSeconds, PlayerMask roster)
    {
        if (m_score.finished)
            return false;
        const auto remaining = elapsedSeconds >= m_settings.seconds ? 0 : m_settings.seconds - elapsedSeconds;
        if (m_score.remaining == remaining)
            return false;
        m_score.remaining = std::uint16_t(remaining);
        if (!remaining)
            finish(roster);
        return true;
    }

    bool delivery(Team team, PlayerMask roster)
    {
        if (!m_capture || m_score.finished || (team != Team::Rebels && team != Team::Imperials))
            return false;
        if (++m_score.teamFrags[std::uint8_t(team) - 1] >= m_settings.fragLimit)
            finish(roster);
        return true;
    }

    void activateSeat(std::uint8_t slot, Team team, bool returning)
    {
        if (slot >= m_score.Seats || m_score.finished)
            return;
        m_teams[slot] = team;
        if (!returning)
        {
            m_score.frags[slot] = 0;
            m_score.deaths[slot] = 0;
        }
    }

    const DeathmatchScore& score() const { return m_score; }

private:
    void finish(PlayerMask roster)
    {
        m_score.finished = true;
        if (m_teamMatch)
        {
            for (std::size_t slot = 0; slot < m_score.Seats; ++slot)
            {
                const auto team = std::uint8_t(m_teams[slot]);
                if (team && (roster & playerBit(slot)) && m_score.teamFrags[team - 1] >= m_score.teamFrags[2 - team])
                    m_score.winners |= playerBit(slot);
            }
            return;
        }
        auto highest = std::numeric_limits<std::int16_t>::min();
        for (std::size_t slot = 0; slot < m_score.Seats; ++slot)
        {
            if (!(roster & playerBit(slot)))
                continue;
            if (m_score.frags[slot] > highest)
            {
                highest = m_score.frags[slot];
                m_score.winners = 0;
            }
            if (m_score.frags[slot] == highest)
                m_score.winners |= playerBit(slot);
        }
    }

    DeathmatchSettings m_settings;
    std::array<Team, DeathmatchScore::Seats> m_teams{};
    bool m_teamMatch = false;
    bool m_capture = false;
    DeathmatchScore m_score;
};
}
