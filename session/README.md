# Native session transport

The session library uses nonblocking IPv4 TCP through Winsock 2.2. The default bind address is `127.0.0.1`. Supply an explicit host interface address to bind elsewhere. Each game loop owns one `TFE_Coop::Session`, polls it without waiting, and consumes its events. No game archive or resource payload crosses the connection.

## Integration

Use the CMake target `tfe_coop_session` or compile `session.cpp` and link `ws2_32` and `bcrypt`. The API is in `session.h`. The host owns slot zero and admits up to seven remote connections. Both endpoints compare the build identifier and game-data fingerprint before assigning the client a slot. The host starts a campaign mission after the required peers have joined. The mission number and roster are distributed in reliable order. A departing lobby peer frees its slot. Started sessions accept only previously admitted peers with a live reconnect credential.

LAN advertising is opt-in. The host answers bounded UDP discovery requests only from its selected local IPv4 subnet or, on a wildcard bind, its attached subnets. The browser passes the address and game port to the same authenticated TCP join path. Discovery has its own message version and does not change the game's protocol.

Protocol 23 adds the neutral plans state, return timer and delivery-only team totals. The original Capture the Plans arena loads through the native Dark Forces level loader using the players' separate classic data.

Protocol 22 adds explicit lobby team choices and synchronized Rebel and Imperial totals. Team friendly fire is independent of cooperative settings.

Protocol 21 carries experimental Deathmatch lobby limits and final scores. Competitive rounds use the native mission-ready barrier, keep their own winning conditions and omit campaign continuation, admission and recovery rules.

Protocol 20 adds active-mission admission through the existing catch-up barrier. New guests wait outside the active roster while loading and synchronizing. Requests received during a campaign load wait until the next playable mission. The host can allow or disable active admission without disabling saved-seat reconnect.

Protocol 19 distinguishes expired seats, changed missions and rejected reconnect credentials. Checkpoint lobbies reserve their saved seats for the original returning guests. Active-session reservations and reconnect attempts default to 120 seconds, bounded by the current mission. Automated fixtures can override the duration through the session timer configuration.

Protocol 18 supports a bounded restored-scene transfer through the existing mission load barrier. Protocol 17 adds native actor collision dimensions for player prediction and native simulation times for scrolling floor or ceiling samples. Protocol 16 communicates host cheat permission at start and on reconnect. Cheat requests address only their admitted slot, except the host simulates an explicitly requested enemy freeze for everyone. Ghost movement flags travel with the authoritative pose.

Clients submit ordered movement, use, weapon and equipment input. Player snapshots acknowledge applied input and carry ground contact, velocity and stance. The owner replays pending movement against the snapshot and current native collision geometry. Protocol 11 adds reliable native pickup message IDs for the collector and shot confirmations for the shooter. Confirmations carry the accepted input tick so the shooter can match predicted first-person effects. The positional shot cue goes to everyone else. These momentary notices are scoped to the current mission and are not replayed during reconnect catch-up.

The transport also carries sector planes, wall vertices and state, object poses and lifetimes, and shared goal flags. Sector, wall, and vertex identifiers address the native level arrays. Native object identifiers are allocation identities owned by the host. Clients load models, sprites, textures, and sounds from their own game data. The transport assigns the source of an input from its socket's admitted slot. It coalesces pending world and object records by their stable identities and bounds the queue for each peer.

The client retries for up to 20 seconds after losing the TCP connection during gameplay. The same process can reclaim its slot using a 128-bit in-memory Windows RNG credential while the same mission is still active. The host releases the disconnected slot from the active roster immediately and sends retained mission geometry, actor and pickup state, and goals in bounded batches on return. The joining engine waits for a fresh player pose before sending input. The credential is ephemeral and the private TCP channel has no encryption. Restarting the process, missing a mission boundary, and joining an active mission for the first time are outside this reconnect path.

After native completion, the host announces the immediately following mission and waits for readiness from its surviving roster. Each mission has a generation on input and state records so old movement, objectives and object IDs are discarded at the boundary. The load barrier preserves player slots until the host releases the party into the new mission.

With campaign presentation enabled, the host announces the native presentation stage, film and difficulty. Each film or briefing has a fresh sequence number. The host records one skip vote per admitted slot and relays the tally. Only active roster members count toward unanimity. The host can advance with F10. Every connected peer acknowledges its entry before the host can continue. Each engine plays its local resources. Native playback and briefing loops keep polling heartbeats, and a disconnected peer leaves the barrier. Gameplay messages are suspended until the host and surviving peers confirm native mission loading.

Frames contain two fixed marker bytes, an unsigned big-endian payload length, a message kind and explicitly encoded fields. Handshake, idle and heartbeat timers use a monotonic clock. Read and write work, pending peers, send buffers and queued events are bounded. Duplicate and stale input and state sequence numbers are discarded, including the wrap from `0xffffffff` to zero. Current movement samples travel on the same ordered TCP connection as control messages. A later real-time transport design should measure any latency caused by retransmission before selecting an unreliable movement channel.

The native menu opens a manual lobby. The host sets mission, difficulty, capacity and session options. Guests advertise a unique name, receive a roster and mark themselves ready. The host can start once at least one guest is ready and every connected guest is ready. Host configuration changes clear guest readiness. Optional passwords use Windows CNG PBKDF2 with HMAC-SHA256, 120,000 iterations and a random lobby salt. The host verifies an HMAC proof that covers a per-connection nonce, the compatibility fields and the player name. A strong private password matters because someone who captures the exchange can test password guesses. Gameplay stays on plain private TCP. The automatic launcher workflow remains available.

## Verification

From the Project C root, run:

```powershell
python -B .\TFE_Coop\session\run_tests.py --latency
```

The runner uses the installed MinGW compiler or accepts `--compiler C:\path\to\g++.exe`. It writes a fresh results directory under `TFE_Coop`, with compilation and runtime logs and a hash of the executable. The tests cover wire layout, frame validation, identity mismatch, mission start, input and state samples, shutdown, eight assigned network slots, heartbeat timeout, and a credentialed reconnect with retained state. The runner then starts two separate test processes on an OS-assigned loopback port and verifies a mission handshake, an input sample, a state reply and clean disconnection.

Pass `--bind-address` with an existing local IPv4 address to exercise the manual lobby there. The optional latency checks delay TCP stream chunks between two local test processes and measure one input-to-state sample per delay. The relay includes seeded jitter. These results describe a transport fixture using synthetic game fingerprints. Remote VPN traffic, packet loss and gameplay frame timing have separate acceptance requirements. The native engine probes are in the [Phase 3 report](../docs/PHASE3.md).
