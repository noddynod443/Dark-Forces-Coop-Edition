#pragma once

#include "session.h"
#include <bitset>

namespace TFE_Coop
{
enum class PickupSupply : std::uint8_t { Ammo, Consumable, Individual };

struct PickupStock
{
    std::uint8_t remaining = 1;
    std::uint8_t eligible = 0;
    bool individual = false;
    bool unlimited = false;

    bool allows(std::uint8_t player) const
    {
        return individual ? (eligible & player) != 0 : unlimited || remaining != 0;
    }
    bool collect(std::uint8_t player)
    {
        if (!allows(player))
            return false;
        if (individual)
            eligible &= ~player;
        else if (!unlimited)
            --remaining;
        return true;
    }
    bool available() const { return allows(0xff); }
};

inline PickupStock pickupStock(ResourceMode mode, PickupSupply supply, std::uint8_t roster, bool fraction)
{
    PickupStock stock;
    if (mode == ResourceMode::Original)
        return stock;
    if (supply == PickupSupply::Individual)
    {
        stock.individual = true;
        stock.eligible = roster;
        return stock;
    }
    const auto players = std::bitset<MaxCampaignPlayers>(roster).count();
    constexpr std::uint8_t ammo[]{1, 1, 2, 2, 3, 3, 4, 4};
    constexpr std::uint8_t other[]{1, 2, 2, 3, 3, 4, 4, 5};
    if (players)
    {
        stock.unlimited = mode == ResourceMode::Respawning;
        stock.remaining = mode == ResourceMode::Generous ? players :
            supply == PickupSupply::Ammo ? ammo[players - 1] + (players == 2 && fraction) : other[players - 1];
    }
    return stock;
}
}
