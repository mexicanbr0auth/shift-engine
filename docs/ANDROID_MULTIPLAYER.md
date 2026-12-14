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
timeout query. The free-roam session now polls the transport without blocking,
sends vehicle snapshots at 20 Hz, and draws a remote car instance using a
100 ms interpolation delay. The pause menu exposes **ONLINE FREEROAM** with
Host, IPv4 and session-code entry, Join, and Disconnect controls. While this
screen is open, the app checks local IPv4 interfaces every two seconds, prefers
private addresses on tunnel-like interfaces (`zt*`, `tun*`, or `wg*`), and shows
a VPN-interface status plus the selected local address. The interface-name
check is a heuristic: Android does not expose the VPN provider through this
native code path, so the label does not prove that ZeroTier specifically is
connected. Text entry uses SDL's Android text input; rows can be selected with
touch, a gamepad, or a keyboard.

## Current playable slice

1. Install and authorize both phones on the same private ZeroTier network.
2. Load the same world (Colorado) and enter free roam on both phones.
3. On the host, open Pause → ONLINE FREEROAM → Host ZeroTier session. Share the
   displayed ZeroTier IPv4 and 16-digit session code with the other player.
4. On the joining phone, select Join IPv4 and enter the host address, select
   Session code and enter the code, then select Join session. VPN presence is
   shown automatically, but the peer address and session code still come from
   the host; automatic peer discovery is not implemented.
5. Once the status says connected, drive around. The other player's position,
   heading and speed are sent over UDP; the remote car currently uses the local
   player's loaded car model as a visual placeholder.

This is an early free-roam slice, not full synchronized multiplayer. It has no
shared physics or collisions, no vehicle-specific remote model selection, no
race sessions, progression/save sharing, NAT traversal, reconnect handshake, or
server/relay. Both phones must have compatible world data and remain reachable
on the private VPN. A fresh Android build and two-device play session are still
required to confirm the UI, VPN routing, and rendered transform on hardware.
