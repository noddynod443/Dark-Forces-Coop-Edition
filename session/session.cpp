#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#include <istream>
#include <iphlpapi.h>

#include "session.h"
#include "wire.h"

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstring>
#include <map>
#include <optional>
#include <utility>

#ifdef _MSC_VER
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "iphlpapi.lib")
#endif

namespace TFE_Coop
{
namespace
{
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using Wire::Bytes;
using Wire::Frame;
using Wire::Message;

constexpr std::size_t MaxQueueBytes = 32 * 1024;
constexpr std::size_t SnapshotQueueTarget = 8 * 1024;
constexpr std::size_t MaxDeferredState = 1024;
constexpr std::size_t MaxQueuedEvents = 1024;
constexpr std::size_t MaxQueuedWorldRecords = 8192;
constexpr unsigned IoBudget = 4;
constexpr auto MissionReadyTimeout = std::chrono::seconds(30);
constexpr auto ActiveAppearanceTimeout = std::chrono::minutes(2);
constexpr auto ReconnectInterval = std::chrono::milliseconds(500);
constexpr std::uint16_t DiscoveryPort = 23416;
constexpr std::uint8_t DiscoveryFormat = 1;
constexpr std::size_t DiscoveryQuerySize = 64;
constexpr std::array<std::uint8_t, 4> DiscoveryQuery{'T', 'F', 'L', 'Q'};
constexpr std::array<std::uint8_t, 4> DiscoveryOffer{'T', 'F', 'L', 'A'};
constexpr std::size_t MaxReconnectRecords = 32768;
using Credential = std::array<std::uint8_t, 16>;
using PasswordKey = std::array<std::uint8_t, 32>;
constexpr ULONG PasswordWorkFactor = 120000;
constexpr std::uint16_t UnknownPing = 0xffff;
static_assert(38 + MaxPlayerName + 1 <= Wire::MaxPayload, "named greeting must fit a wire frame");

bool nameValid(const std::string& value, std::size_t limit)
{
    return !value.empty() && value.size() <= limit && value.front() != ' ' && value.back() != ' ' &&
        std::all_of(value.begin(), value.end(), [](unsigned char byte) { return byte >= ' ' && byte <= '~'; });
}

bool sameName(const std::string& left, const std::string& right)
{
    const auto fold = [](char letter) { return letter >= 'A' && letter <= 'Z' ? letter + ('a' - 'A') : letter; };
    return std::equal(left.begin(), left.end(), right.begin(), right.end(),
                     [&](char a, char b) { return fold(a) == fold(b); });
}

constexpr std::uint8_t maxLobbyCapacity(GameMode mode)
{
    return competitive(mode) ? MaxPlayers : MaxCampaignPlayers;
}

std::uint8_t ruleBits(const LobbySettings& settings)
{
    return std::uint8_t((settings.lives == LivesMode::ThreeLives ? 1 : 0) |
        (settings.deathRespawn == DeathRespawn::MissionStart ? 2 : 0) |
        (settings.randomizeSecurityCodes ? 4 : 0) |
        (!settings.enemyFriendlyFire ? 8 : 0));
}

void readRules(LobbySettings& settings, std::uint8_t bits)
{
    settings.lives = (bits & 1) ? LivesMode::ThreeLives : LivesMode::Unlimited;
    settings.deathRespawn = (bits & 2) ? DeathRespawn::MissionStart : DeathRespawn::NearestLivingTeammate;
    settings.randomizeSecurityCodes = (bits & 4) != 0;
    settings.enemyFriendlyFire = (bits & 8) == 0;
}

std::uint8_t competitiveOptions(const LobbySettings& settings)
{
    if (!competitive(settings.mode))
        return 0;
    return std::uint8_t((settings.competitiveFriendlyFire ? 1 : 0) | (!settings.competitiveCrouchAnimations ? 2 : 0));
}

void readCompetitiveOptions(LobbySettings& settings, std::uint8_t options)
{
    settings.competitiveFriendlyFire = (options & 1) != 0;
    settings.competitiveCrouchAnimations = (options & 2) == 0;
}

std::uint8_t nextGeneration(std::uint8_t value)
{
    return value == 255 ? 1 : std::uint8_t(value + 1);
}

bool earlierGeneration(std::uint8_t published, std::uint8_t current)
{
    if (!published || !current)
        return false;
    const auto distance = (int(current) + 255 - int(published)) % 255;
    return distance > 0 && distance <= 127;
}

bool lobbyValid(const LobbySettings& settings)
{
    return settings.mission && settings.mission <= LastCampaignMission && settings.difficulty <= 2 &&
        settings.capacity >= 2 && settings.capacity <= maxLobbyCapacity(settings.mode) &&
        settings.resourceMode <= ResourceMode::Respawning && settings.lives <= LivesMode::ThreeLives &&
        settings.deathRespawn <= DeathRespawn::MissionStart &&
        nameValid(settings.serverName, MaxServerName) && validDeathmatch(settings.deathmatch) &&
        (settings.mode == GameMode::Campaign || (competitive(settings.mode) &&
            (settings.mode != GameMode::CaptureThePlans || settings.mission <= 2) &&
            !settings.showPresentation && !settings.allowCheats &&
            !settings.allowRecovery && !ruleBits(settings)));
}

constexpr bool botsAllowed(GameMode mode, std::uint8_t mission)
{
    if (mode == GameMode::CaptureThePlans)
        return mission == 1 || mission == 2;
    return mission >= 1 && mission <= LastCampaignMission &&
        (mode == GameMode::Deathmatch || mode == GameMode::TeamDeathmatch);
}

bool passwordKey(const std::string& password, Credential salt, PasswordKey& derived)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0)
        return false;
    const auto result = BCryptDeriveKeyPBKDF2(algorithm, reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())),
        static_cast<ULONG>(password.size()), salt.data(), static_cast<ULONG>(salt.size()),
        PasswordWorkFactor, derived.data(), static_cast<ULONG>(derived.size()), 0);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return result == 0;
}

bool passwordProof(PasswordKey& key, const Credential& challenge, const Bytes& compatibility,
                   const std::string& playerName, PasswordKey& proof)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0)
        return false;
    BCRYPT_HASH_HANDLE hash = nullptr;
    Bytes transcript{'T', 'F', 'E', '-', 'l', 'o', 'b', 'b', 'y'};
    transcript.insert(transcript.end(), challenge.begin(), challenge.end());
    transcript.insert(transcript.end(), compatibility.begin(), compatibility.end());
    transcript.insert(transcript.end(), playerName.begin(), playerName.end());
    const auto success = BCryptCreateHash(algorithm, &hash, nullptr, 0, key.data(), static_cast<ULONG>(key.size()), 0) == 0 &&
        BCryptHashData(hash, transcript.data(), static_cast<ULONG>(transcript.size()), 0) == 0 &&
        BCryptFinishHash(hash, proof.data(), static_cast<ULONG>(proof.size()), 0) == 0;
    if (hash)
        BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return success;
}

bool issueCredential(Credential& credential)
{
    return BCryptGenRandom(nullptr, credential.data(), static_cast<ULONG>(credential.size()),
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

template<std::size_t Size>
bool matchesCredential(const std::array<std::uint8_t, Size>& expected, Bytes::const_iterator actual)
{
    unsigned difference = 0;
    for (const auto byte : expected)
        difference |= byte ^ *actual++;
    return difference == 0;
}

void closeSocket(SOCKET socket)
{
    if (socket != INVALID_SOCKET)
        closesocket(socket);
}

struct Socket
{
    SOCKET value = INVALID_SOCKET;

    Socket() = default;
    explicit Socket(SOCKET socket) : value(socket) {}
    ~Socket() { closeSocket(value); }
    Socket(Socket&& other) noexcept : value(std::exchange(other.value, INVALID_SOCKET)) {}
    Socket& operator=(Socket&& other) noexcept
    {
        if (this != &other)
        {
            closeSocket(value);
            value = std::exchange(other.value, INVALID_SOCKET);
        }
        return *this;
    }
    explicit operator bool() const { return value != INVALID_SOCKET; }
};

struct Connection
{
    explicit Connection(Socket socket, Time now, SessionStats& counters)
        : handle(std::move(socket)), stats(&counters), created(now), rx(now), tx(now) {}

    Socket handle;
    SessionStats* stats;
    std::uint8_t slot = UnassignedSlot;
    DisconnectReason dropped = DisconnectReason::None;
    bool closing = false;
    bool voluntary = false;
    bool removed = false;
    bool waitingForRejoinLoad = false;
    bool pendingJoin = false;
    bool pendingCompetitiveReturn = false;
    bool admissionCharacterPending = false;
    bool queuedJoin = false;
    Time admissionDeadline{};
    const char* failedOperation = nullptr;
    int socketError = 0;
    std::uint32_t lastReceivedInputAck = 0;
    std::optional<std::uint32_t> lastInput;
    std::optional<std::uint64_t> syncAfter;
    std::optional<Credential> challenge;
    std::string requestedName;
    std::optional<Time> pingSent;
    Time pingDue{};
    NetworkTiming timing;
    LinkStats link;
    std::uint64_t pingWriteBoundary = 0;
    int currentPingQueueMs = -1;
    std::array<int, 8> roundTrips{};
    unsigned roundTripCount = 0;
    unsigned nextRoundTrip = 0;
    std::array<Bytes, MaxPlayers> deferredPlayers;
    // Only absolute live state may wait here. The TCP FIFO holds all ordered events.
    std::map<std::uint64_t, Bytes> deferredState;
    std::uint64_t deferredCursor = 0;
    Bytes input;
    Bytes output;
    std::size_t sent = 0;
    Time created;
    Time rx;
    Time tx;
};

TransportDiagnosticSink transportSink = nullptr;

void markFailure(Connection& connection, const char* operation, DisconnectReason reason, int code = 0)
{
    if (connection.dropped != DisconnectReason::None)
        return;
    connection.failedOperation = operation;
    connection.socketError = code;
    connection.dropped = reason;
}

bool nonblocking(const Socket& socket)
{
    unsigned long enabled = 1;
    return ioctlsocket(socket.value, FIONBIO, &enabled) == 0;
}

struct LocalLink
{
    std::uint32_t address;
    std::uint32_t mask;
};

std::vector<LocalLink> localLinks(bool loopbackOnly = false)
{
    std::vector<LocalLink> links{{0x7f000001u, 0xff000000u}};
    if (loopbackOnly)
        return links;
    ULONG length = 15000;
    std::vector<std::max_align_t> storage((length + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
    constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    auto result = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &length);
    if (result == ERROR_BUFFER_OVERFLOW && length <= 1024 * 1024)
    {
        storage.resize((length + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
        result = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &length);
    }
    if (result != NO_ERROR)
        return links;
    for (auto* adapter = adapters; adapter; adapter = adapter->Next)
    {
        if (adapter->OperStatus != IfOperStatusUp)
            continue;
        for (auto* address = adapter->FirstUnicastAddress; address; address = address->Next)
        {
            if (!address->Address.lpSockaddr || address->Address.iSockaddrLength < int(sizeof(sockaddr_in)) ||
                address->Address.lpSockaddr->sa_family != AF_INET || !address->OnLinkPrefixLength ||
                address->OnLinkPrefixLength > 32)
                continue;
            const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(address->Address.lpSockaddr);
            const auto host = ntohl(ipv4->sin_addr.s_addr);
            if (host && (host >> 24) != 127)
                links.push_back({host, 0xffffffffu << (32 - address->OnLinkPrefixLength)});
        }
    }
    return links;
}

bool onLocalLink(const sockaddr_in& remote, const std::vector<LocalLink>& links, std::uint32_t bound = 0)
{
    const auto address = ntohl(remote.sin_addr.s_addr);
    return address && (address >> 28) < 14 && std::any_of(links.begin(), links.end(), [&](const LocalLink& link) {
        return (!bound || link.address == bound || ((bound >> 24) == 127 && (link.address >> 24) == 127)) &&
            (address & link.mask) == (link.address & link.mask);
    });
}

void discoveryAddress(sockaddr_in& destination, std::uint32_t hostAddress, std::uint16_t port)
{
    destination = {};
    destination.sin_family = AF_INET;
    destination.sin_addr.s_addr = htonl(hostAddress);
    destination.sin_port = htons(port);
}

void setNoDelay(const Socket& socket)
{
    const int enabled = 1;
    setsockopt(socket.value, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&enabled), sizeof(enabled));
}

bool makeAddress(const Endpoint& endpoint, sockaddr_in& address, bool allowWildcard)
{
    address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(endpoint.port);
    if (endpoint.address.find('\0') != std::string::npos ||
        InetPtonA(AF_INET, endpoint.address.c_str(), &address.sin_addr) != 1)
        return false;
    const auto host = ntohl(address.sin_addr.s_addr);
    const auto first = host >> 24;
    return (allowWildcard && host == INADDR_ANY) || (first != 0 && first < 224);
}

bool queueFrame(Connection& connection, Message message, const Bytes& encoded)
{
    if (connection.dropped != DisconnectReason::None)
        return false;
    if (connection.output.size() - connection.sent + encoded.size() > MaxQueueBytes)
    {
        ++connection.stats->queueOverflows;
        markFailure(connection, "send-queue", DisconnectReason::TransportError);
        return false;
    }
    if (connection.sent)
    {
        connection.output.erase(connection.output.begin(), connection.output.begin() + connection.sent);
        connection.sent = 0;
    }
    connection.output.insert(connection.output.end(), encoded.begin(), encoded.end());
    auto& stats = *connection.stats;
    connection.link.peakQueuedBytes = std::max(connection.link.peakQueuedBytes, connection.output.size());
    stats.peakQueuedBytes = std::max(stats.peakQueuedBytes, std::uint64_t(connection.output.size()));
    stats.playerPackets += message == Message::Player;
    stats.worldPackets += message == Message::World || message == Message::Sector;
    stats.objectPackets += message == Message::Object;
    return true;
}

bool queueLatest(Connection& connection, Message message, const Bytes& encoded,
                 std::uint64_t key, bool replaceable)
{
    auto pending = connection.deferredState.find(key);
    if (replaceable && !connection.syncAfter && !connection.waitingForRejoinLoad &&
        (pending != connection.deferredState.end() ||
         (connection.output.size() - connection.sent >= SnapshotQueueTarget &&
          connection.deferredState.size() < MaxDeferredState)))
    {
        if (pending == connection.deferredState.end())
            connection.deferredState.emplace(key, encoded);
        else
        {
            pending->second = encoded;
            ++connection.stats->supersededSnapshots;
        }
        return true;
    }
    // A newer reliable record for this identity supersedes any unsent pose.
    if (pending != connection.deferredState.end())
    {
        connection.deferredState.erase(pending);
        ++connection.stats->supersededSnapshots;
    }
    return queueFrame(connection, message, encoded);
}

bool queue(Connection& connection, Message message, const Bytes& body = {}, std::uint8_t mission = 0)
{
    return connection.dropped == DisconnectReason::None &&
        queueFrame(connection, message, Wire::frame(message, body, mission));
}

void flush(Connection& connection, Time now)
{
    if (connection.dropped != DisconnectReason::None)
        return;
    for (unsigned iteration = 0; iteration < IoBudget && connection.sent < connection.output.size(); ++iteration)
    {
        const auto remaining = static_cast<int>(connection.output.size() - connection.sent);
        const auto data = reinterpret_cast<const char*>(connection.output.data() + connection.sent);
        const int sent = send(connection.handle.value, data, remaining, 0);
        if (sent <= 0)
        {
            const int code = sent < 0 ? WSAGetLastError() : 0;
            if (code != WSAEWOULDBLOCK)
                markFailure(connection, "send", DisconnectReason::TransportError, code);
            else
                ++connection.link.blockedWrites;
            return;
        }
        connection.sent += static_cast<std::size_t>(sent);
        connection.stats->sentBytes += sent;
        connection.link.sentBytes += sent;
        if (connection.pingWriteBoundary && connection.link.sentBytes >= connection.pingWriteBoundary)
        {
            connection.currentPingQueueMs = int(std::chrono::duration_cast<std::chrono::milliseconds>(
                now - *connection.pingSent).count());
            connection.pingWriteBoundary = 0;
        }
        connection.tx = now;
    }
    if (connection.sent == connection.output.size())
    {
        connection.output.clear();
        connection.sent = 0;
    }
}

template<typename Handler>
void receive(Connection& connection, Time now, Handler&& onPacket)
{
    if (connection.closing || connection.dropped != DisconnectReason::None)
        return;
    for (unsigned iteration = 0; iteration < IoBudget; ++iteration)
    {
        std::uint8_t buffer[4096];
        const int received = recv(connection.handle.value, reinterpret_cast<char*>(buffer), sizeof(buffer), 0);
        if (received == 0)
        {
            markFailure(connection, "receive-fin", DisconnectReason::PeerClosed);
            return;
        }
        if (received < 0)
        {
            const int code = WSAGetLastError();
            if (code != WSAEWOULDBLOCK)
                markFailure(connection, "receive",
                            code == WSAECONNRESET ? DisconnectReason::PeerClosed : DisconnectReason::TransportError, code);
            return;
        }

        connection.stats->receivedBytes += received;
        connection.link.receivedBytes += received;
        connection.input.insert(connection.input.end(), buffer, buffer + received);
        std::size_t offset = 0;
        Frame packet{};
        while (true)
        {
            const auto result = Wire::nextFrame(connection.input, offset, packet);
            if (result == Wire::FrameResult::Pending)
                break;
            if (result == Wire::FrameResult::Invalid || !onPacket(connection, packet))
            {
                connection.dropped = DisconnectReason::ProtocolError;
                return;
            }
            connection.rx = now;
            if (connection.closing || connection.dropped != DisconnectReason::None)
                return;
        }
        connection.input.erase(connection.input.begin(), connection.input.begin() + offset);
    }
}

bool connected(const Connection& connection, int& code, const char*& operation)
{
    fd_set writing, errors;
    FD_ZERO(&writing);
    FD_ZERO(&errors);
    FD_SET(connection.handle.value, &writing);
    FD_SET(connection.handle.value, &errors);
    timeval timeout{};
    const auto ready = select(0, nullptr, &writing, &errors, &timeout);
    if (ready == SOCKET_ERROR)
    {
        code = WSAGetLastError();
        operation = "connect-poll";
        return false;
    }
    if (ready == 0)
        return false;
    int length = sizeof(code);
    if (getsockopt(connection.handle.value, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&code), &length) != 0)
    {
        code = WSAGetLastError();
        operation = "connect-getsockopt";
    }
    else
        operation = "connect-completion";
    return code == 0;
}

Bytes rosterMessage(PlayerMask roster)
{
    Wire::Writer data;
    data.u32(roster);
    return std::move(data.data);
}

bool advanceTick(std::optional<std::uint32_t>& previous, std::uint32_t tick)
{
    if (previous)
    {
        const std::uint32_t delta = tick - *previous;
        if (delta == 0 || delta >= 0x80000000u)
            return false;
    }
    previous = tick;
    return true;
}

bool skippable(Presentation step)
{
    return step != Presentation::None && step != Presentation::Launch && step != Presentation::Done;
}

bool validPresentationStep(SessionStatus status, Presentation previous, Presentation step)
{
    if (status == SessionStatus::Finishing)
    {
        return (previous == Presentation::None && step == Presentation::Debrief)
            || (previous == Presentation::Debrief && step == Presentation::Ending)
            || (previous == Presentation::Ending && step == Presentation::Done);
    }
    if (status != SessionStatus::Transitioning)
        return false;
    switch (previous)
    {
        case Presentation::None:
            return step == Presentation::Prologue || step == Presentation::Debrief || step == Presentation::Arrival;
        case Presentation::Prologue:
        case Presentation::Debrief:
            return step == Presentation::Arrival;
        case Presentation::Arrival:
            return step == Presentation::Briefing;
        case Presentation::Briefing:
            return step == Presentation::Launch;
        default:
            return false;
    }
}

bool validPresentationUpdate(SessionStatus status, Presentation current, Presentation step,
    std::uint16_t currentFilm, std::uint16_t film, bool dedicated)
{
    if (dedicated)
    {
        if (film)
            return false;
        if (status == SessionStatus::Finishing)
            return current == Presentation::None && step == Presentation::Done;
        return status == SessionStatus::Transitioning &&
            ((current == Presentation::None && step == Presentation::Briefing) ||
             (current == Presentation::Briefing && step == Presentation::Launch));
    }
    if (film && (!skippable(step) || step == Presentation::Briefing))
        return false;
    if (step == current)
        return film && film != currentFilm && skippable(step);
    return validPresentationStep(status, current, step);
}


bool joinRejected(DisconnectReason reason)
{
    switch (reason)
    {
        case DisconnectReason::Incompatible:
        case DisconnectReason::VersionMismatch:
        case DisconnectReason::Full:
        case DisconnectReason::AlreadyPlaying:
        case DisconnectReason::WrongPassword:
        case DisconnectReason::NameInUse:
        case DisconnectReason::LobbyRequired:
        case DisconnectReason::ReconnectExpired:
        case DisconnectReason::ReconnectRejected:
        case DisconnectReason::ReconnectMissionChanged:
        case DisconnectReason::CheckpointTicketRequired:
        case DisconnectReason::CooperativeIdentityRequired:
        case DisconnectReason::JoinGameRequired:
        case DisconnectReason::CampaignLoading:
        case DisconnectReason::JoinWorldUnavailable:
        case DisconnectReason::PlayerRemoved:
            return true;
        default:
            return false;
    }
}

bool disconnectPacket(Connection& connection, const Frame& packet)
{
    if (packet.body.size() != 1)
        return false;
    const auto reason = static_cast<DisconnectReason>(packet.body[0]);
    switch (packet.type)
    {
        case Message::Reject:
            if (!joinRejected(reason))
                return false;
            break;
        case Message::Leave:
            if (reason != DisconnectReason::HostStopped && reason != DisconnectReason::PeerClosed &&
                reason != DisconnectReason::PlayerRemoved)
                return false;
            connection.voluntary = true;
            break;
        default:
            return false;
    }
    connection.dropped = reason;
    return true;
}
}

bool archiveSha256(std::istream& input, std::array<std::uint8_t, 32>& digest)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        return false;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    std::array<char, 16384> bytes;
    while (ok && (input.read(bytes.data(), bytes.size()) || input.gcount()))
        ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(input.gcount()), 0) == 0;
    ok = ok && input.eof() && !input.bad() &&
        BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0;
    if (hash)
        BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

const char* describe(DisconnectReason reason)
{
    switch (reason)
    {
        case DisconnectReason::None: return "session active";
        case DisconnectReason::HostStopped: return "host stopped the session";
        case DisconnectReason::PeerClosed: return "network peer disconnected";
        case DisconnectReason::Timeout: return "network peer timed out";
        case DisconnectReason::ReconnectExpired: return "Your saved reservation has expired. Ask the host when the next lobby opens.";
        case DisconnectReason::ReconnectRejected: return "The server rejected this saved seat credential. Verify the host address and use the original game profile.";
        case DisconnectReason::ReconnectMissionChanged: return "This saved seat belongs to a different mission. Verify the active mission or checkpoint with the host.";
        case DisconnectReason::CheckpointTicketRequired: return "This checkpoint is restricted to its saved party. Join from the game profile that originally occupied the seat.";
        case DisconnectReason::CooperativeIdentityRequired: return "That name belongs to a reserved cooperative seat. Join from the game profile that originally occupied it.";
        case DisconnectReason::JoinGameRequired: return "This saved seat no longer applies. Use Join Game to request an ordinary seat.";
        case DisconnectReason::CampaignLoading: return "The server is changing missions or finishing a match. Try joining again once the next lobby or mission opens.";
        case DisconnectReason::JoinWorldUnavailable: return "The host could not prepare the current mission for a new player.";
        case DisconnectReason::ProtocolError: return "unexpected session message. Check that both players use the same Alpha build";
        case DisconnectReason::Incompatible: return "game data or the custom map version does not match the host";
        case DisconnectReason::Full: return "server is full";
        case DisconnectReason::AlreadyPlaying: return "The host disabled joining while a mission or match is in progress. Wait for the next lobby.";
        case DisconnectReason::TransportError: return "network transport error";
        case DisconnectReason::WrongPassword: return "Incorrect server password. Check the password with the host.";
        case DisconnectReason::VersionMismatch: return "The host uses a different multiplayer protocol. Update the host and client to the same build.";
        case DisconnectReason::NameInUse: return "That player name is in use by a connected or joining participant.";
        case DisconnectReason::LobbyRequired: return "host and join must both use the Multiplayer menu or both use development launchers";
        case DisconnectReason::HostUnavailable: return "Could not reach the host. Verify the address and port and check that the lobby is running.";
        case DisconnectReason::VoluntaryLeave: return "player left the session";
        case DisconnectReason::PlayerRemoved: return "You were removed by the server administrator.";
    }
    return "unknown network error";
}

struct Session::Impl
{
    explicit Impl(Timeouts timeouts) : limits(timeouts) {}
    ~Impl()
    {
        reset();
        if (winsock)
            WSACleanup();
    }

    bool configure(const Endpoint& endpoint, sockaddr_in& address, const Compatibility& compatible, std::string& error, bool allowWildcard = false)
    {
        if (status == SessionStatus::Connecting || status == SessionStatus::Lobby ||
            status == SessionStatus::Running || status == SessionStatus::Transitioning ||
            status == SessionStatus::Finishing || status == SessionStatus::Reconnecting || status == SessionStatus::Failing)
        {
            error = "Stop the current session before hosting or joining another one";
            return false;
        }
        reset();
        stats = {};
        events.clear();
        lastError.clear();
        if (!makeAddress(endpoint, address, allowWildcard))
            return fail(allowWildcard ? "Enter a valid IPv4 bind address such as 0.0.0.0 or 127.0.0.1." :
                "Enter a valid IPv4 host address such as 127.0.0.1.", error);
        if (limits.handshake.count() <= 0 || limits.heartbeat.count() <= 0 || limits.idle <= limits.heartbeat)
            return fail("Invalid session timeouts", error);
        if (!compatible.build || std::none_of(compatible.gameData.begin(), compatible.gameData.end(), [](auto byte) { return byte != 0; }))
            return fail("Protocol requires a build identifier and a game data fingerprint", error);
        if (!winsock)
        {
            WSADATA data{};
            const int code = WSAStartup(MAKEWORD(2, 2), &data);
            if (code != 0)
                return fail("Winsock startup failed (" + std::to_string(code) + ")", error);
            winsock = true;
        }
        customMap = compatible.build == CustomMapBuild;
        hello = Wire::hello(compatible);
        return true;
    }

    bool fail(std::string message, std::string& error)
    {
        status = SessionStatus::Failed;
        error = lastError = std::move(message);
        return false;
    }

    void reset()
    {
        listener = Socket{};
        discovery = Socket{};
        discoveryReply = Socket{};
        advertisedLinks.clear();
        boundAddress = 0;
        discoveryEpoch = {};
        discoveryReplies = 0;
        clients.clear();
        server.reset();
        status = SessionStatus::Stopped;
        host = dedicated = hostLoaded = false;
        connecting = false;
        slot = UnassignedSlot;
        roster = 0;
        capacity = 0;
        manual = false;
        preferredCharacter = Character::Auto;
        preferredUniform = UniformColor::Green;
        settings = {};
        lobbyRevision = 1;
        members.fill({});
        teamPattern.fill(Team::Auto);
        joinName.clear();
        clearJoinPassword();
        SecureZeroMemory(hostPasswordKey.data(), hostPasswordKey.size());
        passwordProtected = false;
        mission = generation = 0;
        freshMissionStart = repeatTransition = competitionFinished = false;
        ready = 0;
        difficulty = 1;
        showPresentation = false;
        presentation = Presentation::None;
        presented = 0;
        presentationSequence = 0;
        presentationFilm = 0;
        skipVotes = 0;
        port = 0;
        lastSent.reset();
        lastPlayers.fill(std::nullopt);
        worldEvents.clear();
        objectEvents.clear();
        history.clear();
        historyOverflow = false;
        credentials.fill({});
        reservedUntil.fill({});
        removedNames.clear();
        checkpointLobby = false;
        ownCredential.reset();
        remoteAddress = {};
        reconnectUntil = {};
        nextAttempt = {};
        restoreStaged = restoreSending = restoreReceiving = false;
        syncPending = false;
        rejoinLoading = pendingAdmission = waitingToJoin = chooseActiveAppearance = false;
        clearAppearanceSelection();
        interactiveRejoin = false;
        rejoinFailure = DisconnectReason::HostUnavailable;
    }

    void clearJoinPassword()
    {
        if (!joinPassword.empty())
            SecureZeroMemory(joinPassword.data(), joinPassword.size());
        joinPassword.clear();
    }

    void event(Event value)
    {
        if (events.size() == MaxQueuedEvents)
        {
            // Prefer lifecycle evidence when an engine consumer falls behind.
            const auto update = std::find_if(events.begin(), events.end(), [](const Event& queued)
            {
                return queued.kind == EventKind::InputReceived || queued.kind == EventKind::PlayerReceived;
            });
            if (update != events.end())
                events.erase(update);
            else if (value.kind == EventKind::InputReceived || value.kind == EventKind::PlayerReceived)
                return;
            else
                events.erase(events.begin());
        }
        events.push_back(value);
    }

    bool announce(Message message, const Bytes& body, std::uint8_t epoch = 0, std::uint8_t exceptSlot = UnassignedSlot,
                  std::optional<std::uint64_t> stateKey = {}, bool replaceable = false)
    {
        bool complete = true;
        Bytes framed;
        for (auto& client : clients)
        {
            if (client.slot != UnassignedSlot && client.slot != exceptSlot && !client.closing &&
                client.dropped == DisconnectReason::None && (!client.waitingForRejoinLoad || !epoch))
            {
                if (message == Message::Sound && (client.syncAfter || client.pendingJoin))
                    continue;
                if (message == Message::Roster && client.pendingJoin)
                    complete = queue(client, message, rosterMessage(roster | playerBit(client.slot))) && complete;
                else
                {
                    if (framed.empty())
                        framed = Wire::frame(message, body, epoch);
                    complete = (stateKey ? queueLatest(client, message, framed, *stateKey, replaceable) :
                        queueFrame(client, message, framed)) && complete;
                }
            }
        }
        return complete;
    }

    bool sendFeedback(std::uint8_t slot, Message message, const Bytes& body)
    {
        if (!host || status != SessionStatus::Running || (!dedicated && slot == 0) || slot >= MaxPlayers)
            return false;
        for (auto& client : clients)
        {
            if (client.slot == slot && !client.closing && client.dropped == DisconnectReason::None && !client.syncAfter && !client.waitingForRejoinLoad)
                return queue(client, message, body, generation);
        }
        return false;
    }

    bool publishRetainedState(Message message, std::uint64_t identity, Bytes body, bool replaceable = false)
    {
        const auto key = (std::uint64_t(message) << 56) | identity;
        const bool announced = announce(message, body, generation, UnassignedSlot, key, replaceable);
        if (!historyOverflow)
        {
            if (history.size() < MaxReconnectRecords || history.count(key))
                history.insert_or_assign(key, Frame{message, std::move(body)});
            else
                historyOverflow = true;
        }
        return announced;
    }

    void sendCatchup(Connection& client, bool initialRestore = false)
    {
        if (!client.syncAfter || client.dropped != DisconnectReason::None || client.closing)
            return;
        auto update = history.upper_bound(*client.syncAfter);
        // Leave space for live input responses and ordinary gameplay deltas.
        for (unsigned sent = 0; sent < 96 && update != history.end() &&
             client.output.size() - client.sent < MaxQueueBytes / 2; ++sent, ++update)
        {
            if (!queue(client, update->second.type, update->second.body, generation))
                return;
            client.syncAfter = update->first;
        }
        if (update != history.end() || (!initialRestore && !queue(client, Message::RejoinSynced, {generation})))
            return;
        client.syncAfter.reset();
        if (client.pendingJoin)
        {
            client.pendingJoin = false;
            roster |= playerBit(client.slot);
            announce(Message::Roster, rosterMessage(roster));
            if (manual || competitive(settings.mode))
                announce(Message::LobbyMember, lobbyMember(client.slot));
            if (client.pendingCompetitiveReturn)
                reservedUntil[client.slot] = {};
            event({client.pendingCompetitiveReturn ? EventKind::PeerReconnected : EventKind::PeerJoined, client.slot, mission});
            client.pendingCompetitiveReturn = false;
        }
    }

    bool canSelectAppearance() const
    {
        return status == SessionStatus::Running ||
            (status == SessionStatus::Transitioning && presentation == Presentation::Briefing);
    }

    bool setParticipantAppearance(std::uint8_t seat, bool opening, Character character, UniformColor uniform)
    {
        const auto bit = playerBit(seat);
        if (!canSelectAppearance() || !(roster & bit))
            return false;
        auto& member = members[seat];
        if (opening)
            appearanceSlots |= bit;
        else
        {
            if (!(appearanceSlots & bit) || !characterAllowed(character, settings.mode, member.team) ||
                !uniformAllowed(uniform, character, settings.mode))
                return false;
            if (member.character != character)
                member.assignedCharacter = Character::Auto;
            member.character = character;
            member.uniform = uniform;
            appearanceSlots &= ~bit;
            announce(Message::LobbyMember, lobbyMember(seat));
        }
        event({EventKind::AppearanceChanged, seat, mission});
        return true;
    }

    void clearAppearanceSelection()
    {
        appearanceSlots = 0;
        waitingForAppearance = false;
        difficultyVotes.fill(0);
    }

    void returnToLobbyState()
    {
        clearAppearanceSelection();
        status = SessionStatus::Lobby;
        mission = 0;
        ready = presented = 0;
        presentation = Presentation::None;
        presentationSequence = skipVotes = 0;
        presentationFilm = 0;
        freshMissionStart = repeatTransition = competitionFinished = hostLoaded = checkpointLobby = false;
        restoreStaged = restoreSending = restoreReceiving = false;
        rejoinLoading = syncPending = pendingAdmission = false;
        lastSent.reset();
        lastPlayers.fill(std::nullopt);
        worldEvents.clear();
        objectEvents.clear();
        history.clear();
        historyOverflow = false;
        events.clear();
        reservedUntil.fill({});
        for (std::uint8_t peer = 0; peer < capacity; ++peer)
        {
            if (!(roster & playerBit(peer)))
            {
                credentials[peer] = {};
                members[peer] = {};
            }
            else
                members[peer].ready = members[peer].bot || (!dedicated && peer == 0);
        }
        for (auto& client : clients)
        {
            client.lastInput.reset();
            client.syncAfter.reset();
            client.waitingForRejoinLoad = false;
            client.deferredPlayers = {};
            client.deferredState.clear();
            client.deferredCursor = 0;
        }
    }

    void beginTransition(std::uint8_t next, bool retry = false)
    {
        clearAppearanceSelection();
        if (host)
            removedNames.clear();
        status = SessionStatus::Transitioning;
        mission = next;
        generation = nextGeneration(generation);
        freshMissionStart = false;
        repeatTransition = retry;
        ready = 0;
        hostLoaded = false;
        presentation = Presentation::None;
        presented = 0;
        presentationSequence = 0;
        presentationFilm = 0;
        skipVotes = 0;
        transitionStart = Clock::now();
        lastSent.reset();
        lastPlayers.fill(std::nullopt);
        for (auto& client : clients)
        {
            client.lastInput.reset();
            client.syncAfter.reset();
            client.waitingForRejoinLoad = false;
            client.deferredPlayers = {};
            client.deferredState.clear();
            client.deferredCursor = 0;
        }
        worldEvents.clear();
        objectEvents.clear();
        history.clear();
        historyOverflow = false;
        restoreStaged = restoreSending = restoreReceiving = false;
        rejoinLoading = syncPending = false;
        competitionFinished = false;
        if (!retry && !competitive(settings.mode))
            reservedUntil.fill({});
        else if (retry)
        {
            for (auto& deadline : reservedUntil)
                if (deadline == Time::max())
                    deadline = transitionStart + limits.reconnect;
        }
        events.erase(std::remove_if(events.begin(), events.end(), [](const Event& event)
        {
            return event.kind >= EventKind::InputReceived;
        }), events.end());
        event({EventKind::MissionChanged, slot, mission});
    }

    void beginFailure()
    {
        clearAppearanceSelection();
        status = SessionStatus::Failing;
        skipVotes = 0;
        worldEvents.clear();
        objectEvents.clear();
        events.erase(std::remove_if(events.begin(), events.end(), [](const Event& event)
        {
            return event.kind >= EventKind::InputReceived;
        }), events.end());
        event({EventKind::MissionFailed, slot, mission});
    }

    void beginEnding()
    {
        clearAppearanceSelection();
        status = SessionStatus::Finishing;
        presentation = Presentation::None;
        presented = 0;
        presentationSequence = 0;
        presentationFilm = 0;
        skipVotes = 0;
        worldEvents.clear();
        objectEvents.clear();
        events.erase(std::remove_if(events.begin(), events.end(), [](const Event& event)
        {
            return event.kind >= EventKind::InputReceived;
        }), events.end());
    }

    void resumeWhenReady()
    {
        if (status == SessionStatus::Transitioning && hostLoaded && ((ready | botSlots()) & roster) == roster)
        {
            if (restoreStaged)
            {
                if (!restoreSending)
                {
                    for (auto& client : clients)
                    {
                        if (client.slot != UnassignedSlot && client.dropped == DisconnectReason::None &&
                            !client.closing && queue(client, Message::RestoreWorld, {generation}))
                            client.syncAfter = 0;
                    }
                    restoreSending = true;
                    return;
                }
                for (const auto& client : clients)
                    if (client.syncAfter && client.dropped == DisconnectReason::None && !client.closing)
                        return;
                // Ordinary reconnect sends the current poses separately.
                for (std::uint8_t player = 0; player < MaxPlayers; ++player)
                    history.erase((std::uint64_t(Message::Player) << 56) | player);
                restoreStaged = restoreSending = false;
            }
            announce(Message::Resume, {generation});
            status = SessionStatus::Running;
            repeatTransition = false;
            event({EventKind::MissionResumed, slot, mission});
        }
    }

    void reject(Connection& client, DisconnectReason reason)
    {
        queue(client, Message::Reject, {static_cast<std::uint8_t>(reason)});
        client.closing = true;
        event({EventKind::Rejected, UnassignedSlot, mission, reason});
    }

    bool rejoin(Connection& client, const Bytes& body)
    {
        if (body.size() != 4 + hello.size() + Credential{}.size() || body.back() > 1)
            return false;
        const auto claimed = body[0];
        constexpr auto versionBytes = 2;
        const bool competing = competitive(settings.mode);
        if (!std::equal(hello.begin(), hello.begin() + versionBytes, body.begin() + 2))
            reject(client, DisconnectReason::VersionMismatch);
        else if (!std::equal(hello.begin(), hello.end(), body.begin() + 2))
            reject(client, DisconnectReason::Incompatible);
        else if (status == SessionStatus::Lobby && !checkpointLobby)
            reject(client, DisconnectReason::JoinGameRequired);
        else if (competing && !settings.allowRunningJoins)
            reject(client, DisconnectReason::AlreadyPlaying);
        else if ((!dedicated && !claimed) || claimed >= capacity || credentials[claimed] == Credential{} ||
                 !matchesCredential(credentials[claimed], body.begin() + 2 + hello.size()))
            reject(client, competing ? DisconnectReason::JoinGameRequired : DisconnectReason::ReconnectRejected);
        else if (!competing && body[1] != (checkpointLobby ? settings.mission : mission))
            reject(client, DisconnectReason::ReconnectMissionChanged);
        else if (checkpointLobby && status == SessionStatus::Lobby)
        {
            if (!(roster & playerBit(claimed)) && body.back())
                welcome(client, claimed, members[claimed].name);
            else
                reject(client, DisconnectReason::ReconnectRejected);
        }
        else if (status == SessionStatus::Transitioning || status == SessionStatus::Failing ||
                 (competitive(settings.mode) && dedicated && competitionFinished))
        {
            queue(client, Message::RejoinWait);
            client.closing = true;
        }
        else if (status != SessionStatus::Running || (competing && competitionFinished))
            reject(client, DisconnectReason::CampaignLoading);
        else if (historyOverflow)
            reject(client, DisconnectReason::JoinWorldUnavailable);
        else if (!(roster & playerBit(claimed)) && reservedUntil[claimed] <= Clock::now())
            reject(client, competing ? DisconnectReason::JoinGameRequired : DisconnectReason::ReconnectExpired);
        else
            return rejoinRunning(client, claimed, body.back() != 0 || body[1] != mission || body[body.size() - 2] != generation);
        return true;
    }

    bool rejoinRunning(Connection& client, std::uint8_t claimed, bool load)
    {
        const bool occupied = (roster & playerBit(claimed)) != 0 ||
            std::any_of(clients.begin(), clients.end(), [claimed](const Connection& peer) {
                return peer.pendingJoin && peer.slot == claimed && !peer.closing && peer.dropped == DisconnectReason::None;
            });
        if (occupied)
        {
            // The new socket can arrive just before the host observes the old socket closing.
            queue(client, Message::RejoinWait);
            client.closing = true;
            return true;
        }
        client.slot = claimed;
        client.waitingForRejoinLoad = load;
        if (!load)
            client.syncAfter = 0;
        const auto visible = roster | playerBit(claimed);
        const bool competitiveReturn = competitive(settings.mode);
        client.pendingJoin = client.pendingCompetitiveReturn = competitiveReturn;
        if (competitiveReturn)
            client.admissionDeadline = Clock::now() + MissionReadyTimeout;
        queue(client, Message::Rejoined, attachedSession(claimed, visible, std::uint8_t(load)));
        sendAttachedMembers(client, visible);
        if (!competitiveReturn)
        {
            reservedUntil[claimed] = {};
            roster = visible;
            announce(Message::Roster, rosterMessage(roster));
            if (manual)
                announce(Message::LobbyMember, lobbyMember(claimed), 0, claimed);
            event({EventKind::PeerReconnected, claimed, mission});
        }
        return true;
    }

    Bytes attachedSession(std::uint8_t seat, PlayerMask visible, std::uint8_t stage) const
    {
        Wire::Writer header;
        header.u8(seat);
        header.u32(visible);
        header.u8(std::uint8_t(dedicated));
        header.u8(generation);
        header.u8(stage);
        const auto config = lobbyConfig(true);
        header.data.insert(header.data.end(), config.begin(), config.end());
        return std::move(header.data);
    }

    void sendAttachedMembers(Connection& client, PlayerMask visible)
    {
        if (!manual && !competitive(settings.mode))
            return;
        for (std::uint8_t peer = 0; peer < capacity; ++peer)
            if (visible & playerBit(peer))
                queue(client, Message::LobbyMember, lobbyMember(peer));
    }

    Bytes lobbyConfig(bool live = false) const
    {
        Wire::Writer data;
        data.u16(lobbyRevision);
        data.u8(live ? mission : settings.mission);
        data.u8(live ? difficulty : settings.difficulty);
        data.u8(settings.capacity);
        data.u8(static_cast<std::uint8_t>((settings.allowCheats ? 1 : 0) | (settings.friendlyFire ? 2 : 0) |
                                          ((live ? showPresentation : settings.showPresentation) ? 4 : 0) | (settings.allowRecovery ? 8 : 0) |
                                          (std::uint8_t(settings.resourceMode) << 4) | (settings.allowRunningJoins ? 64 : 0) |
                                          (checkpointLobby ? 128 : 0)));
        data.u8(std::uint8_t(settings.mode));
        data.u8(settings.deathmatch.fragLimit);
        data.u16(settings.deathmatch.seconds);
        data.u8(competitiveOptions(settings));
        data.u8(settings.deathmatch.plansReturnSeconds);
        data.u8(ruleBits(settings));
        data.data.insert(data.data.end(), settings.serverName.begin(), settings.serverName.end());
        return data.data;
    }

    bool readLobbyConfig(const Bytes& body, bool attaching = false)
    {
        if (body.size() <= 13 || body.size() > 13 + MaxServerName || body[10] > 3 || body[12] > 15)
            return false;
        Wire::Reader data(body);
        const auto revision = data.u16();
        LobbySettings next;
        next.mission = data.u8();
        next.difficulty = data.u8();
        next.capacity = data.u8();
        const auto flags = data.u8();
        next.allowCheats = (flags & 1) != 0;
        next.friendlyFire = (flags & 2) != 0;
        next.showPresentation = (flags & 4) != 0;
        next.allowRecovery = (flags & 8) != 0;
        next.resourceMode = static_cast<ResourceMode>((flags >> 4) & 3);
        next.allowRunningJoins = (flags & 64) != 0;
        next.mode = static_cast<GameMode>(data.u8());
        next.deathmatch.fragLimit = data.u8();
        next.deathmatch.seconds = data.u16();
        const auto competitiveFlags = data.u8();
        if (competitiveFlags && !competitive(next.mode))
            return false;
        readCompetitiveOptions(next, competitiveFlags);
        next.deathmatch.plansReturnSeconds = data.u8();
        readRules(next, data.u8());
        next.serverName.assign(body.begin() + 13, body.end());
        if (!revision || !lobbyValid(next) ||
            (!attaching && (roster & ~playersMask(next.capacity))) ||
            ((flags & 128) && (attaching || next.mode != GameMode::Campaign)))
            return false;
        lobbyRevision = revision;
        checkpointLobby = (flags & 128) != 0;
        if (!attaching)
            capacity = next.capacity;
        settings = std::move(next);
        return true;
    }

    Team balanceTeam(std::uint8_t except, PlayerMask participants) const
    {
        std::uint8_t rebels = 0, imperials = 0;
        for (std::uint8_t slot = 0; slot < capacity; ++slot)
        {
            if (slot == except || !(participants & playerBit(slot)))
                continue;
            rebels += members[slot].team == Team::Rebels;
            imperials += members[slot].team == Team::Imperials;
        }
        return rebels <= imperials ? Team::Rebels : Team::Imperials;
    }

    bool applyTeam(std::uint8_t peer, Team requested)
    {
        if (status != SessionStatus::Lobby || !teamMode(settings.mode) ||
            !(roster & playerBit(peer)) || requested > Team::Imperials)
            return false;
        auto& member = members[peer];
        const auto team = requested == Team::Auto ? balanceTeam(peer, roster) : requested;
        if (team != member.team)
        {
            member.team = team;
            if (!characterAllowed(member.character, settings.mode, team))
                member.character = Character::Auto;
            member.ready = !dedicated && peer == 0;
            if (manual)
                announce(Message::LobbyMember, lobbyMember(peer));
        }
        return true;
    }

    bool applyAppearance(std::uint8_t peer, Character requested, UniformColor uniform)
    {
        auto& member = members[peer];
        if (checkpointLobby || !characterAllowed(requested, settings.mode, member.team) ||
            !uniformAllowed(uniform, requested, settings.mode))
            return false;
        if (member.character != requested || member.uniform != uniform)
        {
            if (member.character != requested)
                member.assignedCharacter = Character::Auto;
            member.character = requested;
            member.uniform = uniform;
            member.ready = !dedicated && peer == 0;
            announce(Message::LobbyMember, lobbyMember(peer));
        }
        return true;
    }

    Team botFaction(const LobbyPlayer& member) const
    {
        if (member.team != Team::Auto)
            return member.team;
        return characterAllowed(member.character, GameMode::TeamDeathmatch, Team::Rebels) ? Team::Rebels : Team::Imperials;
    }

    bool canManageBots() const
    {
        return host && botsAllowed(settings.mode, settings.mission) &&
            (status == SessionStatus::Lobby || (status == SessionStatus::Running && !competitionFinished));
    }

    std::array<PlayerMask, 2> botFactions() const
    {
        std::array<PlayerMask, 2> masks{};
        for (std::uint8_t peer = dedicated ? 0 : 1; peer < MaxPlayers; ++peer)
            if ((roster & playerBit(peer)) && members[peer].bot)
                masks[botFaction(members[peer]) == Team::Imperials] |= playerBit(peer);
        return masks;
    }

    PlayerMask botSlots() const
    {
        const auto masks = botFactions();
        return masks[0] | masks[1];
    }

    bool bothTeams() const
    {
        bool rebels = false, imperials = false;
        for (std::uint8_t slot = 0; slot < capacity; ++slot)
        {
            if (!(roster & playerBit(slot)))
                continue;
            rebels |= members[slot].team == Team::Rebels;
            imperials |= members[slot].team == Team::Imperials;
        }
        return rebels && imperials;
    }

    Bytes lobbyMember(std::uint8_t peer) const
    {
        const auto& player = members[peer];
        Wire::Writer data;
        data.u8(peer);
        data.u8(std::uint8_t((player.ready ? 1 : 0) | (player.bot ? 2 : 0)));
        data.u16(player.pingMs < 0 ? UnknownPing : static_cast<std::uint16_t>(player.pingMs));
        data.u8(std::uint8_t(player.team));
        const auto assigned = player.character == Character::Auto &&
            characterAllowed(player.assignedCharacter, settings.mode, player.team) ? player.assignedCharacter : Character::Auto;
        data.u8(std::uint8_t(player.character) | (std::uint8_t(assigned) << 4));
        data.u8(std::uint8_t(player.uniform));
        const std::string name = player.name.empty() ? "Player " + std::to_string(unsigned(peer) + 1) : player.name;
        data.data.insert(data.data.end(), name.begin(), name.end());
        return data.data;
    }

    bool readLobbyMember(const Bytes& body)
    {
        if (body.size() <= 7 || body.size() > 7 + MaxPlayerName || body[0] >= MaxPlayers ||
            !(roster & playerBit(body[0])) || body[1] > 3 || body[4] > std::uint8_t(Team::Imperials))
            return false;
        const bool bot = body[1] & 2;
        const auto team = static_cast<Team>(body[4]);
        const auto character = static_cast<Character>(body[5] & 15);
        const auto assigned = static_cast<Character>(body[5] >> 4);
        const auto uniform = static_cast<UniformColor>(body[6]);
        if (!characterAllowed(character, settings.mode, team) || !uniformAllowed(uniform, character, settings.mode) ||
            !characterAllowed(assigned, settings.mode, team) || (character != Character::Auto && assigned != Character::Auto) ||
            (bot && (!botsAllowed(settings.mode, settings.mission) || (!dedicated && body[0] == 0) ||
                     body[0] == slot || !(body[1] & 1) || character == Character::Auto)))
            return false;
        std::string name(body.begin() + 7, body.end());
        if (!nameValid(name, MaxPlayerName))
            return false;
        const auto peer = body[0];
        const auto ping = static_cast<std::uint16_t>(body[2] << 8 | body[3]);
        auto& player = members[peer];
        const bool appearanceChanged = player.character != character || player.uniform != uniform || player.assignedCharacter != assigned;
        player.name = std::move(name);
        player.ready = body[1] & 1;
        player.bot = bot;
        player.team = team;
        player.character = character;
        player.assignedCharacter = assigned;
        player.uniform = uniform;
        if (peer != 0 || player.pingMs < 0)
            player.pingMs = ping == UnknownPing ? -1 : static_cast<int>(ping);
        if (status == SessionStatus::Running && appearanceChanged)
            event({EventKind::AppearanceChanged, peer, mission});
        return true;
    }

    bool canJoinMission() const
    {
        if (!settings.allowRunningJoins)
            return false;
        if (competitive(settings.mode))
            return dedicated ? status == SessionStatus::Running || status == SessionStatus::Transitioning :
                status == SessionStatus::Running && !competitionFinished;
        return status == SessionStatus::Running || status == SessionStatus::Transitioning || status == SessionStatus::Failing;
    }

    bool canJoinBriefing() const
    {
        return settings.allowRunningJoins && status == SessionStatus::Transitioning && presentation == Presentation::Briefing;
    }

    void admit(Connection& client, const std::string& name)
    {
        const bool briefing = canJoinBriefing();
        const bool active = status != SessionStatus::Lobby;
        if (active)
        {
            if (manual && std::any_of(removedNames.begin(), removedNames.end(),
                    [&](const std::string& removed) { return sameName(removed, name); }))
            {
                reject(client, DisconnectReason::PlayerRemoved);
                return;
            }
            if (!briefing && !canJoinMission())
            {
                reject(client, settings.allowRunningJoins ? DisconnectReason::CampaignLoading : DisconnectReason::AlreadyPlaying);
                return;
            }
            if (historyOverflow)
            {
                reject(client, DisconnectReason::JoinWorldUnavailable);
                return;
            }
            if ((status == SessionStatus::Transitioning && !briefing) || status == SessionStatus::Failing ||
                (competitive(settings.mode) && competitionFinished))
            {
                client.queuedJoin = true;
                client.requestedName = name;
                queue(client, Message::JoinWaiting);
                return;
            }
        }
        auto unavailable = roster;
        if (active)
        {
            const auto now = Clock::now();
            for (std::uint8_t peer = dedicated ? 0 : 1; peer < capacity; ++peer)
                if (reservedUntil[peer] > now)
                    unavailable |= playerBit(peer);
            for (const auto& pending : clients)
                if (pending.pendingJoin)
                    unavailable |= playerBit(pending.slot);
        }
        if (manual)
        {
            for (std::uint8_t peer = 0; peer < capacity; ++peer)
            {
                if ((unavailable & playerBit(peer)) && sameName(members[peer].name, name))
                {
                    const bool connected = (roster & playerBit(peer)) ||
                        std::any_of(clients.begin(), clients.end(), [peer](const Connection& other) {
                            return other.pendingJoin && other.slot == peer;
                        });
                    if (connected || !competitive(settings.mode))
                    {
                        reject(client, connected ? DisconnectReason::NameInUse : DisconnectReason::CooperativeIdentityRequired);
                        return;
                    }
                    // A disconnected competitive reservation offers score continuity when a valid ticket
                    // is supplied. An ordinary same-name join requests a fresh seat and retires it.
                    unavailable &= ~playerBit(peer);
                    reservedUntil[peer] = {};
                    credentials[peer] = {};
                    members[peer] = {};
                }
            }
        }
        std::uint8_t freeSlot = dedicated ? 0 : 1;
        while (freeSlot < capacity && (unavailable & playerBit(freeSlot)))
            ++freeSlot;
        if (freeSlot == capacity || !issueCredential(credentials[freeSlot]))
        {
            reject(client, DisconnectReason::Full);
            return;
        }

        if (!active)
        {
            welcome(client, freeSlot, name);
            return;
        }
        client.slot = freeSlot;
        client.pendingJoin = !briefing;
        client.admissionCharacterPending = manual;
        client.waitingForRejoinLoad = !briefing;
        client.admissionDeadline = Clock::now() + (manual ? ActiveAppearanceTimeout : MissionReadyTimeout);
        const auto preferredTeam = teamPattern[freeSlot];
        const auto selected = teamMode(settings.mode) ?
            (preferredTeam == Team::Auto ? balanceTeam(freeSlot, unavailable) : preferredTeam) : Team::Auto;
        members[freeSlot] = {name, false, -1, selected};
        const auto visible = roster | playerBit(freeSlot);
        auto message = attachedSession(freeSlot, visible, briefing ? presentationSequence : std::uint8_t(0));
        message.insert(message.end(), hello.begin(), hello.end());
        const auto& credential = credentials[freeSlot];
        message.insert(message.end(), credential.begin(), credential.end());
        queue(client, Message::JoinActive, message);
        sendAttachedMembers(client, visible);
        if (briefing)
        {
            roster = visible;
            announce(Message::Roster, rosterMessage(roster), 0, freeSlot);
            if (manual)
                announce(Message::LobbyMember, lobbyMember(freeSlot), 0, freeSlot);
            queue(client, Message::SkipTally, {generation, presentationSequence, skipVotes});
            queue(client, Message::BriefingDifficultyTally, {generation, presentationSequence,
                difficultyVotes[0], difficultyVotes[1], difficultyVotes[2]});
            event({EventKind::PeerJoined, freeSlot, mission});
        }
    }

    void cancelPendingJoins()
    {
        for (auto& client : clients)
            if (client.pendingJoin && !client.closing)
                reject(client, DisconnectReason::CampaignLoading);
    }

    void welcome(Connection& client, std::uint8_t freeSlot, const std::string& name)
    {
        client.slot = freeSlot;
        roster |= playerBit(freeSlot);
        Wire::Writer welcome;
        welcome.u8(freeSlot);
        welcome.u32(roster);
        welcome.u8(std::uint8_t((manual ? 1 : 0) | (dedicated ? 2 : 0)));
        welcome.u8(capacity);
        welcome.data.insert(welcome.data.end(), hello.begin(), hello.end());
        const auto& credential = credentials[freeSlot];
        welcome.data.insert(welcome.data.end(), credential.begin(), credential.end());
        queue(client, Message::Welcome, welcome.data);
        announce(Message::Roster, rosterMessage(roster));
        const auto selected = teamMode(settings.mode) ?
            (teamPattern[freeSlot] != Team::Auto ? teamPattern[freeSlot] : balanceTeam(freeSlot, roster)) : Team::Auto;
        const auto character = checkpointLobby ? members[freeSlot].character : Character::Auto;
        const auto uniform = checkpointLobby ? members[freeSlot].uniform : UniformColor::Green;
        members[freeSlot] = {name, false, -1, selected, character, uniform};
        if (manual)
        {
            queue(client, Message::LobbyConfig, lobbyConfig());
            for (std::uint8_t i = 0; i < capacity; ++i)
            {
                if (i != freeSlot && (roster & playerBit(i)))
                    queue(client, Message::LobbyMember, lobbyMember(i));
            }
            announce(Message::LobbyMember, lobbyMember(freeSlot));
        }
        event({EventKind::PeerJoined, freeSlot});
    }

    bool authenticate(Connection& client, const Frame& packet)
    {
        if (client.queuedJoin)
        {
            if (packet.type == Message::Ping || packet.type == Message::Pong)
                return heartbeat(client, packet);
            if (packet.type == Message::Leave)
                return disconnectPacket(client, packet);
            return false;
        }
        if (packet.type == Message::Rejoin && !client.challenge)
            return rejoin(client, packet.body);
        if (packet.type == Message::AuthProof && client.challenge)
        {
            PasswordKey expected{};
            const bool correct = packet.body.size() == expected.size() &&
                passwordProof(hostPasswordKey, *client.challenge, hello, client.requestedName, expected) &&
                matchesCredential(expected, packet.body.begin());
            SecureZeroMemory(expected.data(), expected.size());
            client.challenge.reset();
            if (correct)
                admit(client, client.requestedName);
            else
                reject(client, DisconnectReason::WrongPassword);
            return true;
        }
        if (packet.type != Message::Hello || client.challenge || packet.body.size() < hello.size() ||
            packet.body.size() > hello.size() + MaxPlayerName)
            return false;
        constexpr auto versionBytes = 2;
        if (!std::equal(hello.begin(), hello.begin() + versionBytes, packet.body.begin()))
            reject(client, DisconnectReason::VersionMismatch);
        else if (!std::equal(hello.begin() + versionBytes, hello.end(), packet.body.begin() + versionBytes))
            reject(client, DisconnectReason::Incompatible);
        else if (status != SessionStatus::Lobby && !canJoinMission() && !canJoinBriefing())
            reject(client, settings.allowRunningJoins ? DisconnectReason::CampaignLoading : DisconnectReason::AlreadyPlaying);
        else if (checkpointLobby)
            reject(client, DisconnectReason::CheckpointTicketRequired);
        else if (manual != (packet.body.size() > hello.size()))
            reject(client, DisconnectReason::LobbyRequired);
        else
        {
            std::string name(packet.body.begin() + hello.size(), packet.body.end());
            if (manual && !nameValid(name, MaxPlayerName))
                return false;
            if (!passwordProtected)
                admit(client, name);
            else
            {
                Credential challenge{};
                if (!issueCredential(challenge))
                    return false;
                client.challenge = challenge;
                client.requestedName = std::move(name);
                Bytes prompt(passwordSalt.begin(), passwordSalt.end());
                prompt.insert(prompt.end(), challenge.begin(), challenge.end());
                return queue(client, Message::AuthChallenge, prompt);
            }
        }
        return true;
    }

    bool answerChallenge(Connection& connection, const Bytes& body)
    {
        Credential salt{}, challenge{};
        if (!manual || connection.challenge || body.size() != salt.size() + challenge.size())
            return false;
        std::copy_n(body.begin(), salt.size(), salt.begin());
        std::copy_n(body.begin() + salt.size(), challenge.size(), challenge.begin());
        connection.challenge = challenge;
        PasswordKey key{}, proof{};
        const bool supplied = !joinPassword.empty();
        const bool success = !supplied ||
            (passwordKey(joinPassword, salt, key) && passwordProof(key, challenge, hello, joinName, proof));
        clearJoinPassword();
        SecureZeroMemory(key.data(), key.size());
        const auto queued = success && queue(connection, Message::AuthProof, Bytes(proof.begin(), proof.end()));
        SecureZeroMemory(proof.data(), proof.size());
        return queued;
    }

    void acceptConnections(Time now)
    {
        for (unsigned count = 0; count < MaxPlayers && clients.size() < MaxPlayers + 4; ++count)
        {
            Socket newClient(accept(listener.value, nullptr, nullptr));
            if (!newClient)
            {
                const int code = WSAGetLastError();
                if (code != WSAEWOULDBLOCK)
                    reportTransport("accept", DisconnectReason::TransportError, code, now);
                return;
            }
            if (!nonblocking(newClient))
            {
                const int code = WSAGetLastError();
                reportTransport("accept-nonblocking", DisconnectReason::TransportError, code, now);
                continue;
            }
            setNoDelay(newClient);
            clients.emplace_back(std::move(newClient), now, stats);
        }
    }

    bool hostPacket(Connection& client, Frame& packet)
    {
        if (client.slot == UnassignedSlot)
            return authenticate(client, packet);
        if (packet.type == Message::AppearanceRequest)
        {
            const auto& body = packet.body;
            if (body.size() != 5 || !body[0] || body[2] > 1)
                return false;
            if (body[0] != generation)
                return earlierGeneration(body[0], generation);
            const auto stage = presentation == Presentation::Briefing ? presentationSequence : std::uint8_t{};
            if (manual && canSelectAppearance() && body[1] == stage && !client.pendingJoin &&
                !client.syncAfter && !client.waitingForRejoinLoad)
                setParticipantAppearance(client.slot, body[2] == 0, Character(body[3]), UniformColor(body[4]));
            return queue(client, Message::AppearanceStatus,
                         {generation, std::uint8_t((appearanceSlots & playerBit(client.slot)) != 0)});
        }
        if (packet.type == Message::TeamChoice)
        {
            if (!manual || packet.body.size() != 1 || packet.body[0] > std::uint8_t(Team::Imperials))
                return false;
            const auto choice = static_cast<Team>(packet.body[0]);
            if (status == SessionStatus::Lobby)
                return applyTeam(client.slot, choice);
            if (client.admissionCharacterPending && client.pendingJoin && client.waitingForRejoinLoad && teamMode(settings.mode))
            {
                auto& member = members[client.slot];
                member.team = choice == Team::Auto ? balanceTeam(client.slot, roster) : choice;
                if (!characterAllowed(member.character, settings.mode, member.team))
                    member.character = Character::Auto;
                queue(client, Message::LobbyMember, lobbyMember(client.slot));
            }
            return true;
        }
        if (packet.type == Message::CharacterChoice)
        {
            if (!manual || packet.body.size() != 2 || packet.body[0] > std::uint8_t(Character::Jan) ||
                packet.body[1] > std::uint8_t(UniformColor::Silver))
                return false;
            const auto character = static_cast<Character>(packet.body[0]);
            const auto uniform = static_cast<UniformColor>(packet.body[1]);
            if (status == SessionStatus::Lobby)
                applyAppearance(client.slot, character, uniform);
            else if (client.admissionCharacterPending &&
                     ((client.pendingJoin && client.waitingForRejoinLoad) ||
                      (canJoinBriefing() && std::exchange(client.admissionCharacterPending, false))) &&
                     characterAllowed(character, settings.mode, members[client.slot].team) &&
                     uniformAllowed(uniform, character, settings.mode))
            {
                if (members[client.slot].character != character)
                    members[client.slot].assignedCharacter = Character::Auto;
                members[client.slot].character = character;
                members[client.slot].uniform = uniform;
                if (client.pendingJoin)
                    queue(client, Message::LobbyMember, lobbyMember(client.slot));
                else
                    announce(Message::LobbyMember, lobbyMember(client.slot));
            }
            return true;
        }
        if (packet.type == Message::LobbyReady)
        {
            if (!manual || packet.body.size() != 3 || packet.body[2] > 1)
                return false;
            Wire::Reader data(packet.body);
            if (status == SessionStatus::Lobby && data.u16() == lobbyRevision)
            {
                auto& player = members[client.slot];
                const bool ready = data.u8() != 0;
                if (player.ready != ready)
                {
                    player.ready = ready;
                    announce(Message::LobbyMember, lobbyMember(client.slot));
                }
            }
            return true; // A queued ready change can cross a config update or launch.
        }
        if (packet.type == Message::Ping || packet.type == Message::Pong)
            return heartbeat(client, packet);
        if (packet.type == Message::Leave && packet.body == Bytes{static_cast<std::uint8_t>(DisconnectReason::PeerClosed)})
            return disconnectPacket(client, packet);
        if (packet.type == Message::RejoinReady)
        {
            if (packet.body.size() != 1 || !packet.body[0])
                return false;
            if (packet.body[0] != generation)
                return earlierGeneration(packet.body[0], generation);
            if (status == SessionStatus::Failing || (status == SessionStatus::Lobby && !mission))
                return true; // The authority has already ended this scene.
            if (status != SessionStatus::Running || !client.waitingForRejoinLoad)
                return false;
            client.waitingForRejoinLoad = false;
            client.admissionDeadline = Clock::now() + MissionReadyTimeout;
            client.syncAfter = 0;
            return true;
        }
        if (packet.type == Message::Ready)
        {
            if (status == SessionStatus::Lobby && !mission && generation && packet.body == Bytes{generation})
                return true;
            if (status != SessionStatus::Transitioning || packet.body != Bytes{generation}
                || (showPresentation && !repeatTransition && presentation != Presentation::Launch))
                return false;
            ready |= playerBit(client.slot);
            return true;
        }
        if (packet.type == Message::BriefingDifficultyVote)
        {
            const auto& body = packet.body;
            if (body.size() != 3 || !body[0] || !body[1] || body[2] > 2)
                return false;
            if (body[0] != generation)
                return earlierGeneration(body[0], generation);
            if (body[1] < presentationSequence || status == SessionStatus::Lobby)
                return true;
            if (presentation != Presentation::Briefing || body[1] != presentationSequence)
                return false;
            registerDifficultyVote(client.slot, body[2]);
            return true;
        }
        if (packet.type == Message::SkipVote)
        {
            if (packet.body.size() != 2 || !packet.body[0] || !packet.body[1])
                return false;
            if (packet.body[0] != generation)
                return earlierGeneration(packet.body[0], generation);
            if (packet.body[1] < presentationSequence || (status == SessionStatus::Lobby && !mission && generation))
                return true; // A local vote can cross the host's stage-advance or retained-lobby packet.
            if (!skippable(presentation) || packet.body[1] != presentationSequence)
                return false;
            registerSkipVote(client.slot);
            return true;
        }
        if (packet.type == Message::PresentSeen)
        {
            if (packet.body.size() != 3 || !packet.body[0] || !packet.body[1] || packet.body[2] > 1)
                return false;
            if (packet.body[0] != generation)
                return earlierGeneration(packet.body[0], generation);
            if (packet.body[1] < presentationSequence || (status == SessionStatus::Lobby && !mission && generation))
                return true;
            if (!showPresentation || (status != SessionStatus::Transitioning && status != SessionStatus::Finishing)
                || !skippable(presentation) || packet.body[1] != presentationSequence ||
                (packet.body[2] && presentation == Presentation::Briefing))
                return false;
            presented |= playerBit(client.slot);
            if (packet.body[2])
                finishedPresentation |= playerBit(client.slot);
            return true;
        }
        if (packet.type == Message::CheatRequest)
        {
            if (packet.body.size() != 14 || !packet.body.front())
                return false;
            if (packet.body.front() != generation)
                return earlierGeneration(packet.body.front(), generation);
            if (status != SessionStatus::Running || client.syncAfter || client.waitingForRejoinLoad || !settings.allowCheats)
                return true;
            Wire::Reader reader(packet.body);
            reader.u8();
            const auto action = reader.u8();
            if (action > std::uint8_t(CheatAction::Teleport))
                return false;
            Event request{EventKind::CheatRequested, client.slot, mission};
            request.cheat = {CheatAction(action), reader.i32(), reader.i32(), reader.i32()};
            event(request);
            return true;
        }
        if (packet.type == Message::SuicideRequest)
        {
            if (packet.body.size() != 1 || !packet.body[0] || settings.mode != GameMode::Campaign)
                return false;
            if (packet.body[0] != generation)
                return earlierGeneration(packet.body[0], generation);
            if (status == SessionStatus::Running && !client.syncAfter && !client.waitingForRejoinLoad && !client.pendingJoin)
                event({EventKind::SuicideRequested, client.slot, mission});
            return true;
        }
        if (packet.type == Message::RecoveryRequest || packet.type == Message::RecoveryAnswer || packet.type == Message::RallyVote)
        {
            if (packet.body.empty() || !packet.body[0])
                return false;
            if (packet.body[0] != generation)
                return earlierGeneration(packet.body[0], generation);
            if (status != SessionStatus::Running || client.syncAfter || client.waitingForRejoinLoad ||
                (appearanceSlots & playerBit(client.slot)))
                return true;
            if (settings.mode != GameMode::Campaign)
                return false;
            Event command{EventKind::RallyVoted, client.slot, mission};
            if (packet.type == Message::RecoveryRequest)
            {
                if (packet.body.size() != 3 || packet.body[1] >= MaxCampaignPlayers || packet.body[2] >= MaxCampaignPlayers)
                    return false;
                command.kind = EventKind::RecoveryRequested;
                command.recovery.subject = packet.body[1];
                command.recovery.destination = packet.body[2];
            }
            else if (packet.type == Message::RecoveryAnswer)
            {
                if (packet.body.size() != 6 || packet.body[5] > 1)
                    return false;
                Wire::Reader reader(packet.body);
                reader.u8();
                command.kind = EventKind::RecoveryAnswered;
                command.recovery.id = reader.u32();
                command.approved = reader.u8() != 0;
            }
            else
            {
                if (packet.body.size() != 2 || packet.body[1] > 1)
                    return false;
                command.approved = packet.body[1] != 0;
            }
            event(command);
            return true;
        }
        if (packet.type != Message::Input || packet.body.empty() || !packet.body.front())
            return false;
        if (packet.body.front() != generation)
            return earlierGeneration(packet.body.front(), generation);
        if (status == SessionStatus::Finishing || status == SessionStatus::Failing ||
            (status == SessionStatus::Lobby && !mission && generation))
            return true; // Input already in flight when the host suspended play.
        if (status != SessionStatus::Running)
            return false;
        packet.body.erase(packet.body.begin());
        PlayerInput input{};
        if (!Wire::decode(packet.body, input))
            return false;
        if (client.syncAfter || client.waitingForRejoinLoad || client.pendingJoin)
            return true;
        if (!(appearanceSlots & playerBit(client.slot)) && advanceTick(client.lastInput, input.tick))
        {
            Event received{EventKind::InputReceived, client.slot, mission};
            received.input = input;
            event(received);
        }
        return true;
    }

    bool heartbeat(Connection& connection, const Frame& packet)
    {
        if (!packet.body.empty())
            return false;
        if (packet.type == Message::Ping)
            return queue(connection, Message::Pong);
        if (connection.pingSent)
        {
            const auto measured = std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now() - *connection.pingSent).count();
            connection.pingSent.reset();
            connection.link.pingSendQueueMs = connection.currentPingQueueMs;
            connection.pingWriteBoundary = 0;
            const int sample = static_cast<int>(std::min<decltype(measured)>(measured, UnknownPing - 1));
            connection.roundTrips[connection.nextRoundTrip] = sample;
            connection.nextRoundTrip = (connection.nextRoundTrip + 1) % connection.roundTrips.size();
            connection.roundTripCount = std::min(connection.roundTripCount + 1, unsigned(connection.roundTrips.size()));
            const auto begin = connection.roundTrips.begin();
            const auto end = begin + connection.roundTripCount;
            const auto range = std::minmax_element(begin, end);
            int sum = 0;
            for (auto it = begin; it != end; ++it)
                sum += *it;
            connection.timing = {sample, sum / int(connection.roundTripCount), *range.second - *range.first};
            if (manual && status == SessionStatus::Lobby)
            {
                const auto peer = host ? connection.slot : 0;
                members[peer].pingMs = sample;
                if (host)
                    announce(Message::LobbyMember, lobbyMember(peer));
            }
        }
        return true;
    }

    bool updateRoster(PlayerMask updated)
    {
        if ((!dedicated && !(updated & playerBit(0))) || !(updated & playerBit(slot)) || (updated & ~playersMask(capacity)))
            return false;
        for (std::uint8_t peer = 0; peer < MaxPlayers; ++peer)
        {
            if (peer == slot || !((roster ^ updated) & playerBit(peer)))
                continue;
            if (updated & playerBit(peer))
                event({EventKind::PeerJoined, peer, mission});
            else
            {
                lastPlayers[peer].reset();
                if (status == SessionStatus::Lobby)
                    members[peer] = {};
                event({EventKind::PeerLeft, peer, mission, DisconnectReason::PeerClosed});
            }
        }
        roster = updated;
        skipVotes = std::uint8_t(skipVotes & roster);
        for (auto& votes : difficultyVotes)
            votes = std::uint8_t(votes & roster);
        return true;
    }

    bool readAttachedSession(const Bytes& body, std::size_t suffix, bool rejoining)
    {
        constexpr std::size_t headerSize = 8;
        if (body.size() <= headerSize + suffix)
            return false;
        const auto configEnd = body.end() - suffix;
        const Bytes config(body.begin() + headerSize, configEnd);
        if (!readLobbyConfig(config, true))
            return false;
        Wire::Reader header(body);
        const auto seat = header.u8();
        const auto visible = header.u32();
        const auto authority = header.u8();
        const auto nextGeneration = header.u8();
        const auto stage = header.u8();
        if (authority > 1 || (!authority && !seat) || seat >= settings.capacity || !nextGeneration ||
            (rejoining && (seat != slot || stage > 1 || (!competitive(settings.mode) && settings.mission != mission))) ||
            (!rejoining && stage && !settings.showPresentation))
            return false;
        dedicated = authority != 0;
        slot = seat;
        capacity = settings.capacity;
        mission = settings.mission;
        difficulty = settings.difficulty;
        showPresentation = settings.showPresentation;
        if (generation != nextGeneration)
            lastSent.reset();
        generation = nextGeneration;
        return updateRoster(visible);
    }

    bool joinActive(Connection& connection, const Bytes& body)
    {
        const auto suffix = hello.size() + Credential{}.size();
        if (body.size() <= suffix ||
            !std::equal(hello.begin(), hello.end(), body.end() - suffix) ||
            !readAttachedSession(body, suffix, false))
            return false;
        ownCredential.emplace();
        std::copy_n(body.end() - ownCredential->size(), ownCredential->size(), ownCredential->begin());
        clearJoinPassword();
        waitingToJoin = false;
        freshMissionStart = false;
        const bool briefing = body[7] != 0;
        rejoinLoading = syncPending = pendingAdmission = !briefing;
        status = briefing ? SessionStatus::Transitioning : SessionStatus::Running;
        if (briefing)
        {
            presentation = Presentation::Briefing;
            presentationSequence = body[7];
        }
        if (manual && (!chooseActiveAppearance || briefing) &&
            (preferredCharacter != Character::Auto || preferredUniform != UniformColor::Green))
            queue(connection, Message::CharacterChoice, {std::uint8_t(preferredCharacter), std::uint8_t(preferredUniform)});
        event({EventKind::SessionStarted, slot, mission});
        return true;
    }

    bool clientPacket(Connection& connection, Frame& packet)
    {
        if (status == SessionStatus::Reconnecting && packet.type == Message::Welcome)
        {
            if (!rejoinLoading || packet.body.empty() || packet.body[0] != slot)
                return false;
            status = SessionStatus::Connecting;
            rejoinLoading = false;
        }
        if (status == SessionStatus::Reconnecting)
        {
            if (packet.type == Message::Reject || (packet.type == Message::Leave &&
                packet.body == Bytes{static_cast<std::uint8_t>(DisconnectReason::PlayerRemoved)}))
                return disconnectPacket(connection, packet);
            if (packet.type == Message::RejoinWait && packet.body.empty())
            {
                rejoinFailure = DisconnectReason::Timeout;
                connection.dropped = DisconnectReason::PeerClosed;
                return true;
            }
            if (packet.type != Message::Rejoined || !readAttachedSession(packet.body, 0, true))
                return false;
            rejoinLoading = packet.body[7] != 0;
            freshMissionStart = repeatTransition = false;
            status = SessionStatus::Running;
            syncPending = true;
            clearJoinPassword();
            lastPlayers.fill(std::nullopt);
            return true;
        }
        if (status == SessionStatus::Connecting)
        {
            if (packet.type == Message::JoinWaiting && packet.body.empty() && !waitingToJoin)
            {
                waitingToJoin = true;
                clearJoinPassword();
                return true;
            }
            if (waitingToJoin && (packet.type == Message::Ping || packet.type == Message::Pong))
                return heartbeat(connection, packet);
            if (packet.type == Message::JoinActive)
                return joinActive(connection, packet.body);
            if (packet.type == Message::Reject || (waitingToJoin && packet.type == Message::Leave))
                return disconnectPacket(connection, packet);
            if (packet.type == Message::AuthChallenge)
                return answerChallenge(connection, packet.body);
            constexpr std::size_t prefix = 3 + sizeof(PlayerMask);
            if (packet.type != Message::Welcome || packet.body.size() != hello.size() + prefix + Credential{}.size() ||
                !std::equal(hello.begin(), hello.end(), packet.body.begin() + prefix))
                return false;
            if (ownCredential && !matchesCredential(*ownCredential, packet.body.end() - ownCredential->size()))
                return false;
            Wire::Reader welcome(packet.body);
            const auto assigned = welcome.u8();
            const auto members = welcome.u32();
            const auto manualLobby = welcome.u8();
            const auto seats = welcome.u8();
            if ((!assigned && !(manualLobby & 2)) || assigned >= seats || seats > MaxPlayers || manualLobby > 3)
                return false;
            manual = (manualLobby & 1) != 0;
            dedicated = (manualLobby & 2) != 0;
            slot = assigned;
            capacity = settings.capacity = seats;
            if (!updateRoster(members))
                return false;
            ownCredential.emplace();
            std::copy_n(packet.body.end() - ownCredential->size(), ownCredential->size(), ownCredential->begin());
            clearJoinPassword();
            status = SessionStatus::Lobby;
            return true;
        }
        if (packet.type == Message::Ping || packet.type == Message::Pong)
            return heartbeat(connection, packet);
        if (packet.type == Message::Roster)
        {
            Wire::Reader data(packet.body);
            return packet.body.size() == sizeof(PlayerMask) && updateRoster(data.u32());
        }
        if (packet.type == Message::ReturnLobby)
        {
            if (!manual || (status != SessionStatus::Running && status != SessionStatus::Failing && status != SessionStatus::Transitioning) ||
                packet.body != Bytes{generation} || pendingAdmission)
                return false;
            returnToLobbyState();
            return true;
        }
        if (packet.type == Message::AppearanceStatus)
        {
            if (packet.body.size() != 2 || !packet.body[0] || packet.body[1] > 1)
                return false;
            if (packet.body[0] != generation)
                return earlierGeneration(packet.body[0], generation);
            appearanceSlots = canSelectAppearance() && packet.body[1] ? playerBit(slot) : PlayerMask{};
            waitingForAppearance = false;
            return true;
        }
        if (packet.type == Message::LobbyConfig)
            return manual && status == SessionStatus::Lobby && readLobbyConfig(packet.body);
        if (packet.type == Message::LobbyMember)
            return (manual || competitive(settings.mode)) && (status == SessionStatus::Lobby || status == SessionStatus::Running ||
                status == SessionStatus::Transitioning) && readLobbyMember(packet.body);
        if (packet.type == Message::Reject && pendingAdmission)
            return disconnectPacket(connection, packet);
        if (packet.type == Message::RejoinSynced)
        {
            if (!syncPending || status != SessionStatus::Running || packet.body != Bytes{generation})
                return false;
            const auto kind = pendingAdmission ? EventKind::AdmissionCompleted : EventKind::ReconnectCompleted;
            syncPending = pendingAdmission = false;
            event({kind, slot, mission});
            return true;
        }
        if (packet.type == Message::Leave && (packet.body == Bytes{static_cast<std::uint8_t>(DisconnectReason::HostStopped)} ||
            packet.body == Bytes{static_cast<std::uint8_t>(DisconnectReason::PlayerRemoved)}))
            return disconnectPacket(connection, packet);
        if (packet.type == Message::Start)
        {
            if (status != SessionStatus::Lobby || packet.body.size() != 12 + MaxPlayers + 2 * sizeof(PlayerMask) ||
                packet.body[0] == 0 || packet.body[4] > 63 || !packet.body.back() ||
                (generation && packet.body.back() != nextGeneration(generation))
                || packet.body[0] > LastCampaignMission || packet.body[1] > 2 || packet.body[2] > 1
                || packet.body[3] > std::uint8_t(ResourceMode::Respawning)
                || (manual && (packet.body[3] != std::uint8_t(settings.resourceMode) || bool(packet.body[4] & 1) != settings.allowCheats ||
                    (packet.body[4] >> 2) != ruleBits(settings))))
                return false;
            const auto mode = static_cast<GameMode>(packet.body[5]);
            const DeathmatchSettings limits{packet.body[6], std::uint16_t((packet.body[7] << 8) | packet.body[8]), packet.body[10]};
            if (!validDeathmatch(limits) || (mode != GameMode::Campaign && !competitive(mode)) || packet.body[9] > 3 ||
                (!competitive(mode) && packet.body[9]) ||
                capacity > maxLobbyCapacity(mode) ||
                (competitive(mode) && ((mode == GameMode::CaptureThePlans && packet.body[0] > 2) || packet.body[2] || packet.body[4])) ||
                (manual && (packet.body[0] != settings.mission || mode != settings.mode || limits.fragLimit != settings.deathmatch.fragLimit ||
                    limits.seconds != settings.deathmatch.seconds || limits.plansReturnSeconds != settings.deathmatch.plansReturnSeconds)))
                return false;
            Wire::Reader factions(packet.body, 11 + MaxPlayers);
            const auto rebels = factions.u32();
            const auto imperials = factions.u32();
            const auto bots = rebels | imperials;
            if ((rebels & imperials) || (bots & ~roster) || (bots & ((dedicated ? 0 : playerBit(0)) | playerBit(slot))) ||
                (bots && !botsAllowed(mode, packet.body[0])) || (manual && botSlots() != bots))
                return false;
            for (std::uint8_t peer = 0; peer < MaxPlayers; ++peer)
            {
                const auto team = static_cast<Team>(packet.body[11 + peer]);
                const bool imperial = imperials & playerBit(peer);
                const bool bot = bots & playerBit(peer);
                const auto character = imperial ? Character::Stormtrooper : Character::Rebel;
                if (team > Team::Imperials ||
                    (teamMode(mode) && (roster & playerBit(peer)) && team == Team::Auto) ||
                    (!teamMode(mode) && team != Team::Auto) ||
                    (bot && ((teamMode(mode) && team != (imperial ? Team::Imperials : Team::Rebels)) ||
                             (manual && !characterAllowed(members[peer].character, mode, team)))))
                    return false;
                auto& member = members[peer];
                member.team = team;
                if (bot && !manual)
                    member = {"Bot " + std::to_string(peer + 1), true, -1, team, character, UniformColor::Green, true};
            }
            settings.mode = mode;
            settings.deathmatch = limits;
            readCompetitiveOptions(settings, packet.body[9]);
            mission = packet.body[0];
            generation = packet.body.back();
            readRules(settings, packet.body[4] >> 2);
            difficulty = packet.body[1];
            showPresentation = packet.body[2] != 0;
            settings.resourceMode = static_cast<ResourceMode>(packet.body[3]);
            settings.allowCheats = (packet.body[4] & 1) != 0;
            freshMissionStart = (packet.body[4] & 2) == 0;
            status = showPresentation || manual || competitive(mode) || !freshMissionStart ? SessionStatus::Transitioning : SessionStatus::Running;
            event({EventKind::SessionStarted, slot, mission});
            return true;
        }
        if (packet.type == Message::Transition)
        {
            if (status != SessionStatus::Running)
                return false;
            if (settings.mode == GameMode::Campaign)
            {
                if (mission >= LastCampaignMission || packet.body != Bytes{static_cast<std::uint8_t>(mission + 1)})
                    return false;
            }
            else
            {
                if (!dedicated || packet.body.size() != 3 || !botsAllowed(settings.mode, packet.body[0]) ||
                    packet.body[1] != nextGeneration(generation) || packet.body[2] > 1)
                    return false;
                settings.mission = packet.body[0];
                settings.competitiveCrouchAnimations = packet.body[2] != 0;
            }
            beginTransition(packet.body.front());
            return true;
        }
        if (packet.type == Message::MissionFailed)
        {
            if (settings.mode != GameMode::Campaign || settings.lives != LivesMode::ThreeLives ||
                status != SessionStatus::Running || packet.body != Bytes{generation})
                return false;
            beginFailure();
            return true;
        }
        if (packet.type == Message::RestartMission)
        {
            if (settings.mode != GameMode::Campaign || status != SessionStatus::Failing ||
                packet.body != Bytes{nextGeneration(generation)})
                return false;
            syncPending = false;
            beginTransition(mission, true);
            return true;
        }
        if (packet.type == Message::Finish)
        {
            if (!showPresentation || status != SessionStatus::Running || mission != LastCampaignMission || packet.body != Bytes{mission})
                return false;
            syncPending = false;
            beginEnding();
            return true;
        }
        if (packet.type == Message::BriefingDifficultyTally)
        {
            const auto& body = packet.body;
            if (body.size() != 5 || body[0] != generation || body[1] != presentationSequence ||
                presentation != Presentation::Briefing || ((body[2] | body[3] | body[4]) & ~roster) ||
                (body[2] & body[3]) || (body[2] & body[4]) || (body[3] & body[4]))
                return false;
            difficultyVotes = {body[2], body[3], body[4]};
            return true;
        }
        if (packet.type == Message::SkipTally)
        {
            if (!skippable(presentation) || packet.body.size() != 3 ||
                packet.body[0] != generation || packet.body[1] != presentationSequence || (packet.body[2] & ~roster))
                return false;
            skipVotes = packet.body[2];
            return true;
        }
        if (packet.type == Message::Present)
        {
            if (!showPresentation || packet.body.size() != 6 || packet.body[0] != generation || packet.body[2] > 2 ||
                packet.body[5] > std::uint8_t(PresentationAdvance::HostSkip) ||
                (packet.body[5] && (!skippable(presentation) || presentation == Presentation::Briefing)))
                return false;
            const auto next = static_cast<Presentation>(packet.body[1]);
            const auto film = static_cast<std::uint16_t>((packet.body[3] << 8) | packet.body[4]);
            const auto advance = static_cast<PresentationAdvance>(packet.body[5]);
            if (advance == PresentationAdvance::Continued && (next != presentation || !film))
                return false;
            if (presentationSequence == 255 || !validPresentationUpdate(status, presentation, next, presentationFilm, film, dedicated))
                return false;
            ++presentationSequence;
            presentationFilm = film;
            presentationAdvance = advance;
            finishedPresentation = 0;
            if (advance != PresentationAdvance::Continued)
                skipVotes = 0;
            clearAppearanceSelection();
            presentation = next;
            difficulty = packet.body[2];
            presented = 0;
            return true;
        }
        if (packet.type == Message::RestoreWorld)
        {
            if (settings.mode != GameMode::Campaign || status != SessionStatus::Transitioning ||
                restoreReceiving || !(ready & playerBit(slot)) || packet.body != Bytes{generation})
                return false;
            restoreReceiving = true;
            return true;
        }
        if (packet.type == Message::Resume)
        {
            if (status != SessionStatus::Transitioning || !(ready & playerBit(slot)) || packet.body != Bytes{generation})
                return false;
            restoreReceiving = repeatTransition = false;
            status = SessionStatus::Running;
            event({EventKind::MissionResumed, slot, mission});
            return true;
        }
        const bool acceptScene = status == SessionStatus::Running || restoreReceiving;
        if ((packet.type >= Message::Player && packet.type <= Message::Sound) ||
            packet.type == Message::PickupNotice || packet.type == Message::ShotNotice ||
            packet.type == Message::RecoveryState || packet.type == Message::RallyState || packet.type == Message::DeathmatchScore ||
            packet.type == Message::KillTotals || packet.type == Message::SecurityCodes ||
            packet.type == Message::CampaignSecrets)
        {
            if (packet.body.empty() || !packet.body.front())
                return false;
            if (packet.body.front() != generation)
                return earlierGeneration(packet.body.front(), generation);
            packet.body.erase(packet.body.begin());
        }
        if (packet.type == Message::CampaignSecrets)
        {
            if (!acceptScene || settings.mode != GameMode::Campaign || packet.body.size() != 3 || packet.body[2] > 1)
                return false;
            Wire::Reader reader(packet.body);
            Event update{EventKind::CampaignSecretsReceived, slot, mission};
            update.campaignSecrets = reader.u16();
            update.foundSecret = reader.u8() != 0;
            event(update);
            return true;
        }
        if (packet.type == Message::KillTotals)
        {
            Event update{EventKind::CampaignKillsReceived, slot, mission};
            if (!acceptScene || settings.mode != GameMode::Campaign ||
                packet.body.size() != sizeof(std::uint16_t) * update.campaignKills.size() || events.size() == MaxQueuedEvents)
                return false;
            Wire::Reader reader(packet.body);
            for (auto& total : update.campaignKills)
                total = reader.u16();
            event(update);
            return true;
        }
        if (packet.type == Message::DeathmatchScore)
        {
            Event update{EventKind::DeathmatchScoreReceived, slot, mission};
            if (status != SessionStatus::Running || !competitive(settings.mode) || !Wire::decode(packet.body, update.deathmatch) ||
                (settings.mode == GameMode::CaptureThePlans) != (update.deathmatch.plans.phase != PlansPhase::Inactive))
                return false;
            event(update);
            return true;
        }
        if (status == SessionStatus::Running && packet.type == Message::PickupNotice)
        {
            if (packet.body.size() != 2)
                return false;
            Wire::Reader reader(packet.body);
            Event feedback{EventKind::PickupReceived, slot, mission};
            feedback.pickupMessage = reader.u16();
            if (!feedback.pickupMessage || events.size() == MaxQueuedEvents)
                return false;
            event(feedback);
            return true;
        }
        if (status == SessionStatus::Running && packet.type == Message::ShotNotice)
        {
            if (packet.body.size() != 6)
                return false;
            Wire::Reader reader(packet.body);
            Event feedback{EventKind::ShotReceived, slot, mission};
            feedback.shot.input = reader.u32();
            feedback.shot.weapon = reader.u8();
            const auto flags = reader.u8();
            if (feedback.shot.weapon >= NativeWeaponCount || flags > 3 || events.size() == MaxQueuedEvents)
                return false;
            feedback.shot.secondary = (flags & 1) != 0;
            feedback.shot.supercharged = (flags & 2) != 0;
            event(feedback);
            return true;
        }
        if (acceptScene && packet.type == Message::World)
        {
            Event state{EventKind::WorldReceived, 0, mission};
            if (!Wire::decode(packet.body, state.world))
                return false;
            ++stats.worldPackets;
            const auto key = std::uint64_t(state.world.kind) << 32 |
                             std::uint64_t(state.world.sector) << 16 | state.world.index;
            return retainLatest(worldEvents, key, state);
        }
        if (acceptScene && packet.type == Message::Object)
        {
            Event state{EventKind::ObjectReceived, 0, mission};
            if (!Wire::decode(packet.body, state.object))
                return false;
            ++stats.objectPackets;
            const auto previous = objectEvents.find(state.object.id);
            // Keep one visible pose if a short projectile reaches the client
            // and retires in the same poll. The second key sorts after its pose.
            const bool preservePose = state.object.kind == ObjectKind::Removed &&
                previous != objectEvents.end() && (previous->second.object.flags & ObjectProjectile);
            const auto key = std::uint64_t(state.object.id) | (std::uint64_t(preservePose) << 32);
            return retainLatest(objectEvents, key, state);
        }
        if (status == SessionStatus::Running && settings.mode == GameMode::Campaign && packet.type == Message::RecoveryState)
        {
            if (packet.body.size() != 9)
                return false;
            Wire::Reader reader(packet.body);
            Event update{EventKind::RecoveryUpdated, 0, mission};
            auto& state = update.recovery;
            state.id = reader.u32();
            state.requester = reader.u8();
            state.subject = reader.u8();
            state.destination = reader.u8();
            state.approved = reader.u8();
            const auto outcome = reader.u8();
            if (!state.id || state.requester >= MaxCampaignPlayers || state.subject >= MaxCampaignPlayers ||
                state.destination >= MaxCampaignPlayers || outcome > std::uint8_t(RecoveryOutcome::Unavailable))
                return false;
            state.outcome = RecoveryOutcome(outcome);
            event(update);
            return true;
        }
        if (status == SessionStatus::Running && settings.mode == GameMode::Campaign && packet.type == Message::RallyState)
        {
            if (packet.body.size() != 9 || packet.body[7] > 1 || packet.body[8] > 5)
                return false;
            Wire::Reader reader(packet.body);
            Event update{EventKind::RallyUpdated, 0, mission};
            auto& rally = update.rally;
            rally = {reader.u16(), reader.u8(), reader.u8(), reader.u8(), reader.u8(), reader.u8(), reader.u8() != 0, reader.u8()};
            if ((rally.living & ~rally.required) || (rally.gathered & ~rally.living) ||
                ((rally.votes | rally.noVotes) & ~rally.voters()) || (rally.votes & rally.noVotes))
                return false;
            event(update);
            return true;
        }
        if (acceptScene && packet.type == Message::SecurityCodes)
        {
            Event state{EventKind::SecurityCodesReceived, 0, mission};
            if (!settings.randomizeSecurityCodes || settings.mode != GameMode::Campaign ||
                (mission != 4 && mission != 6) || packet.body.size() != state.securityCodes.size() * 2 ||
                events.size() == MaxQueuedEvents)
                return false;
            Wire::Reader reader(packet.body);
            for (std::size_t i = 0; i < state.securityCodes.size(); ++i)
            {
                const auto code = reader.u16();
                const bool present = mission == 4 ? i == 0 : i != 0;
                if (present ? code >= 512 : code != NoSecurityCode)
                    return false;
                state.securityCodes[i] = code;
            }
            if (mission == 6 && (state.securityCodes[1] == state.securityCodes[2] ||
                state.securityCodes[1] == state.securityCodes[3] || state.securityCodes[2] == state.securityCodes[3] ||
                state.securityCodes[5] == state.securityCodes[6]))
                return false;
            event(state);
            return true;
        }
        if (acceptScene && packet.type == Message::Goals)
        {
            Event state{EventKind::GoalsReceived, 0, mission};
            if (!Wire::decodeGoals(packet.body, state.goalFlags) || events.size() == MaxQueuedEvents)
                return false;
            event(state);
            return true;
        }
        if (status == SessionStatus::Running && packet.type == Message::Sound)
        {
            Event state{EventKind::SoundReceived, 0, mission};
            if (!Wire::decode(packet.body, state.sound))
                return false;
            if (state.sound.dialogue || events.size() < MaxQueuedEvents / 2)
                event(state);
            return true;
        }
        if (acceptScene && packet.type == Message::Sector)
        {
            Event state{EventKind::SectorReceived, 0, mission};
            if (!Wire::decode(packet.body, state.sector))
                return false;
            ++stats.worldPackets;
            const auto previous = std::find_if(events.begin(), events.end(), [&state](const Event& pending)
            {
                return pending.kind == EventKind::SectorReceived && pending.sector.index == state.sector.index;
            });
            if (previous != events.end())
            {
                *previous = state;
                return true;
            }
            if (events.size() == MaxQueuedEvents && std::none_of(events.begin(), events.end(), [](const Event& pending)
                { return pending.kind == EventKind::PlayerReceived; }))
                return false;
            event(state);
            return true;
        }
        if (packet.type != Message::Player || !acceptScene)
            return false;
        PlayerState player{};
        if (!Wire::decode(packet.body, player) || !(roster & playerBit(player.slot)))
            return false;
        ++stats.playerPackets;
        if (advanceTick(lastPlayers[player.slot], player.tick))
        {
            if (player.slot == slot)
                connection.lastReceivedInputAck = player.inputAck;
            Event state{EventKind::PlayerReceived, player.slot, mission};
            state.player = player;
            event(state);
        }
        return true;
    }

    void reportTransport(const char* operation, DisconnectReason reason, int code, Time now,
                         const Connection* connection = nullptr, bool remoteServer = false)
    {
        if (!transportSink)
            return;
        const std::uint8_t peer = remoteServer ? 0 : connection ? connection->slot : UnassignedSlot;
        std::uint32_t ack = connection ? connection->lastInput.value_or(0) : 0;
        if (remoteServer && connection)
            ack = connection->lastReceivedInputAck;
        const auto age = connection ?
            std::chrono::duration_cast<std::chrono::milliseconds>(now - connection->rx).count() : 0;
        char description[192]{};
        if (code)
        {
            FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                           code, 0, description, sizeof(description), nullptr);
            description[::strcspn(description, "\r\n")] = 0;
        }
        transportSink({operation, code, reason, status, peer, mission,
                       connection ? connection->output.size() - connection->sent : 0,
                       connection ? connection->link.blockedWrites : 0, ack, age, description});
    }

    void reportTransport(const Connection& connection, Time now, bool remoteServer = false)
    {
        if (connection.failedOperation)
            reportTransport(connection.failedOperation, connection.dropped, connection.socketError, now, &connection, remoteServer);
    }

    void serviceTimers(Connection& connection, Time now, bool handshaking,
                       bool waitingForMissionReady = false)
    {
        if (connection.dropped != DisconnectReason::None)
            return;
        if ((handshaking || connection.closing) && now - connection.created >= limits.handshake)
            markFailure(connection, connection.closing ? "close-timeout" : "handshake-timeout", DisconnectReason::Timeout);
        else if (!handshaking && !connection.closing)
        {
            if (!waitingForMissionReady && now - connection.rx >= limits.idle)
                markFailure(connection, "receive-timeout", DisconnectReason::Timeout);
            else if (!connection.pingSent && connection.pingDue <= now &&
                     (connection.output.size() - connection.sent < SnapshotQueueTarget) &&
                     queue(connection, Message::Ping))
            {
                connection.pingSent = now;
                connection.pingWriteBoundary = connection.link.sentBytes + connection.output.size() - connection.sent;
                connection.currentPingQueueMs = -1;
                connection.pingDue = now + limits.heartbeat;
            }
        }
    }

    bool retainLatest(std::map<std::uint64_t, Event>& updates, std::uint64_t key, const Event& state)
    {
        const auto previous = updates.lower_bound(key);
        if (previous != updates.end() && previous->first == key)
            previous->second = state;
        else if (updates.size() == MaxQueuedWorldRecords)
            return false;
        else
            updates.emplace_hint(previous, key, state);
        return true;
    }

    void replyToDiscovery(Time now)
    {
        if (!discovery || checkpointLobby || (status != SessionStatus::Lobby && !canJoinMission()))
            return;
        if (now - discoveryEpoch >= std::chrono::seconds(1))
        {
            discoveryEpoch = now;
            discoveryReplies = 0;
        }
        for (unsigned attempt = 0; attempt < 8 && discoveryReplies < 12; ++attempt)
        {
            std::array<std::uint8_t, DiscoveryQuerySize + 1> request{};
            sockaddr_in from{};
            int size = sizeof(from);
            const int length = recvfrom(discovery.value, reinterpret_cast<char*>(request.data()), int(request.size()), 0,
                                       reinterpret_cast<sockaddr*>(&from), &size);
            if (length == SOCKET_ERROR)
                return;
            if (length != int(DiscoveryQuerySize) || !std::equal(DiscoveryQuery.begin(), DiscoveryQuery.end(), request.begin()) ||
                request[4] != DiscoveryFormat || !onLocalLink(from, advertisedLinks, boundAddress))
                continue;
            Wire::Writer response;
            response.data.insert(response.data.end(), DiscoveryOffer.begin(), DiscoveryOffer.end());
            response.data.insert(response.data.end(), request.begin() + 4, request.begin() + 5 + Credential{}.size());
            response.u16(Wire::ProtocolVersion);
            response.u16(port);
            response.u8(std::uint8_t(settings.mode));
            response.u8(std::uint8_t(std::bitset<MaxPlayers>(roster).count()));
            response.u8(capacity);
            response.u8(std::uint8_t((passwordProtected ? 1 : 0) | (status != SessionStatus::Lobby ? 2 : 0)));
            response.data.insert(response.data.end(), settings.serverName.begin(), settings.serverName.end());
            sendto(discoveryReply.value, reinterpret_cast<const char*>(response.data.data()), int(response.data.size()), 0,
                   reinterpret_cast<const sockaddr*>(&from), size);
            ++discoveryReplies;
        }
    }

    void pollHost(Time now)
    {
        replyToDiscovery(now);
        acceptConnections(now);
        for (auto& client : clients)
        {
            receive(client, now, [this](Connection& from, Frame& packet) { return hostPacket(from, packet); });
            if (client.queuedJoin && ((status == SessionStatus::Running && !competitionFinished) || canJoinBriefing()) &&
                client.dropped == DisconnectReason::None && !client.closing)
            {
                client.queuedJoin = false;
                const auto name = std::exchange(client.requestedName, {});
                admit(client, name);
            }
            if (client.pendingJoin && !client.closing && (now > client.admissionDeadline || historyOverflow))
                reject(client, DisconnectReason::JoinWorldUnavailable);
            const bool waitingForMissionReady = status == SessionStatus::Transitioning && hostLoaded &&
                !client.pendingJoin && client.slot != UnassignedSlot && !(ready & playerBit(client.slot));
            // Synchronous native loads can defer heartbeat replies. The existing
            // mission-ready deadline still bounds the wait for an assigned seat.
            if (waitingForMissionReady && now - transitionStart > MissionReadyTimeout)
                markFailure(client, "mission-ready-timeout", DisconnectReason::Timeout);
            serviceTimers(client, now, client.slot == UnassignedSlot && !client.queuedJoin, waitingForMissionReady);
            if (status == SessionStatus::Running || restoreSending)
                sendCatchup(client, restoreSending);
            flush(client, now);
            if (status == SessionStatus::Running && !client.closing && !client.syncAfter && !client.waitingForRejoinLoad &&
                client.dropped == DisconnectReason::None && client.slot != UnassignedSlot &&
                client.output.size() - client.sent < SnapshotQueueTarget)
            {
                for (auto& snapshot : client.deferredPlayers)
                {
                    if (!snapshot.empty())
                    {
                        queueFrame(client, Message::Player, snapshot);
                        snapshot.clear();
                    }
                }
                while (!client.deferredState.empty() && client.output.size() - client.sent < SnapshotQueueTarget)
                {
                    auto next = client.deferredState.upper_bound(client.deferredCursor);
                    if (next == client.deferredState.end())
                        next = client.deferredState.begin();
                    const auto type = Message(next->first >> 56);
                    if (!queueFrame(client, type, next->second))
                        break;
                    client.deferredCursor = next->first;
                    client.deferredState.erase(next);
                }
                flush(client, now);
            }
        }
        const auto previousRoster = roster;
        for (auto it = clients.begin(); it != clients.end();)
        {
            if (it->dropped == DisconnectReason::None && !(it->closing && it->output.empty()))
            {
                ++it;
                continue;
            }
            // Send a FIN after the removal notice while the peer may still be sending gameplay commands.
            if (it->removed && it->dropped == DisconnectReason::None)
                shutdown(it->handle.value, SD_SEND);
            reportTransport(*it, now);
            if (it->pendingJoin)
            {
                if (it->removed || !it->pendingCompetitiveReturn || it->dropped == DisconnectReason::ProtocolError)
                {
                    credentials[it->slot] = {};
                    reservedUntil[it->slot] = {};
                    members[it->slot] = {};
                }
                if (it->removed)
                    event({EventKind::PeerLeft, it->slot, mission, DisconnectReason::PlayerRemoved});
            }
            else if (it->slot != UnassignedSlot)
            {
                roster &= ~playerBit(it->slot);
                appearanceSlots &= ~playerBit(it->slot);
                for (auto& votes : difficultyVotes)
                    votes = std::uint8_t(votes & roster);
                ready &= roster;
                presented &= roster;
                skipVotes = std::uint8_t(skipVotes & roster);
                lastPlayers[it->slot].reset();
                for (auto& recipient : clients)
                    recipient.deferredPlayers[it->slot].clear();
                const bool preserveCheckpointSeat = status == SessionStatus::Lobby && checkpointLobby;
                if (preserveCheckpointSeat)
                {
                    members[it->slot].ready = false;
                    members[it->slot].pingMs = -1;
                }
                else if (status == SessionStatus::Lobby)
                    members[it->slot] = {};
                // A clean guest exit can reopen the game and present the same
                // credential, just like a guest whose connection dropped.
                const bool campaignSeat = settings.mode == GameMode::Campaign &&
                    (status == SessionStatus::Running || status == SessionStatus::Failing ||
                     (status == SessionStatus::Transitioning && repeatTransition));
                const bool competitiveSeat = competitive(settings.mode) && settings.allowRunningJoins &&
                    (status == SessionStatus::Running || status == SessionStatus::Transitioning);
                if ((campaignSeat || competitiveSeat) && !it->removed &&
                    it->dropped != DisconnectReason::ProtocolError && !historyOverflow)
                    reservedUntil[it->slot] = campaignSeat && settings.lives == LivesMode::ThreeLives ?
                        Time::max() : now + limits.reconnect;
                else if (!preserveCheckpointSeat)
                {
                    reservedUntil[it->slot] = {};
                    credentials[it->slot] = {};
                }
                const auto reason = it->removed ? DisconnectReason::PlayerRemoved :
                    it->voluntary ? DisconnectReason::VoluntaryLeave : it->dropped;
                event({EventKind::PeerLeft, it->slot, mission, reason});
            }
            it = clients.erase(it);
        }
        if (previousRoster != roster)
            announce(Message::Roster, rosterMessage(roster));
        resumeWhenReady();
    }

    void sendGreeting(Connection& connection)
    {
        if (status == SessionStatus::Reconnecting && ownCredential)
        {
            Bytes request{slot, mission};
            request.insert(request.end(), hello.begin(), hello.end());
            request.insert(request.end(), ownCredential->begin(), ownCredential->end());
            request.push_back(generation);
            request.push_back(rejoinLoading ? 1 : 0);
            queue(connection, Message::Rejoin, request);
        }
        else
        {
            Bytes greeting = hello;
            greeting.insert(greeting.end(), joinName.begin(), joinName.end());
            queue(connection, Message::Hello, greeting);
        }
    }

    void preferSavedSeat(const RejoinTicket& ticket, bool interactive)
    {
        slot = ticket.slot;
        capacity = MaxPlayers;
        mission = ticket.mission;
        ownCredential = ticket.credential;
        manual = true;
        rejoinLoading = true;
        status = SessionStatus::Reconnecting;
        const auto now = Clock::now();
        reconnectUntil = now + (interactive ? std::min(limits.reconnect, limits.handshake + limits.idle) : limits.reconnect);
        nextAttempt = now;
        interactiveRejoin = interactive;
    }

    bool connectClient(const Endpoint& endpoint, const Compatibility& compatibility, const std::string& playerName,
                       const std::string& password, std::string& error, const RejoinTicket* saved = nullptr)
    {
        sockaddr_in address{};
        if (!configure(endpoint, address, compatibility, error))
            return false;
        if (endpoint.port == 0)
            return fail("Joining requires a host port greater than zero", error);
        remoteAddress = address;
        manual = !playerName.empty();
        joinName = playerName;
        joinPassword = password;
        if (saved && saved->endpoint.address == endpoint.address && saved->endpoint.port == endpoint.port &&
            saved->slot < MaxPlayers && saved->mission && saved->mission <= LastCampaignMission)
        {
            preferSavedSeat(*saved, true);
            error.clear();
            return true;
        }
        status = SessionStatus::Connecting;
        const int code = openServer(Clock::now());
        if (code)
        {
            clearJoinPassword();
            return fail("Host unavailable (" + std::to_string(code) + ")", error);
        }
        error.clear();
        return true;
    }

    int openServer(Time now)
    {
        Socket connection(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
        if (!connection || !nonblocking(connection))
        {
            const int code = WSAGetLastError();
            reportTransport(connection ? "connect-nonblocking" : "connect-socket",
                            DisconnectReason::HostUnavailable, code, now, nullptr, true);
            return code;
        }
        setNoDelay(connection);
        const int result = connect(connection.value, reinterpret_cast<const sockaddr*>(&remoteAddress), sizeof(remoteAddress));
        const int code = result != 0 ? WSAGetLastError() : 0;
        if (code && code != WSAEWOULDBLOCK)
        {
            reportTransport("connect", DisconnectReason::HostUnavailable, code, now, nullptr, true);
            return code;
        }
        connecting = result != 0;
        server.emplace(std::move(connection), now, stats);
        if (!connecting)
            sendGreeting(*server);
        return 0;
    }

    bool beginReconnect(Time now, DisconnectReason reason)
    {
        const bool progressing = status == SessionStatus::Transitioning &&
            (repeatTransition || (dedicated && competitive(settings.mode)));
        if (host || (status != SessionStatus::Running && status != SessionStatus::Failing && !progressing) ||
            !ownCredential || pendingAdmission || (competitive(settings.mode) && !settings.allowRunningJoins))
            return false;
        status = SessionStatus::Reconnecting;
        clearAppearanceSelection();
        server.reset();
        connecting = false;
        syncPending = false;
        reconnectUntil = now + limits.reconnect;
        nextAttempt = now;
        interactiveRejoin = false;
        events.clear();
        worldEvents.clear();
        objectEvents.clear();
        event({EventKind::ReconnectStarted, slot, mission, reason});
        return true;
    }

    void dropServer(DisconnectReason reason, Time now, bool voluntary = false)
    {
        if (reason == DisconnectReason::JoinGameRequired && status == SessionStatus::Reconnecting &&
            interactiveRejoin && !joinName.empty())
        {
            // The authority explicitly offered ordinary admission. Its fresh greeting still checks
            // the current match policy, password, name and capacity. Explicit reconnect stops here.
            server.reset();
            slot = UnassignedSlot;
            mission = 0;
            ownCredential.reset();
            rejoinLoading = interactiveRejoin = false;
            status = SessionStatus::Connecting;
            if (openServer(now) == 0)
                return;
            reason = DisconnectReason::HostUnavailable;
        }
        const bool retryable = !voluntary && (reason == DisconnectReason::PeerClosed ||
            reason == DisconnectReason::Timeout || reason == DisconnectReason::TransportError);
        if (retryable && beginReconnect(now, reason))
            return;
        if (retryable && status == SessionStatus::Reconnecting && now < reconnectUntil)
        {
            server.reset();
            connecting = false;
            nextAttempt = now + ReconnectInterval;
            return;
        }
        const bool rejected = !voluntary && joinRejected(reason);
        const bool clean = reason == DisconnectReason::HostStopped || reason == DisconnectReason::PeerClosed;
        event({rejected ? EventKind::Rejected : EventKind::Disconnected, slot, mission, reason});
        reset();
        status = clean ? SessionStatus::Stopped : SessionStatus::Failed;
        lastError = describe(reason);
    }

    void pollClient(Time now)
    {
        if (status == SessionStatus::Reconnecting && now >= reconnectUntil)
        {
            dropServer(rejoinFailure, now);
            return;
        }
        if (!server)
        {
            if (status == SessionStatus::Reconnecting && now >= nextAttempt)
            {
                nextAttempt = now + ReconnectInterval;
                if (const int code = openServer(now); interactiveRejoin && code == WSAECONNREFUSED)
                    dropServer(DisconnectReason::HostUnavailable, now);
            }
            return;
        }
        auto& connection = *server;
        if (connecting)
        {
            int code = 0;
            const char* operation = nullptr;
            if (connected(connection, code, operation))
            {
                connecting = false;
                sendGreeting(connection);
            }
            else if (code)
            {
                const auto reason = status == SessionStatus::Connecting ||
                    (interactiveRejoin && code == WSAECONNREFUSED) ? DisconnectReason::HostUnavailable :
                    DisconnectReason::TransportError;
                reportTransport(operation, reason, code, now, &connection, true);
                dropServer(reason, now);
                if (status == SessionStatus::Failed)
                    lastError += " (" + std::to_string(code) + ")";
                return;
            }
            else
            {
                serviceTimers(connection, now, true);
                if (connection.dropped != DisconnectReason::None)
                {
                    if (connection.dropped == DisconnectReason::Timeout)
                    {
                        rejoinFailure = DisconnectReason::Timeout;
                        connection.failedOperation = "connect-timeout";
                    }
                    reportTransport(connection, now, true);
                    dropServer(connection.dropped, now);
                }
                return;
            }
        }
        receive(connection, now, [this](Connection& from, Frame& packet) { return clientPacket(from, packet); });
        serviceTimers(connection, now, (status == SessionStatus::Connecting && !waitingToJoin) || status == SessionStatus::Reconnecting);
        flush(connection, now);
        if (connection.dropped != DisconnectReason::None)
        {
            if (connection.dropped == DisconnectReason::Timeout)
            {
                rejoinFailure = DisconnectReason::Timeout;
                if (status == SessionStatus::Reconnecting)
                    connection.failedOperation = "rejoin-response-timeout";
            }
            reportTransport(connection, now, true);
            dropServer(connection.dropped, now, connection.voluntary);
        }
    }

    Timeouts limits;
    bool winsock = false;
    bool host = false;
    bool connecting = false;
    SessionStatus status = SessionStatus::Stopped;
    std::uint8_t capacity = 0;
    bool manual = false;
    Character preferredCharacter = Character::Auto;
    UniformColor preferredUniform = UniformColor::Green;
    LobbySettings settings{};
    std::array<LobbyPlayer, MaxPlayers> members{};
    std::array<Team, MaxPlayers> teamPattern{};
    std::uint16_t lobbyRevision = 1;
    std::string joinName;
    std::string joinPassword;
    bool passwordProtected = false;
    Credential passwordSalt{};
    PasswordKey hostPasswordKey{};
    bool dedicated = false;
    bool hostLoaded = false;
    std::uint8_t slot = UnassignedSlot;
    PlayerMask roster = 0;
    std::uint8_t mission = 0;
    std::uint8_t generation = 0;
    bool freshMissionStart = false;
    bool repeatTransition = false;
    bool competitionFinished = false;
    PlayerMask ready = 0;
    std::uint8_t difficulty = 1;
    void registerSkipVote(std::uint8_t voter)
    {
        const auto mask = std::uint8_t(playerBit(voter) & playersMask(MaxCampaignPlayers));
        if ((roster & presented & ~appearanceSlots & mask) && !(skipVotes & mask))
        {
            skipVotes |= mask;
            announce(Message::SkipTally, {generation, presentationSequence, skipVotes});
        }
    }

    bool registerDifficultyVote(std::uint8_t voter, std::uint8_t skill)
    {
        const auto mask = std::uint8_t(playerBit(voter));
        if (presentation != Presentation::Briefing || skill >= difficultyVotes.size() ||
            !(roster & presented & ~appearanceSlots & mask))
            return false;
        if (difficultyVotes[skill] & mask)
            return true;
        for (auto& votes : difficultyVotes)
            votes &= ~mask;
        difficultyVotes[skill] |= mask;
        announce(Message::BriefingDifficultyTally, {generation, presentationSequence,
            difficultyVotes[0], difficultyVotes[1], difficultyVotes[2]});
        return true;
    }

    std::uint8_t presentationSequence = 0;
    std::uint16_t presentationFilm = 0;
    std::array<std::uint8_t, 3> difficultyVotes{};
    std::uint8_t skipVotes = 0;
    bool showPresentation = false;
    Presentation presentation = Presentation::None;
    PresentationAdvance presentationAdvance = PresentationAdvance::Playback;
    PlayerMask finishedPresentation = 0;
    PlayerMask presented = 0;
    Time transitionStart{};
    std::uint16_t port = 0;
    Bytes hello;
    bool customMap = false;
    Socket listener, discovery, discoveryReply;
    std::vector<LocalLink> advertisedLinks;
    std::uint32_t boundAddress = 0;
    Time discoveryEpoch{};
    unsigned discoveryReplies = 0;
    std::vector<Connection> clients;
    std::optional<Connection> server;
    std::optional<std::uint32_t> lastSent;
    std::array<std::optional<std::uint32_t>, MaxPlayers> lastPlayers{};
    std::vector<Event> events;
    std::map<std::uint64_t, Event> worldEvents;
    std::map<std::uint64_t, Event> objectEvents;
    sockaddr_in remoteAddress{};
    std::array<Credential, MaxPlayers> credentials{};
    std::array<Time, MaxPlayers> reservedUntil{};
    std::vector<std::string> removedNames;
    std::optional<Credential> ownCredential;
    std::map<std::uint64_t, Frame> history;
    bool historyOverflow = false;
    bool checkpointLobby = false;
    bool pendingAdmission = false;
    PlayerMask appearanceSlots = 0;
    bool waitingForAppearance = false;
    bool chooseActiveAppearance = false;
    bool interactiveRejoin = false;
    DisconnectReason rejoinFailure = DisconnectReason::HostUnavailable;
    bool waitingToJoin = false;
    bool restoreStaged = false;
    bool restoreSending = false;
    bool restoreReceiving = false;
    bool syncPending = false;
    bool rejoinLoading = false;
    Time reconnectUntil{};
    Time nextAttempt{};
    SessionStats stats;
    std::string lastError;
};

struct LanBrowser::Impl
{
    ~Impl()
    {
        socket = {};
        if (winsock)
            WSACleanup();
    }

    void send()
    {
        for (const auto& address : destinations)
            sendto(socket.value, reinterpret_cast<const char*>(request.data()), int(request.size()), 0,
                   reinterpret_cast<const sockaddr*>(&address), sizeof(address));
    }

    bool readOffer(const Bytes& reply, sockaddr_in& remote, LanOffer& offer) const
    {
        constexpr std::size_t Prefix = 5 + Credential{}.size();
        constexpr std::size_t NameOffset = Prefix + 8;
        if (reply.size() <= NameOffset || reply.size() > NameOffset + MaxServerName ||
            !std::equal(DiscoveryOffer.begin(), DiscoveryOffer.end(), reply.begin()) ||
            !std::equal(request.begin() + 4, request.begin() + Prefix, reply.begin() + 4) ||
            !onLocalLink(remote, links))
            return false;
        const Bytes body(reply.begin() + Prefix, reply.end());
        Wire::Reader data(body);
        offer.protocol = data.u16();
        offer.endpoint.port = data.u16();
        offer.mode = static_cast<GameMode>(data.u8());
        offer.players = data.u8();
        offer.capacity = data.u8();
        const auto flags = data.u8();
        offer.serverName.assign(reply.begin() + NameOffset, reply.end());
        if (!offer.endpoint.port || offer.mode > GameMode::CaptureThePlans || !offer.protocol ||
            !offer.players || offer.players > offer.capacity || offer.capacity > maxLobbyCapacity(offer.mode) || flags > 3 ||
            !nameValid(offer.serverName, MaxServerName))
            return false;
        char address[INET_ADDRSTRLEN]{};
        if (!InetNtopA(AF_INET, &remote.sin_addr, address, sizeof(address)))
            return false;
        offer.endpoint.address = address;
        offer.password = (flags & 1) != 0;
        offer.running = (flags & 2) != 0;
        offer.compatible = offer.protocol == Wire::ProtocolVersion;
        return true;
    }

    bool winsock = false;
    Socket socket;
    Bytes request;
    std::vector<LocalLink> links;
    std::vector<sockaddr_in> destinations;
    std::vector<LanOffer> offers;
    Time deadline{}, repeat{};
};

LanBrowser::LanBrowser() : m(std::make_unique<Impl>()) {}
LanBrowser::~LanBrowser() = default;

bool LanBrowser::refresh(std::string& error, bool localMachineOnly)
{
    stop();
    error.clear();
    if (!m->winsock)
    {
        WSADATA sockets{};
        if (WSAStartup(MAKEWORD(2, 2), &sockets))
        {
            error = "Windows sockets could not start LAN discovery.";
            return false;
        }
        m->winsock = true;
    }
    Socket query(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    Credential nonce{};
    const BOOL broadcast = TRUE;
    if (!query || !nonblocking(query) || !issueCredential(nonce) ||
        (!localMachineOnly && setsockopt(query.value, SOL_SOCKET, SO_BROADCAST,
                       reinterpret_cast<const char*>(&broadcast), sizeof(broadcast))))
    {
        error = "Could not start the LAN browser.";
        return false;
    }
    m->socket = std::move(query);
    m->request.assign(DiscoveryQuery.begin(), DiscoveryQuery.end());
    m->request.push_back(DiscoveryFormat);
    m->request.insert(m->request.end(), nonce.begin(), nonce.end());
    m->request.resize(DiscoveryQuerySize);
    m->links = localLinks(localMachineOnly);
    sockaddr_in destination{};
    discoveryAddress(destination, 0x7f000001u, DiscoveryPort);
    m->destinations.push_back(destination);
    for (const auto& link : m->links)
    {
        if ((link.address >> 24) == 127 || (~link.mask) < 3)
            continue;
        discoveryAddress(destination, link.address | ~link.mask, DiscoveryPort);
        if (std::none_of(m->destinations.begin(), m->destinations.end(), [&](const sockaddr_in& existing) {
                return existing.sin_addr.s_addr == destination.sin_addr.s_addr;
            }))
            m->destinations.push_back(destination);
    }
    const auto now = Clock::now();
    m->deadline = now + std::chrono::seconds(2);
    m->repeat = now + std::chrono::milliseconds(450);
    m->send();
    return true;
}

void LanBrowser::poll()
{
    if (!m->socket)
        return;
    const auto now = Clock::now();
    if (m->repeat != Time{} && now >= m->repeat)
    {
        m->repeat = {};
        m->send();
    }
    for (unsigned received = 0; received < 8; ++received)
    {
        std::array<char, DiscoveryQuerySize + 1> bytes{};
        sockaddr_in remote{};
        int addressSize = sizeof(remote);
        const int length = recvfrom(m->socket.value, bytes.data(), int(bytes.size()), 0,
                                    reinterpret_cast<sockaddr*>(&remote), &addressSize);
        if (length == SOCKET_ERROR)
            break;
        LanOffer offer;
        if (!m->readOffer(Bytes(bytes.begin(), bytes.begin() + length), remote, offer))
            continue;
        const auto existing = std::find_if(m->offers.begin(), m->offers.end(), [&](const LanOffer& item) {
            return item.endpoint.port == offer.endpoint.port && item.endpoint.address == offer.endpoint.address;
        });
        if (existing != m->offers.end())
            *existing = std::move(offer);
        else if (m->offers.size() < 64)
            m->offers.push_back(std::move(offer));
    }
    if (now >= m->deadline)
        m->socket = {};
}

void LanBrowser::stop()
{
    m->socket = {};
    m->offers.clear();
    m->destinations.clear();
    m->links.clear();
}

bool LanBrowser::scanning() const { return bool(m->socket); }
const std::vector<LanOffer>& LanBrowser::offers() const { return m->offers; }

void setTransportDiagnosticSink(TransportDiagnosticSink sink)
{
    transportSink = sink;
}

Session::Session(Timeouts timeouts) : m(std::make_unique<Impl>(timeouts)) {}
Session::~Session() = default;

bool Session::host(const Endpoint& endpoint, const Compatibility& compatibility, std::uint8_t slots, std::string& error, GameMode mode, bool dedicated)
{
    sockaddr_in address{};
    if (!m->configure(endpoint, address, compatibility, error, dedicated))
        return false;
    if (mode != GameMode::Campaign && !competitive(mode))
        return m->fail("Invalid game mode", error);
    if (slots < 2 || slots > maxLobbyCapacity(mode))
        return m->fail("Host supports 2 through " + std::to_string(maxLobbyCapacity(mode)) + " slots in this mode", error);
    Socket listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (!listener || !nonblocking(listener))
        return m->fail("Cannot create a nonblocking host socket", error);
    const int exclusive = 1;
    if (setsockopt(listener.value, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0)
        return m->fail("Cannot reserve an exclusive host port", error);
    if (bind(listener.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || listen(listener.value, MaxPlayers) != 0)
    {
        const int reason = WSAGetLastError();
        const auto location = endpoint.address + ":" + std::to_string(endpoint.port);
        return m->fail(reason == WSAEADDRINUSE ? "The listening port is already in use at " + location :
            "Cannot listen on " + location + " (Windows socket error " + std::to_string(reason) + ")", error);
    }
    int size = sizeof(address);
    if (getsockname(listener.value, reinterpret_cast<sockaddr*>(&address), &size) != 0)
        return m->fail("Cannot determine the bound host port", error);
    m->listener = std::move(listener);
    m->boundAddress = ntohl(address.sin_addr.s_addr);
    m->port = ntohs(address.sin_port);
    m->capacity = m->settings.capacity = slots;
    m->settings.mode = mode;
    if (competitive(mode))
    {
        if (!dedicated)
            m->members[0].team = teamMode(mode) ? Team::Rebels : Team::Auto;
        m->settings.allowRecovery = m->settings.showPresentation = false;
    }
    m->host = true;
    m->status = SessionStatus::Lobby;
    m->dedicated = dedicated;
    m->slot = dedicated ? UnassignedSlot : 0;
    m->roster = playerBit(m->slot);
    error.clear();
    return true;
}

bool Session::join(const Endpoint& endpoint, const Compatibility& compatibility, std::string& error)
{
    return m->connectClient(endpoint, compatibility, {}, {}, error);
}

bool Session::hostLobby(const Endpoint& endpoint, const Compatibility& compatibility, const LobbySettings& settings,
                        const std::string& playerName, const std::string& password, std::string& error, bool dedicated)
{
    if ((!dedicated && !nameValid(playerName, MaxPlayerName)) || !lobbyValid(settings) || password.size() > MaxLobbyPassword)
    {
        error = "Invalid lobby settings or name. Use a readable name and a password of at most 128 bytes";
        return false;
    }
    Credential salt{};
    PasswordKey key{};
    const bool protectedLobby = !password.empty();
    if (protectedLobby && (!issueCredential(salt) || !passwordKey(password, salt, key)))
    {
        SecureZeroMemory(key.data(), key.size());
        error = "Cannot initialize password protection";
        return false;
    }
    const bool opened = host(endpoint, compatibility, settings.capacity, error, settings.mode, dedicated);
    if (opened)
    {
        m->manual = true;
        m->settings = settings;
        if (!dedicated)
            m->members[0] = {playerName, true, 0, teamMode(settings.mode) ? Team::Rebels : Team::Auto};
        m->passwordProtected = protectedLobby;
        m->passwordSalt = salt;
        m->hostPasswordKey = key;
    }
    SecureZeroMemory(key.data(), key.size());
    return opened;
}

bool Session::joinLobby(const Endpoint& endpoint, const Compatibility& compatibility, const std::string& playerName,
                        const std::string& password, std::string& error, Character preferred, UniformColor uniform,
                        bool chooseActiveAppearance, const RejoinTicket* preferredSeat)
{
    if (!nameValid(playerName, MaxPlayerName) || password.size() > MaxLobbyPassword)
    {
        error = "Use a readable player name and a password of at most 128 bytes";
        return false;
    }
    const bool opened = m->connectClient(endpoint, compatibility, playerName, password, error, preferredSeat);
    if (opened)
    {
        m->preferredCharacter = preferred;
        m->preferredUniform = uniform;
        m->chooseActiveAppearance = chooseActiveAppearance;
    }
    return opened;
}

bool Session::setLanAdvertised(bool enabled, std::string& error)
{
    error.clear();
    if (!enabled)
    {
        m->discovery = Socket{};
        m->discoveryReply = Socket{};
        m->advertisedLinks.clear();
        return true;
    }
    if (!m->host || m->status != SessionStatus::Lobby)
    {
        error = "Open a host lobby before advertising it on the LAN.";
        return false;
    }
    if (m->discovery)
        return true;
    Socket receiver(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)), sender(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (!receiver || !sender || !nonblocking(receiver) || !nonblocking(sender))
    {
        error = "Could not open LAN discovery sockets.";
        return false;
    }
    sockaddr_in bindAddress{};
    discoveryAddress(bindAddress, (m->boundAddress >> 24) == 127 ? m->boundAddress : 0, DiscoveryPort);
    const BOOL exclusive = TRUE;
    if (setsockopt(receiver.value, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) ||
        bind(receiver.value, reinterpret_cast<const sockaddr*>(&bindAddress), sizeof(bindAddress)) == SOCKET_ERROR)
    {
        error = "LAN discovery port 23416 is already in use or unavailable. Direct IPv4 joins are still available.";
        return false;
    }
    discoveryAddress(bindAddress, m->boundAddress, 0);
    if (bind(sender.value, reinterpret_cast<const sockaddr*>(&bindAddress), sizeof(bindAddress)) == SOCKET_ERROR)
    {
        error = "Could not bind LAN replies to the selected game interface.";
        return false;
    }
    m->advertisedLinks = localLinks((m->boundAddress >> 24) == 127);
    m->discovery = std::move(receiver);
    m->discoveryReply = std::move(sender);
    return true;
}

bool Session::lanAdvertised() const { return bool(m->discovery); }

bool Session::manualLobby() const { return m->manual; }
const LobbySettings& Session::lobbySettings() const { return m->settings; }
const LobbyPlayer& Session::lobbyPlayer(std::uint8_t slot) const
{
    static const LobbyPlayer empty;
    return slot < MaxPlayers ? m->members[slot] : empty;
}

bool Session::updateLobby(const LobbySettings& requested)
{
    auto settings = requested;
    if (m->customMap)
    {
        settings.mission = 1;
        settings.showPresentation = false;
    }
    if (!m->host || !m->manual || m->status != SessionStatus::Lobby || m->checkpointLobby ||
        !lobbyValid(settings) || (m->roster & ~playersMask(settings.capacity)) ||
        (m->botSlots() && !botsAllowed(settings.mode, settings.mission)))
        return false;
    const auto before = m->lobbyConfig();
    m->settings = settings;
    m->capacity = settings.capacity;
    if (m->lobbyConfig() == before)
        return true;
    if (++m->lobbyRevision == 0)
        m->lobbyRevision = 1;
    m->announce(Message::LobbyConfig, m->lobbyConfig());
    for (std::uint8_t peer = 0; peer < m->capacity; ++peer)
    {
        if (!(m->roster & playerBit(peer)))
            continue;
        auto& member = m->members[peer];
        if (!teamMode(settings.mode))
            member.team = Team::Auto;
        else if (member.team == Team::Auto)
            member.team = member.bot ? (member.character == Character::Stormtrooper ? Team::Imperials : Team::Rebels) :
                m->balanceTeam(peer, m->roster & playersMask(peer));
        if (!characterAllowed(member.character, settings.mode, member.team))
            member.character = Character::Auto;
        if (!uniformAllowed(member.uniform, member.character, settings.mode))
            member.uniform = UniformColor::Green;
        member.ready = member.bot || (!m->dedicated && !peer);
        m->announce(Message::LobbyMember, m->lobbyMember(peer));
    }
    return true;
}

std::uint16_t Session::lobbyRevision() const { return m->lobbyRevision; }

bool Session::setLobbyReady(bool ready)
{
    if (m->host || !m->manual || m->status != SessionStatus::Lobby || !m->server ||
        m->members[m->slot].name.empty())
        return false;
    Wire::Writer data;
    data.u16(m->lobbyRevision);
    data.u8(static_cast<std::uint8_t>(ready));
    return queue(*m->server, Message::LobbyReady, data.data);
}

bool Session::canStartLobby() const
{
    if (!m->host || !m->manual || m->status != SessionStatus::Lobby || (m->dedicated ? m->roster == 0 : m->roster <= 1) ||
        (teamMode(m->settings.mode) && !m->bothTeams()))
        return false;
    for (std::uint8_t peer = m->dedicated ? 0 : 1; peer < m->capacity; ++peer)
    {
        if ((m->roster & playerBit(peer)) ? !m->members[peer].ready :
            (m->checkpointLobby && m->credentials[peer] != Credential{}))
            return false;
    }
    return true;
}

bool Session::startLobby()
{
    const auto& settings = m->settings;
    return start(settings.mission, settings.difficulty, settings.showPresentation, settings.resourceMode, settings.allowCheats);
}

bool Session::start(std::uint8_t mission, std::uint8_t difficulty, bool presentation, ResourceMode resources, bool allowCheats, bool restore)
{
    if (m->customMap)
    {
        mission = 1;
        presentation = false;
    }
    if (!m->host || m->status != SessionStatus::Lobby || (m->dedicated ? m->roster == 0 : m->roster <= 1) || !mission || mission > LastCampaignMission || difficulty > 2)
        return false;
    if (m->manual && (!canStartLobby() || mission != m->settings.mission || difficulty != m->settings.difficulty ||
                      presentation != m->settings.showPresentation || resources != m->settings.resourceMode || allowCheats != m->settings.allowCheats))
        return false;
    if (resources > ResourceMode::Respawning ||
        (competitive(m->settings.mode) && ((m->settings.mode == GameMode::CaptureThePlans && mission > 2) ||
            presentation || allowCheats || restore)) ||
        (teamMode(m->settings.mode) && !m->bothTeams()) || (m->botSlots() && !botsAllowed(m->settings.mode, mission)))
        return false;
    if (m->checkpointLobby)
    {
        for (std::uint8_t peer = m->dedicated ? 0 : 1; peer < m->capacity; ++peer)
            if (m->credentials[peer] != Credential{} && !(m->roster & playerBit(peer)))
                return false;
        m->checkpointLobby = false;
        restore = true;
    }
    m->settings.resourceMode = resources;
    m->settings.allowCheats = allowCheats;
    const auto limits = m->settings.deathmatch;
    Bytes start{mission, difficulty, std::uint8_t(presentation), std::uint8_t(resources),
        std::uint8_t((allowCheats ? 1 : 0) | (restore ? 2 : 0) | (ruleBits(m->settings) << 2)), std::uint8_t(m->settings.mode), limits.fragLimit,
        std::uint8_t(limits.seconds >> 8), std::uint8_t(limits.seconds), competitiveOptions(m->settings), limits.plansReturnSeconds};
    for (const auto& member : m->members)
        start.push_back(std::uint8_t(member.team));
    const auto bots = m->botFactions();
    Wire::Writer factions;
    factions.u32(bots[0]);
    factions.u32(bots[1]);
    start.insert(start.end(), factions.data.begin(), factions.data.end());
    const auto epoch = m->generation ? nextGeneration(m->generation) : mission;
    start.push_back(epoch);
    m->announce(Message::Start, start);
    m->freshMissionStart = !restore;
    m->removedNames.clear();
    m->status = presentation || m->manual || restore || competitive(m->settings.mode) ? SessionStatus::Transitioning : SessionStatus::Running;
    m->transitionStart = Clock::now();
    m->mission = mission;
    m->generation = epoch;
    m->difficulty = difficulty;
    m->showPresentation = presentation;
    m->event({EventKind::SessionStarted, 0, mission});
    return true;
}

bool Session::returnToLobby()
{
    if (!m->host || !m->manual ||
        (!m->canSelectAppearance() && m->status != SessionStatus::Failing))
        return false;
    m->cancelPendingJoins();
    m->announce(Message::ReturnLobby, {m->generation});
    m->returnToLobbyState();
    if (++m->lobbyRevision == 0)
        m->lobbyRevision = 1;
    m->announce(Message::LobbyConfig, m->lobbyConfig());
    for (std::uint8_t peer = 0; peer < m->capacity; ++peer)
        if (m->roster & playerBit(peer))
            m->announce(Message::LobbyMember, m->lobbyMember(peer));
    return true;
}

bool Session::beginAppearanceSelection()
{
    if (!m->manual || !m->canSelectAppearance() || m->syncPending || (m->dedicated && m->host) ||
        selectingAppearance() || m->waitingForAppearance)
        return false;
    if (m->host)
        return m->setParticipantAppearance(m->slot, true, Character::Auto, UniformColor::Green);
    if (!m->server)
        return false;
    const auto stage = m->presentation == Presentation::Briefing ? m->presentationSequence : std::uint8_t{};
    m->waitingForAppearance = queue(*m->server, Message::AppearanceRequest, {m->generation, stage, 0, 0, 0});
    return m->waitingForAppearance;
}

bool Session::confirmAppearanceSelection(Character character, UniformColor uniform)
{
    if (!selectingAppearance() || m->waitingForAppearance)
        return false;
    if (m->host)
        return m->setParticipantAppearance(m->slot, false, character, uniform);
    if (!m->server || !characterAllowed(character, m->settings.mode, m->members[m->slot].team) ||
        !uniformAllowed(uniform, character, m->settings.mode))
        return false;
    const auto stage = m->presentation == Presentation::Briefing ? m->presentationSequence : std::uint8_t{};
    m->waitingForAppearance = queue(*m->server, Message::AppearanceRequest,
        {m->generation, stage, 1, std::uint8_t(character), std::uint8_t(uniform)});
    return m->waitingForAppearance;
}

bool Session::selectingAppearance() const
{
    return m->canSelectAppearance() && (m->appearanceSlots & playerBit(m->slot));
}

bool Session::appearancePending() const { return m->waitingForAppearance; }

PlayerMask Session::activeMembership() const { return m->roster & ~m->appearanceSlots; }

bool Session::advanceMission()
{
    if (!m->host || m->status != SessionStatus::Running || m->mission >= LastCampaignMission ||
        m->settings.mode != GameMode::Campaign)
        return false;
    m->cancelPendingJoins();
    const auto next = static_cast<std::uint8_t>(m->mission + 1);
    m->announce(Message::Transition, {next});
    m->beginTransition(next);
    return true;
}

bool Session::restartCompetitiveMatch(std::uint8_t mission, std::optional<bool> crouchAnimations)
{
    if (!m->host || !m->dedicated || m->status != SessionStatus::Running || !m->roster ||
        !botsAllowed(m->settings.mode, mission) || (teamMode(m->settings.mode) && !m->bothTeams()))
        return false;
    m->cancelPendingJoins();
    if (crouchAnimations)
        m->settings.competitiveCrouchAnimations = *crouchAnimations;
    m->announce(Message::Transition, {mission, nextGeneration(m->generation),
        std::uint8_t(m->settings.competitiveCrouchAnimations)});
    m->settings.mission = mission;
    m->beginTransition(mission);
    return true;
}

bool Session::failMission()
{
    if (!m->host || m->status != SessionStatus::Running || !m->roster ||
        m->settings.mode != GameMode::Campaign || m->settings.lives != LivesMode::ThreeLives)
        return false;
    m->cancelPendingJoins();
    m->announce(Message::MissionFailed, {m->generation});
    m->beginFailure();
    return true;
}

bool Session::restartFailedMission()
{
    if (!m->host || m->status != SessionStatus::Failing)
        return false;
    m->announce(Message::RestartMission, {nextGeneration(m->generation)});
    m->beginTransition(m->mission, true);
    return true;
}

bool Session::restartingMission() const { return m->repeatTransition; }

bool Session::finishCampaign()
{
    if (!m->host || !m->showPresentation || m->status != SessionStatus::Running || m->mission != LastCampaignMission)
        return false;
    m->cancelPendingJoins();
    m->announce(Message::Finish, {m->mission});
    m->beginEnding();
    return true;
}

bool Session::setPresentation(Presentation step, std::uint8_t difficulty, std::uint16_t film, PresentationAdvance advance)
{
    if (!m->host || !m->showPresentation || difficulty > 2 || m->presentationSequence == 255
        || !validPresentationUpdate(m->status, m->presentation, step, m->presentationFilm, film, m->dedicated)
        || (m->presentation != Presentation::None && (m->presented & m->roster) != m->roster)
        || (advance != PresentationAdvance::Playback && (!skippable(m->presentation) || m->presentation == Presentation::Briefing))
        || (advance == PresentationAdvance::Continued && (step != m->presentation || !film))
        || (advance == PresentationAdvance::VoteSkip && (m->skipVotes & m->roster) != m->roster)
        || (m->presentation == Presentation::Briefing &&
            std::bitset<MaxPlayers>(skipVotes()).count() <= std::bitset<MaxPlayers>(m->roster).count() / 2))
        return false;
    if (m->presentation == Presentation::Briefing && step == Presentation::Launch)
        difficulty = agreedBriefingDifficulty().value_or(m->difficulty);
    m->announce(Message::Present, {m->generation, static_cast<std::uint8_t>(step), difficulty,
        static_cast<std::uint8_t>(film >> 8), static_cast<std::uint8_t>(film), static_cast<std::uint8_t>(advance)});
    ++m->presentationSequence;
    m->presentationFilm = film;
    m->presentationAdvance = advance;
    m->finishedPresentation = 0;
    if (advance != PresentationAdvance::Continued)
        m->skipVotes = 0;
    m->clearAppearanceSelection();
    m->presentation = step;
    m->difficulty = difficulty;
    m->presented = m->dedicated ? 0 : playerBit(m->slot);
    return true;
}

bool Session::voteToSkip(bool briefingConfirmation)
{
    if ((m->host && m->dedicated) || selectingAppearance() || m->waitingForAppearance ||
        !skippable(m->presentation) || briefingConfirmation != (m->presentation == Presentation::Briefing))
        return false;
    const auto own = playerBit(m->slot);
    if (m->skipVotes & own)
        return true;
    if (m->host)
        m->registerSkipVote(m->slot);
    else if (!m->server || !queue(*m->server, Message::SkipVote, {m->generation, m->presentationSequence}))
        return false;
    return true;
}

bool Session::voteBriefingDifficulty(std::uint8_t skill)
{
    if (skill > 2 || m->presentation != Presentation::Briefing || m->slot >= MaxCampaignPlayers ||
        selectingAppearance() || m->waitingForAppearance || !(m->roster & m->presented & playerBit(m->slot)))
        return false;
    return m->host ? m->registerDifficultyVote(m->slot, skill) :
        m->server && queue(*m->server, Message::BriefingDifficultyVote, {m->generation, m->presentationSequence, skill});
}

std::array<std::uint8_t, 3> Session::briefingDifficultyCounts() const
{
    std::array<std::uint8_t, 3> counts{};
    for (std::size_t i = 0; i < counts.size(); ++i)
        counts[i] = std::uint8_t(std::bitset<MaxCampaignPlayers>(m->difficultyVotes[i] & m->roster).count());
    return counts;
}

std::optional<std::uint8_t> Session::agreedBriefingDifficulty() const
{
    const auto eligible = std::uint8_t(m->roster);
    if (m->presentation == Presentation::Briefing && eligible)
        for (std::uint8_t skill = 0; skill < m->difficultyVotes.size(); ++skill)
            if ((m->difficultyVotes[skill] & eligible) == eligible)
                return skill;
    return std::nullopt;
}

std::uint8_t Session::skipVotes() const { return std::uint8_t(m->skipVotes & m->roster); }
std::uint8_t Session::presentationSequence() const { return m->presentationSequence; }
std::uint16_t Session::presentationFilm() const { return m->presentationFilm; }

PresentationAdvance Session::presentationAdvance() const { return m->presentationAdvance; }

bool Session::presentationSeen(bool finished)
{
    if (!skippable(m->presentation) || (finished && m->presentation == Presentation::Briefing))
        return false;
    const auto own = playerBit(m->slot);
    if ((finished ? m->finishedPresentation : m->presented) & own)
        return true;
    if (!m->host && (!m->server || !queue(*m->server, Message::PresentSeen,
        {m->generation, m->presentationSequence, static_cast<std::uint8_t>(finished)})))
        return false;
    m->presented |= own;
    if (finished)
        m->finishedPresentation |= own;
    return true;
}

bool Session::presentationFinished() const
{
    return m->host && (m->finishedPresentation & m->roster) == m->roster;
}

bool Session::stageMissionRestore(const std::vector<SectorState>& sectors, const std::vector<WorldState>& world,
                                  const std::vector<ObjectState>& objects, const std::vector<PlayerState>& poses,
                                  std::uint32_t goals)
{
    if (!m->host || m->status != SessionStatus::Transitioning || m->restoreStaged || m->hostLoaded ||
        sectors.size() + MaxCampaignPlayers + 2 >= MaxQueuedEvents || world.size() > MaxQueuedWorldRecords || objects.size() > MaxQueuedWorldRecords ||
        poses.size() > MaxCampaignPlayers || m->settings.mode != GameMode::Campaign)
        return false;

    std::map<std::uint64_t, Frame> scene;
    const auto staged = [&](Message message, std::uint64_t key, Bytes body)
    {
        return scene.emplace((std::uint64_t(message) << 56) | key, Frame{message, std::move(body)}).second;
    };
    for (const auto& sector : sectors)
        if (!Wire::validSector(sector) || !staged(Message::Sector, sector.index, Wire::encode(sector)))
            return false;
    for (const auto& vertex : world)
    {
        const std::uint64_t key = (std::uint64_t(vertex.kind) << 32) |
                                  (std::uint64_t(vertex.sector) << 16) | vertex.index;
        if (!Wire::validWorld(vertex) || !staged(Message::World, key, Wire::encode(vertex)))
            return false;
    }
    for (const auto& object : objects)
        if (!Wire::validObject(object) || !staged(Message::Object, object.id, Wire::encode(object)))
            return false;

    PlayerMask slots = 0;
    for (const auto& pose : poses)
    {
        if (!Wire::validPlayer(pose) || !(m->roster & playerBit(pose.slot)) ||
            !staged(Message::Player, pose.slot, Wire::encode(pose)))
            return false;
        slots |= playerBit(pose.slot);
    }
    Wire::Writer goalBody;
    goalBody.u32(goals);
    std::uint32_t acceptedGoals = 0;
    if (slots != m->roster || !Wire::decodeGoals(goalBody.data, acceptedGoals))
        return false;
    staged(Message::Goals, 0, std::move(goalBody.data));
    if (scene.size() > MaxReconnectRecords)
        return false;
    m->history = std::move(scene);
    for (const auto& pose : poses)
        m->lastPlayers[pose.slot] = pose.tick;
    m->restoreStaged = true;
    return true;
}

bool Session::missionReady()
{
    if (m->status == SessionStatus::Running)
    {
        if (choosingActiveAppearance())
            return false;
        if (m->rejoinLoading)
        {
            if (!m->server || !queue(*m->server, Message::RejoinReady, {m->generation}))
                return false;
            m->rejoinLoading = false;
        }
        return true;
    }
    if (m->status != SessionStatus::Transitioning || (m->showPresentation && !m->repeatTransition && m->presentation != Presentation::Launch))
        return false;
    const auto local = playerBit(m->slot);
    if (m->host ? m->hostLoaded : (m->ready & local) != 0)
        return true;
    if (!m->host && (!m->server || !queue(*m->server, Message::Ready, {m->generation})))
        return false;
    m->ready |= local;
    if (m->host)
    {
        m->hostLoaded = true;
        m->transitionStart = Clock::now();
        m->resumeWhenReady();
    }
    return true;
}

void Session::poll()
{
    const auto now = Clock::now();
    if (m->host)
        m->pollHost(now);
    else
        m->pollClient(now);
}

bool Session::resumeGuest(const RejoinTicket& ticket, const Compatibility& compatibility, std::string& error,
                          bool frontEndAttempt)
{
    sockaddr_in address{};
    if (ticket.slot >= MaxPlayers || !ticket.mission || ticket.mission > LastCampaignMission ||
        !ticket.endpoint.port)
    {
        error = "Invalid last-session record";
        return false;
    }
    if (!m->configure(ticket.endpoint, address, compatibility, error))
        return false;
    m->remoteAddress = address;
    m->preferSavedSeat(ticket, frontEndAttempt);
    return true;
}

bool Session::waitingToJoinMission() const { return m->waitingToJoin || m->pendingAdmission; }

bool Session::choosingActiveAppearance() const
{
    return m->status == SessionStatus::Running && m->pendingAdmission && m->chooseActiveAppearance;
}

bool Session::confirmActiveAppearance()
{
    if (!choosingActiveAppearance() || m->members[m->slot].name.empty())
        return false;
    m->chooseActiveAppearance = false;
    return true;
}

void Session::allowRunningJoins(bool enabled)
{
    if (m->host && m->status == SessionStatus::Lobby && !m->manual)
        m->settings.allowRunningJoins = enabled;
}

bool Session::configureCampaignRules(LivesMode mode, DeathRespawn respawn)
{
    if (!m->host || m->status != SessionStatus::Lobby || m->manual || m->settings.mode != GameMode::Campaign ||
        mode > LivesMode::ThreeLives || respawn > DeathRespawn::MissionStart)
        return false;
    m->settings.lives = mode;
    m->settings.deathRespawn = respawn;
    return true;
}

bool Session::configureDeathmatch(DeathmatchSettings settings, GameMode mode, bool friendlyFire)
{
    if (!m->host || m->status != SessionStatus::Lobby || m->manual || !validDeathmatch(settings) || !competitive(mode) ||
        (m->botSlots() && mode != m->settings.mode))
        return false;
    m->settings.mode = mode;
    m->settings.lives = LivesMode::Unlimited;
    m->settings.deathRespawn = DeathRespawn::NearestLivingTeammate;
    m->settings.deathmatch = settings;
    m->settings.competitiveFriendlyFire = friendlyFire;
    if (teamMode(mode) && !m->dedicated)
        m->members[0].team = Team::Rebels;
    m->settings.allowRecovery = m->settings.showPresentation = m->settings.allowRunningJoins = false;
    return true;
}

bool Session::configureTeamPattern(const std::array<Team, MaxPlayers>& pattern)
{
    if (!m->host || m->status != SessionStatus::Lobby || m->manual || !teamMode(m->settings.mode) ||
        std::any_of(pattern.begin(), pattern.end(), [](Team team) { return team > Team::Imperials; }))
        return false;
    m->teamPattern = pattern;
    if (!m->dedicated)
        m->members[0].team = pattern[0] == Team::Auto ? Team::Rebels : pattern[0];
    return true;
}

bool Session::setLobbyTeam(Team team)
{
    if ((m->status != SessionStatus::Lobby && !choosingActiveAppearance()) || !m->manual ||
        !teamMode(m->settings.mode) || team > Team::Imperials)
        return false;
    if (m->host)
        return !m->dedicated && m->applyTeam(0, team);
    return m->server && queue(*m->server, Message::TeamChoice, {std::uint8_t(team)});
}

PlayerMask Session::pendingAdmissionSlots() const
{
    PlayerMask slots = 0;
    if (m->host)
        for (const auto& client : m->clients)
            // Ownership lasts until pollHost releases the pending seat and its metadata.
            if (client.pendingJoin)
                slots |= playerBit(client.slot);
    return slots;
}

PlayerMask Session::removablePlayers() const
{
    if (!m->host || m->checkpointLobby)
        return 0;
    PlayerMask slots = reservedSlots();
    for (const auto& client : m->clients)
        if (client.slot < m->capacity && !client.closing && client.dropped == DisconnectReason::None)
            slots |= playerBit(client.slot);
    return slots & ~m->botSlots() & ~(m->dedicated ? 0u : playerBit(0));
}

bool Session::removePlayer(std::uint8_t slot)
{
    if (slot >= m->capacity || !(removablePlayers() & playerBit(slot)))
        return false;

    if (m->mission && (competitive(m->settings.mode) || m->settings.lives == LivesMode::ThreeLives))
        m->removedNames.push_back(m->members[slot].name);
    m->credentials[slot] = {};
    m->reservedUntil[slot] = {};

    const auto peer = std::find_if(m->clients.begin(), m->clients.end(), [slot](const Connection& client)
    {
        return client.slot == slot && !client.closing && client.dropped == DisconnectReason::None;
    });
    if (peer != m->clients.end())
    {
        queue(*peer, Message::Leave, {static_cast<std::uint8_t>(DisconnectReason::PlayerRemoved)});
        peer->removed = peer->closing = true;
        peer->created = Clock::now();
    }
    else
    {
        m->event({EventKind::PeerLeft, slot, m->mission, DisconnectReason::PlayerRemoved});
        m->members[slot] = {};
    }
    return true;
}

bool Session::setLobbyBots(std::uint8_t rebels, std::uint8_t imperials)
{
    return m->status == SessionStatus::Lobby && setBotPopulation(rebels, imperials);
}

bool Session::setBotPopulation(std::uint8_t rebels, std::uint8_t imperials)
{
    const auto factions = m->botFactions();
    const auto unavailable = (m->roster & ~(factions[0] | factions[1])) | reservedSlots() | pendingAdmissionSlots();
    if (!m->canManageBots() || std::size_t(rebels) + imperials + std::bitset<MaxPlayers>(unavailable).count() > m->capacity)
        return false;

    const std::array<std::uint8_t, 2> targets{rebels, imperials};
    std::array<std::uint8_t, 2> counts{};
    for (std::size_t group = 0; group < factions.size(); ++group)
    {
        counts[group] = std::uint8_t(std::bitset<MaxPlayers>(factions[group]).count());
        for (std::uint8_t slot = 0; slot < m->capacity && counts[group] > targets[group]; ++slot)
            if ((factions[group] & playerBit(slot)) && removeBot(slot))
                --counts[group];
    }
    for (std::size_t group = 0; group < targets.size(); ++group)
        if (targets[group] > counts[group] &&
            !addBots(std::uint8_t(targets[group] - counts[group]), group == 0 ? Team::Rebels : Team::Imperials))
            return false;
    return true;
}

bool Session::addBots(std::uint8_t count, Team faction, Character model)
{
    const auto unavailable = m->roster | reservedSlots() | pendingAdmissionSlots();
    if (!m->canManageBots() || !count || faction > Team::Imperials || model > Character::Jan ||
        (m->status == SessionStatus::Lobby && !m->manual && model != Character::Auto) ||
        count + std::bitset<MaxPlayers>(unavailable).count() > m->capacity)
        return false;

    const bool teamMatch = teamMode(m->settings.mode);
    if (teamMatch && faction == Team::Auto && model != Character::Auto)
        faction = characterAllowed(model, GameMode::TeamDeathmatch, Team::Rebels) ? Team::Rebels : Team::Imperials;
    if (teamMatch && faction != Team::Auto && !characterAllowed(model, m->settings.mode, faction))
        return false;

    const auto oldRoster = m->roster;
    for (int peer = m->capacity - 1; peer >= (m->dedicated ? 0 : 1) && count; --peer)
    {
        const auto bit = playerBit(std::uint8_t(peer));
        if (unavailable & bit)
            continue;
        const Team side = faction == Team::Auto ? m->balanceTeam(std::uint8_t(peer), m->roster) : faction;
        const Team team = teamMatch ? side : Team::Auto;
        const Character character = model != Character::Auto ? model :
            side == Team::Rebels ? Character::Rebel : Character::Stormtrooper;
        auto name = "Bot " + std::to_string(peer + 1);
        while (std::any_of(m->members.begin(), m->members.end(),
                           [&](const LobbyPlayer& member) { return sameName(name, member.name); }))
            name += "*";
        m->members[peer] = {std::move(name), true, -1, team, character, UniformColor::Green, true};
        m->roster |= bit;
        --count;
    }

    m->announce(Message::Roster, rosterMessage(m->roster));
    for (std::uint8_t peer = 0; peer < m->capacity; ++peer)
    {
        if (!((m->roster ^ oldRoster) & playerBit(peer)))
            continue;
        if (m->manual || m->status == SessionStatus::Running)
            m->announce(Message::LobbyMember, m->lobbyMember(peer));
        if (m->status == SessionStatus::Running)
            m->event({EventKind::PeerJoined, peer, m->mission});
    }
    return true;
}

bool Session::removeBot(std::uint8_t slot)
{
    if (!m->canManageBots() || slot >= m->capacity || !(m->botSlots() & playerBit(slot)))
        return false;
    m->roster &= ~playerBit(slot);
    m->ready &= m->roster;
    m->members[slot] = {};
    m->lastPlayers[slot].reset();
    for (auto& client : m->clients)
        client.deferredPlayers[slot].clear();
    m->announce(Message::Roster, rosterMessage(m->roster));
    if (m->status == SessionStatus::Running)
        m->event({EventKind::PeerLeft, slot, m->mission});
    return true;
}

bool Session::setLobbyBotModel(std::uint8_t slot, Character model)
{
    if (!m->canManageBots() || !m->manual || m->status != SessionStatus::Lobby || slot >= m->capacity ||
        !(m->botSlots() & playerBit(slot)))
        return false;
    auto& bot = m->members[slot];
    if (!characterAllowed(model, m->settings.mode, bot.team))
        return false;
    bot.character = model != Character::Auto ? model :
        m->botFaction(bot) == Team::Rebels ? Character::Rebel : Character::Stormtrooper;
    m->announce(Message::LobbyMember, m->lobbyMember(slot));
    return true;
}

PlayerMask Session::bots() const
{
    return m->botSlots();
}

bool Session::setLobbyCharacter(Character character)
{
    const auto uniform = lobbyPlayer(m->slot).uniform;
    return setLobbyAppearance(character, uniformAllowed(uniform, character, m->settings.mode) ? uniform : UniformColor::Green);
}

bool Session::setLobbyAppearance(Character character, UniformColor uniform)
{
    if ((m->status != SessionStatus::Lobby && !choosingActiveAppearance()) || !m->manual || m->checkpointLobby ||
        !characterAllowed(character, m->settings.mode, m->members[m->slot].team) ||
        !uniformAllowed(uniform, character, m->settings.mode))
        return false;
    if (m->host)
        return m->applyAppearance(0, character, uniform);
    return m->server && !m->members[m->slot].name.empty() &&
        queue(*m->server, Message::CharacterChoice, {std::uint8_t(character), std::uint8_t(uniform)});
}

bool Session::lobbyCharacterLocked() const { return m->checkpointLobby; }

std::array<Team, MaxPlayers> Session::teams() const
{
    std::array<Team, MaxPlayers> teams{};
    for (std::size_t slot = 0; slot < teams.size(); ++slot)
        teams[slot] = m->members[slot].team;
    return teams;
}

bool Session::publishDeathmatchScore(const DeathmatchScore& score)
{
    if (!m->host || m->status != SessionStatus::Running || !competitive(m->settings.mode))
        return false;
    m->competitionFinished = score.finished;
    if (score.finished)
        m->cancelPendingJoins();
    return m->publishRetainedState(Message::DeathmatchScore, 0, Wire::encode(score));
}

bool Session::savedSeat(std::uint8_t slot, SavedSeat& seat) const
{
    if (!m->host || m->status != SessionStatus::Running || m->settings.mode != GameMode::Campaign ||
        (!slot && !m->dedicated) || slot >= m->capacity || m->credentials[slot] == Credential{} ||
        (!(m->roster & playerBit(slot)) && (!m->dedicated || m->reservedUntil[slot] <= Clock::now())))
        return false;
    seat = {m->members[slot].name, m->credentials[slot], m->members[slot].character, m->members[slot].uniform,
        m->members[slot].assignedCharacter};
    return true;
}

bool Session::reserveCheckpointParty(std::uint8_t mission, const std::array<SavedSeat, MaxCampaignPlayers>& party)
{
    const std::uint8_t firstGuest = m->dedicated ? 0 : 1;
    const auto localRoster = m->dedicated ? PlayerMask{} : playerBit(0);
    if (!m->host || m->status != SessionStatus::Lobby || m->roster != localRoster || m->checkpointLobby ||
        m->settings.mode != GameMode::Campaign || !mission || mission > LastCampaignMission || (m->manual && mission != m->settings.mission))
        return false;
    bool hasGuest = false;
    for (std::uint8_t slot = firstGuest; slot < MaxCampaignPlayers; ++slot)
    {
        if (party[slot].credential == Credential{})
            continue;
        if (slot >= m->capacity || !nameValid(party[slot].name, MaxPlayerName) ||
            !characterAllowed(party[slot].character, GameMode::Campaign, Team::Auto) ||
            !uniformAllowed(party[slot].uniform, party[slot].character, GameMode::Campaign))
            return false;
        hasGuest = true;
    }
    if (!hasGuest)
        return false;
    if (!m->dedicated)
    {
        if (!characterAllowed(party[0].character, GameMode::Campaign, Team::Auto) ||
            !uniformAllowed(party[0].uniform, party[0].character, GameMode::Campaign))
            return false;
        m->members[0].character = party[0].character;
        m->members[0].uniform = party[0].uniform;
        m->members[0].assignedCharacter = party[0].assignedCharacter;
    }
    for (std::uint8_t slot = firstGuest; slot < m->capacity; ++slot)
    {
        m->members[slot] = {party[slot].name, false, -1, Team::Auto, party[slot].character, party[slot].uniform};
        m->members[slot].assignedCharacter = party[slot].assignedCharacter;
        m->credentials[slot] = party[slot].credential;
    }
    m->settings.mission = mission;
    m->checkpointLobby = true;
    return true;
}

bool Session::rejoinTicket(RejoinTicket& ticket) const
{
    if (m->host || (competitive(m->settings.mode) && !m->settings.allowRunningJoins) ||
        !m->ownCredential || !m->mission || m->slot >= m->capacity)
        return false;
    char address[INET_ADDRSTRLEN]{};
    if (!InetNtopA(AF_INET, &m->remoteAddress.sin_addr, address, sizeof(address)))
        return false;
    ticket = {{address, ntohs(m->remoteAddress.sin_port)}, *m->ownCredential, m->slot, m->mission,
              m->members[m->slot].name};
    return true;
}

bool Session::retryConnection()
{
    return m->beginReconnect(Clock::now(), DisconnectReason::PeerClosed);
}

void Session::stop()
{
    const auto now = Clock::now();
    // Send a TCP end-of-stream after the Leave frame before destroying the last
    // Winsock owner. Closing directly with gameplay commands still in flight
    // can make a deliberate exit look like a dropped connection.
    const auto finish = [now](Connection& connection)
    {
        flush(connection, now);
        if (connection.dropped == DisconnectReason::None && connection.output.empty())
            shutdown(connection.handle.value, SD_SEND);
    };
    if (m->host)
    {
        m->announce(Message::Leave, {static_cast<std::uint8_t>(DisconnectReason::HostStopped)});
        for (auto& client : m->clients)
            finish(client);
    }
    else if (m->server && !m->connecting && m->status != SessionStatus::Connecting && m->status != SessionStatus::Reconnecting)
    {
        queue(*m->server, Message::Leave, {static_cast<std::uint8_t>(DisconnectReason::PeerClosed)});
        finish(*m->server);
    }
    m->reset();
    m->events.clear();
    m->lastError.clear();
}

bool Session::submitInput(const PlayerInput& input)
{
    if (m->host || m->status != SessionStatus::Running || m->syncPending || !m->server ||
        selectingAppearance() || m->waitingForAppearance || !Wire::validInput(input) || !advanceTick(m->lastSent, input.tick))
        return false;
    if (!queue(*m->server, Message::Input, Wire::encode(input), m->generation))
        return false;
    // The frame already polled receives. Send this command now without
    // making it wait for the next rendered frame's network poll.
    flush(*m->server, Clock::now());
    return true;
}

bool Session::publishPlayer(const PlayerState& player)
{
    if (!m->host || m->status != SessionStatus::Running || !Wire::validPlayer(player) || !(m->roster & playerBit(player.slot)) ||
        !advanceTick(m->lastPlayers[player.slot], player.tick))
        return false;
    Bytes framed;
    for (auto& client : m->clients)
    {
        if (client.slot == UnassignedSlot || client.closing || client.dropped != DisconnectReason::None)
            continue;
        if (framed.empty())
            framed = Wire::frame(Message::Player, Wire::encode(player), m->generation);
        auto& pending = client.deferredPlayers[player.slot];
        if (!client.syncAfter && !client.waitingForRejoinLoad &&
            client.output.size() - client.sent < SnapshotQueueTarget && pending.empty())
            queueFrame(client, Message::Player, framed);
        else
        {
            m->stats.supersededSnapshots += !pending.empty();
            pending = framed;
        }
    }
    return true;
}

bool Session::publishSector(const SectorState& sector)
{
    return m->host && m->status == SessionStatus::Running && Wire::validSector(sector) &&
        m->publishRetainedState(Message::Sector, sector.index, Wire::encode(sector), true);
}

bool Session::publishWorld(const WorldState& world)
{
    const auto key = std::uint64_t(world.kind) << 32 | std::uint64_t(world.sector) << 16 | world.index;
    if (!m->host || m->status != SessionStatus::Running || !Wire::validWorld(world))
        return false;
    bool replaceable = world.kind != WorldKind::WallLink;
    if (!replaceable)
    {
        const auto existing = m->history.find((std::uint64_t(Message::World) << 56) | key);
        WorldState prior{};
        // Lighting changes do not change the adjoin topology or collision flags.
        replaceable = existing != m->history.end() && Wire::decode(existing->second.body, prior) &&
            world.adjacentSector == prior.adjacentSector && world.mirrorWall == prior.mirrorWall &&
            world.wallFlags == prior.wallFlags;
    }
    return m->publishRetainedState(Message::World, key, Wire::encode(world), replaceable);
}

bool Session::publishObject(const ObjectState& object)
{
    if (!m->host || m->status != SessionStatus::Running || !Wire::validObject(object))
        return false;
    const auto key = (std::uint64_t(Message::Object) << 56) | object.id;
    const auto existing = m->history.find(key);
    ObjectState prior{};
    // Creation, retirement, morphs and gameplay changes stay in the reliable FIFO.
    const bool pose = existing != m->history.end() && Wire::decode(existing->second.body, prior) &&
        object.kind != ObjectKind::Removed && object.kind == prior.kind && object.flags == prior.flags &&
        object.health == prior.health && object.resource == prior.resource && object.assetPool == prior.assetPool &&
        object.animation == prior.animation && object.collisionWidth == prior.collisionWidth &&
        object.collisionHeight == prior.collisionHeight;
    return m->publishRetainedState(Message::Object, object.id, Wire::encode(object), pose);
}

bool Session::requestCheat(const CheatRequest& request)
{
    if (m->host || m->status != SessionStatus::Running || m->syncPending || !m->server ||
        !m->settings.allowCheats || request.action > CheatAction::Teleport)
        return false;
    Wire::Writer data;
    data.u8(std::uint8_t(request.action));
    data.u32(std::uint32_t(request.x));
    data.u32(std::uint32_t(request.z));
    data.u32(std::uint32_t(request.layer));
    return queue(*m->server, Message::CheatRequest, data.data, m->generation);
}

bool Session::requestSuicide()
{
    return !m->host && m->status == SessionStatus::Running && m->server && !m->syncPending &&
        m->settings.mode == GameMode::Campaign && queue(*m->server, Message::SuicideRequest, {}, m->generation);
}

bool Session::requestRecovery(std::uint8_t subject, std::uint8_t destination)
{
    return !m->host && m->status == SessionStatus::Running && !m->syncPending && m->server &&
        m->settings.mode == GameMode::Campaign && subject < MaxCampaignPlayers && destination < MaxCampaignPlayers && subject != destination &&
        queue(*m->server, Message::RecoveryRequest, {subject, destination}, m->generation);
}

bool Session::answerRecovery(std::uint32_t id, bool accept)
{
    Wire::Writer data;
    data.u32(id);
    data.u8(std::uint8_t(accept));
    return !m->host && m->status == SessionStatus::Running && !m->syncPending && m->server &&
        m->settings.mode == GameMode::Campaign && id &&
        queue(*m->server, Message::RecoveryAnswer, data.data, m->generation);
}

bool Session::publishRecovery(const RecoveryState& state)
{
    if (!m->host || m->status != SessionStatus::Running || m->settings.mode != GameMode::Campaign)
        return false;
    Wire::Writer data;
    data.u32(state.id);
    data.u8(state.requester);
    data.u8(state.subject);
    data.u8(state.destination);
    data.u8(state.approved);
    data.u8(std::uint8_t(state.outcome));
    return m->announce(Message::RecoveryState, data.data, m->generation);
}

bool Session::voteRally(bool yes)
{
    return !m->host && m->status == SessionStatus::Running && !m->syncPending && m->server &&
        !selectingAppearance() && !m->waitingForAppearance && m->settings.mode == GameMode::Campaign &&
        queue(*m->server, Message::RallyVote, {std::uint8_t(yes)}, m->generation);
}

bool Session::publishRally(const RallyState& state)
{
    if (!m->host || m->status != SessionStatus::Running || m->settings.mode != GameMode::Campaign)
        return false;
    Wire::Writer data;
    data.u16(state.sector);
    data.u8(state.required);
    data.u8(state.gathered);
    data.u8(state.votes);
    data.u8(state.living);
    data.u8(state.noVotes);
    data.u8(std::uint8_t(state.majority));
    data.u8(state.countdown);
    return m->publishRetainedState(Message::RallyState, 0, std::move(data.data));
}

bool Session::publishCampaignKills(const CampaignKillTotals& totals)
{
    if (!m->host || m->status != SessionStatus::Running || m->settings.mode != GameMode::Campaign)
        return false;
    Wire::Writer writer;
    for (auto total : totals)
        writer.u16(total);
    return m->publishRetainedState(Message::KillTotals, 0, std::move(writer.data));
}

bool Session::publishCampaignSecrets(std::uint16_t found)
{
    if (!m->host || m->settings.mode != GameMode::Campaign || m->status != SessionStatus::Running)
        return false;
    Wire::Writer writer;
    writer.u16(found);
    writer.u8(0);
    return m->publishRetainedState(Message::CampaignSecrets, 0, std::move(writer.data));
}

bool Session::notifyCampaignSecret(std::uint8_t discoverer, std::uint16_t found)
{
    if (m->settings.mode != GameMode::Campaign)
        return false;
    Wire::Writer writer;
    writer.u16(found);
    writer.u8(1);
    return m->sendFeedback(discoverer, Message::CampaignSecrets, writer.data);
}

bool Session::publishSecurityCodes(const SecurityCodeState& codes)
{
    if (!m->host || m->status != SessionStatus::Running || !m->settings.randomizeSecurityCodes)
        return false;
    Wire::Writer writer;
    for (const auto code : codes)
        writer.u16(code);
    return m->publishRetainedState(Message::SecurityCodes, 0, std::move(writer.data));
}

bool Session::publishGoals(std::uint32_t flags)
{
    if (!m->host || m->status != SessionStatus::Running)
        return false;
    Wire::Writer writer;
    writer.u32(flags);
    return m->publishRetainedState(Message::Goals, 0, std::move(writer.data));
}

bool Session::publishSound(const SoundState& sound, std::uint8_t exceptSlot)
{
    return m->host && m->status == SessionStatus::Running && Wire::validSound(sound) &&
        m->announce(Message::Sound, Wire::encode(sound), m->generation, exceptSlot);
}

bool Session::notifyPickup(std::uint8_t slot, std::uint16_t message)
{
    if (!message)
        return false;
    Wire::Writer writer;
    writer.u16(message);
    return m->sendFeedback(slot, Message::PickupNotice, writer.data);
}

bool Session::notifyLocalSound(std::uint8_t slot, const std::array<char, 13>& resource)
{
    SoundState sound{};
    sound.resource = resource;
    sound.dialogue = true; // Existing nonpositional playback path.
    return Wire::validSound(sound) && m->sendFeedback(slot, Message::Sound, Wire::encode(sound));
}

bool Session::confirmShot(std::uint8_t slot, const ShotNotice& shot)
{
    if (shot.weapon >= NativeWeaponCount)
        return false;
    Wire::Writer writer;
    writer.u32(shot.input);
    writer.u8(shot.weapon);
    writer.u8((shot.secondary ? 1 : 0) | (shot.supercharged ? 2 : 0));
    return m->sendFeedback(slot, Message::ShotNotice, writer.data);
}

std::vector<Event> Session::takeEvents()
{
    auto events = std::exchange(m->events, {});
    events.reserve(events.size() + m->worldEvents.size() + m->objectEvents.size());
    for (auto& update : m->worldEvents)
        events.push_back(std::move(update.second));
    for (auto& update : m->objectEvents)
        events.push_back(std::move(update.second));
    m->worldEvents.clear();
    m->objectEvents.clear();
    return events;
}
SessionStatus Session::status() const { return m->status; }
bool Session::isHost() const { return m->host; }
bool Session::dedicatedAuthority() const { return m->dedicated; }
std::uint8_t Session::localSlot() const { return m->slot; }
PlayerMask Session::membership() const { return m->roster; }
PlayerMask Session::reservedSlots() const
{
    const auto now = Clock::now();
    PlayerMask reserved = 0;
    for (std::uint8_t slot = m->dedicated ? 0 : 1; slot < m->capacity; ++slot)
        if (m->reservedUntil[slot] > now)
            reserved |= playerBit(slot);
    return reserved;
}
bool Session::restoringConnection() const { return m->status == SessionStatus::Reconnecting || m->syncPending; }
std::uint8_t Session::mission() const { return m->mission; }
std::uint8_t Session::missionGeneration() const { return m->generation; }
bool Session::startingFreshMission() const { return m->freshMissionStart; }
std::uint8_t Session::difficulty() const { return m->difficulty; }
bool Session::showsPresentation() const { return m->showPresentation && !m->repeatTransition; }
Presentation Session::presentation() const { return m->presentation; }
std::uint16_t Session::boundPort() const { return m->port; }
SessionStats Session::stats() const { return m->stats; }

NetworkTiming Session::networkTiming() const
{
    if (!m->host)
        return m->server ? m->server->timing : NetworkTiming{};
    NetworkTiming worst;
    for (const auto& peer : m->clients)
    {
        if (peer.slot != UnassignedSlot && !peer.closing && peer.dropped == DisconnectReason::None &&
            peer.timing.roundTripMs > worst.roundTripMs)
            worst = peer.timing;
    }
    return worst;
}
std::vector<LinkStats> Session::linkStats() const
{
    const auto now = Clock::now();
    std::vector<LinkStats> rows;
    const auto append = [&](const Connection& connection, std::uint8_t slot)
    {
        auto row = connection.link;
        row.slot = slot;
        row.queuedBytes = connection.output.size() - connection.sent;
        row.deferredRecords = connection.deferredState.size();
        row.receiveAgeMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - connection.rx).count();
        row.roundTripMs = connection.timing.roundTripMs;
        rows.push_back(row);
    };
    if (m->host)
    {
        for (const auto& peer : m->clients)
            if (peer.slot != UnassignedSlot && !peer.closing && peer.dropped == DisconnectReason::None)
                append(peer, peer.slot);
    }
    else if (m->server)
        append(*m->server, 0);
    return rows;
}
const std::string& Session::error() const { return m->lastError; }
}
