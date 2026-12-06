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
implausible coordinates, and excessive speed. `tests/netplay_tests.cpp` covers
round-trip, truncation, corruption, and invalid numeric states.

The codec is not yet connected to UDP sockets, the in-game Multiplayer menu,
vehicle simulation, or remote-car rendering. Do not use this prototype as a
claim that two phones can already race. The next integration step is a bounded
UDP host/client transport, then remote guest-car interpolation in free roam.
Race authority, collisions, shared progression, reconnects, and anti-cheat are
out of scope for the first playable prototype.
