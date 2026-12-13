# Android private-network multiplayer (prototype)

The original project has no game-session netcode. Its existing Wi-Fi Sync moves
files and saves, and its UDP telemetry is one-way; neither is used for driving.
This fork is beginning a separate, opt-in free-roam peer protocol. This is not
Xbox Live emulation and does not modify game assets or saves.

## ZeroTier setup target

Both Android devices will need to join the same private ZeroTier network. The
host device will listen on a UDP port and the joining device will target the
host's ZeroTier-managed IPv4 address. No PC or public port-forwarding is needed.
Keep the network private and only authorize devices you recognize. Android may
suspend the game or VPN in the background; keep both apps allowed to run while
playing.

## Current implementation status

`libs/drive/netplay.h` defines a fixed-width, versioned vehicle-state packet;
`libs/drive/src/netplay.cpp` encodes/decodes its big-endian fields and CRC32.
The decoder rejects malformed lengths, bad versions/checksums, NaN/Infinity,
implausible coordinates, and excessive speed. `PeerTransport` provides a
non-blocking one-peer UDP host/join transport. The host learns the peer endpoint
only from a valid packet carrying the expected session code; subsequent packets
from another endpoint are ignored. Join mode only accepts packets from the
configured host address and port. Both sides reject duplicate and out-of-order
sequence numbers, with wrap-safe comparison. The receiver drains at most 16
datagrams per poll so malformed traffic cannot monopolize a frame. Unit tests
cover codec validation and local UDP exchange.

`VehicleStateBuffer` is a fixed-capacity (32 sample) interpolation buffer with
wrap-safe sequence checks, shortest-arc heading interpolation, and a freshness
timeout query. It avoids per-packet heap allocations and is intended to feed a
remote guest-car transform at a small render delay.

The transport and interpolation buffer are not yet connected to the in-game
Multiplayer menu, vehicle simulation, or remote-car rendering. Do not use this
prototype as a claim that two phones can already play together. The next step is
to connect host/join controls and the state buffer to the free-roam session, then
spawn and draw the remote guest car.
Race authority, collisions, shared progression, reconnects, and anti-cheat are
out of scope for the first playable prototype.
