#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "drive/netplay.h"

namespace drive::netplay {
// Non-blocking one-peer UDP transport. Use over a private overlay such as
// ZeroTier or the same LAN; this layer never opens a public relay.
//
// Legacy mode (default) is the original v1 CRC packet. Secure v2 mode adds a
// nonce handshake authenticated with HMAC-SHA256 keyed by the session code
// (the code itself never goes on the wire), per-packet authentication,
// heartbeat/ping with RTT + loss stats, timeout detection, automatic
// re-handshake (reconnect, including from a changed endpoint), and LAN
// discovery replies. Android enables v2; other platforms keep v1 behavior.
struct TransportOptions {
  bool secure_v2 = false;
  // Public relay (see tools/netplay_relay.py): when set, both host and joiner
  // connect outbound to this relay IPv4, which forwards packets between the
  // two endpoints of the session. Works behind CGNAT; no port forwarding.
  std::string relay_ipv4;
};

enum class LinkState { kOffline, kWaiting, kHandshaking, kConnected, kStale };

struct LinkStats {
  LinkState state = LinkState::kOffline;
  double rtt_ms = -1.0;      // -1 until first pong
  double loss_pct = 0.0;     // state-sequence gaps since handshake
  uint64_t rx_packets = 0;
  uint64_t tx_packets = 0;
  uint64_t last_rx_age_ms = 0;
};

class PeerTransport {
 public:
  PeerTransport();
  ~PeerTransport();
  PeerTransport(const PeerTransport&) = delete;
  PeerTransport& operator=(const PeerTransport&) = delete;
  bool open_host(uint16_t port, uint64_t session, uint32_t local_peer, std::string* error = nullptr,
                 TransportOptions options = {});
  bool open_join(const std::string& host_ipv4, uint16_t port, uint64_t session, uint32_t local_peer,
                 std::string* error = nullptr, TransportOptions options = {});
  bool send(const VehicleState& state);
  // Drives handshake retries, heartbeat ping and timeout bookkeeping.
  // Call every frame while open; cheap and non-blocking.
  void poll();
  void poll_at(uint64_t now_us);
  // Drains a bounded number of datagrams and returns the newest valid state.
  bool receive(VehicleState& state);
  bool connected() const;
  LinkStats stats() const;
  void close();
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

struct DiscoveredHost {
  std::string ipv4;
  uint16_t port = 0;
  uint64_t public_session = 0;
};

// LAN broadcast discovery for secure-v2 hosts (same Wi-Fi, no VPN needed).
// The session code is still required to join; discovery only finds the IP.
class HostDiscovery {
 public:
  HostDiscovery();
  ~HostDiscovery();
  HostDiscovery(const HostDiscovery&) = delete;
  HostDiscovery& operator=(const HostDiscovery&) = delete;
  bool start(uint16_t port, std::string* error = nullptr);
  // Returns newly discovered hosts since the last call.
  std::vector<DiscoveredHost> poll();
  bool active() const;
  void close();
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}  // namespace drive::netplay
