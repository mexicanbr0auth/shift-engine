# Android online free-roam multiplayer (prototype)

The original project has no game-session netcode. Its existing Wi-Fi Sync moves
files and saves, and its UDP telemetry is one-way; neither is used for driving.
This fork is beginning a separate, opt-in free-roam peer protocol. This is not
Xbox Live emulation and does not modify game assets or saves.

## Connection options

Same Wi-Fi (LAN): the host listens on UDP 38741 and the joining device can use
**Find LAN host** (broadcast discovery) to fill the host IPv4 automatically.
Different networks: join the same private ZeroTier network and target the
host's ZeroTier-managed IPv4 address. No PC or public port-forwarding is
needed either way.

Public internet: run the relay (`tools/netplay_relay.py`, installer for EC2 in
`tools/install-relay-aws.sh`) on any small VPS with UDP 38741 open. Both
phones connect outbound to the relay, which forwards packets between the two
endpoints of a session; this works behind CGNAT with no port forwarding and
no VPN. In the menu, set **Relay IPv4** once (persisted), then **Host PUBLIC**
or **Join PUBLIC** with the session code. The relay never sees the code and
cannot forge packets. Keep the ZeroTier network private and only authorize
devices you recognize. Android may suspend the game or VPN in the background;
keep both apps allowed to run while playing.

## Current implementation status

`libs/drive/netplay.h` defines a fixed-width, versioned vehicle-state packet;
`libs/drive/src/netplay.cpp` encodes/decodes its big-endian fields and CRC32.
The decoder rejects malformed lengths, bad versions/checksums, NaN/Infinity,
implausible coordinates, and excessive speed. `PeerTransport` provides a
non-blocking one-peer UDP host/join transport.

On Android the transport runs the secure v2 protocol: a nonce handshake
authenticated with HMAC-SHA256 keyed by the session code (the code itself
never goes on the wire; packets carry a derived public session id), per-packet
authentication, 1 Hz ping/pong with RTT and packet-loss stats shown in the
menu, 3 s silence detection, and automatic re-handshake/reconnect — including
from a changed endpoint — with sequence reset. A wrong session code never
establishes a link. LAN discovery (`HostDiscovery`) broadcasts a probe on UDP
38741; a hosting device replies with its endpoint so the joiner only needs the
session code. Other platforms keep the legacy v1 CRC packet behavior. Both
sides reject duplicate and out-of-order sequence numbers, with wrap-safe
comparison. The receiver drains at most 16 datagrams per poll so malformed
traffic cannot monopolize a frame. Unit tests cover codec validation, local
UDP exchange, the v2 handshake, wrong-code rejection, reconnect, and
discovery (UDP tests need a host that permits localhost UDP).

`VehicleStateBuffer` is a fixed-capacity (32 sample) interpolation buffer with
wrap-safe sequence checks, shortest-arc heading interpolation, a freshness
timeout query, and capped dead-reckoning extrapolation (250 ms) to cover
packet loss. The free-roam session now polls the transport without blocking,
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

1. Same Wi-Fi, or install and authorize both phones on the same private
   ZeroTier network.
2. Load the same world (Colorado) and enter free roam on both phones.
3. On the host, open Pause → ONLINE FREEROAM → Host session. Share the
   displayed local IPv4 and 16-digit session code with the other player.
4. On the joining phone, select Find LAN host (same Wi-Fi) to fill the host
   address automatically, or enter the ZeroTier IPv4 manually. Enter the
   session code, then select Join session.
5. Once the status says connected (with ping/loss), drive around. The other
   player's position, heading and speed are sent over UDP at 20 Hz; the remote
   car currently uses the local player's loaded car model as a visual
   placeholder. If a peer goes silent, the link auto-reconnects.

This is an early free-roam slice, not full synchronized multiplayer. It has no
shared physics or collisions, no vehicle-specific remote model selection, no
race sessions, progression/save sharing, NAT traversal, or server/relay. Both
phones must have compatible world data and remain reachable on the LAN or
private VPN. A two-device play session is still required to confirm the UI,
routing, and rendered transform on hardware.
