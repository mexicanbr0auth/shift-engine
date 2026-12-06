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

The transport is not yet connected to the in-game Multiplayer menu, vehicle
simulation, or remote-car rendering. Do not use this prototype as a claim that
two phones can already race. The next integration step is remote guest-car
interpolation in free roam, then an in-game host/join flow.
Race authority, collisions, shared progression, reconnects, and anti-cheat are
out of scope for the first playable prototype.
