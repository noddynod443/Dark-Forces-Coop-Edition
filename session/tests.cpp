#include <memory>
#include "dedicated_admin.h"
#include "session.h"
#include "resources.h"
#include "wire.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace
{
using namespace TFE_Coop;
using namespace std::chrono_literals;

void check(bool accepted, const char* description)
{
    if (!accepted)
        throw std::runtime_error(description);
}

Compatibility fixtureIdentity()
{
    Compatibility identity;
    identity.build = 1;
    identity.gameData.fill(42);
    return identity;
}

template<typename Condition>
void waitFor(const std::vector<Session*>& sessions, Condition condition, const char* description)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline)
    {
        for (auto* session : sessions)
            session->poll();
        if (condition())
            return;
        std::this_thread::sleep_for(1ms);
    }
    throw std::runtime_error(description);
}

bool hasEvent(const std::vector<Event>& events, EventKind kind, std::uint8_t slot, DisconnectReason reason)
{
    return std::any_of(events.begin(), events.end(), [=](const Event& event)
    {
        return event.kind == kind && event.slot == slot && event.reason == reason;
    });
}

void protocolTest()
{
    constexpr unsigned expectedAmmo[]{1, 1, 2, 2, 3, 3, 4, 4};
    constexpr unsigned expectedOther[]{1, 2, 2, 3, 3, 4, 4, 5};
    for (unsigned players = 1; players <= MaxCampaignPlayers; ++players)
    {
        const auto mask = std::uint8_t((1u << players) - 1);
        check(pickupStock(ResourceMode::Balanced, PickupSupply::Ammo, mask, false).remaining ==
              expectedAmmo[players - 1], "balanced ammo scaling");
        check(pickupStock(ResourceMode::Balanced, PickupSupply::Ammo, mask, true).remaining ==
              expectedAmmo[players - 1] + (players == 2), "fractional balanced ammo");
        check(pickupStock(ResourceMode::Balanced, PickupSupply::Consumable, mask, true).remaining ==
              expectedOther[players - 1], "balanced health/shield/battery scaling");
        check(pickupStock(ResourceMode::Generous, PickupSupply::Ammo, mask, false).remaining ==
              players, "generous ammo scaling");
        auto stock = pickupStock(ResourceMode::Respawning, PickupSupply::Individual, mask, false);
        for (std::uint8_t bit = 0; bit < players; ++bit)
        {
            check(stock.collect(1u << bit), "individual share not granted");
            check(!stock.collect(1u << bit), "individual share was granted twice");
        }
        check(!stock.available(), "all individual shares should be exhausted");
    }
    auto finite = pickupStock(ResourceMode::Balanced, PickupSupply::Consumable, 3, false);
    auto unlimited = pickupStock(ResourceMode::Respawning, PickupSupply::Consumable, 3, false);
    check(finite.collect(1) && finite.collect(2) && !finite.collect(1), "finite stock exhausted");
    for (unsigned i = 0; i < 48; ++i)
        check(unlimited.collect(1), "unlimited stock exhausted");
    const PlayerInput input{0x12345678, -123, 32767, -32768, 10, Use | Jump, NoWeaponRequest, -2, 1024, 0x1234};
    const auto output = Wire::frame(Wire::Message::Input, Wire::encode(input));
    const Wire::Bytes expected{'T', 'F', 0, 21, 9, 0x12, 0x34, 0x56, 0x78, 0xff, 0x85, 0x7f, 0xff, 0x80, 0, 0, 10, 0, 3, 255, 6, 4, 0, 0x12, 0x34};
    check(output == expected, "input packet byte order changed");
    Wire::Frame decoded{};
    for (std::size_t length = 0; length < output.size(); ++length)
    {
        const Wire::Bytes partial(output.begin(), output.begin() + length);
        std::size_t offset = 0;
        check(Wire::nextFrame(partial, offset, decoded) == Wire::FrameResult::Pending && !offset,
              "partial frame was consumed");
    }
    auto coalesced = output;
    const auto ping = Wire::frame(Wire::Message::Ping);
    coalesced.insert(coalesced.end(), ping.begin(), ping.end());
    std::size_t offset = 0;
    check(Wire::nextFrame(coalesced, offset, decoded) == Wire::FrameResult::Ready && decoded.type == Wire::Message::Input,
          "coalesced input missing");
    PlayerInput roundTrip{};
    check(Wire::decode(decoded.body, roundTrip) && roundTrip.tick == input.tick && roundTrip.forward == input.forward &&
          roundTrip.strafe == input.strafe && roundTrip.turn == input.turn && roundTrip.look == input.look &&
          roundTrip.buttons == input.buttons && roundTrip.weaponRequest == input.weaponRequest &&
          roundTrip.weaponCycle == input.weaponCycle && roundTrip.duration == input.duration &&
          roundTrip.movementEpoch == input.movementEpoch, "input did not round trip");
    check(Wire::nextFrame(coalesced, offset, decoded) == Wire::FrameResult::Ready && decoded.type == Wire::Message::Ping &&
          offset == coalesced.size(), "coalesced ping missing");

    const std::vector<Wire::Bytes> invalidFrames{{'U', 'F', 0, 1, 7}, {'T', 'F', 0, 0},
                                                 {'T', 'F', 0, Wire::MaxPayload + 1}, {'T', 'F', 0, 1, 255}};
    for (const auto& frame : invalidFrames)
    {
        offset = 0;
        check(Wire::nextFrame(frame, offset, decoded) == Wire::FrameResult::Invalid && !offset,
              "invalid frame accepted");
    }
    auto badInput = Wire::encode(input);
    badInput[badInput.size() - 8] |= 0x80;
    check(!Wire::decode(badInput, roundTrip), "unknown input bits accepted");
    badInput.pop_back();
    check(!Wire::decode(badInput, roundTrip), "truncated input accepted");
    badInput = Wire::encode(input);
    badInput[badInput.size() - 5] = 255;
    check(!Wire::decode(badInput, roundTrip), "out-of-range weapon cycle accepted");
    auto longInput = input;
    longInput.duration = MaxInputDuration + 1;
    check(!Wire::decode(Wire::encode(longInput), roundTrip), "out-of-range movement time accepted");
    auto equipmentInput = input;
    equipmentInput.buttons |= EquipmentToggles;
    check(Wire::decode(Wire::encode(equipmentInput), roundTrip) &&
              (roundTrip.buttons & EquipmentToggles) == EquipmentToggles,
          "equipment input did not round trip");

    PlayerState state{};
    state.slot = 4;
    state.x = std::numeric_limits<std::int32_t>::min();
    state.y = std::numeric_limits<std::int32_t>::max();
    state.z = -2;
    state.yaw = 8192;
    state.pitch = -512;
    state.velocityY = -1024;
    state.sector = 320;
    state.health = 75;
    state.shields = 150;
    state.flags = Alive | Walking | HeadlampOn | HasGoggles | GogglesOn | HasGasmask | GasmaskOn | HasCleats | CleatsOn;
    state.weapon = 9;
    state.firstPersonFrame = 15;
    state.battery = 123456;
    state.headwaveSpeed = 5024;
    state.inputAck = 42;
    state.momentumX = -512;
    state.momentumZ = 1024;
    state.supportFloor = -65536;
    state.bodyHeight = 327680;
    state.movementEpoch = 3;
    state.jumpHeld = true;
    state.surfaceX = -1042;
    state.surfaceZ = 2048;
    state.sceneTick = 999;
    state.ownedWeapons = 0x7f;
    state.reserveAmmo = {1, 2, 3, 4, 5, 6};
    PlayerState reconstituted{};
    check(Wire::decode(Wire::encode(state), reconstituted) && Wire::encode(state) == Wire::encode(reconstituted),
          "player fields did not round trip");
    check(Wire::encode(state).size() == 111, "player snapshot size changed");
    check(reconstituted.firstPersonFrame == 15 && reconstituted.weapon == 9, "first-person frame affected the weapon identity");
    auto invalidView = state;
    invalidView.firstPersonFrame = 16;
    check(!Wire::validPlayer(invalidView), "out-of-range first-person frame accepted");
    const auto savedPose = Wire::encode(state, true);
    check(savedPose.size() == Wire::LegacyPoseSize && !Wire::decode(savedPose, reconstituted) &&
          Wire::decode(savedPose, reconstituted, true) && reconstituted.sceneTick == state.sceneTick &&
          !reconstituted.firstPersonFrame && reconstituted.weapon == 9 &&
          !reconstituted.ownedWeapons && reconstituted.reserveAmmo[0] == 0, "legacy world pose changed");
    auto invalidInventory = state;
    invalidInventory.ownedWeapons = 0x80;
    check(!Wire::decode(Wire::encode(invalidInventory), reconstituted), "invalid weapon ownership accepted");
    auto impossibleLamp = state;
    impossibleLamp.battery = 0;
    check(!Wire::decode(Wire::encode(impossibleLamp), reconstituted), "headlamp accepted with no battery");
    auto missingMask = state;
    missingMask.flags &= ~HasGasmask;
    check(!Wire::decode(Wire::encode(missingMask), reconstituted), "gas mask activated without ownership");
    for (const auto slot : {7, 8, 31})
    {
        state.slot = static_cast<std::uint8_t>(slot);
        check(Wire::decode(Wire::encode(state), reconstituted) && reconstituted.slot == slot,
              "competitive snapshot slot did not round trip");
        check(Wire::decode(Wire::encode(state, true), reconstituted, true) == (slot < MaxCampaignPlayers),
              "campaign checkpoint pose accepted a competitive-only slot or rejected a campaign slot");
    }
    state.slot = MaxPlayers;
    check(!Wire::decode(Wire::encode(state), reconstituted), "invalid slot accepted");

    SectorState sector{18, 320, 1234, -786432, -65536, 19 * 65536, {65536, -214444, 0, 0}};
    SectorState sectorCopy{};
    auto sectorBytes = Wire::encode(sector);
    check(Wire::decode(sectorBytes, sectorCopy) && Wire::encode(sectorCopy) == sectorBytes, "sector state did not round trip");
    for (const std::int32_t ambient : {7944 * 65536, -12380 * 65536})
    {
        sector.ambient = ambient;
        check(Wire::decode(Wire::encode(sector), sectorCopy) && sectorCopy.ambient == ambient,
              "native lights sector ambient did not round trip");
    }
    sectorBytes.pop_back();
    check(!Wire::decode(sectorBytes, sectorCopy), "truncated sector state accepted");
    sector.floor = std::numeric_limits<std::int32_t>::max();
    check(!Wire::decode(Wire::encode(sector), sectorCopy), "unsafe sector height accepted");
}

void competitiveProtocolTest()
{
    static_assert(MaxCampaignPlayers == 8 && MaxPlayers == 32 && Wire::ProtocolVersion == 35);
    static_assert(playerBit(7) == 0x80u && playerBit(8) == 0x100u &&
                  playerBit(31) == 0x80000000u && playerBit(32) == 0);
    static_assert(playersMask(0) == 0 && playersMask(31) == 0x7fffffffu && playersMask(32) == 0xffffffffu);

    DeathmatchScore state;
    state.remaining = 300;
    state.finished = true;
    state.winners = playerBit(7) | playerBit(8) | playerBit(31);
    state.frags[7] = -7;
    state.frags[8] = 8;
    state.frags[31] = 40;
    state.deaths[31] = 108;
    state.teamFrags = {14, 6};
    state.plans = {PlansPhase::Carried, 31, 0};
    const auto body = Wire::encode(state);
    const Wire::Bytes prefix{0x01, 0x2c, 0x80, 0x00, 0x01, 0x80, 1};
    check(body.size() == 142 && std::equal(prefix.begin(), prefix.end(), body.begin()),
          "competitive score size or winner byte order changed");
    const auto scoreFrame = Wire::frame(Wire::Message::DeathmatchScore, body, 1);
    Wire::Frame frame{};
    std::size_t offset = 0;
    check(scoreFrame.size() == Wire::HeaderSize + Wire::MaxPayload &&
          Wire::nextFrame(scoreFrame, offset, frame) == Wire::FrameResult::Ready &&
          offset == scoreFrame.size() && frame.type == Wire::Message::DeathmatchScore && frame.body.front() == 1,
          "largest competitive frame was rejected or lost its mission prefix");
    DeathmatchScore decoded;
    check(Wire::decode(Wire::Bytes(frame.body.begin() + 1, frame.body.end()), decoded) &&
          Wire::encode(decoded) == body, "upper slots lost their competitive scores, winner bits or carrier identity");

    auto invalid = body;
    invalid[6] = 2;
    check(!Wire::decode(invalid, decoded), "invalid match-finished flag was accepted");
    invalid[6] = 0;
    check(!Wire::decode(invalid, decoded), "unfinished match accepted winner bits");
    invalid = body;
    invalid[invalid.size() - 2] = MaxPlayers;
    check(!Wire::decode(invalid, decoded), "out-of-range plans carrier was accepted");
    invalid.pop_back();
    check(!Wire::decode(invalid, decoded), "truncated expanded scoreboard was accepted");

    NeutralPlans plans;
    plans.begin(5);
    check(!plans.take(MaxPlayers) && plans.take(31) && !plans.deliver(8) && !plans.drop(7, 10) &&
          plans.drop(31, 10) && plans.take(8) && plans.deliver(8),
          "plans lifecycle lost upper carrier identity");
    std::array<Team, MaxPlayers> teams{};
    teams[7] = teams[31] = Team::Rebels;
    teams[8] = Team::Imperials;
    const PlayerMask participants = playerBit(7) | playerBit(8) | playerBit(31);
    Deathmatch score;
    score.begin({1, 15}, teams, true);
    check(score.death(31, 8, participants) && score.score().deaths[31] == 1 && score.score().teamFrags[1] == 0 &&
          score.delivery(Team::Rebels, participants) && score.score().finished &&
          score.score().winners == (playerBit(7) | playerBit(31)),
          "upper-seat objective win or non-scoring carrier death failed");
}

void lifecycleTest()
{
    Session host, client, incompatible, late;
    std::string message;
    const auto identity = fixtureIdentity();
    check(!host.host({"0.0.0.0", 0}, identity, 2, message), "ordinary wildcard listener accepted");
    check(!client.join({"0.0.0.0", 33101}, identity, message), "wildcard join destination accepted");
    Session dedicated;
    check(!dedicated.host({"0.0.0.1", 0}, identity, 2, message, GameMode::Campaign, true),
          "non-wildcard zero-range address accepted");
    check(dedicated.host({"0.0.0.0", 0}, identity, 2, message, GameMode::Campaign, true) &&
          dedicated.boundPort() && dedicated.membership() == 0, "dedicated wildcard listener failed");
    check(host.host({"127.0.0.1", 0}, identity, 2, message), "cannot host on an ephemeral port");
    check(host.boundPort() && host.localSlot() == 0 && host.membership() == 1 && !host.start(1), "invalid initial host state");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    auto wrongIdentity = identity;
    wrongIdentity.gameData[0] ^= 1;
    check(incompatible.join(endpoint, wrongIdentity, message), "cannot test different data fingerprint");
    waitFor({&host, &incompatible}, [&] { return incompatible.status() == SessionStatus::Failed; }, "bad fingerprint not rejected");
    check(hasEvent(incompatible.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::Incompatible),
          "incompatibility reason missing");
    check(host.membership() == 1 && client.join(endpoint, identity, message), "valid join failed after rejection");
    waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Lobby; }, "valid join did not reach lobby");
    check(client.localSlot() == 1 && client.membership() == 3 && host.membership() == 3, "wrong lobby identity");
    check(!host.start(0) && !host.start(15) && !client.start(1) && !client.submitInput({}), "out-of-lobby operation accepted");
    check(host.start(14) && !host.start(14), "host start state changed unexpectedly");
    waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Running; }, "mission start not delivered");
    check(client.mission() == 14 && hasEvent(client.takeEvents(), EventKind::SessionStarted, 1, DisconnectReason::None),
          "mission start did not preserve host choice");

    const PlayerInput input{0xffffffffu, -200, 4, -102, 90, Run | Use};
    PlayerInput next = input;
    next.tick = 0;
    check(client.submitInput(input) && !client.submitInput(input) && client.submitInput(next), "client tick sequencing failed");
    PlayerState player{};
    player.slot = 1;
    player.tick = 10;
    player.x = -243500;
    player.y = 17;
    player.z = 100000;
    player.yaw = 4096;
    player.sector = 35;
    player.health = 100;
    player.flags = Alive | Walking;
    check(!client.publishPlayer(player) && host.publishPlayer(player) && !host.publishPlayer(player), "snapshot authority failed");
    const SectorState sector{10, 10, -65536, -786432, 0, 20 * 65536};
    check(!client.publishSector(sector) && host.publishSector(sector), "sector authority failed");
    constexpr std::uint32_t goals = 1u << 3 | 1u << 10 | 1u << 20 | 1u << 31;
    check(!client.publishGoals(goals) && host.publishGoals(goals),
          "goal authority failed");
    const CampaignKillTotals kills{7, 12};
    check(!client.publishCampaignKills(kills) && host.publishCampaignKills(kills),
          "campaign kill count authority failed");
    check(!client.publishCampaignSecrets(4) && host.publishCampaignSecrets(4) &&
          !client.notifyCampaignSecret(1, 4) && host.notifyCampaignSecret(1, 4), "campaign secrets authority failed");
    SoundState sound{20 * 65536, -4 * 65536, 36 * 65536};
    sound.resource = {'T', 'E', 'S', 'T', '.', 'V', 'O', 'C'};
    auto unsafeSound = sound;
    unsafeSound.resource[0] = '/';
    check(!client.publishSound(sound) && !host.publishSound(unsafeSound) && host.publishSound(sound),
          "native cue authority or asset name check failed");
    auto dialogue = sound;
    dialogue.dialogue = true;
    check(!client.publishSound(dialogue) && host.publishSound(dialogue), "dialogue authority failed");
    unsigned inputs = 0;
    bool snapshot = false;
    bool sectorSnapshot = false;
    bool receivedGoals = false, receivedKills = false, sharedSecrets = false, secretNotice = false;
    bool receivedSound = false, receivedDialogue = false;
    waitFor({&host, &client}, [&]
    {
        for (const auto& event : host.takeEvents())
        {
            if (event.kind != EventKind::InputReceived)
                continue;
            check(event.slot == 1 && event.mission == 14 && event.input.forward == -200 &&
                  event.input.tick == (inputs ? next.tick : input.tick), "wrong input owner, sequence or data");
            ++inputs;
        }
        for (const auto& event : client.takeEvents())
        {
            if (event.kind == EventKind::SectorReceived)
            {
                check(event.slot == 0 && Wire::encode(event.sector) == Wire::encode(sector), "wrong sector snapshot");
                sectorSnapshot = true;
            }
            if (event.kind == EventKind::GoalsReceived)
            {
                check(event.goalFlags == goals, "wrong party goals snapshot");
                receivedGoals = true;
            }
            if (event.kind == EventKind::CampaignSecretsReceived)
            {
                check(event.campaignSecrets == 4, "wrong shared secret count");
                (event.foundSecret ? secretNotice : sharedSecrets) = true;
            }
            if (event.kind == EventKind::CampaignKillsReceived)
            {
                check(event.campaignKills == kills, "wrong per-participant kill totals");
                receivedKills = true;
            }
            if (event.kind == EventKind::SoundReceived)
            {
                const auto& expected = event.sound.dialogue ? dialogue : sound;
                check(Wire::encode(event.sound) == Wire::encode(expected), "wrong native cue data");
                (event.sound.dialogue ? receivedDialogue : receivedSound) = true;
            }
            if (event.kind != EventKind::PlayerReceived)
                continue;
            check(event.slot == 1 && Wire::encode(event.player) == Wire::encode(player), "wrong snapshot slot or values");
            snapshot = true;
        }
        return inputs == 2 && snapshot && sectorSnapshot && receivedGoals && receivedKills && receivedSound && receivedDialogue &&
            sharedSecrets && secretNotice;
    }, "input, state, goals, and native cue not exchanged");

    check(late.join(endpoint, identity, message), "cannot test join during session");
    waitFor({&host, &client, &late}, [&] { return late.status() == SessionStatus::Failed; }, "late join not blocked");
    check(hasEvent(late.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::AlreadyPlaying),
          "late join reason missing");
    host.stop();
    waitFor({&client}, [&] { return client.status() == SessionStatus::Stopped; }, "host stop not delivered");
    check(hasEvent(client.takeEvents(), EventKind::Disconnected, 1, DisconnectReason::HostStopped), "clean shutdown reason missing");
}

void privateFeedbackTest()
{
    Session host, collector, observer;
    std::string error;
    const auto identity = fixtureIdentity();
    check(host.host({"127.0.0.1", 0}, identity, 3, error), "feedback host failed");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(collector.join(endpoint, identity, error) && observer.join(endpoint, identity, error), "feedback join failed");
    const std::vector<Session*> party{&host, &collector, &observer};
    waitFor(party, [&] { return host.membership() == 7 && collector.membership() == 7 && observer.membership() == 7; },
            "feedback party not admitted");
    check(host.start(1), "feedback mission failed to start");
    waitFor(party, [&] { return collector.status() == SessionStatus::Running && observer.status() == SessionStatus::Running; },
            "feedback mission not received");
    const auto slot = collector.localSlot();
    const ShotNotice shot{305, 4, true, false};
    SoundState cue{};
    cue.resource = {'T', 'E', 'S', 'T', '.', 'V', 'O', 'C'};
    check(!collector.notifyPickup(slot, 200) && !collector.confirmShot(slot, shot) &&
          !collector.notifyLocalSound(slot, cue.resource), "guest published authoritative feedback");
    check(!host.notifyPickup(0, 200) && !host.notifyPickup(slot, 0) &&
          !host.notifyLocalSound(0, cue.resource) && !host.notifyLocalSound(slot, {}), "invalid pickup targeted");
    check(host.notifyPickup(slot, 200) && host.confirmShot(slot, shot) &&
          host.notifyLocalSound(slot, cue.resource) && host.publishSound(cue, slot) &&
          host.publishGoals(1), "feedback dispatch failed");
    unsigned pickup = 0, confirmed = 0, personal = 0, positional = 0, endMarkers = 0;
    waitFor(party, [&]
    {
        for (auto* peer : {&collector, &observer})
        {
            for (const auto& event : peer->takeEvents())
            {
                if (event.kind == EventKind::PickupReceived)
                {
                    check(peer == &collector && event.pickupMessage == 200, "pickup notice reached wrong peer");
                    ++pickup;
                }
                if (event.kind == EventKind::ShotReceived)
                {
                    check(peer == &collector && event.shot.input == shot.input && event.shot.weapon == shot.weapon &&
                          event.shot.secondary && !event.shot.supercharged, "shot confirmation reached wrong peer or changed");
                    ++confirmed;
                }
                if (event.kind == EventKind::SoundReceived)
                {
                    check(event.sound.resource == cue.resource, "pickup resource changed in transit");
                    if (event.sound.dialogue)
                    {
                        check(peer == &collector, "personal pickup cue reached an observer");
                        ++personal;
                    }
                    else
                    {
                        check(peer == &observer, "pickup collector received a positional duplicate");
                        ++positional;
                    }
                }
                endMarkers += event.kind == EventKind::GoalsReceived;
            }
        }
        return endMarkers == 2;
    }, "feedback did not finish in reliable order");
    check(pickup == 1 && confirmed == 1 && personal == 1 && positional == 1, "feedback lost or duplicated");

    const auto recipient = observer.localSlot();
    check(collector.requestRecovery(slot, recipient) && collector.answerRecovery(81, true) && observer.voteRally(),
          "ready peers could not send their cooperative actions");
    bool request = false, accepted = false, voted = false;
    waitFor(party, [&]
    {
        for (const auto& event : host.takeEvents())
        {
            request |= event.kind == EventKind::RecoveryRequested && event.slot == slot &&
                event.recovery.subject == slot && event.recovery.destination == recipient;
            accepted |= event.kind == EventKind::RecoveryAnswered && event.slot == slot &&
                event.recovery.id == 81 && event.approved;
            voted |= event.kind == EventKind::RallyVoted && event.slot == recipient;
        }
        return request && accepted && voted;
    }, "cooperative actions lost identity, request ID or mission");
    const RallyState rally{77, 7, 3, 2, 7};
    for (std::uint8_t size = 2; size <= MaxCampaignPlayers; ++size)
    {
        RallyState vote;
        const auto seats = std::uint8_t((1u << size) - 1);
        vote.refresh(seats, seats, 1, false);
        check(vote.cast(0, true) && !vote.cast(1, true) && !vote.passed(), "early outside vote counted");
        vote.refresh(seats, seats, 1, true);
        check(vote.majority && vote.threshold() == unsigned(size / 2 + 1), "majority threshold incorrect");
        for (std::uint8_t slot = 1; slot < vote.threshold(); ++slot)
        {
            check(!vote.passed(), "tie or minority passed");
            check(vote.cast(slot, true) && !vote.cast(slot, true), "remote vote failed or duplicated");
        }
        check(vote.passed(), "strict majority failed");
        vote.refresh(seats, seats, 0, true);
        check(!vote.passed() && vote.offsiteApproved(), "empty extraction bypassed countdown or lost approval");
        check(vote.cast(0, false) && !vote.offsiteApproved(), "withdrawal did not revoke off-site approval");
    }
    RallyState attendance;
    attendance.refresh(7, 3, 3, true);
    check(!attendance.majority && !attendance.cast(2, true) && attendance.cast(0, true) &&
          !attendance.passed() && attendance.cast(1, true) && attendance.passed(),
          "dead voter blocked living unanimity or cast a ballot");
    attendance.refresh(7, 7, 7, true);
    check(!attendance.passed() && attendance.cast(2, false), "respawn did not require a fresh vote");
    attendance.refresh(7, 3, 3, true);
    check(attendance.passed() && !attendance.noVotes, "vote from a dead seat remained");
    attendance.refresh(7, 7, 7, true);
    check(!attendance.passed(), "a revoked vote returned with the player");
    attendance.refresh(3, 7, 7, true);
    check(attendance.passed() && attendance.required == 3, "disconnected voter or body still counted");
    const RecoveryState recovery{81, slot, slot, recipient, std::uint8_t(1u << slot)};
    check(!collector.publishRecovery(recovery) && !observer.publishRally(rally) &&
          host.publishRecovery(recovery) && host.publishRally(rally), "cooperative state authority failed");
    bool notified = false, tally = false;
    waitFor(party, [&]
    {
        for (const auto& event : observer.takeEvents())
        {
            notified |= event.kind == EventKind::RecoveryUpdated && event.recovery.id == 81 &&
                event.recovery.subject == slot && event.recovery.destination == recipient;
            tally |= event.kind == EventKind::RallyUpdated && event.rally.sector == 77 &&
                event.rally.required == 7 && event.rally.gathered == 3 && event.rally.votes == 2;
        }
        return notified && tally;
    }, "authoritative recovery or rally state failed delivery");

}

void campaignTransitionTest()
{
    Session host, client, second;
    const auto identity = fixtureIdentity();
    std::string error;
    check(host.host({"127.0.0.1", 0}, identity, 3, error), "campaign host listen failed");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(client.join(endpoint, identity, error) && second.join(endpoint, identity, error), "campaign peer join failed");
    waitFor({&host, &client, &second}, [&] { return client.membership() == 7 && second.membership() == 7; },
        "campaign roster never filled");
    const auto firstSlot = client.localSlot();
    check(host.start(1), "campaign start failed");
    waitFor({&host, &client, &second}, [&] { return client.mission() == 1 && second.mission() == 1; }, "mission start not received");

    PlayerState state{};
    state.slot = firstSlot;
    state.tick = 130;
    state.x = 2000;
    ObjectState object{};
    object.id = 1;
    object.tick = 129;
    check(host.publishPlayer(state) && host.publishGoals(1026) && host.publishObject(object),
        "old campaign state not queued");
    host.poll();
    client.poll();
    PlayerInput input{};
    input.tick = 500;
    check(client.submitInput(input), "old campaign input not queued");
    check(!client.advanceMission() && host.advanceMission() && !host.advanceMission(), "campaign transition authority failed");
    waitFor({&host, &client, &second}, [&]
    {
        return client.status() == SessionStatus::Transitioning && second.status() == SessionStatus::Transitioning;
    }, "campaign transition not delivered");
    check(client.mission() == 2 && second.mission() == 2 && client.localSlot() == firstSlot && host.membership() == 7,
        "campaign transition changed mission, slot or roster unexpectedly");
    const auto received = client.takeEvents();
    check(hasEvent(received, EventKind::MissionChanged, firstSlot, DisconnectReason::None), "mission marker missing");
    check(std::none_of(received.begin(), received.end(), [](const Event& event)
    {
        return event.kind == EventKind::PlayerReceived || event.kind == EventKind::GoalsReceived ||
            event.kind == EventKind::ObjectReceived;
    }), "old player, goal or object state survived mission boundary");
    const auto inputs = host.takeEvents();
    check(std::none_of(inputs.begin(), inputs.end(), [](const Event& event) { return event.kind == EventKind::InputReceived; }),
        "in-flight old input survived mission boundary");
    check(!client.submitInput(input) && !host.publishPlayer(state) && !host.publishObject(object),
        "gameplay accepted before next mission loaded");
    check(host.missionReady() && client.missionReady(), "local readiness not accepted");
    host.poll();
    client.poll();
    check(host.status() == SessionStatus::Transitioning, "host resumed while a registered peer was loading");
    second.stop();
    waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Running; },
        "campaign did not resume after the pending peer disconnected");
    check(host.status() == SessionStatus::Running && client.mission() == 2 && client.localSlot() == firstSlot &&
        host.membership() == (playerBit(0) | playerBit(firstSlot)), "resumed campaign lost live slot");
    input.tick = 1;
    state.tick = 1;
    state.x = 4000;
    object.tick = 1;
    object.kind = ObjectKind::Hidden;
    check(client.submitInput(input) && host.publishPlayer(state) && host.publishGoals(0) && host.publishObject(object),
        "new mission state could not reuse mission-local ticks or IDs");
    bool newInput = false, newState = false, newGoals = false, newObject = false;
    waitFor({&host, &client}, [&]
    {
        for (const auto& event : host.takeEvents())
            newInput |= event.kind == EventKind::InputReceived && event.mission == 2 && event.input.tick == 1;
        for (const auto& event : client.takeEvents())
        {
            newState |= event.kind == EventKind::PlayerReceived && event.mission == 2 && event.player.x == 4000;
            newGoals |= event.kind == EventKind::GoalsReceived && event.mission == 2 && event.goalFlags == 0;
            newObject |= event.kind == EventKind::ObjectReceived && event.mission == 2 && event.object.id == object.id &&
                event.object.tick == 1 && event.object.kind == ObjectKind::Hidden;
        }
        return newInput && newState && newGoals && newObject;
    }, "mission two did not exchange current gameplay");

    // The engine still needs its own native completion proof per mission.
    for (std::uint8_t next = 3; next <= LastCampaignMission; ++next)
    {
        check(host.advanceMission() && host.missionReady(), "next campaign transition not started");
        waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Transitioning; },
            "subsequent campaign transition not delivered");
        check(client.mission() == next && client.localSlot() == firstSlot && client.missionReady(),
            "subsequent campaign transition changed peer identity or mission order");
        waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Running; },
            "subsequent campaign transition did not resume");
        check(host.status() == SessionStatus::Running && host.mission() == next && host.membership() == (playerBit(0) | playerBit(firstSlot)),
            "subsequent campaign transition lost host or roster");
        client.takeEvents();
        host.takeEvents();
    }
    check(!host.advanceMission(), "campaign advanced beyond the final native mission");
}

void campaignRetryTest(bool dedicated)
{
    const auto identity = fixtureIdentity();
    Session host, first, second, waiting;
    LobbySettings settings;
    settings.capacity = 4;
    settings.mission = 4;
    settings.difficulty = 2;
    settings.lives = LivesMode::ThreeLives;
    settings.deathRespawn = DeathRespawn::MissionStart;
    settings.showPresentation = false;
    settings.allowRunningJoins = true;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, "Host", "", error, dedicated),
          "cannot open cooperative retry lobby");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    const std::vector<Session*> party{&host, &first, &second};
    check(first.joinLobby(endpoint, identity, "First", "", error) && second.joinLobby(endpoint, identity, "Second", "", error),
          "could not connect both players before failure");
    waitFor(party, [&]
    {
        return first.status() == SessionStatus::Lobby && second.status() == SessionStatus::Lobby &&
            first.lobbySettings().lives == LivesMode::ThreeLives &&
            second.lobbySettings().deathRespawn == DeathRespawn::MissionStart;
    }, "authoritative life and respawn settings did not arrive");
    const auto firstSlot = first.localSlot();
    check(first.setLobbyAppearance(Character::Jan, UniformColor::Blue) && first.setLobbyReady(true) &&
          second.setLobbyReady(true), "initial lobby selection or readiness failed");
    waitFor(party, [&] { return host.canStartLobby(); }, "retry lobby not ready");
    check(host.startLobby() && host.missionReady(), "could not start retry test mission");
    waitFor(party, [&]
    {
        return first.status() == SessionStatus::Transitioning && second.status() == SessionStatus::Transitioning;
    }, "initial load boundary missing");
    check(host.startingFreshMission() && first.startingFreshMission() && second.startingFreshMission(), "fresh lobby launch missed a connected seat");
    check(first.missionReady() && second.missionReady(), "initial client loads failed");
    waitFor(party, [&] { return first.status() == SessionStatus::Running && second.status() == SessionStatus::Running; },
            "initial retry test world never entered gameplay");

    check(first.requestSuicide() && !host.requestSuicide(), "guest recovery request did not require a connection");
    bool request = false;
    waitFor(party, [&]
    {
        for (const auto& event : host.takeEvents())
            request |= event.kind == EventKind::SuicideRequested && event.slot == firstSlot;
        return request;
    }, "only the requesting guest should receive a suicide intent");
    auto generation = first.missionGeneration();
    check(generation && host.missionGeneration() == generation && second.missionGeneration() == generation,
          "initial generation did not match");
    check(first.submitInput({500}) && host.publishGoals(4), "could not stage previous-attempt data");
    check(!first.failMission() && !first.restartFailedMission() && host.failMission() &&
          !host.failMission() && !host.advanceMission(), "mission failure was not exactly once and authority-only");
    waitFor(party, [&]
    {
        return first.status() == SessionStatus::Failing && second.status() == SessionStatus::Failing;
    }, "failure message did not reach both clients");
    const auto fail = first.takeEvents();
    check(std::count_if(fail.begin(), fail.end(), [](const Event& event) { return event.kind == EventKind::MissionFailed; }) == 1 &&
          !first.submitInput({501}) && !first.requestSuicide() && !host.publishGoals(1),
          "gameplay or duplicate failure escaped the failure barrier");

    check(first.retryConnection(), "the existing guest could not reconnect during failure");
    check(waiting.joinLobby(endpoint, identity, "Waiting", "", error), "new admission during failure was refused");
    const std::vector<Session*> extended{&host, &first, &second, &waiting};
    waitFor(extended, [&]
    {
        return waiting.waitingToJoinMission() && (host.reservedSlots() & playerBit(firstSlot));
    }, "failure did not reserve the returning guest and hold the new admission");

    check(host.restartFailedMission() && !host.restartFailedMission() && host.restartingMission() &&
          host.mission() == 4 && host.missionGeneration() != generation && host.missionReady(), "retry created the wrong world boundary");
    waitFor(extended, [&] { return second.status() == SessionStatus::Transitioning; }, "connected guest missed same-map retry");
    check(!host.startingFreshMission() && !second.startingFreshMission(), "ordinary or dedicated intentional retry treated as a fresh start");
    check(second.restartingMission() && second.mission() == 4 && second.missionReady(), "same-map native load acknowledgment failed");
    waitFor(extended, [&]
    {
        return second.status() == SessionStatus::Running && first.status() == SessionStatus::Running &&
            waiting.status() == SessionStatus::Running;
    }, "retry did not reopen waiting arrivals after connected players loaded");
    check(first.missionGeneration() == host.missionGeneration() && first.restoringConnection() && first.missionReady() &&
          waiting.missionGeneration() == host.missionGeneration() && waiting.restoringConnection() && waiting.missionReady(),
          "restart reconnect or late admission entered the wrong generation");
    check(!first.startingFreshMission() && !waiting.startingFreshMission(), "reconnect or active admission treated as a fresh start");
    check(!first.restartingMission() && first.lobbySettings().lives == LivesMode::ThreeLives &&
          first.lobbySettings().deathRespawn == DeathRespawn::MissionStart &&
          waiting.lobbySettings().lives == LivesMode::ThreeLives &&
          waiting.lobbySettings().deathRespawn == DeathRespawn::MissionStart, "retry lost authority settings");

    waitFor(extended, [&] { return !first.restoringConnection() && !waiting.restoringConnection(); },
            "returning clients did not resolve catch-up");
    check(first.lobbyPlayer(firstSlot).character == Character::Jan && first.lobbyPlayer(firstSlot).uniform == UniformColor::Blue,
          "returning identity or Jan appearance was lost");
    check(first.submitInput({1}), "returning guest could not restart its input tick in the new generation");
    bool freshInput = false;
    waitFor(extended, [&]
    {
        for (const auto& event : host.takeEvents())
            freshInput |= event.kind == EventKind::InputReceived && event.slot == firstSlot && event.input.tick == 1;
        return freshInput;
    }, "host did not accept current-attempt native input");
    RejoinTicket ticket;
    check(first.rejoinTicket(ticket), "returning client had no protected ticket");
    first.stop();
    waitFor(extended, [&] { return (host.reservedSlots() & playerBit(firstSlot)) != 0; },
            "voluntary leave failed to preserve the protected seat");
    check(hasEvent(host.takeEvents(), EventKind::PeerLeft, firstSlot, DisconnectReason::VoluntaryLeave),
          "voluntary exit was indistinguishable from a network drop");
    check(first.resumeGuest(ticket, identity, error), "voluntary return through the existing ticket was rejected");
    waitFor(extended, [&] { return first.status() == SessionStatus::Running; }, "voluntary return never reached a running world");
    check(first.missionReady() && first.mission() == 4, "voluntary return incorrectly reset the shared mission");
}

void administrationTest(bool dedicated)
{
    using Action = DedicatedAdminAction;
    const auto command = parseDedicatedAdminCommand("24 bots 12 8");
    check(command.action == Action::BotPopulation && command.serial == 24 && command.first == 12 && command.second == 8,
          "dedicated bot command operands were not preserved");
    check(parseDedicatedAdminCommand("2 bots").action == Action::Bots &&
          parseDedicatedAdminCommand("3 players").action == Action::Players &&
          parseDedicatedAdminCommand("4 kick 32").action == Action::Kick &&
          parseDedicatedAdminCommand("5 map 14").action == Action::Map &&
          parseDedicatedAdminCommand("6 status   ").action == Action::Status &&
          parseDedicatedAdminCommand("7 restart").action == Action::Restart &&
          parseDedicatedAdminCommand("8 shutdown").action == Action::Shutdown &&
          parseDedicatedAdminCommand("9 end-mission").action == Action::EndMission &&
          parseDedicatedAdminCommand("10 start").action == Action::Start &&
          parseDedicatedAdminCommand("11 start 1").action == Action::Invalid,
          "dedicated command verb could not be parsed");
    for (const auto* malformed : {"-1 shutdown", "0 shutdown", "4294967296 shutdown", "9 shutdown now",
                                  "9 kick 0", "9 kick 33", "9 kick 2.5", "9 map 15",
                                  "9 bots 1", "9 bots -1 2", "9 bots 31 2", "9 status extra"})
    {
        check(parseDedicatedAdminCommand(malformed).action == Action::Invalid, "malformed local command was accepted");
    }

    const auto add = parseDedicatedAdminCommand("10 bot-add 2 imperials officer");
    check(add.action == Action::AddBots && add.first == 2 && add.faction == Team::Imperials && add.model == Character::Officer &&
          parseDedicatedAdminCommand("11 bot-model 3 kyle").action == Action::BotModel &&
          parseDedicatedAdminCommand("12 bot-remove 32").action == Action::RemoveBot &&
          parseDedicatedAdminCommand("13 crouch-animations 0").action == Action::CrouchAnimations &&
          parseDedicatedAdminCommand("14 bot-add 2 imperials jan now").action == Action::Invalid &&
          parseDedicatedAdminCommand("15 bot-add 33 auto auto").action == Action::Invalid,
          "expanded bot and visuals commands accepted an invalid operand or lost a valid command");
    const auto identity = fixtureIdentity();
    Session host(Timeouts{400ms, 1500ms, 30ms}), removed, retained, pending;
    LobbySettings settings;
    settings.capacity = 3;
    settings.showPresentation = false;
    settings.allowRunningJoins = true;
    settings.lives = LivesMode::ThreeLives;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, dedicated ? "" : "Ordinary host", "", error, dedicated),
          "cannot open administration lobby");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    const std::vector<Session*> party{&host, &removed, &retained, &pending};
    check(removed.joinLobby(endpoint, identity, "Removed", "", error) &&
          retained.joinLobby(endpoint, identity, "Retained", "", error), "dedicated admin guests could not connect");
    waitFor(party, [&] { return removed.status() == SessionStatus::Lobby && retained.status() == SessionStatus::Lobby; },
            "dedicated admin guests did not join");
    check(removed.setLobbyReady(true) && retained.setLobbyReady(true), "dedicated admin readiness failed");
    waitFor(party, [&] { return host.canStartLobby(); }, "dedicated administration lobby not ready");
    check(host.startLobby() && host.missionReady(), "dedicated administration mission did not start");
    waitFor(party, [&] { return removed.status() == SessionStatus::Transitioning && retained.status() == SessionStatus::Transitioning; },
            "dedicated administration load barrier did not reach both guests");
    check(removed.missionReady() && retained.missionReady(), "dedicated administration client load failed");
    waitFor(party, [&] { return removed.status() == SessionStatus::Running && retained.status() == SessionStatus::Running; },
            "dedicated administration session did not start");
    const auto kickedSlot = removed.localSlot();
    const auto keptSlot = retained.localSlot();
    RejoinTicket ticket;
    check(removed.rejoinTicket(ticket), "could not capture the guest's existing ticket");
    check(!retained.removePlayer(kickedSlot) && !host.removePlayer(UnassignedSlot) && (dedicated || !host.removePlayer(0)),
          "remote client, authority seat or invalid slot triggered player removal");

    check(removed.submitInput({1}), "could not leave an incoming gameplay command queued before removal");
    std::this_thread::sleep_for(450ms); // Keep that input unread past the original handshake window.
    check(host.removePlayer(kickedSlot) && !host.removePlayer(kickedSlot), "stale active connection could not be removed exactly once");
    waitFor(party, [&]
    {
        return removed.status() == SessionStatus::Failed &&
            retained.membership() == (playerBit(keptSlot) | (dedicated ? 0u : playerBit(0)));
    }, "removal notice or synchronized roster did not arrive");
    check((host.reservedSlots() & playerBit(kickedSlot)) == 0 &&
          hasEvent(removed.takeEvents(), EventKind::Disconnected, kickedSlot, DisconnectReason::PlayerRemoved) &&
          hasEvent(host.takeEvents(), EventKind::PeerLeft, kickedSlot, DisconnectReason::PlayerRemoved) &&
          retained.status() == SessionStatus::Running && retained.mission() == host.mission(),
          "administrative removal did not distinguish the departed player or preserve the running world");
    check(removed.resumeGuest(ticket, identity, error), "protected return attempt could not be submitted");
    waitFor(party, [&] { return removed.status() == SessionStatus::Failed; }, "administratively revoked ticket was accepted");
    check(hasEvent(removed.takeEvents(), EventKind::Rejected, kickedSlot, DisconnectReason::ReconnectRejected),
          "old ticket was not explicitly rejected after administrative removal");
    check(removed.joinLobby(endpoint, identity, "removed", "", error), "fresh removal retry could not be submitted");
    waitFor(party, [&] { return removed.status() == SessionStatus::Failed; },
            "an administratively removed name received fresh Three Lives entry in the same attempt");
    check(removed.error() == describe(DisconnectReason::PlayerRemoved), "fresh removed-name retry reported the wrong reason");

    check(pending.joinLobby(endpoint, identity, "Pending", "", error, Character::Kyle, UniformColor::Green, true),
          "could not open an independent appearance admission");
    waitFor(party, [&] { return pending.choosingActiveAppearance(); }, "new player never became pending");
    const auto pendingSlot = pending.localSlot();
    check((host.pendingAdmissionSlots() & playerBit(pendingSlot)) && host.removePlayer(pendingSlot),
          "host could not remove a pending admission");
    waitFor(party, [&] { return pending.status() == SessionStatus::Failed; }, "removed pending admission did not close");
    check(!(host.membership() & playerBit(pendingSlot)) && !(host.pendingAdmissionSlots() & playerBit(pendingSlot)),
          "removed pending player still occupied the roster");

    retained.stop();
    waitFor(party, [&] { return (host.reservedSlots() & playerBit(keptSlot)) != 0; },
            "could not return the retained participant's seat to the protected roster");
    check(host.removePlayer(keptSlot) && !(host.reservedSlots() & playerBit(keptSlot)) && !host.removePlayer(keptSlot),
          "host could not revoke an existing protected reservation exactly once");
}

void dedicatedBriefingTest()
{
    const Timeouts timeouts{1500ms, 400ms, 40ms};
    Session host(timeouts), first(timeouts), second(timeouts), late(timeouts);
    const auto identity = fixtureIdentity();
    LobbySettings settings;
    settings.capacity = 4;
    settings.mission = LastCampaignMission - 1;
    settings.showPresentation = true;
    settings.allowRunningJoins = true;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, {}, {}, error, true),
        "dedicated briefing host listen failed");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(first.joinLobby(endpoint, identity, "First", {}, error) &&
          second.joinLobby(endpoint, identity, "Second", {}, error), "dedicated briefing join failed");
    waitFor({&host, &first, &second}, [&] { return first.membership() == 3 && second.membership() == 3; },
        "dedicated briefing roster never filled");
    check(host.localSlot() == UnassignedSlot && !host.canStartLobby() &&
          first.setLobbyReady(true) && second.setLobbyReady(true), "dedicated lobby readiness failed");
    waitFor({&host, &first, &second}, [&] { return host.canStartLobby() && host.startLobby(); },
        "dedicated briefing could not start the lobby");
    check(!host.setPresentation(Presentation::Prologue, 1) &&
          host.setPresentation(Presentation::Briefing, 1) && !host.voteToSkip(true) && !host.missionReady(),
          "dedicated authority entered or voted for a local presentation");

    waitFor({&host, &first, &second}, [&] {
        return first.presentation() == Presentation::Briefing && second.presentation() == Presentation::Briefing;
    }, "native briefing was not delivered to both clients");
    check(first.presentationSeen() && first.voteToSkip(true), "first briefing confirmation failed");
    waitFor({&host, &first, &second}, [&] { return host.skipVotes() == playerBit(first.localSlot()); },
        "first player's ready vote did not arrive");
    check(!host.setPresentation(Presentation::Launch, 1) && !second.missionReady(),
        "one player or a load-ready packet bypassed the two-person majority");

    check(late.joinLobby(endpoint, identity, "Late", {}, error), "late briefing player could not connect");
    waitFor({&host, &first, &second, &late}, [&] {
        return late.presentation() == Presentation::Briefing && late.membership() == 7 &&
            late.skipVotes() == playerBit(first.localSlot());
    }, "late player did not see the briefing and current tally");
    check(late.presentationSeen() && late.voteToSkip(true), "later player's ready vote failed");
    waitFor({&host, &first, &second, &late}, [&] {
        return host.skipVotes() == (playerBit(first.localSlot()) | playerBit(late.localSlot()));
    }, "two human votes did not reach the headless server");
    check(!host.setPresentation(Presentation::Launch, 1) && second.presentationSeen(),
        "the authority mistook a player's seat for its own viewer acknowledgement");
    waitFor({&host, &first, &second, &late}, [&] { return host.setPresentation(Presentation::Launch, 1); },
        "two of three human votes did not launch once all clients entered the briefing");

    const auto ready = [&] {
        waitFor({&host, &first, &second, &late}, [&] {
            return first.presentation() == Presentation::Launch && second.presentation() == Presentation::Launch &&
                late.presentation() == Presentation::Launch;
        }, "dedicated launch did not synchronize");
        check(host.missionReady() && first.missionReady() && second.missionReady() && late.missionReady(),
            "dedicated launch load barrier failed");
        waitFor({&host, &first, &second, &late}, [&] {
            return first.status() == SessionStatus::Running && second.status() == SessionStatus::Running &&
                late.status() == SessionStatus::Running;
        }, "dedicated briefing peers did not resume gameplay");
    };
    ready();
    check(host.advanceMission() && host.setPresentation(Presentation::Briefing, 1) && !host.skipVotes(),
        "next dedicated briefing did not reset all votes");
    waitFor({&host, &first, &second, &late}, [&] {
        return first.presentation() == Presentation::Briefing && second.presentation() == Presentation::Briefing &&
            late.presentation() == Presentation::Briefing;
    }, "second dedicated briefing did not synchronize");
    check(first.presentationSeen() && second.presentationSeen() && late.presentationSeen() &&
          first.voteToSkip(true) && second.voteToSkip(true), "second dedicated briefing confirmation failed");
    waitFor({&host, &first, &second, &late}, [&] { return host.setPresentation(Presentation::Launch, 1); },
        "second dedicated briefing did not launch");
    ready();
    check(host.finishCampaign() && host.setPresentation(Presentation::Done, 1),
        "dedicated finale required an authority cinematic");
    waitFor({&host, &first, &second, &late}, [&] {
        return late.status() == SessionStatus::Finishing && late.presentation() == Presentation::Done;
    }, "dedicated finale did not synchronize");
}

void campaignPresentationTest()
{
    const Timeouts timeouts{1500ms, 400ms, 40ms};
    Session host(timeouts), peer(timeouts), departing(timeouts);
    const auto identity = fixtureIdentity();
    std::string error;
    check(host.host({"127.0.0.1", 0}, identity, 3, error), "presentation host listen failed");
    host.allowRunningJoins(true);
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(peer.join(endpoint, identity, error) && departing.join(endpoint, identity, error), "presentation join failed");
    waitFor({&host, &peer, &departing}, [&] { return peer.membership() == 7 && departing.membership() == 7; },
        "presentation roster never filled");
    check(host.start(LastCampaignMission - 1, 2, true), "presentation start failed");
    waitFor({&host, &peer, &departing}, [&] { return peer.showsPresentation() && departing.showsPresentation(); },
        "presentation setting was not delivered");
    check(peer.difficulty() == 2 && peer.status() == SessionStatus::Transitioning && !peer.submitInput({}) &&
        !host.publishGoals(1) && !peer.missionReady() && !host.missionReady() && !peer.setPresentation(Presentation::Arrival, 2),
        "gameplay, load readiness or guest progression accepted during presentation");
    check(host.setPresentation(Presentation::Arrival, 2), "native arrival stage failed to start");
    waitFor({&host, &peer, &departing}, [&] {
        return peer.presentation() == Presentation::Arrival && departing.presentation() == Presentation::Arrival;
    }, "native arrival stage not delivered");
    check(!host.setPresentation(Presentation::Briefing, 2) && peer.presentationSeen(), "next stage ignored viewer entry barrier");

    // Remain in presentation beyond idle without gameplay packets.
    const auto until = std::chrono::steady_clock::now() + 650ms;
    while (std::chrono::steady_clock::now() < until)
    {
        host.poll();
        peer.poll();
        departing.poll();
        std::this_thread::sleep_for(2ms);
    }
    check(host.membership() == 7 && peer.presentation() == Presentation::Arrival && !host.setPresentation(Presentation::Briefing, 2),
        "heartbeat or presentation barrier failed while viewing");
    departing.stop();
    waitFor({&host, &peer}, [&] { return host.setPresentation(Presentation::Briefing, 2); },
        "departed viewer blocked briefing");

    auto view = [&](Presentation step)
    {
        waitFor({&host, &peer}, [&] { return peer.presentation() == step; }, "presentation step not delivered");
        check(peer.presentationSeen(), "peer could not acknowledge viewed step");
    };
    auto proceed = [&](Presentation step, std::uint8_t skill)
    {
        waitFor({&host, &peer}, [&] { return host.setPresentation(step, skill); }, "host could not advance presented step");
    };
    auto load = [&](std::uint8_t mission, std::uint8_t skill)
    {
        check(!host.setPresentation(Presentation::Launch, skill) && !peer.voteToSkip(),
            "briefing advanced without deliberate readiness");
        check(host.voteToSkip(true) && peer.voteToSkip(true), "briefing confirmation failed");
        proceed(Presentation::Launch, skill);
        waitFor({&host, &peer}, [&] { return peer.presentation() == Presentation::Launch; }, "load command not delivered");
        check(peer.mission() == mission && peer.difficulty() == skill && host.missionReady() && peer.missionReady(),
            "host-confirmed difficulty or load barrier failed");
        waitFor({&host, &peer}, [&] { return peer.status() == SessionStatus::Running; }, "party did not resume after presentation");
    };
    view(Presentation::Briefing);
    Session late(timeouts);
    check(peer.voteToSkip(true) && late.join(endpoint, identity, error), "could not start late briefing admission");
    waitFor({&host, &peer, &late}, [&] {
        return late.status() == SessionStatus::Transitioning && late.presentation() == Presentation::Briefing &&
            late.presentationSequence() == host.presentationSequence() && late.skipVotes() == 2;
    }, "late guest did not receive the active briefing and readiness tally");
    check(late.presentationSeen() && !late.missionReady() && !late.submitInput({}), "late guest bypassed presentation");
    late.stop();
    waitFor({&host, &peer}, [&] { return host.membership() == 3; }, "departed briefing guest remained in the roster");
    check(host.voteBriefingDifficulty(0) && peer.voteBriefingDifficulty(1), "briefing votes failed");
    waitFor({&host, &peer}, [&] {
        return host.briefingDifficultyCounts() == std::array<std::uint8_t, 3>{1, 1, 0} &&
            peer.briefingDifficultyCounts() == host.briefingDifficultyCounts();
    }, "conflicting votes were not synchronized");
    check(!host.agreedBriefingDifficulty(), "conflicting difficulty votes unexpectedly passed");
    load(LastCampaignMission - 1, 2);
    check(host.advanceMission() && !host.finishCampaign(), "later native mission transition failed");
    proceed(Presentation::Debrief, 0);
    view(Presentation::Debrief);
    proceed(Presentation::Arrival, 0);
    view(Presentation::Arrival);
    proceed(Presentation::Briefing, 0);
    view(Presentation::Briefing);
    check(host.voteBriefingDifficulty(2) && host.voteBriefingDifficulty(1) && peer.voteBriefingDifficulty(1),
        "briefing ballot could not be replaced");
    waitFor({&host, &peer}, [&] {
        return peer.agreedBriefingDifficulty() == 1 && host.agreedBriefingDifficulty() == 1;
    }, "unanimous difficulty vote did not reach the guest");
    load(LastCampaignMission, 1);
    const auto initialSlot = peer.localSlot();
    check(!peer.finishCampaign() && host.finishCampaign() && !host.publishGoals(1), "ending advanced without host authority");
    proceed(Presentation::Debrief, 1);
    view(Presentation::Debrief);
    check(peer.status() == SessionStatus::Finishing && peer.localSlot() == initialSlot && !peer.submitInput({}),
        "ending lost identity or accepted gameplay");
    proceed(Presentation::Ending, 1);
    view(Presentation::Ending);
    check(host.voteToSkip() && peer.voteToSkip(), "ending votes were not accepted");
    waitFor({&host, &peer}, [&] { return host.skipVotes() == host.membership(); },
        "ending votes did not reach unanimity");
    waitFor({&host, &peer}, [&] { return host.setPresentation(Presentation::Ending, 1, 1510); },
        "native ending could not advance to the next credit sequence");
    waitFor({&host, &peer}, [&] { return peer.presentationFilm() == 1510; }, "credits were not synchronized");
    check(!host.skipVotes() && !peer.skipVotes() && peer.presentationSeen(), "ending votes carried over to credits");
    proceed(Presentation::Done, 1);
    waitFor({&host, &peer}, [&] { return peer.presentation() == Presentation::Done; }, "ending completion not delivered");
}

void manualLobbyTest(const std::string& address)
{
    const Timeouts timeouts{3500ms, 1200ms, 100ms};
    Session host(timeouts), guest(timeouts), other(timeouts), rejected(timeouts);
    auto compatibility = fixtureIdentity();
    std::string error;
    LobbySettings settings{"Private test", 2, 2, 8, false, true, false};
    const std::string password = "fixture-access-only";
    check(host.hostLobby({address, 0}, compatibility, settings, "Host", password, error),
        "manual lobby could not bind");
    const Endpoint endpoint{address, host.boundPort()};

    auto checkReject = [&](const char* name, const char* credential, Compatibility identity, DisconnectReason reason)
    {
        check(rejected.joinLobby(endpoint, identity, name, credential, error), "manual rejection probe did not connect");
        waitFor({&host, &guest, &other, &rejected}, [&] { return rejected.status() == SessionStatus::Failed; },
            "manual rejection status never arrived");
        const bool diagnosed = rejected.error() == describe(reason);
        check(diagnosed && hasEvent(rejected.takeEvents(), EventKind::Rejected, UnassignedSlot, reason),
            "manual join did not report the expected rejection");
    };
    check(!rejected.joinLobby(endpoint, compatibility, "", "", error), "manual join accepted an empty name");
    checkReject("Guest", "wrong", compatibility, DisconnectReason::WrongPassword);
    checkReject("Guest", "", compatibility, DisconnectReason::WrongPassword);
    auto wrongVersion = compatibility;
    wrongVersion.build++;
    checkReject("Guest", password.c_str(), wrongVersion, DisconnectReason::Incompatible);
    auto wrongData = compatibility;
    wrongData.gameData[0]++;
    checkReject("Guest", password.c_str(), wrongData, DisconnectReason::Incompatible);
    check(host.membership() == 1 && !host.startLobby(), "failed private joins changed the active party");

    check(guest.joinLobby(endpoint, compatibility, "Guest", password, error), "private lobby join failed");
    waitFor({&host, &guest}, [&] {
        return guest.lobbyPlayer(0).name == "Host" && guest.lobbyPlayer(guest.localSlot()).name == "Guest";
    }, "private lobby roster never synchronized");
    checkReject("gUEsT", password.c_str(), compatibility, DisconnectReason::NameInUse);
    check(guest.manualLobby() && host.lobbyPlayer(1).name == "Guest" && !guest.lobbyPlayer(1).ready &&
        guest.lobbySettings().serverName == settings.serverName && guest.lobbySettings().mission == 2 &&
        guest.lobbySettings().difficulty == 2 && guest.lobbySettings().capacity == 8 &&
        guest.lobbySettings().friendlyFire && !guest.lobbySettings().showPresentation,
        "host configuration was not received in the shared lobby");
    check(!guest.updateLobby(settings) && !host.startLobby() && !guest.startLobby(),
        "unready guest started the game or changed host settings");

    check(other.joinLobby(endpoint, compatibility, "Third", password, error), "third lobby member failed to join");
    waitFor({&host, &guest, &other}, [&] {
        return guest.lobbyPlayer(2).name == "Third" && other.lobbyPlayer(1).name == "Guest" &&
            guest.lobbyPlayer(2).pingMs >= 0 && other.lobbyPlayer(1).pingMs >= 0;
    }, "third member and ping did not synchronize");
    check(!host.canStartLobby() && guest.setLobbyReady(true) && other.setLobbyReady(true), "ready requests failed");
    waitFor({&host, &guest, &other}, [&] {
        return host.canStartLobby() && guest.lobbyPlayer(2).ready && other.lobbyPlayer(1).ready;
    }, "ready changes did not synchronize");

    settings.mission = 3;
    settings.difficulty = 0;
    settings.allowCheats = true;
    settings.friendlyFire = false;
    settings.resourceMode = ResourceMode::Generous;
    settings.enemyFriendlyFire = false;
    check(host.updateLobby(settings) && guest.setLobbyReady(true), "host change or stale ready request failed");
    waitFor({&host, &guest, &other}, [&] {
        return guest.lobbySettings().mission == 3 && other.lobbySettings().mission == 3 &&
            !guest.lobbyPlayer(1).ready && !other.lobbyPlayer(2).ready &&
            guest.lobbySettings().allowCheats && !guest.lobbySettings().friendlyFire &&
            guest.lobbySettings().resourceMode == ResourceMode::Generous && !guest.lobbySettings().enemyFriendlyFire;
    }, "changed settings did not clear old readiness");
    check(!host.canStartLobby(), "stale readiness carried over to the new configuration");
    other.stop();
    waitFor({&host, &guest}, [&] { return host.membership() == 3 && guest.lobbyPlayer(2).name.empty(); },
        "departed player remained in the lobby");

    check(guest.setLobbyReady(true), "guest could not ready after a settings change");
    waitFor({&host, &guest}, [&] { return host.canStartLobby(); }, "two players could not start a maximum-eight lobby");
    check(host.startLobby() && host.missionReady(), "host could not prepare the chosen native mission");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Transitioning; }, "host did not start the guest");
    check(host.status() == SessionStatus::Transitioning && !guest.submitInput({}) && guest.mission() == 3 &&
        guest.difficulty() == 0 && !guest.showsPresentation(), "manual lobby bypassed the native load barrier");
    check(!guest.requestCheat({CheatAction::God}), "cheat queued before the native load barrier");
    check(guest.missionReady(), "guest could not acknowledge the initial load");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Running; }, "manual lobby did not resume play");
    check(!guest.lobbySettings().enemyFriendlyFire, "enemy friendly-fire changed across the load barrier");
    check(!host.requestCheat({CheatAction::God}) &&
          guest.requestCheat({CheatAction::Teleport, 66000, -17000, -2}),
          "cheat request authority or permission was not enforced");
    waitFor({&host, &guest}, [&] {
        for (const auto& event : host.takeEvents())
        {
            if (event.kind == EventKind::CheatRequested)
                return event.slot == guest.localSlot() && event.mission == 3 &&
                    event.cheat.action == CheatAction::Teleport && event.cheat.x == 66000 &&
                    event.cheat.z == -17000 && event.cheat.layer == -2;
        }
        return false;
    }, "native cheat command did not retain its admitted slot and signed automap coordinates");
    checkReject("Third", password.c_str(), compatibility, DisconnectReason::AlreadyPlaying);
}

void skipVotingTest(std::uint8_t players)
{
    Session host;
    const auto identity = fixtureIdentity();
    std::string error;
    check(host.host({"127.0.0.1", 0}, identity, players, error), "skip test host failed");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    std::vector<std::unique_ptr<Session>> guests;
    std::vector<Session*> party{&host};
    for (std::uint8_t i = 1; i < players; ++i)
    {
        auto guest = std::make_unique<Session>();
        check(guest->join(endpoint, identity, error), "skip test guest failed to join");
        party.push_back(guest.get());
        guests.push_back(std::move(guest));
    }
    const auto fullRoster = static_cast<std::uint8_t>((1u << players) - 1);
    waitFor(party, [&] { return party.back()->membership() == fullRoster; }, "skip test roster did not fill");
    check(!host.voteToSkip() && host.start(1, 1, true) && host.setPresentation(Presentation::Prologue, 1),
        "skip test prologue failed");
    auto enter = [&](Presentation step, std::uint8_t sequence)
    {
        waitFor(party, [&] {
            return std::all_of(party.begin(), party.end(), [&](const Session* viewer) {
                return viewer->presentation() == step && viewer->presentationSequence() == sequence && !viewer->skipVotes();
            });
        }, "skip votes carried into a new presentation");
        for (std::size_t i = 1; i < party.size(); ++i)
            check(party[i]->presentationSeen() && !party[i]->missionReady(), "viewing failed or gameplay launched early");
    };
    enter(Presentation::Prologue, 1);
    for (std::size_t i = 0; i + 1 < party.size(); ++i)
        check(party[i]->voteToSkip() && party[i]->voteToSkip(), "repeat vote rejected");
    const auto remaining = static_cast<std::uint8_t>(fullRoster & ~(1u << party.back()->localSlot()));
    waitFor(party, [&] {
        return std::all_of(party.begin(), party.end(), [&](const Session* viewer) { return viewer->skipVotes() == remaining; });
    }, "repeat votes changed the tally or a viewer saw the wrong tally");
    check(host.skipVotes() != host.membership() && !party.back()->setPresentation(Presentation::Arrival, 1),
        "partial votes or guest attempted to advance presentation");
    if (players == 8)
    {
        party.back()->stop();
        party.pop_back();
        waitFor(party, [&] { return host.membership() == remaining; }, "disconnected player still counted");
    }
    else
    {
        check(party.back()->voteToSkip(), "last connected vote failed");
        waitFor(party, [&] { return host.skipVotes() == fullRoster; }, "unanimity failed");
    }
    check(host.skipVotes() == host.membership() && host.setPresentation(Presentation::Prologue, 1, 20),
        "unanimous vote could not advance to the next native film");
    enter(Presentation::Prologue, 2);
    check(party.back()->presentationFilm() == 20, "next native film did not synchronize");
    waitFor(party, [&] { return host.setPresentation(Presentation::Arrival, 1); },
        "host could not force progression before voting");
    enter(Presentation::Arrival, 3);
    waitFor(party, [&] { return host.setPresentation(Presentation::Briefing, 1); }, "briefing could not start");
    enter(Presentation::Briefing, 4);
    const auto minimum = party.size() / 2 + 1;
    for (std::size_t i = 0; i < minimum; ++i)
    {
        check(!party[i]->voteToSkip() && party[i]->voteToSkip(true), "briefing confirmation failed");
        waitFor(party, [&] { return std::bitset<MaxPlayers>(host.skipVotes()).count() == i + 1; },
            "briefing tally did not converge");
        if (i + 1 < minimum)
            check(!host.setPresentation(Presentation::Launch, 1), "briefing launched without a majority");
    }
    check(host.setPresentation(Presentation::Launch, 1) && host.missionReady(), "host could not launch after briefing vote");
    waitFor(party, [&] { return party.back()->presentation() == Presentation::Launch; }, "briefing launch did not synchronize");
    check(host.status() == SessionStatus::Transitioning && !host.voteToSkip(), "presentation bypassed the mission load barrier");
}

void objectStateTest()
{
    ObjectState actor{};
    actor.id = 1;
    actor.tick = 17;
    actor.kind = ObjectKind::Sprite;
    actor.resource = {'A', 'c', 't', 'o', 'r', '.', 'W', 'A', 'X'};
    actor.sector = 190;
    actor.x = -6 * 65536;
    actor.yaw = -1024;
    actor.animation = 8;
    actor.frame = 3;
    actor.health = 12;
    actor.flags = ObjectActor | ObjectPain | ObjectStartup;
    actor.collisionWidth = 93716;
    actor.collisionHeight = 393216;
    ObjectState model = actor;
    model.id = 2;
    model.kind = ObjectKind::Model;
    model.resource = {'M', 'o', 'd', 'e', 'l', '.', '3', 'D', 'O'};
    model.modelTransform = {0, 16384, 0, -16384, 0, 0, 0, 0, 16384};

    ObjectState hidden{};
    hidden.id = actor.id;
    hidden.tick = 18;
    hidden.kind = ObjectKind::Hidden;
    ObjectState removal{};
    removal.id = actor.id;
    removal.tick = 20;
    for (const auto& object : {actor, model, hidden, removal})
    {
        auto bytes = Wire::encode(object);
        ObjectState decoded{};
        check(bytes.size() < Wire::MaxPayload && Wire::decode(bytes, decoded) &&
              Wire::encode(decoded) == bytes, "object state did not round trip");
        check(decoded.collisionWidth == object.collisionWidth && decoded.collisionHeight == object.collisionHeight,
              "native actor collider dimensions changed on the wire");
        bytes.pop_back();
        check(!Wire::decode(bytes, decoded), "truncated object state accepted");
    }
    ObjectState invalid = actor;
    invalid.resource = {'.', '.', '/', 'A', '.', 'W', 'A', 'X'};
    ObjectState decoded{};
    check(!Wire::decode(Wire::encode(invalid), decoded), "unsafe object resource path accepted");
    invalid = model;
    invalid.resource = actor.resource;
    check(!Wire::decode(Wire::encode(invalid), decoded), "mismatched render resource type accepted");
    invalid = actor;
    invalid.id = 0;
    check(!Wire::decode(Wire::encode(invalid), decoded), "invalid object ID accepted");
    invalid = actor;
    invalid.collisionWidth = -1;
    check(!Wire::decode(Wire::encode(invalid), decoded), "negative actor collision width accepted");
    invalid = actor;
    invalid.flags = ObjectPickup;
    check(!Wire::decode(Wire::encode(invalid), decoded), "pickup with authoritative actor collision accepted");

    Session host, client;
    std::string error;
    const auto identity = fixtureIdentity();
    check(host.host({"127.0.0.1", 0}, identity, 2, error), "object test host failed");
    check(!host.publishObject(actor), "object publication accepted before mission start");
    check(client.join({"127.0.0.1", host.boundPort()}, identity, error), "object test client failed");
    waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Lobby; }, "object test handshake failed");
    check(host.start(1), "object test start failed");
    waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Running; }, "object test mission did not start");
    check(!client.publishObject(actor) && host.publishObject(actor) && host.publishObject(model), "object authority failed");

    const auto receiveObject = [&](const ObjectState& wanted)
    {
        waitFor({&host, &client}, [&]
        {
            for (const auto& event : client.takeEvents())
            {
                if (event.kind == EventKind::ObjectReceived && event.object.id == wanted.id)
                {
                    check(event.slot == 0 && event.mission == 1 &&
                          Wire::encode(event.object) == Wire::encode(wanted), "wrong authoritative object payload");
                    return true;
                }
            }
            return false;
        }, "object state did not reach client");
    };
    receiveObject(actor);
    check(host.publishObject(hidden), "object hide failed");
    receiveObject(hidden);
    actor.tick = 19;
    actor.x += 65536;
    actor.frame = 4;
    check(host.publishObject(actor), "object update failed");
    receiveObject(actor);
    check(host.publishObject(removal), "object removal failed");
    receiveObject(removal);
    model.tick = 21;
    check(host.publishObject(model), "object publication after removal failed");
    receiveObject(model);

    ObjectState bolt = model;
    bolt.id = 41;
    bolt.tick = 22;
    bolt.flags = ObjectProjectile;
    bolt.collisionWidth = bolt.collisionHeight = 0;
    ObjectState retired{};
    retired.id = bolt.id;
    retired.tick = 23;
    check(host.publishObject(bolt) && host.publishObject(retired), "short projectile publication failed");
    std::vector<ObjectKind> lifetime;
    waitFor({&host, &client}, [&]
    {
        for (const auto& event : client.takeEvents())
            if (event.kind == EventKind::ObjectReceived && event.object.id == bolt.id)
                lifetime.push_back(event.object.kind);
        return lifetime.size() >= 2;
    }, "short projectile pose was coalesced away before removal");
    check(lifetime == std::vector<ObjectKind>{ObjectKind::Model, ObjectKind::Removed},
          "short projectile arrived out of order or duplicated");
}

void worldStateTest()
{
    WorldState vertex;
    vertex.kind = WorldKind::Vertex;
    vertex.sector = 34;
    vertex.index = 101;
    vertex.tick = 50;
    vertex.x = std::numeric_limits<std::int32_t>::min();
    vertex.z = 65536;
    WorldState decoded{};
    check(!Wire::decode(Wire::encode(vertex), decoded), "unsafe vertex coordinate accepted");
    vertex.x = -4 * 65536;

    WorldState link = vertex;
    link.kind = WorldKind::WallLink;
    link.mirrorWall = 2;
    link.wallFlags = {1, 0, 16};
    link.wallLight = -13 * 65536;
    check(!Wire::decode(Wire::encode(link), decoded), "partial wall link accepted");
    link.adjacentSector = 127;
    WorldState lightOnly = link;
    lightOnly.adjacentSector = lightOnly.mirrorWall = NoWorldIndex;
    lightOnly.wallFlags = {256, 0, 0};
    lightOnly.wallLight = -8 * 65536 - 7;
    const auto compact = Wire::encode(lightOnly);
    check(compact.size() == 15 && Wire::decode(compact, decoded) &&
          decoded.adjacentSector == NoWorldIndex && decoded.mirrorWall == NoWorldIndex &&
          decoded.wallFlags == lightOnly.wallFlags && decoded.wallLight == lightOnly.wallLight,
          "compact wall light did not preserve native fixed-point data");
    auto invalid = compact;
    invalid.pop_back();
    check(!Wire::decode(invalid, decoded), "truncated compact wall accepted");
    invalid = compact;
    invalid.push_back(0);
    check(!Wire::decode(invalid, decoded), "trailing bytes in compact wall accepted");
    WorldState wide = link;
    wide.wallFlags = {0xffffffff, 0x10000, 0x80000000};
    wide.wallLight = 256 * 65536;
    check(Wire::encode(wide).size() == 30 && Wire::decode(Wire::encode(wide), decoded) &&
          decoded.adjacentSector == wide.adjacentSector && decoded.mirrorWall == wide.mirrorWall &&
          decoded.wallFlags == wide.wallFlags && decoded.wallLight == wide.wallLight,
          "large wall flags, adjoin or light did not round trip");

    WorldState surface = vertex;
    surface.kind = WorldKind::WallSurface;
    surface.offsets = {-65536, 0, 65536, 0, 131072, 0, 0, 196608};
    surface.textures[0] = {2, NoWorldIndex};
    surface.textures[3] = {99, 3};
    WorldState flat = surface;
    flat.kind = WorldKind::SectorSurface;
    flat.simulationTime = 1234567;
    flat.index = 0;
    flat.textures[1] = {12, 1};
    check(!Wire::decode(Wire::encode(flat), decoded), "per-frame flat slot accepted");
    flat.textures[1].frame = NoWorldIndex;

    for (const auto& original : {vertex, link, surface, flat})
    {
        const auto payload = Wire::encode(original);
        check(payload.size() < Wire::MaxPayload && Wire::decode(payload, decoded) &&
              Wire::encode(decoded) == payload, "world update did not round trip");
        if (original.kind == WorldKind::SectorSurface)
            check(decoded.simulationTime == original.simulationTime, "native motion sample time changed on the wire");
        auto incomplete = payload;
        incomplete.pop_back();
        check(!Wire::decode(incomplete, decoded), "truncated world update accepted");
    }

    Session host, client;
    std::string error;
    const auto identity = fixtureIdentity();
    check(host.host({"127.0.0.1", 0}, identity, 2, error), "world test host failed");
    check(!host.publishWorld(vertex), "world publication accepted before mission start");
    check(client.join({"127.0.0.1", host.boundPort()}, identity, error), "world test client failed");
    waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Lobby; }, "world test handshake failed");
    check(host.start(1), "world test start failed");
    waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Running; }, "world test mission did not start");
    check(!client.publishWorld(vertex), "client world mutation accepted");
    check(host.publishWorld(vertex) && host.publishWorld(link), "host could not publish world update");
    ++vertex.tick;
    vertex.x += 65536;
    check(host.publishWorld(vertex), "host could not publish the next vertex delta");

    bool receivedVertex = false;
    bool receivedLink = false;
    waitFor({&host, &client}, [&]
    {
        for (const auto& event : client.takeEvents())
        {
            if (event.kind != EventKind::WorldReceived)
                continue;
            check(event.slot == 0 && event.mission == 1, "world update authority changed");
            if (event.world.kind == WorldKind::Vertex && event.world.tick == vertex.tick)
            {
                check(Wire::encode(event.world) == Wire::encode(vertex), "incorrect latest vertex position");
                receivedVertex = true;
            }
            if (event.world.kind == WorldKind::WallLink)
            {
                check(Wire::encode(event.world) == Wire::encode(link), "incorrect link state");
                receivedLink = true;
            }
        }
        return receivedVertex && receivedLink;
    }, "world updates with equal indices but different kinds did not arrive");
}

void missionRestoreBarrierTest()
{
    Session host, first, second;
    std::vector<Session*> party{&host, &first, &second};
    const auto identity = fixtureIdentity();
    LobbySettings settings{"Restored mission", 4, 1, 4, false, false, false};
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, "Host", "", error), "restore host failed");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(first.joinLobby(endpoint, identity, "First", "", error) &&
          second.joinLobby(endpoint, identity, "Second", "", error), "restore guests could not connect");
    waitFor(party, [&]
    {
        return first.status() == SessionStatus::Lobby && second.status() == SessionStatus::Lobby &&
               host.membership() == 7;
    }, "restore lobby did not reach the intended roster");
    check(first.setLobbyReady(true) && second.setLobbyReady(true), "restore lobby ready failed");
    waitFor(party, [&] { return host.canStartLobby(); }, "restore host could not start");
    check(host.startLobby(), "restore lobby start failed");
    waitFor(party, [&]
    {
        return first.status() == SessionStatus::Transitioning && second.status() == SessionStatus::Transitioning;
    }, "restore did not enter the load barrier");

    SectorState sector{};
    sector.index = 2;
    sector.floor = 65536;
    std::vector<WorldState> world(320);
    for (std::uint16_t index = 0; index < world.size(); ++index)
    {
        world[index].sector = 2;
        world[index].index = index;
        world[index].x = index * 65536;
    }
    ObjectState object{};
    object.id = 12;
    object.kind = ObjectKind::Sprite;
    object.sector = 2;
    object.resource = {'A', '.', 'W', 'A', 'X'};
    PlayerState local{}, one{}, two{};
    local.slot = 0;
    local.sector = one.sector = two.sector = 2;
    one.slot = first.localSlot();
    two.slot = second.localSlot();
    one.health = 57;
    two.health = 31;

    check(!first.stageMissionRestore({sector}, world, {object}, {local, one, two}, 1), "guest staged a restore");
    check(!host.stageMissionRestore({sector, sector}, world, {object}, {local, one, two}, 1), "duplicate state accepted");
    check(!host.stageMissionRestore({sector}, world, {object}, {local, one}, 1), "missing player state accepted");
    check(host.stageMissionRestore({sector}, world, {object}, {local, one, two}, 1), "valid restore state rejected");
    check(!host.stageMissionRestore({sector}, world, {object}, {local, one, two}, 1), "restore staged twice");
    check(first.missionReady() && host.missionReady(), "partial restore readiness failed");
    for (int i = 0; i < 8; ++i)
        for (auto* station : party) station->poll();
    check(first.status() == SessionStatus::Transitioning && !first.submitInput(PlayerInput{}) &&
          !hasEvent(first.takeEvents(), EventKind::WorldReceived, 0, DisconnectReason::None), "restore bypassed the final peer's load barrier");
    check(second.missionReady(), "last restore guest did not become ready");
    std::array<unsigned, 2> vertices{}, players{}, sectorsSeen{}, objectsSeen{}, goalsSeen{};
    waitFor(party, [&]
    {
        Session* guests[] = {&first, &second};
        for (size_t i = 0; i < 2; ++i)
        {
            for (const auto& event : guests[i]->takeEvents())
            {
                vertices[i] += event.kind == EventKind::WorldReceived;
                players[i] += event.kind == EventKind::PlayerReceived;
                sectorsSeen[i] += event.kind == EventKind::SectorReceived;
                objectsSeen[i] += event.kind == EventKind::ObjectReceived;
                goalsSeen[i] += event.kind == EventKind::GoalsReceived && event.goalFlags == 1;
            }
            if (guests[i]->status() == SessionStatus::Running)
                check(vertices[i] == 320 && players[i] == 3 && sectorsSeen[i] == 1 &&
                      objectsSeen[i] == 1 && goalsSeen[i] == 1, "guest entered gameplay before the restored scene arrived");
            else
                check(!guests[i]->submitInput(PlayerInput{}), "guest could move during checkpoint catch-up");
        }
        return first.status() == SessionStatus::Running && second.status() == SessionStatus::Running;
    }, "checkpoint catch-up never crossed the mission barrier");
}

void capacityTest()
{
    Session host;
    std::array<Session, MaxCampaignPlayers - 1> clients;
    std::string message;
    const auto identity = fixtureIdentity();
    LobbySettings overflowSettings;
    overflowSettings.capacity = MaxCampaignPlayers + 1;
    check(!host.hostLobby({"127.0.0.1", 0}, identity, overflowSettings, "Host", "", message) &&
          !host.host({"127.0.0.1", 0}, identity, MaxCampaignPlayers + 1, message),
          "campaign allowed a nine-seat lobby");
    check(host.host({"127.0.0.1", 0}, identity, MaxCampaignPlayers, message), "eight-slot host failed");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    std::vector<Session*> stations{&host};
    for (std::size_t index = 0; index < clients.size(); ++index)
    {
        auto& client = clients[index];
        stations.push_back(&client);
        check(client.join(endpoint, identity, message), "client capacity connection failed");
        waitFor(stations, [&] { return client.status() == SessionStatus::Lobby; }, "client capacity admission failed");
        check(client.localSlot() == index + 1, "duplicate or unordered slot assignment");
    }
    waitFor(stations, [&]
    {
        return std::all_of(stations.begin(), stations.end(), [](auto* station) { return station->membership() == 0xff; });
    }, "eight members did not receive identical roster");
    Session overflow;
    stations.push_back(&overflow);
    check(overflow.join(endpoint, identity, message), "cannot test full host");
    waitFor(stations, [&] { return overflow.status() == SessionStatus::Failed; }, "nine slots accepted");
    check(hasEvent(overflow.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::Full), "full host reason missing");
    clients[2].stop();
    waitFor(stations, [&] { return host.membership() == 0xf7 && clients[1].membership() == 0xf7; }, "departure not broadcast");
    check(hasEvent(host.takeEvents(), EventKind::PeerLeft, 3, DisconnectReason::VoluntaryLeave), "voluntary peer disconnect not reported");
    check(overflow.join(endpoint, identity, message), "cannot test slot reuse");
    waitFor(stations, [&] { return overflow.status() == SessionStatus::Lobby; }, "freed lobby slot not reusable");
    check(overflow.localSlot() == 3 && host.membership() == 0xff, "wrong freed slot reused");
}

void timeoutTest()
{
    constexpr Timeouts timeouts{400ms, 250ms, 40ms};
    Session host(timeouts), client(timeouts);
    std::string message;
    const auto identity = fixtureIdentity();
    check(host.host({"127.0.0.1", 0}, identity, 2, message), "cannot host timeout test");
    check(client.join({"127.0.0.1", host.boundPort()}, identity, message), "cannot join timeout test");
    waitFor({&host, &client}, [&] { return client.status() == SessionStatus::Lobby; }, "timeout test lobby failed");
    const auto start = std::chrono::steady_clock::now();
    waitFor({&host, &client}, [&] { return std::chrono::steady_clock::now() - start > 550ms; }, "heartbeat wait failed");
    check(host.membership() == 3 && client.status() == SessionStatus::Lobby, "heartbeat failed while both peers polled");
    waitFor({&host}, [&] { return host.membership() == 1; }, "silent peer did not time out");
    check(hasEvent(host.takeEvents(), EventKind::PeerLeft, 1, DisconnectReason::Timeout), "timeout reason missing");
}

void slowMissionLoadTest()
{
    constexpr Timeouts timeouts{500ms, 200ms, 40ms};
    Session host(timeouts), client;
    const auto identity = fixtureIdentity();
    LobbySettings settings;
    settings.capacity = 2;
    settings.showPresentation = false;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, "Host", "", error), "cannot host slow load test");
    check(client.joinLobby({"127.0.0.1", host.boundPort()}, identity, "Client", "", error), "cannot join slow load test");
    const std::vector<Session*> party{&host, &client};
    waitFor(party, [&] { return client.status() == SessionStatus::Lobby; }, "slow load test lobby failed");
    check(client.setLobbyReady(true), "slow load guest could not ready in the lobby");
    waitFor(party, [&] { return host.canStartLobby(); }, "slow load host could not start");
    check(host.startLobby() && host.missionReady(), "slow load host could not enter the mission");
    waitFor(party, [&] { return client.status() == SessionStatus::Transitioning; }, "guest missed the load barrier");
    const auto start = std::chrono::steady_clock::now();
    waitFor({&host}, [&] { return std::chrono::steady_clock::now() - start > timeouts.idle * 2; },
            "failed to hold the guest inside the load barrier");
    check(host.membership() == 3 && host.status() == SessionStatus::Transitioning,
          "host dropped a guest during the mission-ready window");
    check(client.missionReady(), "slow guest could not acknowledge native readiness");
    waitFor(party, [&] { return client.status() == SessionStatus::Running; }, "slow guest failed to enter gameplay");
    waitFor({&host}, [&] { return host.membership() == 1; }, "ordinary idle timeout did not resume in gameplay");
}

std::uint16_t probePort(const char* value)
{
    const std::string argument(value);
    std::size_t used = 0;
    const auto port = std::stoul(argument, &used);
    check(used == argument.size() && port <= 65535, "probe port must fit a 16-bit number");
    return static_cast<std::uint16_t>(port);
}

void processProbe(bool hosting, std::uint16_t port, bool fromLan = false)
{
    Session session;
    std::string message;
    Endpoint endpoint{"127.0.0.1", port};
    const auto identity = fixtureIdentity();
    if (hosting)
    {
        check(session.host(endpoint, identity, 2, message), "process probe cannot bind host");
        if (fromLan)
            check(session.setLanAdvertised(true, message), message.c_str());
        std::cout << "Listening on 127.0.0.1:" << session.boundPort() << std::endl;
        waitFor({&session}, [&] { return session.membership() == 3; }, "process peer did not join");
        check(session.start(1), "process probe start failed");
        waitFor({&session}, [&]
        {
            for (const auto& event : session.takeEvents())
            {
                if (event.kind != EventKind::InputReceived)
                    continue;
                check(event.slot == 1 && event.input.forward == 32767, "unexpected input from client process");
                PlayerState state{};
                state.slot = 1;
                state.tick = 1;
                state.x = 81920;
                state.flags = Alive;
                check(session.publishPlayer(state), "host process could not publish sample player fields");
                std::cout << "Mission 1 started. Input received from assigned slot 1." << std::endl;
                return true;
            }
            return false;
        }, "client process did not send input");
        waitFor({&session}, [&] { return session.membership() == 1; }, "client process did not disconnect");
        std::cout << "Client cleanly disconnected." << std::endl;
    }
    else
    {
        if (fromLan)
        {
            LanBrowser browser;
            check(browser.refresh(message, true), message.c_str());
            waitFor({}, [&] {
                browser.poll();
                return std::any_of(browser.offers().begin(), browser.offers().end(), [&](const LanOffer& offer) {
                    if (offer.endpoint.port != port)
                        return false;
                    check(offer.compatible && offer.players == 1 && offer.capacity == 2 &&
                          offer.mode == GameMode::Campaign && !offer.password, "unexpected LAN offer metadata");
                    endpoint = offer.endpoint;
                    return true;
                });
            }, "LAN browser did not find the independent host");
            std::cout << "Discovered " << endpoint.address << ':' << endpoint.port << std::endl;
        }
        check(session.join(endpoint, identity, message), "process probe cannot connect client");
        waitFor({&session}, [&] { return session.status() == SessionStatus::Running; }, "host process did not start mission");
        check(session.localSlot() == 1 && session.mission() == 1, "client process received wrong slot or mission");
        const PlayerInput input{1, 32767};
        const auto inputSent = std::chrono::steady_clock::now();
        check(session.submitInput(input), "client process cannot submit input");
        waitFor({&session}, [&]
        {
            for (const auto& event : session.takeEvents())
            {
                if (event.kind != EventKind::PlayerReceived)
                    continue;
                check(event.slot == 1 && event.player.x == 81920 && event.player.flags == Alive,
                      "unexpected host process player fields");
                const auto response = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - inputSent);
                std::cout << "Assigned slot 1. Received mission 1 and a host player update." << std::endl;
                std::cout << "Response sample ms=" << response.count() << " peak_send_bytes="
                          << session.stats().peakQueuedBytes << std::endl;
                return true;
            }
            return false;
        }, "host process did not publish data");
    }
    session.stop();
}

void processRetryProbe(bool hosting, std::uint16_t port, bool dedicated)
{
    Session session(Timeouts{3000ms, 2500ms, 60ms});
    std::string error;
    const auto identity = fixtureIdentity();
    const Endpoint endpoint{"127.0.0.1", port};
    constexpr std::uint8_t mission = 4;
    constexpr auto failureDisplay = 600ms;
    if (hosting)
    {
        LobbySettings settings;
        settings.capacity = 2;
        settings.mission = mission;
        settings.lives = LivesMode::ThreeLives;
        settings.showPresentation = false;
        check(session.hostLobby(endpoint, identity, settings, "Host", "", error, dedicated), "retry process could not bind host");
        std::cout << "Listening on 127.0.0.1:" << session.boundPort() << std::endl;
        waitFor({&session}, [&] { return session.canStartLobby(); }, "retry process guest did not ready up");
        check(session.startLobby() && session.missionReady(), "retry process could not launch the initial mission");
        waitFor({&session}, [&] { return session.status() == SessionStatus::Running; }, "retry process initial load failed");
        waitFor({&session}, [&]
        {
            const auto events = session.takeEvents();
            return std::any_of(events.begin(), events.end(), [](const Event& event)
            { return event.kind == EventKind::InputReceived && event.input.tick == 10; });
        }, "retry process did not receive initial guest input");
        check(session.failMission() && !session.failMission(), "retry process failed to announce exactly one failure");
        const auto until = std::chrono::steady_clock::now() + failureDisplay;
        waitFor({&session}, [&] { return std::chrono::steady_clock::now() >= until; },
                "retry process failure did not remain synchronized");
        check(session.networkTiming().roundTripMs >= 0 && session.restartFailedMission() && session.missionReady(),
              "retry process did not maintain heartbeats or load a new attempt");
        waitFor({&session}, [&] { return session.status() == SessionStatus::Running; }, "retry process did not receive delayed load ACK");
        waitFor({&session}, [&]
        {
            const auto events = session.takeEvents();
            return std::any_of(events.begin(), events.end(), [](const Event& event)
            { return event.kind == EventKind::InputReceived && event.input.tick == 1; });
        }, "retry process did not accept a fresh command from the new generation");
        check(session.publishGoals(0x400), "could not acknowledge new-attempt input");
        const auto ownRoster = dedicated ? PlayerMask{} : playerBit(0);
        waitFor({&session}, [&] { return session.membership() == ownRoster; }, "retry process guest did not disconnect cleanly");
    }
    else
    {
        check(session.joinLobby(endpoint, identity, "Guest", "", error), "retry process could not connect to host");
        waitFor({&session}, [&] { return session.status() == SessionStatus::Lobby && session.lobbySettings().lives == LivesMode::ThreeLives &&
            !session.lobbyPlayer(session.localSlot()).name.empty(); }, "retry process did not receive lobby rules");
        check(session.setLobbyReady(true), "retry process could not ready up");
        waitFor({&session}, [&] { return session.status() == SessionStatus::Transitioning; }, "retry process did not enter initial loading");
        check(session.missionReady(), "retry process initial mission could not load");
        waitFor({&session}, [&] { return session.status() == SessionStatus::Running; }, "retry process entered gameplay early");
        const auto sent = std::chrono::steady_clock::now();
        const auto original = session.missionGeneration();
        check(session.submitInput({10}), "retry process could not trigger the host test");
        waitFor({&session}, [&] { return session.status() == SessionStatus::Failing; }, "retry process did not receive the failure message");
        const auto failureAt = std::chrono::steady_clock::now();
        const auto failed = session.takeEvents();
        check(std::count_if(failed.begin(), failed.end(), [](const Event& event) { return event.kind == EventKind::MissionFailed; }) == 1 &&
              !session.submitInput({11}), "retry process allowed input or duplicate failure while failed");
        waitFor({&session}, [&] { return session.status() == SessionStatus::Transitioning; }, "retry process did not receive restart");
        check(session.mission() == mission && session.missionGeneration() != original && session.restartingMission() &&
              failureAt + 400ms <= std::chrono::steady_clock::now() && session.missionReady(),
              "retry process did not retain the map, honor the failure interval, and load a new attempt");
        waitFor({&session}, [&] { return session.status() == SessionStatus::Running; }, "retry process never resumed the new attempt");
        check(session.submitInput({1}), "retry process did not reset the command sequence");
        waitFor({&session}, [&]
        {
            const auto events = session.takeEvents();
            return std::any_of(events.begin(), events.end(), [](const Event& event)
            { return event.kind == EventKind::GoalsReceived && event.goalFlags == 0x400; });
        }, "retry process did not receive fresh gameplay after synchronization");
        std::cout << "Failure sample ms="
                  << std::chrono::duration_cast<std::chrono::milliseconds>(failureAt - sent).count()
                  << " synchronized mission=" << unsigned(session.mission()) << std::endl;
    }
    session.stop();
}
}

void reconnectTest()
{
    Session host, guest, observer, unrelated;
    std::string error;
    const auto identity = fixtureIdentity();
    check(host.host({"127.0.0.1", 0}, identity, 3, error), "cannot host reconnect test");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(guest.join(endpoint, identity, error), "cannot admit reconnect peer");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Lobby; }, "initial guest handshake failed");
    check(observer.join(endpoint, identity, error), "cannot admit surviving peer");
    waitFor({&host, &guest, &observer}, [&] { return observer.status() == SessionStatus::Lobby; },
            "observer handshake failed");
    check(guest.localSlot() == 1 && observer.localSlot() == 2 && host.start(2), "reconnect fixture setup failed");
    waitFor({&host, &guest, &observer}, [&] { return guest.status() == SessionStatus::Running &&
            observer.status() == SessionStatus::Running; }, "reconnect peers did not start");
    auto discardEvents = [&] { host.takeEvents(); guest.takeEvents(); observer.takeEvents(); };
    discardEvents();

    check(guest.retryConnection() && guest.restoringConnection() && !guest.submitInput({1}),
          "disconnected guest can still send gameplay input");
    waitFor({&host, &observer}, [&] { return host.membership() == 0x05 && host.reservedSlots() == 0x02; },
            "host did not reserve the disappeared guest while keeping observer active");
    check(unrelated.join(endpoint, identity, error), "cannot test ordinary active-session admission");
    waitFor({&host, &observer, &unrelated}, [&] { return unrelated.status() == SessionStatus::Failed; },
            "client without a credential was accepted into a running session");
    check(hasEvent(unrelated.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::AlreadyPlaying),
          "credential-less active admission did not get expected rejection");

    SectorState plane{5, 11, 0, -20 * 65536, 0, 8 * 65536};
    WorldState wall{};
    wall.tick = 5;
    wall.kind = WorldKind::Vertex;
    wall.sector = 11;
    wall.index = 7;
    wall.x = 20 * 65536;
    ObjectState removed{};
    removed.tick = 5;
    removed.id = 876;
    check(host.publishSector(plane) && host.publishWorld(wall) && host.publishObject(removed) &&
          host.publishGoals(0x400u), "cannot publish world changes while guest is absent");
    // More than one catch-up batch, with bounded queue use.
    for (std::uint32_t id = 1; id <= 250; ++id)
    {
        removed.id = id;
        check(host.publishObject(removed), "cannot stage retained object");
        if (id % 80 == 0) { host.poll(); observer.poll(); }
    }

    bool sectorRestored = false, wallRestored = false, pickupRemoved = false, goalRestored = false;
    bool completed = false;
    unsigned restoredObjects = 0;
    waitFor({&host, &guest, &observer}, [&]
    {
        for (const Event& event : guest.takeEvents())
        {
            sectorRestored |= event.kind == EventKind::SectorReceived && event.sector.index == 11 && event.sector.tick == 5;
            wallRestored |= event.kind == EventKind::WorldReceived && event.world.sector == 11 && event.world.x == wall.x;
            pickupRemoved |= event.kind == EventKind::ObjectReceived && event.object.id == 876 &&
                event.object.kind == ObjectKind::Removed;
            restoredObjects += event.kind == EventKind::ObjectReceived;
            goalRestored |= event.kind == EventKind::GoalsReceived && event.goalFlags == 0x400u;
            completed |= event.kind == EventKind::ReconnectCompleted && event.slot == 1;
        }
        return completed && sectorRestored && wallRestored && pickupRemoved && goalRestored && restoredObjects == 251;
    }, "reconnecting peer never caught up on retained mission state");
    check(guest.localSlot() == 1 && guest.mission() == 2 && host.membership() == 0x07 &&
          !guest.restoringConnection() && host.reservedSlots() == 0, "original slot or mission changed during reconnect");
    check(hasEvent(host.takeEvents(), EventKind::PeerReconnected, 1, DisconnectReason::None),
          "host did not receive event for an authenticated same-slot rejoin");
    check(guest.submitInput({6}), "restored guest could not send ordinary input");
    waitFor({&host, &guest, &observer}, [&]
    {
        return hasEvent(host.takeEvents(), EventKind::InputReceived, 1, DisconnectReason::None);
    }, "restored input was not assigned to original slot");

    RejoinTicket ticket;
    check(guest.rejoinTicket(ticket), "could not retain the previous process credential");
    guest.stop();
    waitFor({&host, &observer}, [&] { return host.reservedSlots() == 0x02 && host.membership() == 0x05; },
            "clean departure did not reserve its slot while the observer played");
    Session impostor;
    RejoinTicket incorrect = ticket;
    incorrect.credential[0] ^= 1;
    check(impostor.resumeGuest(incorrect, identity, error), "could not initiate wrong-credential test");
    waitFor({&host, &observer, &impostor}, [&] { return impostor.status() == SessionStatus::Failed; },
            "wrong credential was not rejected");
    check(hasEvent(impostor.takeEvents(), EventKind::Rejected, 1, DisconnectReason::ReconnectRejected) &&
          host.reservedSlots() == 0x02 && host.membership() == 0x05,
          "a rejected credential changed the running party or returned the wrong reason");
    Session restarted;
    check(restarted.resumeGuest(ticket, identity, error), "a fresh session could not use the saved credential");
    waitFor({&host, &restarted, &observer}, [&] { return restarted.status() == SessionStatus::Running; },
            "a fresh session could not enter the original mission");
    check(restarted.mission() == 2 && restarted.localSlot() == 1 && restarted.restoringConnection() &&
          !restarted.submitInput({1}), "fresh session had wrong identity or ran gameplay before loading");
    const auto beforeLoad = restarted.takeEvents();
    check(!hasEvent(beforeLoad, EventKind::GoalsReceived, 1, DisconnectReason::None) && restarted.missionReady(),
          "restart could not acknowledge native level loading");
    waitFor({&host, &restarted, &observer}, [&] { return !restarted.restoringConnection(); },
            "restart did not finish catch-up");
    const auto updates = restarted.takeEvents();
    check(std::any_of(updates.begin(), updates.end(), [](const Event& event)
    {
        return event.kind == EventKind::GoalsReceived && event.goalFlags == 0x400u;
    }) && restarted.submitInput({1}), "restart lost goals or could not reset the input sequence");
}

void reconnectWhileOldSocketIsSilentTest()
{
    const Timeouts timeouts{1500ms, 800ms, 50ms, 5000ms};
    Session host(timeouts), silent(timeouts), observer(timeouts), returning(timeouts), duplicate(timeouts);
    LobbySettings settings{"Reconnect test", 1, 1, 3, false, false, false};
    settings.allowRunningJoins = true;
    const auto identity = fixtureIdentity();
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, "Host", "", error), "cannot host named reconnect test");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(silent.joinLobby(endpoint, identity, "Returning", "", error), "cannot join returning peer");
    waitFor({&host, &silent}, [&] { return silent.localSlot() == 1; }, "returning peer did not take slot 1");
    check(observer.joinLobby(endpoint, identity, "Observer", "", error), "cannot join surviving peer");
    waitFor({&host, &silent, &observer}, [&] { return observer.localSlot() == 2; }, "observer did not take slot 2");
    check(silent.setLobbyReady(true) && observer.setLobbyReady(true), "guests could not ready up");
    waitFor({&host, &silent, &observer}, [&] { return host.canStartLobby(); }, "named reconnect lobby was not ready");
    check(host.startLobby() && host.missionReady(), "cannot start named reconnect fixture");
    waitFor({&host, &silent, &observer}, [&] {
        return silent.status() == SessionStatus::Transitioning && observer.status() == SessionStatus::Transitioning;
    }, "named reconnect fixture did not send the native load request");
    check(silent.missionReady() && observer.missionReady(), "named reconnect guests did not ready the scene");
    waitFor({&host, &silent, &observer}, [&] {
        return silent.status() == SessionStatus::Running && observer.status() == SessionStatus::Running;
    }, "named reconnect fixture did not start");
    waitFor({&host, &silent, &observer}, [&] {
        const auto links = host.linkStats();
        return links.size() == 2 && std::all_of(links.begin(), links.end(), [](const LinkStats& link) {
            return link.slot && link.sentBytes && link.receivedBytes && link.roundTripMs >= 0 && link.pingSendQueueMs >= 0;
        });
    }, "per-seat link counters did not record a completed heartbeat");

    RejoinTicket ticket;
    check(silent.rejoinTicket(ticket) && ticket.name == "Returning",
          "cannot capture the credential and name of the live process");
    check(duplicate.joinLobby(endpoint, identity, "RETURNING", "", error), "cannot test duplicate name");
    waitFor({&host, &silent, &observer, &duplicate}, [&] {
        return duplicate.status() == SessionStatus::Failed;
    }, "an ordinary duplicate name did not get a verdict");
    check(hasEvent(duplicate.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::NameInUse),
        "ordinary join did not reject the active name");

    // Leave the old socket open but stop polling its session. The observer
    // keeps playing and the legitimate new process must wait for host cleanup.
    check(returning.resumeGuest(ticket, identity, error), "cannot start credentialed replacement");
    waitFor({&host, &observer, &returning}, [&] { return !returning.linkStats().empty(); }, "replacement never connected");
    check(host.membership() == 7 && returning.status() == SessionStatus::Reconnecting &&
        !returning.submitInput({1}), "replacement could control a still-connected seat");
    waitFor({&host, &observer, &returning}, [&] {
        return returning.status() == SessionStatus::Running && returning.restoringConnection();
    }, "replacement did not recover the timed-out seat");
    const auto lifecycle = host.takeEvents();
    check(hasEvent(lifecycle, EventKind::PeerLeft, 1, DisconnectReason::Timeout) &&
        hasEvent(lifecycle, EventKind::PeerReconnected, 1, DisconnectReason::None) &&
        returning.localSlot() == 1 && host.lobbyPlayer(1).name == "Returning" && host.membership() == 7,
        "host did not replace the old socket under the original name and slot");
    check(returning.missionReady(), "returning client could not signal scene readiness");
    waitFor({&host, &observer, &returning}, [&] { return !returning.restoringConnection(); }, "replacement did not synchronize");
    check(returning.submitInput({1}) && observer.status() == SessionStatus::Running,
        "replacement or observer could not keep playing");
    returning.stop();
    waitFor({&host, &observer}, [&] { return host.reservedSlots() == playerBit(1); },
        "clean departure did not reserve the original identity");
    check(duplicate.joinLobby(endpoint, identity, "Returning", "", error), "cannot inspect a reserved same name");
    waitFor({&host, &observer, &duplicate}, [&] { return duplicate.status() == SessionStatus::Failed; },
        "an uncredentialed connection reused a reserved identity");
    check(hasEvent(duplicate.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::CooperativeIdentityRequired),
        "a protected reservation did not give the saved-credential explanation");
}

void competitiveOrdinaryJoinTest(GameMode mode)
{
    const auto identity = fixtureIdentity();
    LobbySettings config{"Open match", 1, 1, 3, false, false, false};
    config.mode = mode;
    config.allowRecovery = false;
    config.allowRunningJoins = true;
    const Timeouts limits{1500ms, 1000ms, 50ms, 4000ms};
    Session host(limits), guest(limits), trial(limits);
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, config, "Host", "correct", error), "could not open competitive join fixture");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    const std::vector<Session*> peers{&host, &guest, &trial};
    const auto enter = [&]
    {
        check(guest.joinLobby(endpoint, identity, "Guest", "correct", error), "could not start ordinary join");
        waitFor(peers, [&] { return guest.status() == SessionStatus::Lobby && guest.lobbyPlayer(guest.localSlot()).name == "Guest"; },
                "ordinary join could not reach the lobby");
    };
    const auto start = [&]
    {
        check(guest.setLobbyReady(true), "could not ready competitive join fixture");
        waitFor(peers, [&] { return host.canStartLobby(); }, "join fixture could not start");
        check(host.startLobby() && host.missionReady(), "join fixture could not load");
        waitFor(peers, [&] { return guest.status() == SessionStatus::Transitioning; }, "guest did not enter native load stage");
        check(guest.missionReady(), "guest could not confirm load");
        waitFor(peers, [&] { return guest.status() == SessionStatus::Running; }, "guest did not enter the match");
    };
    const auto fresh = [&](const std::string& name, const std::string& password, const RejoinTicket* saved)
    {
        check(trial.joinLobby(endpoint, identity, name, password, error, Character::Auto, UniformColor::Green, true, saved),
              "could not start a preferred or ordinary admission");
    };
    enter();
    start();
    const auto slot = guest.localSlot();
    RejoinTicket ticket;
    check(guest.rejoinTicket(ticket), "could not obtain the pre-rematch competitive credential");
    guest.stop();
    waitFor(peers, [&] { return host.reservedSlots() == playerBit(slot); }, "competitive continuity reserve disappeared");
    // A direct Join under the same name does not require the old credential.
    fresh("Guest", "correct", nullptr);
    waitFor(peers, [&] { return trial.choosingActiveAppearance(); }, "a same-name ordinary admission was forced to reconnect");
    check(trial.confirmActiveAppearance() && trial.missionReady(), "same-name ordinary admission could not load");
    waitFor(peers, [&] { return !trial.restoringConnection(); }, "fresh competitive seat could not complete admission");
    check(host.removePlayer(trial.localSlot()), "could not remove fresh admission");
    waitFor(peers, [&] { return trial.status() == SessionStatus::Failed; }, "competitive kick did not close the connection");
    fresh("Guest", "correct", &ticket);
    waitFor(peers, [&] { return trial.status() == SessionStatus::Failed; }, "saved seat or fresh fallback bypassed a kick");
    check(trial.error() == describe(DisconnectReason::PlayerRemoved), "removed name did not receive the real reason");
    check(host.returnToLobby(), "host could not reopen its listener as a lobby");
    config.allowRunningJoins = false;
    check(host.updateLobby(config), "could not close active admission for the next match");
    fresh("Guest", "bad", &ticket);
    waitFor(peers, [&] { return trial.status() == SessionStatus::Failed; }, "saved fallback bypassed the lobby password");
    check(trial.error() == describe(DisconnectReason::WrongPassword), "fresh fallback hid the password reason");
    // A stored ticket from the completed match should never obstruct a valid ordinary join.
    check(guest.joinLobby(endpoint, identity, "Guest", "correct", error, Character::Auto, UniformColor::Green, true, &ticket),
          "could not start ordinary join with an old ticket");
    waitFor(peers, [&] { return guest.status() == SessionStatus::Lobby && guest.lobbyPlayer(guest.localSlot()).name == "Guest"; },
            "open lobby rejected the returning same-name ordinary Join");
    fresh("GUEST", "correct", nullptr);
    waitFor(peers, [&] { return trial.status() == SessionStatus::Failed; }, "live duplicate name joined the open lobby");
    check(trial.error() == describe(DisconnectReason::NameInUse), "live duplicate returned a reserved-seat error");
    start();
    fresh("Different name", "correct", &ticket);
    waitFor(peers, [&] { return trial.status() == SessionStatus::Failed; }, "changing name bypassed disabled active admission");
    check(trial.error() == describe(DisconnectReason::AlreadyPlaying), "disabled admission returned a saved-seat instruction");
}

void reconnectPolicyTest()
{
    Session host({1000ms, 1000ms, 50ms, 100ms}), guest, returning;
    const auto identity = fixtureIdentity();
    std::string error;
    check(host.host({"127.0.0.1", 0}, identity, 2, error), "cannot host reservation fixture");
    check(guest.join({"127.0.0.1", host.boundPort()}, identity, error), "cannot join reservation fixture");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Lobby; }, "missing reservation lobby");
    check(host.start(1), "cannot start reservation fixture");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Running; }, "reservation fixture did not run");
    RejoinTicket ticket;
    check(guest.rejoinTicket(ticket), "cannot capture reservation fixture ticket");
    guest.stop();
    waitFor({&host}, [&] { return host.reservedSlots() == 2; }, "departure did not reserve its slot");
    waitFor({&host}, [&] { return host.reservedSlots() == 0; }, "reservation did not expire");
    check(returning.resumeGuest(ticket, identity, error), "cannot test expired reservation");
    waitFor({&host, &returning}, [&] { return returning.status() == SessionStatus::Failed; }, "expired seat could rejoin");
    check(hasEvent(returning.takeEvents(), EventKind::Rejected, 1, DisconnectReason::ReconnectExpired),
          "expired seat did not report expiry");
    check(host.advanceMission(), "cannot change the native mission in the reservation fixture");
    check(returning.resumeGuest(ticket, identity, error), "cannot test a prior mission reservation");
    waitFor({&host, &returning}, [&] { return returning.status() == SessionStatus::Failed; }, "old mission could rejoin");
    check(hasEvent(returning.takeEvents(), EventKind::Rejected, 1, DisconnectReason::ReconnectMissionChanged),
          "former mission did not report mission change");
}

void checkpointPartyReconnectTest(std::uint8_t capacity, bool dedicated = false)
{
    const auto identity = fixtureIdentity();
    LobbySettings settings;
    settings.capacity = capacity;
    settings.showPresentation = false;
    const std::uint8_t firstGuest = dedicated ? 0 : 1;
    Session initialHost;
    std::array<std::unique_ptr<Session>, MaxCampaignPlayers> initialGuests;
    std::vector<Session*> initial{&initialHost};
    std::array<RejoinTicket, MaxCampaignPlayers> tickets;
    std::array<SavedSeat, MaxCampaignPlayers> seats;
    std::string error;
    check(initialHost.hostLobby({"127.0.0.1", 0}, identity, settings, "Team Lead", "", error, dedicated),
          "cannot host source party");
    constexpr std::array characters{Character::Jan, Character::Jan, Character::Kyle, Character::Rebel,
                                    Character::Kyle, Character::Rebel, Character::Kyle, Character::Rebel};
    constexpr std::array colors{UniformColor::Silver, UniformColor::Orange, UniformColor::Green, UniformColor::Green,
                                UniformColor::Red, UniformColor::Yellow, UniformColor::Purple, UniformColor::Blue};
    static_assert(characters.size() == MaxCampaignPlayers && colors.size() == MaxCampaignPlayers);
    const auto matchesAppearance = [&](const Session& observer, std::uint8_t slot) {
        const auto& member = observer.lobbyPlayer(slot);
        return member.character == characters[slot] && member.uniform == colors[slot];
    };
    if (!dedicated)
    {
        check(!initialHost.setLobbyAppearance(Character::Jan, static_cast<UniformColor>(255)) &&
              !initialHost.setLobbyAppearance(Character::Kyle, static_cast<UniformColor>(255)) &&
              initialHost.setLobbyAppearance(characters[0], colors[0]),
              "coop host accepted an invalid appearance or rejected a valid one");
        seats[0].character = characters[0];
        seats[0].uniform = colors[0];
    }
    Endpoint endpoint{"127.0.0.1", initialHost.boundPort()};
    for (std::uint8_t slot = firstGuest; slot < capacity; ++slot)
    {
        initialGuests[slot] = std::make_unique<Session>();
        auto& peer = *initialGuests[slot];
        initial.push_back(&peer);
        check(peer.joinLobby(endpoint, identity, "Guest " + std::to_string(slot), "", error), "cannot join source party");
        waitFor(initial, [&] { return peer.localSlot() == slot && !peer.lobbyPlayer(slot).name.empty(); },
                "source party slot was not established");
        check(!peer.setLobbyCharacter(Character::Officer) && !peer.setLobbyAppearance(Character::Jan, static_cast<UniformColor>(255)) &&
              peer.setLobbyAppearance(characters[slot], colors[slot]) && peer.setLobbyReady(true),
              "coop appearance validation or readiness failed");
        waitFor(initial, [&] {
            return std::all_of(initial.begin(), initial.end(), [&](const Session* observer) {
                return matchesAppearance(*observer, 0) && matchesAppearance(*observer, slot);
            });
        }, "appearance selection did not reach host and all guests");
    }
    waitFor(initial, [&] { return initialHost.canStartLobby(); }, "source party did not ready up");
    check(initialHost.startLobby(), "cannot start source party");
    waitFor(initial, [&]
    {
        for (auto* peer : initial)
            if (peer->status() != SessionStatus::Transitioning) return false;
        return true;
    }, "source party did not start loading");
    for (auto* peer : initial)
        check(peer->missionReady(), "cannot acknowledge original loading");
    waitFor(initial, [&] { return initialHost.status() == SessionStatus::Running; }, "source host did not enter mission");
    for (std::uint8_t slot = firstGuest; slot < capacity; ++slot)
        check(initialGuests[slot]->rejoinTicket(tickets[slot]) && initialHost.savedSeat(slot, seats[slot]),
              "could not export saved party identity");
    for (std::uint8_t slot = firstGuest; slot < capacity; ++slot)
        check(seats[slot].name == "Guest " + std::to_string(slot) &&
              seats[slot].character == characters[slot] && seats[slot].uniform == colors[slot],
              "saved seat changed its name, character, or uniform color");
    if (dedicated)
    {
        initialGuests[0]->stop();
        waitFor(initial, [&] { return (initialHost.reservedSlots() & playerBit(0)) != 0; },
                "dedicated first seat did not retain its detached identity");
        SavedSeat detached;
        check(initialHost.savedSeat(0, detached) && detached.credential == seats[0].credential &&
              detached.name == seats[0].name, "empty dedicated first seat could not be checkpointed during its reservation");
    }
    initialHost.stop();
    for (std::uint8_t slot = firstGuest; slot < capacity; ++slot) initialGuests[slot]->stop();

    Session host, unrelated;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, "Team Lead", "restore-password", error, dedicated) &&
          !host.reserveCheckpointParty(settings.mission, {}) && host.reserveCheckpointParty(settings.mission, seats), "cannot reserve checkpoint party");
    endpoint.port = host.boundPort();
    check(unrelated.joinLobby(endpoint, identity, seats[1].name, "restore-password", error), "cannot try a named join");
    waitFor({&host, &unrelated}, [&] { return unrelated.status() == SessionStatus::Failed; },
            "a named join entered the protected checkpoint");
    check(hasEvent(unrelated.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::CheckpointTicketRequired),
          "protected lobby did not direct the joining player to the saved ticket");

    std::array<std::unique_ptr<Session>, MaxCampaignPlayers> guests;
    std::vector<Session*> party{&host};
    for (int index = capacity - 1; index >= firstGuest; --index)
    {
        const auto slot = static_cast<std::uint8_t>(index);
        guests[slot] = std::make_unique<Session>();
        auto& peer = *guests[slot];
        party.push_back(&peer);
        tickets[slot].endpoint = endpoint;
        check(peer.resumeGuest(tickets[slot], identity, error), "cannot reconnect to saved checkpoint party");
        waitFor(party, [&] { return peer.status() == SessionStatus::Lobby && peer.lobbyPlayer(slot).name == seats[slot].name &&
            peer.lobbyCharacterLocked() && matchesAppearance(peer, slot) &&
            (dedicated || matchesAppearance(peer, 0)); },
                "saved party did not return to its original lobby slots in reverse order");
        check(peer.localSlot() == slot && !peer.submitInput({1}) &&
              !peer.setLobbyAppearance(Character::Kyle, UniformColor::Red) && peer.setLobbyReady(true),
              "saved lobby used the wrong seat or enabled gameplay early");
    }
    check(!dedicated || (host.localSlot() == UnassignedSlot && host.membership() == playersMask(capacity)),
          "dedicated checkpoint restore created an authority seat");
    waitFor(party, [&] { return host.canStartLobby(); }, "restored party did not ready up");
    check(host.startLobby(), "cannot start the saved world");
    waitFor(party, [&]
    {
        for (auto* peer : party)
            if (peer->status() != SessionStatus::Transitioning) return false;
        return true;
    }, "checkpoint party crossed the loading barrier early");
    for (auto* peer : party)
        check(!peer->startingFreshMission(), "ordinary or dedicated checkpoint restore treated as a fresh start");
    std::vector<PlayerState> poses;
    for (std::uint8_t slot = 0; slot < capacity; ++slot)
    {
        PlayerState pose{};
        pose.slot = slot;
        pose.health = 100;
        pose.bodyHeight = 5 * 65536;
        poses.push_back(pose);
    }
    check(host.stageMissionRestore({}, {}, {}, poses, 0x400u), "cannot seed saved party");
    for (auto* peer : party) check(peer->missionReady(), "cannot acknowledge restored loading");
    waitFor(party, [&]
    {
        for (auto* peer : party)
            if (peer->status() != SessionStatus::Running) return false;
        return true;
    }, "restored party did not enter gameplay");
    for (const Session* observer : party)
        for (std::uint8_t slot = 0; slot < capacity; ++slot)
            check(matchesAppearance(*observer, slot), "restored appearance changed across the world loading barrier");
    for (std::uint8_t slot = firstGuest; slot < capacity; ++slot)
    {
        const auto events = guests[slot]->takeEvents();
        check(std::any_of(events.begin(), events.end(), [](const Event& event) {
            return event.kind == EventKind::GoalsReceived && event.goalFlags == 0x400u;
        }), "retained objectives were unavailable to a restored player");
    }
}

void attemptSeatReservationTest()
{
    const Timeouts limits{1500ms, 500ms, 40ms, 100ms};
    const auto identity = fixtureIdentity();
    LobbySettings config;
    config.lives = LivesMode::ThreeLives;
    config.showPresentation = false;
    config.allowRunningJoins = false;
    Session host(limits), guest(limits), intruder(limits), returning;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, config, "Host", {}, error),
          "cannot host Three Lives reservation fixture");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(guest.joinLobby(endpoint, identity, "Recognized", {}, error), "cannot open a known seat");
    waitFor({&host, &guest}, [&] { return guest.lobbyPlayer(1).name == "Recognized"; }, "initial seat not delivered");
    check(guest.setLobbyReady(true), "initial readiness rejected");
    waitFor({&host, &guest}, [&] { return host.canStartLobby() && host.startLobby(); }, "initial launch not sent");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Transitioning; }, "initial load missing");
    check(host.missionReady() && guest.missionReady(), "could not load Three Lives test");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Running; }, "the mission did not start");
    RejoinTicket before;
    check(guest.rejoinTicket(before), "known seat did not receive a protected identity");
    guest.stop();
    waitFor({&host}, [&] { return host.reservedSlots() == playerBit(1); }, "known seat disappeared on departure");
    std::this_thread::sleep_for(150ms); // Exceed the ordinary reservation window within the current attempt.
    check(host.reservedSlots() == playerBit(1), "Three Lives reservation lapsed during an unchanged attempt");
    check(intruder.joinLobby(endpoint, identity, "New identity", {}, error), "new participant could not try admission");
    waitFor({&host, &intruder}, [&] { return intruder.status() == SessionStatus::Failed; }, "disabled active joins admitted a new seat");
    check(hasEvent(intruder.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::AlreadyPlaying),
          "host did not report the active-session setting");
    RejoinTicket invalid = before;
    invalid.credential.front() ^= 1;
    check(intruder.joinLobby(endpoint, identity, "Renamed", {}, error, Character::Auto, UniformColor::Green, true, &invalid),
          "cannot test ordinary Join with the wrong protected credential");
    waitFor({&host, &intruder}, [&] { return intruder.status() == SessionStatus::Failed; }, "invalid ticket recovered a protected seat");
    check(intruder.error() == describe(DisconnectReason::ReconnectRejected), "cooperative credential rejection fell through to fresh joining");
    check(returning.joinLobby(endpoint, identity, "Renamed", {}, error, Character::Auto, UniformColor::Green, true, &before),
          "ordinary Join could not use its matching saved cooperative identity");
    waitFor({&host, &returning}, [&] { return returning.status() == SessionStatus::Running; }, "recognized seat blocked by join policy");
    check(returning.localSlot() == 1 && host.lobbyPlayer(1).name == "Recognized" && returning.missionReady(),
          "recognized participant reclaimed a different seat or adopted a new identity");
    waitFor({&host, &returning}, [&] { return !returning.restoringConnection(); }, "protected attempt could not synchronize");
}

void activeAdmissionTest()
{
    const auto identity = fixtureIdentity();
    LobbySettings settings;
    settings.capacity = 4;
    settings.allowRunningJoins = true;
    settings.showPresentation = false;
    settings.friendlyFire = true;
    settings.allowRecovery = false;
    settings.resourceMode = ResourceMode::Generous;
    Session host({5000ms, 10000ms, 2000ms, 100ms}), original, first, second, wrongPassword, full, nextMission;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, "Host", "fixture", error) &&
          host.setLobbyAppearance(Character::Jan, UniformColor::Yellow), "cannot open active-join session as Jan");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(original.joinLobby(endpoint, identity, "Original", "fixture", error), "cannot join initial party");
    const std::vector<Session*> originalParty{&host, &original};
    waitFor(originalParty, [&] { return original.lobbyPlayer(1).name == "Original"; }, "original lobby not available");
    check(original.setLobbyReady(true), "cannot ready original peer");
    waitFor(originalParty, [&] { return host.canStartLobby(); }, "host not ready");
    check(host.startLobby(), "cannot start initial party");
    waitFor(originalParty, [&] { return original.status() == SessionStatus::Transitioning; }, "initial load did not start");
    check(first.joinLobby(endpoint, identity, "Queued", "fixture", error, Character::Auto, UniformColor::Green, true),
          "cannot queue deliberate appearance selection during transition");
    const std::vector<Session*> loading{&host, &original, &first};
    waitFor(loading, [&] { return first.waitingToJoinMission(); }, "join did not wait for transition");
    check(first.status() == SessionStatus::Connecting && host.membership() == 3 && !first.submitInput({1}),
          "the waiting player entered the old party or sent input");
    check(host.missionReady() && original.missionReady(), "cannot resume the original mission");
    waitFor(loading, [&] { return first.status() == SessionStatus::Running; }, "waiting peer could not load current mission");
    check(host.membership() == 3 && first.localSlot() == 2 && first.restoringConnection() &&
          first.choosingActiveAppearance() && !first.missionReady() && !first.submitInput({1}) &&
          first.lobbySettings().friendlyFire && !first.lobbySettings().allowRecovery &&
          first.lobbySettings().resourceMode == ResourceMode::Generous,
          "pending admission was counted early or missed the current settings");
    check(second.joinLobby(endpoint, identity, "Immediate", "fixture", error, Character::Rebel, UniformColor::Blue), "cannot join already running mission");
    const std::vector<Session*> party{&host, &original, &first, &second, &wrongPassword, &full};
    waitFor(party, [&] { return second.status() == SessionStatus::Running; }, "active join did not enter native loading");
    check(second.localSlot() == 3 && host.membership() == 3, "parallel admissions collided or entered the roster");
    check(wrongPassword.joinLobby(endpoint, identity, "Other", "incorrect", error), "cannot test password rejection");
    waitFor(party, [&] { return wrongPassword.status() == SessionStatus::Failed; }, "incorrect password entered active mission");
    check(hasEvent(wrongPassword.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::WrongPassword),
          "active admission skipped lobby protection");
    check(full.joinLobby(endpoint, identity, "Full", "fixture", error), "cannot test admission capacity");
    waitFor(party, [&] { return full.status() == SessionStatus::Failed; }, "pending admissions did not reserve capacity");
    check(hasEvent(full.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::Full),
          "full active mission did not report capacity");
    ObjectState consumed{};
    consumed.id = 14;
    consumed.tick = 1;
    check(host.publishObject(consumed) && host.publishGoals(0x400u) && original.submitInput({1}),
          "existing player or mission stopped while new players loaded");
    check(first.setLobbyAppearance(Character::Jan, UniformColor::Purple),
          "cannot choose Jan and a nondefault color before admission");
    waitFor(party, [&] { return first.lobbyPlayer(2).uniform == UniformColor::Purple; },
            "authority did not acknowledge the pending appearance");
    check(host.membership() == 3 && original.lobbyPlayer(2).name.empty() &&
          first.confirmActiveAppearance() && !first.choosingActiveAppearance(),
          "selection was announced prematurely or could not be confirmed");
    check(first.missionReady() && second.missionReady(), "cannot finish native loading for late guests");
    waitFor(party, [&] {
        return !first.restoringConnection() && !second.restoringConnection() &&
            host.membership() == 15 && first.membership() == 15 && second.membership() == 15;
    }, "active admissions never synchronized their rosters");
    waitFor(party, [&] {
        for (const Session* observer : {&host, &original, &first, &second})
        {
            if (observer->lobbyPlayer(0).character != Character::Jan ||
                observer->lobbyPlayer(0).uniform != UniformColor::Yellow ||
                observer->lobbyPlayer(2).character != Character::Jan ||
                observer->lobbyPlayer(2).uniform != UniformColor::Purple ||
                observer->lobbyPlayer(3).character != Character::Rebel ||
                observer->lobbyPlayer(3).uniform != UniformColor::Blue)
                return false;
        }
        return true;
    }, "late join appearances did not reach existing and new players");
    check(!first.setLobbyAppearance(Character::Kyle, UniformColor::Red), "running guest could change uniform");
    for (auto* peer : {&first, &second})
    {
        const auto slot = peer->localSlot();
        const auto events = peer->takeEvents();
        check(hasEvent(events, EventKind::AdmissionCompleted, slot, DisconnectReason::None) &&
              std::any_of(events.begin(), events.end(), [](const Event& event) {
                  return event.kind == EventKind::GoalsReceived && event.goalFlags == 0x400u;
              }) &&
              std::any_of(events.begin(), events.end(), [](const Event& event) {
                  return event.kind == EventKind::ObjectReceived && event.object.id == 14 &&
                      event.object.kind == ObjectKind::Removed;
              }) && peer->submitInput({1}), "active admission lost objectives, pickups or input");
    }

    second.stop();
    waitFor(party, [&] { return host.membership() == 7 && host.reservedSlots() == 0; },
            "leaving player did not release the seat");
    check(second.joinLobby(endpoint, identity, "Cancelled", "fixture", error,
                           Character::Auto, UniformColor::Green, true), "cannot open an admission to cancel");
    waitFor(party, [&] { return second.choosingActiveAppearance(); }, "cancel test never reached the selection menu");
    second.stop();
    check(host.advanceMission(), "could not advance the active party to the next campaign mission");
    check(nextMission.joinLobby(endpoint, identity, "Next mission", "fixture", error, Character::Jan), "cannot join the changing campaign");
    const std::vector<Session*> nextParty{&host, &original, &first, &nextMission};
    waitFor(nextParty, [&] {
        return nextMission.waitingToJoinMission() && original.status() == SessionStatus::Transitioning &&
            first.status() == SessionStatus::Transitioning;
    }, "new player did not wait at the campaign boundary");
    check(host.missionReady() && original.missionReady() && first.missionReady(),
          "existing players could not finish the next mission load");
    waitFor(nextParty, [&] { return nextMission.status() == SessionStatus::Running; }, "waiting guest did not receive the new mission");
    check(nextMission.localSlot() == 3 && nextMission.mission() == 2 && nextMission.missionReady(),
          "queued player got the wrong mission or seat after the transition");
    waitFor(nextParty, [&] {
        return !nextMission.restoringConnection() && host.membership() == 15 &&
            original.lobbyPlayer(3).character == Character::Jan &&
            original.lobbyPlayer(3).uniform == UniformColor::Green &&
            nextMission.lobbyPlayer(0).character == Character::Jan &&
            nextMission.lobbyPlayer(0).uniform == UniformColor::Yellow &&
            nextMission.lobbyPlayer(2).uniform == UniformColor::Purple;
    }, "queued Jan or carried appearances did not synchronize in the new mission");

    check(host.beginAppearanceSelection() && host.activeMembership() == 14 &&
          host.confirmAppearanceSelection(Character::Rebel, UniformColor::Orange) && host.activeMembership() == 15,
          "the ordinary host could not change appearance and maintain the current mission");
    check(original.beginAppearanceSelection(), "could not open a local guest appearance selection");
    waitFor(nextParty, [&] { return original.selectingAppearance() && host.activeMembership() == 13; },
            "appearance selection did not suspend the participant while preserving the seat");
    check(host.membership() == 15 && !original.submitInput({2}) && !original.voteRally(true) &&
          first.submitInput({2}) && original.confirmAppearanceSelection(Character::Kyle, UniformColor::Red),
          "an inactive participant could act or an active teammate was interrupted");
    waitFor(nextParty, [&] {
        return !original.selectingAppearance() && !original.appearancePending() && host.activeMembership() == 15 &&
            host.lobbyPlayer(1).character == Character::Kyle && nextMission.lobbyPlayer(1).uniform == UniformColor::Red;
    }, "guest confirmation changed the seat or failed to publish the selected appearance");
    const auto oldGeneration = host.missionGeneration();
    const auto oldPort = host.boundPort();
    check(host.returnToLobby(), "the authority could not return the active session to the lobby");
    waitFor(nextParty, [&] {
        return original.status() == SessionStatus::Lobby && first.status() == SessionStatus::Lobby &&
            nextMission.status() == SessionStatus::Lobby;
    }, "a guest lost its session instead of returning to the connected lobby");
    check(host.membership() == 15 && host.boundPort() == oldPort && !host.canStartLobby(),
          "returning to the lobby changed the seats, listener or readiness rules");
    check(!host.startingFreshMission() && !original.startingFreshMission() && !first.startingFreshMission() &&
          !nextMission.startingFreshMission(), "returned lobby retained the fresh launch classification");
    auto match = host.lobbySettings();
    match.mode = GameMode::Deathmatch;
    match.capacity = 3;
    match.mission = 3;
    match.friendlyFire = false;
    check(!host.updateLobby(match), "lobby capacity was reduced below the existing assigned seats");
    match.capacity = 6;
    check(host.updateLobby(match), "could not switch the returned lobby to a different mode and map");
    waitFor(nextParty, [&] {
        return nextMission.lobbySettings().mode == GameMode::Deathmatch && original.lobbySettings().capacity == 6 &&
            first.lobbyPlayer(1).uniform == UniformColor::Green;
    }, "changed rules and player appearances did not reach the existing lobby seats");
    check(original.setLobbyReady(true) && first.setLobbyReady(true) && nextMission.setLobbyReady(true),
          "existing players could not confirm readiness after the lobby returned");
    waitFor(nextParty, [&] { return host.canStartLobby(); }, "returned lobby could not start");
    check(host.startLobby(), "second lobby launch failed");
    waitFor(nextParty, [&] {
        return nextMission.status() == SessionStatus::Transitioning && first.mission() == 3 &&
            original.missionGeneration() == host.missionGeneration() && host.missionGeneration() != oldGeneration;
    }, "the new match did not replace the previous mission generation");
    check(host.startingFreshMission() && original.startingFreshMission() && first.startingFreshMission() &&
          nextMission.startingFreshMission(), "second fresh lobby launch missed a connected seat");
}

void competitiveAdmissionTest()
{
    Session host, newcomer, resumed, rotationReturn, full;
    const auto identity = fixtureIdentity();
    LobbySettings setup;
    setup.mode = GameMode::CaptureThePlans;
    setup.capacity = MaxPlayers;
    setup.allowRecovery = setup.showPresentation = false;
    setup.allowRunningJoins = true;
    setup.deathmatch = {7, 300, 20};
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, setup, {}, {}, error, true),
          "competitive admission host could not start");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    std::vector<std::unique_ptr<Session>> players;
    std::vector<Session*> party{&host, &newcomer, &resumed, &rotationReturn, &full};
    constexpr std::uint8_t highSlot = MaxPlayers - 1;
    for (std::uint8_t slot = 0; slot < highSlot; ++slot)
    {
        auto player = std::make_unique<Session>();
        check(player->joinLobby(endpoint, identity, "Player " + std::to_string(slot + 1), {}, error),
              "cannot open competitive occupied seat");
        party.push_back(player.get());
        waitFor(party, [&] { return player->status() == SessionStatus::Lobby; }, "competitive lobby guest never arrived");
        check(player->localSlot() == slot && player->setLobbyReady(true), "competitive lobby ready failed");
        players.push_back(std::move(player));
    }
    waitFor(party, [&] { return host.canStartLobby(); }, "competitive host did not become ready");
    check(host.startLobby() && host.missionReady(), "competitive host failed to start");
    waitFor(party, [&] { return players.back()->status() == SessionStatus::Transitioning; }, "competitive launch did not reach players");
    for (auto& player : players)
        check(player->missionReady(), "competitive player did not load");
    waitFor(party, [&] { return host.status() == SessionStatus::Running; }, "ready competitive world never began");

    DeathmatchScore score;
    score.remaining = 231;
    score.teamFrags = {2, 1};
    score.plans = {PlansPhase::Carried, 8, 0};
    ObjectState removed;
    removed.id = 19;
    removed.tick = 1;
    check(host.publishObject(removed) && host.publishDeathmatchScore(score), "could not stage retained match state");
    check(newcomer.joinLobby(endpoint, identity, "Late high seat", {}, error, Character::Auto, UniformColor::Green, true),
          "cannot open the last competitive seat");
    waitFor(party, [&] { return newcomer.restoringConnection(); }, "competitive newcomer did not enter the world barrier");
    check(newcomer.mission() == 1 && newcomer.localSlot() == highSlot && newcomer.membership() == playersMask(MaxPlayers) &&
          host.membership() == playersMask(highSlot) && newcomer.lobbySettings().mode == setup.mode &&
          newcomer.lobbySettings().deathmatch.fragLimit == 7 && !newcomer.submitInput({1}),
          "competitive prelude truncated the roster/rules or accepted early input");
    check(newcomer.choosingActiveAppearance() && !newcomer.missionReady() && newcomer.setLobbyTeam(Team::Rebels),
          "competitive newcomer did not wait for an explicit team choice");
    waitFor(party, [&] { return newcomer.lobbyPlayer(highSlot).team == Team::Rebels; },
            "authority did not acknowledge the new Rebel team selection");
    check(!newcomer.setLobbyCharacter(Character::Stormtrooper) && newcomer.setLobbyTeam(Team::Imperials),
          "competitive newcomer could select an enemy faction character");
    waitFor(party, [&] { return newcomer.lobbyPlayer(highSlot).team == Team::Imperials; },
            "authority did not acknowledge the changed Imperial selection");
    check(newcomer.setLobbyCharacter(Character::Stormtrooper) && newcomer.confirmActiveAppearance() &&
          newcomer.missionReady(), "competitive newcomer could not confirm the validated appearance and load");
    waitFor(party, [&] {
        return !newcomer.restoringConnection() && host.membership() == playersMask(MaxPlayers) &&
               host.lobbyPlayer(highSlot).character == Character::Stormtrooper &&
               players.back()->lobbyPlayer(highSlot).team == Team::Imperials;
    }, "competitive team, appearance and admission did not synchronize");
    const auto events = newcomer.takeEvents();
    check(hasEvent(events, EventKind::AdmissionCompleted, highSlot, DisconnectReason::None) &&
          std::any_of(events.begin(), events.end(), [](const Event& event) {
              return event.kind == EventKind::DeathmatchScoreReceived && event.deathmatch.remaining == 231 &&
                  event.deathmatch.plans.phase == PlansPhase::Carried && event.deathmatch.plans.carrier == 8 &&
                  event.deathmatch.teamFrags == std::array<std::int16_t, 2>{2, 1};
          }) && std::any_of(events.begin(), events.end(), [](const Event& event) {
              return event.kind == EventKind::ObjectReceived && event.object.id == 19;
          }), "late competitive seat lost the score, carrier or native object history");

    RejoinTicket ticket;
    check(newcomer.rejoinTicket(ticket) && ticket.slot == highSlot, "could not preserve the last competitive credential");
    score.frags[highSlot] = 3;
    score.deaths[highSlot] = 1;
    score.plans = {PlansPhase::Carried, highSlot, 0};
    check(host.publishDeathmatchScore(score), "could not stage score and carrier before reconnect");
    newcomer.stop();
    waitFor(party, [&] { return host.reservedSlots() == playerBit(highSlot); }, "competitive member was not reserved");
    score.plans = {PlansPhase::Dropped, NoCarrier, 20};
    check(host.publishDeathmatchScore(score), "could not retain dropped objective state");
    check(full.joinLobby(endpoint, identity, "Cannot take reserve", {}, error), "could not try reserved seat");
    waitFor(party, [&] { return full.status() == SessionStatus::Failed; }, "a new connection took the reserved seat");
    check(resumed.resumeGuest(ticket, identity, error), "high-seat ticket rejected locally");
    waitFor(party, [&] { return resumed.status() == SessionStatus::Running; }, "protected competitive handshake did not finish");
    check(host.membership() == playersMask(highSlot) && resumed.localSlot() == highSlot &&
          resumed.restoringConnection() && resumed.missionReady(), "reconnect counted the seat before loading");
    waitFor(party, [&] { return !resumed.restoringConnection() && host.membership() == playersMask(MaxPlayers); },
            "high-seat rejoin never finished");
    const auto recovered = resumed.takeEvents();
    check(hasEvent(recovered, EventKind::ReconnectCompleted, highSlot, DisconnectReason::None) &&
          std::any_of(recovered.begin(), recovered.end(), [](const Event& event) {
              return event.kind == EventKind::DeathmatchScoreReceived && event.deathmatch.frags[highSlot] == 3 &&
                  event.deathmatch.deaths[highSlot] == 1 && event.deathmatch.plans.phase == PlansPhase::Dropped;
          }) && resumed.lobbyPlayer(highSlot).character == Character::Stormtrooper,
          "competitive rejoin lost identity/score or reacquired the dropped objective");

    resumed.stop();
    waitFor(party, [&] { return host.reservedSlots() == playerBit(highSlot); }, "rotation could not reserve departed high seat");
    check(host.restartCompetitiveMatch(2) && host.missionReady(), "could not rotate competitive map with a reserved member");
    check(rotationReturn.resumeGuest(ticket, identity, error), "old-generation ticket could not start reconnect");
    waitFor(party, [&] { return players.back()->status() == SessionStatus::Transitioning; }, "rotation did not reach old members");
    for (auto& player : players)
        check(player->missionReady(), "old competitive member could not load the new map");
    waitFor(party, [&] { return rotationReturn.status() == SessionStatus::Running; },
            "reserved ticket did not cross the rotation");
    check(rotationReturn.mission() == 2 && rotationReturn.localSlot() == highSlot && rotationReturn.missionReady(),
          "returned participant got a stale map or new seat");
    waitFor(party, [&] { return !rotationReturn.restoringConnection() && host.membership() == playersMask(MaxPlayers); },
            "cross-rotation reconnect did not complete");
}

void deathmatchTest(std::uint8_t count)
{
    Session host;
    std::vector<std::unique_ptr<Session>> guests;
    std::vector<Session*> party{&host};
    std::string error;
    const auto identity = fixtureIdentity();
    const DeathmatchSettings limits{2, 15};
    const PlayerMask roster = playersMask(count);
    check(host.host({"127.0.0.1", 0}, identity, count, error, GameMode::Deathmatch) &&
          host.configureDeathmatch(limits),
          "could not create a separate deathmatch");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    for (std::uint8_t slot = 1; slot < count; ++slot)
    {
        guests.push_back(std::make_unique<Session>());
        auto* guest = guests.back().get();
        party.push_back(guest);
        check(guest->join(endpoint, identity, error), "cannot join deathmatch lobby");
        waitFor(party, [&] { return guest->status() == SessionStatus::Lobby && guest->localSlot() == slot; },
                "deathmatch player failed to receive a distinct seat");
    }
    if (count == MaxPlayers)
    {
        Session extra;
        party.push_back(&extra);
        check(extra.join(endpoint, identity, error), "cannot test the competitive capacity limit");
        waitFor(party, [&] { return extra.status() == SessionStatus::Failed; }, "competitive lobby accepted slot 32");
        check(hasEvent(extra.takeEvents(), EventKind::Rejected, UnassignedSlot, DisconnectReason::Full),
              "competitive lobby did not report full capacity");
        guests.back()->stop();
        waitFor(party, [&] {
            return host.membership() == playersMask(count - 1) &&
                guests.front()->membership() == host.membership();
        }, "competitive departure did not clear the highest seat");
        party.pop_back();
        check(guests.back()->join(endpoint, identity, error), "cannot test upper-seat reuse");
        waitFor(party, [&] {
            return guests.back()->status() == SessionStatus::Lobby && guests.back()->localSlot() == count - 1;
        }, "freed highest competitive seat was not reused");
    }
    waitFor(party, [&] {
        return std::all_of(party.begin(), party.end(), [&](Session* peer) { return peer->membership() == roster; });
    }, "competitive lobby members disagreed about the occupied seats");
    check(host.start(1), "could not start the competitive match");
    waitFor(party, [&] {
        return std::all_of(party.begin(), party.end(), [](Session* peer) { return peer->status() == SessionStatus::Transitioning; });
    }, "deathmatch participants did not enter native loading");
    for (auto* peer : party)
        check(peer->missionReady(), "deathmatch participant could not confirm readiness");
    waitFor(party, [&] {
        return std::all_of(party.begin(), party.end(), [&](Session* peer) {
            return peer->status() == SessionStatus::Running && peer->lobbySettings().mode == GameMode::Deathmatch &&
                peer->lobbySettings().deathmatch.seconds == limits.seconds;
        });
    }, "competitive match settings never arrived");
    check(host.linkStats().size() == static_cast<std::size_t>(count - 1),
          "competitive transport count disagreed with the lobby");
    check(!host.advanceMission(), "competitive mode entered the cooperative campaign lifecycle");
    const auto lastSlot = static_cast<std::uint8_t>(count - 1);
    const PlayerInput input{41, -120, 40, 0, 0, Fire};
    check(guests.back()->submitInput(input), "highest competitive seat could not send input");
    waitFor(party, [&] {
        for (const auto& event : host.takeEvents())
            if (event.kind == EventKind::InputReceived && event.slot == lastSlot && event.input.tick == input.tick)
                return event.input.strafe == input.strafe;
        return false;
    }, "highest competitive seat's input lost its source or sequence");
    PlayerState snapshot{};
    snapshot.slot = lastSlot;
    snapshot.tick = 1;
    snapshot.sector = 1;
    snapshot.x = -1037;
    snapshot.inputAck = input.tick;
    snapshot.flags = Alive;
    check(host.publishPlayer(snapshot), "could not publish the highest competitive seat's snapshot");
    PlayerMask snapshotRecipients = playerBit(0);
    waitFor(party, [&] {
        for (const auto& guest : guests)
            for (const auto& event : guest->takeEvents())
                if (event.kind == EventKind::PlayerReceived && event.player.slot == snapshot.slot &&
                    event.player.x == snapshot.x && event.player.inputAck == input.tick)
                    snapshotRecipients |= playerBit(guest->localSlot());
        return snapshotRecipients == roster;
    }, "not every client received the highest competitive seat's snapshot");
    Deathmatch match;
    match.begin(limits);
    check(match.death(1, 1, roster) && match.score().frags[1] == -1 && match.score().deaths[1] == 1,
          "suicide did not penalize its own slot");
    check(match.death(0, count - 1, roster) && match.score().frags[count - 1] == (count == 2 ? 0 : 1),
          "kill did not credit its actual attacker");
    while (!match.score().finished)
        check(match.death(0, count - 1, roster), "round failed to reach its frag limit");
    check(!match.death(0, count - 1, roster) && !match.time(16, roster) &&
          match.score().winners == playerBit(count - 1) && host.publishDeathmatchScore(match.score()),
          "frag limit did not latch one final result");
    PlayerMask delivered = playerBit(0);
    waitFor(party, [&] {
        for (const auto& guest : guests)
            for (const auto& event : guest->takeEvents())
                if (event.kind == EventKind::DeathmatchScoreReceived && event.deathmatch.finished &&
                    event.deathmatch.frags[count - 1] == 2 && event.deathmatch.winners == match.score().winners)
                    delivered |= playerBit(guest->localSlot());
        return delivered == roster;
    }, "not every client received the same final scoreboard");
    match.begin(limits);
    check(match.time(15, roster) && match.score().finished && !match.score().remaining && match.score().winners == roster,
          "time-limit draw or round reset failed");
}

void dedicatedSeatTest(GameMode mode, std::uint8_t count)
{
    Session host;
    auto settings = LobbySettings{};
    settings.mode = mode;
    settings.capacity = count;
    settings.showPresentation = settings.allowRecovery = false;
    std::string error;
    const auto identity = fixtureIdentity();
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, {}, {}, error, true) &&
          host.dedicatedAuthority() && host.localSlot() == UnassignedSlot && !host.membership(),
          "dedicated server occupied a seat");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    std::vector<std::unique_ptr<Session>> clients;
    std::vector<Session*> pumps{&host};
    for (std::uint8_t slot = 0; slot < count; ++slot)
    {
        auto client = std::make_unique<Session>();
        check(client->joinLobby(endpoint, identity, "Player " + std::to_string(slot + 1), {}, error),
              "dedicated participant could not connect");
        pumps.push_back(client.get());
        waitFor(pumps, [&] { return !client->lobbyPlayer(slot).name.empty(); }, "dedicated seat never appeared");
        check(client->dedicatedAuthority() && client->localSlot() == slot && client->setLobbyReady(true),
              "dedicated seat identity or ready flag was lost");
        clients.push_back(std::move(client));
    }
    check(host.membership() == playersMask(count), "dedicated participants did not use the full roster");
    waitFor(pumps, [&] { return host.canStartLobby(); }, "dedicated lobby could not start an all-ready roster");
    check(host.startLobby(), "failed to start dedicated test mission");
    waitFor(pumps, [&] { return clients.back()->status() == SessionStatus::Transitioning; }, "dedicated start not delivered");
    for (auto& client : clients)
        check(client->missionReady(), "dedicated client could not confirm mission load");
    for (int i = 0; i < 3; ++i)
        for (auto* session : pumps)
            session->poll();
    check(host.status() == SessionStatus::Transitioning, "dedicated mission skipped authority's native load barrier");
    check(host.missionReady(), "dedicated authority could not signal native mission load");
    waitFor(pumps, [&] { return clients.front()->status() == SessionStatus::Running &&
                               clients.back()->status() == SessionStatus::Running; }, "dedicated mission never resumed");
    check(host.notifyPickup(0, 608), "dedicated slot zero did not receive private pickup feedback");
    waitFor(pumps, [&]
    {
        const auto events = clients.front()->takeEvents();
        return hasEvent(events, EventKind::PickupReceived, 0, DisconnectReason::None);
    }, "private pickup feedback was not delivered to the dedicated client's first seat");
}

void dedicatedCompetitiveRematchTest(GameMode mode)
{
    const auto identity = fixtureIdentity();
    Session host, first, second;
    LobbySettings settings;
    settings.capacity = 4;
    settings.mode = mode;
    settings.showPresentation = settings.allowRecovery = false;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, {}, "", error, true) &&
          host.setLobbyBots(1, 1), "could not open a dedicated mixed rematch lobby");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    const std::vector<Session*> party{&host, &first, &second};
    check(first.joinLobby(endpoint, identity, "First", "", error) &&
          second.joinLobby(endpoint, identity, "Second", "", error), "unable to join rematch lobby");
    waitFor(party, [&] { return first.status() == SessionStatus::Lobby && second.status() == SessionStatus::Lobby; },
            "rematch lobby did not admit both clients");
    check(first.setLobbyReady(true) && second.setLobbyReady(true), "rematch clients could not ready up");
    waitFor(party, [&] { return host.canStartLobby(); }, "rematch lobby was not ready");
    check(host.startLobby() && host.missionReady(), "cannot start initial competitive world");
    const auto both = [&](SessionStatus status) { return first.status() == status && second.status() == status; };
    waitFor(party, [&] { return both(SessionStatus::Transitioning); }, "initial competitive mission never arrived");
    check(first.missionReady() && second.missionReady(), "clients could not load initial competitive world");
    waitFor(party, [&] { return both(SessionStatus::Running); }, "initial competitive world never resumed");

    const auto firstSlot = first.localSlot();
    const auto secondSlot = second.localSlot();
    const auto bots = host.bots();
    const auto teams = host.teams();
    const auto roster = host.membership();
    const auto originalMap = host.mission();
    const auto otherMap = mode == GameMode::CaptureThePlans ? std::uint8_t(2) : LastCampaignMission;
    for (const auto target : {originalMap, otherMap, originalMap})
    {
        DeathmatchScore score;
        score.finished = true;
        score.winners = playerBit(firstSlot);
        if (mode == GameMode::CaptureThePlans)
            score.plans.phase = PlansPhase::Central;

        const auto previousGeneration = host.missionGeneration();
        check(host.publishDeathmatchScore(score) && first.submitInput({500}), "could not queue preceding match traffic");
        check(!first.restartCompetitiveMatch(target) && !host.restartCompetitiveMatch(0) &&
              (mode != GameMode::CaptureThePlans || !host.restartCompetitiveMatch(3)) &&
              host.restartCompetitiveMatch(target, false) && !host.restartCompetitiveMatch(target),
              "rematch authority, map validation or duplicate prevention failed");
        waitFor(party, [&] { return both(SessionStatus::Transitioning); }, "rematch boundary did not reach both clients");
        const auto pending = first.takeEvents();
        check(std::none_of(pending.begin(), pending.end(), [](const Event& event)
              { return event.kind == EventKind::DeathmatchScoreReceived; }), "old scores survived the match boundary");
        check(first.mission() == target && second.mission() == target && first.lobbySettings().mission == target &&
              !first.lobbySettings().competitiveCrouchAnimations && !second.lobbySettings().competitiveCrouchAnimations
              && first.missionGeneration() != previousGeneration && second.missionGeneration() == host.missionGeneration()
              && !first.restartingMission() && !first.submitInput({501}),
              "rematch did not change map and generation before enabling input");
        check(host.missionReady() && first.missionReady() && host.status() == SessionStatus::Transitioning &&
              second.missionReady(), "rematch readiness failed to wait for native loading");
        waitFor(party, [&] { return both(SessionStatus::Running); }, "retained competitive clients did not resume");
        check(host.localSlot() == UnassignedSlot && first.localSlot() == firstSlot && second.localSlot() == secondSlot &&
              first.membership() == roster && host.bots() == bots && first.bots() == bots && second.teams() == teams &&
              first.lobbyPlayer(secondSlot).name == "Second", "roster, authority, names, bots or teams changed after rematch");
        auto events = host.takeEvents();
        check(std::none_of(events.begin(), events.end(), [](const Event& event) { return event.kind == EventKind::InputReceived; }) &&
              first.submitInput({1}), "old input survived or new input sequence could not begin");
        waitFor(party, [&]
        {
            const auto received = host.takeEvents();
            return std::any_of(received.begin(), received.end(), [firstSlot](const Event& event)
            { return event.kind == EventKind::InputReceived && event.slot == firstSlot && event.input.tick == 1; });
        }, "resumed authority did not accept its existing client's fresh gameplay input");
    }
}

void botSeatTest()
{
    const auto identity = fixtureIdentity();
    const Endpoint local{"127.0.0.1", 0};
    std::string error;
    LobbySettings settings;
    settings.mode = GameMode::TeamDeathmatch;
    settings.showPresentation = settings.allowRecovery = false;
    settings.deathmatch.fragLimit = 1;

    // Seven bots share the regular eight-player roster, but no transport
    // connects for them or sends a native readiness acknowledgement.
    Session solo;
    check(solo.hostLobby(local, identity, settings, "Host", "", error) && solo.setLobbyBots(3, 4) &&
          solo.membership() == 255 && solo.bots() == 254 && solo.canStartLobby() && solo.startLobby(),
          "one human could not open an eight-seat bot match");
    check(solo.missionReady() && solo.status() == SessionStatus::Running && solo.linkStats().empty() &&
          !solo.setLobbyBots(0, 0), "host-only readiness or bot transport ownership failed");

    settings.capacity = 4;
    settings.allowRunningJoins = true;
    Session host, guest;
    check(host.hostLobby(local, identity, settings, "Host", "", error) && host.setLobbyBots(1, 1),
          "could not set bots before a player joins");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    check(guest.joinLobby(endpoint, identity, "Guest", "", error), "could not join a named bot lobby");
    waitFor({&host, &guest}, [&] {
        return guest.localSlot() == 1 && guest.bots() == 12 && guest.lobbyPlayer(3).character == Character::Rebel &&
            guest.lobbyPlayer(2).character == Character::Stormtrooper;
    }, "named lobby lost bot slots or displaced the human guest");
    check(!guest.setLobbyBots(0, 0) && !host.setLobbyBots(0, 3) && host.setLobbyBots(0, 2),
          "invalid host capacity or guest bot management");
    waitFor({&host, &guest}, [&] {
        return guest.lobbyPlayer(3).character == Character::Stormtrooper &&
            guest.lobbyPlayer(3).team == Team::Imperials && guest.bots() == 12;
    }, "reassigning bot seats did not update the guest");
    settings.mission = 2;
    check(host.updateLobby(settings), "competitive map change refused active bot seats");
    waitFor({&host, &guest}, [&] {
        return guest.bots() == 12 && guest.membership() == 15 && guest.lobbySettings().mission == 2;
    }, "competitive map change lost the existing bots or players");

    settings.mission = 1;
    settings.competitiveCrouchAnimations = false;
    check(host.updateLobby(settings) && host.setLobbyBots(0, 2) && host.setLobbyBotModel(3, Character::Officer) &&
          !host.setLobbyBotModel(3, Character::Jan) && !guest.setLobbyBotModel(3, Character::Commando) && !host.canStartLobby(),
          "bot management skipped human lobby readiness");
    waitFor({&host, &guest}, [&] { return guest.bots() == 12 && guest.lobbySettings().mission == 1; },
            "could not restore the bot configuration");
    check(guest.setLobbyReady(true), "guest could not ready up");
    waitFor({&host, &guest}, [&] { return host.canStartLobby(); }, "ready human and bots could not start");
    check(host.startLobby() && host.missionReady() && host.status() == SessionStatus::Transitioning,
          "bots bypassed the human mission barrier");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Transitioning; },
            "guest did not enter native loading");
    check(guest.missionReady(), "guest could not confirm native loading");
    waitFor({&host, &guest}, [&] {
        return guest.status() == SessionStatus::Running && host.status() == SessionStatus::Running;
    }, "host and guest still waited for bot transports");
    check(host.linkStats().size() == 1 && !guest.lobbyPlayer(1).bot, "bot seats had real transports or consumed the human seat");
    check(!guest.lobbySettings().competitiveCrouchAnimations && guest.lobbyPlayer(3).character == Character::Officer,
          "the competitive visual setting or lobby bot model did not reach the active match");
    check(!guest.removeBot(3) && !host.removeBot(1) && !host.addBots(1, Team::Imperials, Character::Commando),
          "bot administration accepted a guest, removed a human or overfilled the roster");
    check(host.removeBot(3) && host.addBots(1, Team::Imperials, Character::Commando),
          "an active match could not remove and replace a bot with a new model");
    waitFor({&host, &guest}, [&] { return guest.bots() == 12 && guest.lobbyPlayer(3).character == Character::Commando; },
            "an active replacement bot did not reach the guest");
    check(host.status() == SessionStatus::Running && guest.status() == SessionStatus::Running,
          "bot replacement interrupted gameplay");

    Session pending;
    check(host.removeBot(3) && pending.joinLobby(endpoint, identity, "Pending", "", error,
          Character::Stormtrooper, UniformColor::Green, true), "could not reserve the bot seat for an incoming human");
    waitFor({&host, &guest, &pending}, [&] { return pending.choosingActiveAppearance(); },
            "incoming human did not reserve the vacant seat");
    check(pending.localSlot() == 3 && host.removePlayer(3) &&
          !host.addBots(1, Team::Imperials, Character::Commando), "bot consumed a seat while the pending kick was closing");
    waitFor({&host, &guest, &pending}, [&] { return !host.pendingAdmissionSlots() && pending.status() == SessionStatus::Failed; },
            "pending removal did not release the seat for a bot");
    check(host.addBots(1, Team::Imperials, Character::Commando), "completed removal left behind an occupied seat");
    Deathmatch team;
    team.begin(settings.deathmatch, host.teams());
    check(team.death(0, 3, host.membership()) && team.score().finished && team.score().frags[3] == 1 &&
          team.score().teamFrags[1] == 1 && (team.score().winners & (1 << 3)) &&
          host.publishDeathmatchScore(team.score()), "native bot slot could not contribute to a team result");
    waitFor({&host, &guest}, [&] {
        for (const auto& event : guest.takeEvents())
            if (event.kind == EventKind::DeathmatchScoreReceived && event.deathmatch.frags[3] == 1)
                return true;
        return false;
    }, "bot scores did not arrive at a remote human");
}

void automaticBotSeatTest()
{
    const auto identity = fixtureIdentity();
    std::string error;
    Session host, guest;
    check(host.host({"127.0.0.1", 0}, identity, 4, error) &&
          host.configureDeathmatch({1, 30}) && host.setLobbyBots(1, 1), "could not add bots to automated Deathmatch");
    check(guest.join({"127.0.0.1", host.boundPort()}, identity, error), "could not join automated bot match");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Lobby; },
            "automatic lobby did not admit human");
    check(!host.start(LastCampaignMission + 1) && host.start(LastCampaignMission) && host.missionReady(),
          "the last competitive campaign map could not start with bots");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Transitioning; },
            "automatic bot match did not enter loading");
    check(guest.bots() == 12 && guest.lobbyPlayer(2).character == Character::Stormtrooper &&
          guest.lobbyPlayer(3).character == Character::Rebel && guest.lobbyPlayer(3).team == Team::Auto &&
          guest.missionReady(), "automatic Start lost its bot identities");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Running; },
            "automatic lobby still waited for bot transport");
    PlayerState bot{};
    bot.slot = 3;
    bot.tick = 1;
    bot.sector = 1;
    bot.x = 23;
    bot.flags = Alive;
    bot.health = 100;
    check(host.publishPlayer(bot), "host could not publish a native bot slot's snapshot");
    waitFor({&host, &guest}, [&] {
        for (const auto& event : guest.takeEvents())
            if (event.kind == EventKind::PlayerReceived && event.player.slot == 3 && event.player.x == 23)
                return true;
        return false;
    }, "automatic bot slot's snapshot did not reach the guest");
}

void mixedUpperSeatTest()
{
    const auto identity = fixtureIdentity();
    LobbySettings settings;
    settings.capacity = MaxPlayers;
    settings.mode = GameMode::TeamDeathmatch;
    settings.showPresentation = settings.allowRecovery = false;
    settings.deathmatch.fragLimit = 1;
    Session host, guest;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, "Host", "", error) && host.setLobbyBots(15, 15) &&
          guest.joinLobby({"127.0.0.1", host.boundPort()}, identity, "Guest", "", error),
          "could not open the mixed 32-seat competitive lobby");
    const auto botMask = playersMask(MaxPlayers) & ~playersMask(2);
    const std::vector<Session*> party{&host, &guest};
    waitFor(party, [&] {
        return guest.membership() == playersMask(MaxPlayers) && guest.localSlot() == 1 && guest.bots() == botMask &&
            guest.lobbyPlayer(31).team == Team::Rebels && guest.lobbyPlayer(31).character == Character::Rebel &&
            guest.lobbyPlayer(8).team == Team::Imperials && guest.lobbyPlayer(8).character == Character::Stormtrooper;
    }, "the full mixed roster lost the team assignments or bot identities of upper seats");
    check(!host.setLobbyBots(16, 15) && !host.canStartLobby() && guest.setLobbyReady(true),
          "a bot could displace the human guest or bypass their lobby readiness");
    waitFor(party, [&] { return host.canStartLobby(); }, "human and bots never became ready");
    check(host.startLobby() && host.missionReady() && host.status() == SessionStatus::Transitioning,
          "the host did not wait for the guest to load");
    waitFor(party, [&] { return guest.status() == SessionStatus::Transitioning; }, "the guest never began loading");
    check(guest.bots() == botMask && guest.teams() == host.teams() && guest.missionReady(),
          "mixed match start lost bot bits or team assignments");
    waitFor(party, [&] { return host.status() == SessionStatus::Running && guest.status() == SessionStatus::Running; },
            "mixed match waited for nonexistent bot connections");
    check(host.linkStats().size() == 1 && !guest.lobbyPlayer(1).bot,
          "bots used client transports or displaced the human guest");

    Deathmatch score;
    score.begin(settings.deathmatch, host.teams());
    check(score.death(8, 31, host.membership()) && score.score().finished &&
          score.score().deaths[8] == 1 && score.score().frags[31] == 1 &&
          (score.score().winners & playerBit(31)) && !(score.score().winners & playerBit(8)) &&
          host.publishDeathmatchScore(score.score()), "an upper-seat bot's kill did not produce the correct result");
    waitFor(party, [&] {
        for (const auto& event : guest.takeEvents())
            if (event.kind == EventKind::DeathmatchScoreReceived)
                return Wire::encode(event.deathmatch) == Wire::encode(score.score());
        return false;
    }, "human client did not receive the upper-seat bot's result");
}

void teamMatchTest(GameMode mode)
{
    const auto identity = fixtureIdentity();
    LobbySettings settings;
    settings.capacity = 4;
    settings.mode = mode;
    settings.showPresentation = settings.allowRecovery = false;
    settings.competitiveFriendlyFire = true;
    Session host, guest, extra, fourth;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, identity, settings, "Host", "", error), "could not open team lobby");
    const Endpoint endpoint{"127.0.0.1", host.boundPort()};
    std::vector<Session*> party{&host, &guest, &extra, &fourth};
    for (std::uint8_t slot = 1; slot < settings.capacity; ++slot)
    {
        auto* peer = party[slot];
        check(peer->joinLobby(endpoint, identity, "Guest " + std::to_string(slot), "", error), "cannot join team lobby");
        waitFor(party, [&] { return peer->localSlot() == slot && peer->lobbyPlayer(slot).team != Team::Auto; },
                "automatic team assignment never arrived");
    }
    check(host.lobbyPlayer(0).team == Team::Rebels && host.lobbyPlayer(1).team == Team::Imperials &&
          host.lobbyPlayer(2).team == Team::Rebels && host.lobbyPlayer(3).team == Team::Imperials,
          "automatic team assignments did not balance");
    check(!host.setLobbyAppearance(Character::Kyle, UniformColor::Orange) &&
          host.setLobbyAppearance(Character::Jan, UniformColor::Green) && !guest.setLobbyCharacter(Character::Kyle) &&
          !guest.setLobbyCharacter(Character::Jan) && guest.setLobbyCharacter(Character::Officer) &&
          extra.setLobbyAppearance(Character::Jan, UniformColor::Green) && extra.setLobbyTeam(Team::Imperials),
          "team appearance validation failed");
    waitFor(party, [&] { return host.lobbyPlayer(2).team == Team::Imperials &&
        host.lobbyPlayer(2).character == Character::Auto && fourth.lobbyPlayer(1).character == Character::Officer; },
        "team switch did not clear the old faction choice or propagate the valid choice");
    check(extra.setLobbyCharacter(Character::Commando) && fourth.setLobbyCharacter(Character::Stormtrooper),
          "Imperial variants could not be chosen");
    for (std::uint8_t slot = 1; slot < settings.capacity; ++slot)
        check(party[slot]->setLobbyReady(true), "could not ready team player");
    waitFor(party, [&] { return host.canStartLobby(); }, "1v3 teams could not start");
    check(host.startLobby(), "cannot start Team Deathmatch");
    waitFor(party, [&] {
        return std::all_of(party.begin(), party.end(), [&](Session* peer) {
            return peer->status() == SessionStatus::Transitioning && peer->teams() == host.teams() &&
                peer->lobbySettings().competitiveFriendlyFire && !peer->lobbySettings().friendlyFire &&
                peer->lobbyPlayer(0).character == Character::Jan &&
                peer->lobbyPlayer(1).character == Character::Officer &&
                peer->lobbyPlayer(2).character == Character::Commando &&
                peer->lobbyPlayer(3).character == Character::Stormtrooper;
        });
    }, "team configuration and separate damage rules were not synchronized");
    for (auto* peer : party)
        check(peer->missionReady(), "cannot start native team play");
    waitFor(party, [&] {
        return std::all_of(party.begin(), party.end(), [](Session* peer) { return peer->status() == SessionStatus::Running; });
    }, "team play did not leave the native barrier");

    const bool capture = mode == GameMode::CaptureThePlans;
    Deathmatch score;
    score.begin({2, 30}, host.teams(), capture);
    if (capture)
    {
        NeutralPlans plans;
        plans.begin(5);
        check(plans.take(0) && !plans.take(3) && !plans.deliver(3) && plans.drop(0, 10) &&
              plans.status().phase == PlansPhase::Dropped && plans.status().secondsToReturn == 5,
              "neutral plans were duplicated or dropped by the wrong player");
        check(!plans.time(14) && plans.time(15) && plans.status().phase == PlansPhase::Central,
              "dropped plans did not return at the configured timeout");
        check(plans.take(3) && plans.deliver(3) && plans.status().phase == PlansPhase::Central &&
              score.death(0, 1, 15) && score.score().teamFrags[1] == 0 &&
              score.delivery(Team::Imperials, 15) && score.delivery(Team::Imperials, 15) &&
              score.score().finished && !score.delivery(Team::Imperials, 15) && score.score().winners == 14,
              "capture scoring used kills or accepted duplicate deliveries");
        auto final = score.score();
        final.plans = plans.status();
        check(host.publishDeathmatchScore(final), "cannot publish final Capture the Plans score");
    }
    else
    {
        check(score.death(2, 1, 15) && score.score().frags[1] == -1 && score.score().teamFrags[1] == -1,
              "team kill did not penalize the killer and team");
        check(score.death(1, 0, 15) && score.death(3, 0, 15) && score.score().finished &&
              score.score().teamFrags[0] == 2 && score.score().winners == 1 && host.publishDeathmatchScore(score.score()),
              "team frag limit did not finish with the correct winning team");
    }
    waitFor(party, [&] {
        for (const auto& event : guest.takeEvents())
            if (event.kind == EventKind::DeathmatchScoreReceived && event.deathmatch.finished &&
                event.deathmatch.teamFrags == score.score().teamFrags)
                return true;
        return false;
    }, "team totals did not reach the guest");
}

void lanDiscoveryTest()
{
    Session host, guest;
    LanBrowser browser;
    LobbySettings settings;
    settings.serverName = "Local private match";
    settings.capacity = 3;
    std::string error;
    check(host.hostLobby({"127.0.0.1", 0}, fixtureIdentity(), settings, "Host", "fixture", error), "could not host LAN test");
    const auto checkHidden = [&] {
        check(browser.refresh(error, true), "could not refresh the local LAN browser");
        waitFor({&host}, [&] { browser.poll(); return !browser.scanning(); }, "LAN scan did not finish");
        check(browser.offers().empty(), "a session was advertised without permission");
    };
    checkHidden();
    check(host.setLanAdvertised(true, error) && browser.refresh(error, true), "could not enable opt-in discovery");
    waitFor({&host}, [&] { browser.poll(); return !browser.offers().empty(); }, "opt-in host did not advertise");
    auto offer = browser.offers().front();
    check(offer.endpoint.port == host.boundPort() && offer.password && !offer.running &&
          offer.serverName == settings.serverName && offer.players == 1 && offer.capacity == 3,
          "the LAN offer did not show the running lobby's metadata");
    check(guest.joinLobby(offer.endpoint, fixtureIdentity(), "Guest", "fixture", error), "could not use discovered endpoint");
    waitFor({&host, &guest}, [&] { return guest.status() == SessionStatus::Lobby; }, "normal authentication failed after discovery");
    check(host.setLanAdvertised(false, error), "could not turn off the LAN offer");
    checkHidden();
    check(guest.status() == SessionStatus::Lobby && host.membership() == 3, "disabling discovery interrupted TCP admission");
}

int main(int argc, char** argv)
{
    try
    {
        if (argc == 3 && std::string(argv[1]) == "--lobby")
        {
            manualLobbyTest(argv[2]);
            std::cout << "Manual lobby on " << argv[2] << ": password, named roster, readiness, live settings and load barrier passed.\n";
        }
        else if (argc == 3 && std::string(argv[1]) == "--host-probe")
            processProbe(true, probePort(argv[2]));
        else if (argc == 3 && std::string(argv[1]) == "--join-probe")
            processProbe(false, probePort(argv[2]));
        else if (argc == 3 && std::string(argv[1]) == "--host-retry-probe")
            processRetryProbe(true, probePort(argv[2]), false);
        else if (argc == 3 && std::string(argv[1]) == "--host-dedicated-retry-probe")
            processRetryProbe(true, probePort(argv[2]), true);
        else if (argc == 3 && std::string(argv[1]) == "--join-retry-probe")
            processRetryProbe(false, probePort(argv[2]), false);
        else if (argc == 3 && std::string(argv[1]) == "--host-lan-probe")
            processProbe(true, probePort(argv[2]), true);
        else if (argc == 3 && std::string(argv[1]) == "--join-lan-probe")
            processProbe(false, probePort(argv[2]), true);
        else
        {
            check(argc == 1, "expected no arguments or --host-probe PORT / --join-probe PORT");
            protocolTest();
            competitiveProtocolTest();
            std::cout << "Protocol: wire encoding, range checks, incomplete frames and malformed frame rejection passed.\n";
            lifecycleTest();
            std::cout << "Loopback: matching data, selected mission, sequenced input, state updates and disconnect passed.\n";
            privateFeedbackTest();
            std::cout << "Feedback: pickup and firing notices reach only the owner. Positional firing cue excludes the owner.\n";
            campaignTransitionTest();
            std::cout << "Campaign: generation boundary, stale packet disposal, load barrier and surviving peer continuity passed.\n";
            campaignRetryTest(false);
            campaignRetryTest(true);
            std::cout << "Retry: lobby rules, authority, generation barrier, voluntary distinction and reconnect passed on both hosts.\n";
            administrationTest(false);
            administrationTest(true);
            std::cout << "Administration: local command validation, active/pending/reserved removal, protected ticket revocation and continuity passed on both hosts.\n";
            campaignPresentationTest();
            std::cout << "Presentation: host progression, viewer barrier, heartbeats, difficulty and finale passed.\n";
            dedicatedBriefingTest();
            std::cout << "Dedicated briefings: human majority, late admission, viewer and load barriers, transition and finale passed.\n";
            manualLobbyTest("127.0.0.1");
            std::cout << "Manual lobby: password proof, version and data mismatch, unique names, ping, configuration and ready checks passed.\n";
            skipVotingTest(2);
            skipVotingTest(8);
            std::cout << "Skip voting: two and eight seats, duplicate votes, departed viewer, film reset, host advance and load barrier passed.\n";
            reconnectTest();
            std::cout << "Reconnect: credential, same-slot restoration, bounded mission catch-up, and fresh input passed.\n";
            reconnectWhileOldSocketIsSilentTest();
            std::cout << "Named reconnect: silent old transport timed out, ordinary duplicate was rejected, and the saved seat recovered.\n";
            reconnectPolicyTest();
            for (const auto mode : {GameMode::Deathmatch, GameMode::TeamDeathmatch, GameMode::CaptureThePlans})
                competitiveOrdinaryJoinTest(mode);
            std::cout << "Competitive admission: stale ticket fallback, password, duplicate name, open rematch and explicit closed policy passed.\n";
            std::cout << "Reconnect policy: expired reservation and changed mission reported separately.\n";
            for (const auto count : {2, 4, 8}) checkpointPartyReconnectTest(count);
            checkpointPartyReconnectTest(2, true);
            std::cout << "Checkpoint rejoin: protected mixed appearances, duplicate Jan, original seats and world barrier passed at 2, 4 and 8 players.\n";
            missionRestoreBarrierTest();
            std::cout << "Mission restoration: authoritative seed reached both guests before gameplay.\n";
            attemptSeatReservationTest();
            activeAdmissionTest();
            competitiveAdmissionTest();
            std::cout << "Active admission: password, pending capacity, queued Jan and colors, and existing world state passed.\n";
            for (const auto count : {2, 4, 8, 12, 16, 24, 32}) deathmatchTest(count);
            std::cout << "Deathmatch: 2, 4, 8, 12, 16, 24 and 32 loopback seats, upper-seat input and snapshots, scores and seat reuse passed.\n";
            dedicatedSeatTest(GameMode::Campaign, MaxCampaignPlayers);
            dedicatedSeatTest(GameMode::Deathmatch, MaxPlayers);
            for (const auto mode : {GameMode::Deathmatch, GameMode::TeamDeathmatch, GameMode::CaptureThePlans})
                dedicatedCompetitiveRematchTest(mode);
            std::cout << "Dedicated rematches: retained mixed rosters, same and changed maps, load barriers, and stale traffic passed.\n";
            botSeatTest();
            automaticBotSeatTest();
            mixedUpperSeatTest();
            std::cout << "Bot seats: host-only 8-seat and mixed 32-seat loads, team assignment, identities, snapshots and scores passed.\n";
            teamMatchTest(GameMode::TeamDeathmatch);
            teamMatchTest(GameMode::CaptureThePlans);
            std::cout << "Team Deathmatch: automatic assignment, 1v3 selection, separate friendly fire and shared team scores passed.\n";
            std::cout << "Capture the Plans: single carrier, drop, timed return, independent deliveries and shared result passed.\n";
            worldStateTest();
            std::cout << "World: native vertex, wall-link and surface payloads, validation and host authority passed.\n";
            objectStateTest();
            std::cout << "Objects: native resources, transforms and authoritative create, hide, update and removal passed.\n";
            capacityTest();
            std::cout << "Campaign capacity: eight distinct slots admitted, nine-seat lobby and ninth connection rejected, freed seat reused.\n";
            lanDiscoveryTest();
            std::cout << "LAN discovery: opt-in advertising, password metadata, normal admission and opt-out passed.\n";
            timeoutTest();
            slowMissionLoadTest();
            std::cout << "Heartbeat: active peers and slow mission loads survived, silent gameplay peers timed out.\n";
        }
    }
    catch (const std::exception& exception)
    {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
