#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include "drive/netplay.h"

namespace drive::netplay {
// Non-blocking one-peer UDP transport. Use over a private overlay such as
// ZeroTier; this layer never opens a public relay or performs discovery.
class PeerTransport {
 public:
  PeerTransport();
  ~PeerTransport();
  PeerTransport(const PeerTransport&) = delete;
  PeerTransport& operator=(const PeerTransport&) = delete;
  bool open_host(uint16_t port, uint64_t session, uint32_t local_peer, std::string* error = nullptr);
  bool open_join(const std::string& host_ipv4, uint16_t port, uint64_t session, uint32_t local_peer,
                 std::string* error = nullptr);
  bool send(const VehicleState& state);
  // Drains a bounded number of datagrams and returns the newest valid state.
  bool receive(VehicleState& state);
  bool connected() const;
  void close();
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}  // namespace drive::netplay
