#include "drive/netplay_transport.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <random>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace drive::netplay {
namespace {

// ---------- SHA-256 / HMAC (compact, for v2 authentication) ----------
struct Sha256 {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  uint8_t buf[64]{};
  size_t used = 0;
  uint64_t total = 0;
  static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
  void block(const uint8_t* p) {
    static constexpr uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
      w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16) |
             (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t t1 = hh + s1 + ch + k[i] + w[i];
      const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = s0 + mj;
      hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  void update(const uint8_t* p, size_t n) {
    total += n;
    while (n) {
      const size_t take = std::min(n, sizeof(buf) - used);
      std::memcpy(buf + used, p, take);
      used += take; p += take; n -= take;
      if (used == sizeof(buf)) { block(buf); used = 0; }
    }
  }
  void update_str(const char* s) { update(reinterpret_cast<const uint8_t*>(s), std::strlen(s)); }
  std::array<uint8_t, 32> finish() {
    const uint64_t bits = total * 8;
    const uint8_t one = 0x80, zero = 0;
    update(&one, 1);
    while (used != 56) update(&zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; ++i) len[i] = uint8_t(bits >> (56 - 8 * i));
    // Bypass total accounting for the length block.
    std::memcpy(buf + used, len, 8);
    block(buf);
    std::array<uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i)
      for (int j = 0; j < 4; ++j) out[size_t(i * 4 + j)] = uint8_t(h[i] >> (24 - 8 * j));
    return out;
  }
};

using Key = std::array<uint8_t, 32>;

Key hmac_sha256(const Key& key, const uint8_t* data, size_t n) {
  uint8_t ipad[64], opad[64];
  for (int i = 0; i < 64; ++i) {
    const uint8_t kb = i < 32 ? key[size_t(i)] : 0;
    ipad[i] = uint8_t(kb ^ 0x36);
    opad[i] = uint8_t(kb ^ 0x5c);
  }
  Sha256 inner;
  inner.update(ipad, 64);
  inner.update(data, n);
  const auto ih = inner.finish();
  Sha256 outer;
  outer.update(opad, 64);
  outer.update(ih.data(), ih.size());
  return outer.finish();
}

void put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
void put32(uint8_t* p, uint32_t v) {
  p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v);
}
void put64(uint8_t* p, uint64_t v) { put32(p, uint32_t(v >> 32)); put32(p + 4, uint32_t(v)); }
uint16_t get16(const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }
uint32_t get32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}
uint64_t get64(const uint8_t* p) { return (uint64_t(get32(p)) << 32) | get32(p + 4); }
void putf(uint8_t* p, float f) { uint32_t u; std::memcpy(&u, &f, 4); put32(p, u); }
float getf(const uint8_t* p) { const uint32_t u = get32(p); float f; std::memcpy(&f, &u, 4); return f; }

Key derive_key(uint64_t secret, const char* label, uint64_t a = 0, uint64_t b = 0) {
  Sha256 s;
  s.update_str("shift-netplay-v2:");
  s.update_str(label);
  uint8_t tmp[24];
  put64(tmp, secret); put64(tmp + 8, a); put64(tmp + 16, b);
  s.update(tmp, sizeof(tmp));
  return s.finish();
}

uint64_t now_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

uint64_t random64() {
  static std::random_device rd;
  const uint64_t v = (uint64_t(rd()) << 32) ^ uint64_t(rd()) ^ now_us();
  return v ? v : 1;
}

// v2 wire format (88 bytes, big-endian):
//  0 magic 'SHNP' | 4 version=2 | 6 type | 8 public_session u64 |
// 16 peer u32 | 20 sequence u32 | 24 nonce/time u64 | 32 nonce2/echo u64 |
// 40 car_key u32 | 44 x,y,z,heading,speed f32 x5 | 64 reserved 8 |
// 72 auth tag (first 16 bytes of HMAC-SHA256 over bytes [0,72))
constexpr size_t kV2Bytes = 88;
constexpr size_t kV2AuthOffset = 72;
constexpr uint32_t kMagic = 0x53484E50;
enum V2Type : uint16_t {
  kHello = 1, kWelcome = 2, kState = 3, kPing = 4, kPong = 5, kBye = 6,
  kDiscover = 7, kDiscoverReply = 8, kRelayRegister = 9,
};

bool auth_ok(const Key& key, const uint8_t* packet) {
  const Key tag = hmac_sha256(key, packet, kV2AuthOffset);
  uint8_t diff = 0;
  for (size_t i = 0; i < 16; ++i) diff |= uint8_t(tag[i] ^ packet[kV2AuthOffset + i]);
  return diff == 0;
}

void sign_packet(const Key& key, uint8_t* packet) {
  const Key tag = hmac_sha256(key, packet, kV2AuthOffset);
  std::memcpy(packet + kV2AuthOffset, tag.data(), 16);
}

bool valid_state_fields(float x, float y, float z, float heading, float speed) {
  constexpr float lim = 10000000.0f;
  return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::isfinite(heading) &&
         std::isfinite(speed) && std::fabs(x) <= lim && std::fabs(y) <= lim &&
         std::fabs(z) <= lim && std::fabs(heading) <= 1000.0f && std::fabs(speed) <= 250.0f;
}

#if defined(_WIN32)
using Socket = SOCKET;
constexpr Socket kInvalidSocket = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
bool winsock_ready() {
  static const bool ready = [] { WSADATA d{}; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
  return ready;
}
#else
using Socket = int;
constexpr Socket kInvalidSocket = -1;
void close_socket(Socket s) { ::close(s); }
bool winsock_ready() { return true; }
#endif

bool set_nonblocking(Socket s) {
#if defined(_WIN32)
  u_long enabled = 1;
  return ioctlsocket(s, FIONBIO, &enabled) == 0;
#else
  const int flags = fcntl(s, F_GETFL, 0);
  return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

bool send_raw(Socket s, const sockaddr_in& to, const uint8_t* data, size_t n) {
#if defined(_WIN32)
  const int sent = sendto(s, reinterpret_cast<const char*>(data), int(n), 0,
                          reinterpret_cast<const sockaddr*>(&to), sizeof(to));
#else
  const auto sent = sendto(s, data, n, 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
#endif
  return sent == static_cast<decltype(sent)>(n);
}

}  // namespace

struct PeerTransport::Impl {
  Socket socket = kInvalidSocket;
  sockaddr_in endpoint{};
  bool have_endpoint = false, host = false, linked = false;
  uint64_t session = 0;  // legacy: wire session; v2: the secret code value
  uint32_t peer = 0, remote_peer = 0, last_sequence = 0;
  bool have_remote_peer = false, have_sequence = false;

  // v2 state
  bool secure = false, established = false, relay = false;
  uint64_t last_register_us = 0;
  uint64_t public_session = 0;
  Key auth_key{}, session_key{};
  uint64_t client_nonce = 0, server_nonce = 0;
  uint64_t last_rx_us = 0, last_hello_us = 0, last_ping_us = 0, last_discover_reply_us = 0;
  uint32_t ping_sequence = 0;
  double rtt_ms = -1.0;
  uint64_t rx_packets = 0, tx_packets = 0, lost_packets = 0, state_packets = 0;

  bool same_endpoint(const sockaddr_in& from) const {
    return from.sin_addr.s_addr == endpoint.sin_addr.s_addr && from.sin_port == endpoint.sin_port;
  }

  std::array<uint8_t, kV2Bytes> make_packet(uint16_t type, uint32_t sequence, uint64_t nonce,
                                            uint64_t nonce2) const {
    std::array<uint8_t, kV2Bytes> p{};
    put32(p.data(), kMagic);
    put16(p.data() + 4, 2);
    put16(p.data() + 6, type);
    put64(p.data() + 8, public_session);
    put32(p.data() + 16, peer);
    put32(p.data() + 20, sequence);
    put64(p.data() + 24, nonce);
    put64(p.data() + 32, nonce2);
    return p;
  }

  bool send_v2(const sockaddr_in& to, std::array<uint8_t, kV2Bytes>& packet, const Key& key) {
    sign_packet(key, packet.data());
    if (!send_raw(socket, to, packet.data(), packet.size())) return false;
    ++tx_packets;
    return true;
  }

  void derive_session_key() {
    session_key = derive_key(session, "session", client_nonce, server_nonce);
  }
};

PeerTransport::PeerTransport() : impl_(std::make_unique<Impl>()) {}
PeerTransport::~PeerTransport() { close(); }

void PeerTransport::close() {
  if (!impl_) return;
  if (impl_->secure && impl_->established && impl_->have_endpoint &&
      impl_->socket != kInvalidSocket) {
    auto bye = impl_->make_packet(kBye, 0, now_us(), 0);
    impl_->send_v2(impl_->endpoint, bye, impl_->session_key);
  }
  if (impl_->socket != kInvalidSocket) close_socket(impl_->socket);
  *impl_ = Impl{};
}

namespace {
bool open_socket(Socket& socket, const char*& fail_msg) {
  if (!winsock_ready()) { fail_msg = "Winsock initialization failed"; return false; }
  socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (socket == kInvalidSocket) { fail_msg = "UDP socket creation failed"; return false; }
  return true;
}
}  // namespace

bool PeerTransport::open_host(uint16_t port, uint64_t session, uint32_t local_peer,
                              std::string* error, TransportOptions options) {
  close();
  auto fail = [&](const char* m) { if (error) *error = m; close(); return false; };
  if (!port || !session || !local_peer) return fail("port, session, and peer id must be nonzero");
  const char* msg = nullptr;
  if (!open_socket(impl_->socket, msg)) return fail(msg);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(port);
  if (::bind(impl_->socket, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0)
    return fail("UDP bind failed");
  if (!set_nonblocking(impl_->socket)) return fail("could not set UDP socket nonblocking");
  impl_->host = true;
  impl_->session = session;
  impl_->peer = local_peer;
  if (!options.relay_ipv4.empty()) {
    impl_->endpoint.sin_family = AF_INET;
    impl_->endpoint.sin_port = htons(port);
    if (inet_pton(AF_INET, options.relay_ipv4.c_str(), &impl_->endpoint.sin_addr) != 1)
      return fail("invalid relay IPv4 address");
    impl_->have_endpoint = true;
    impl_->relay = true;
  }
  if (options.secure_v2) {
    impl_->secure = true;
    impl_->public_session = get64(derive_key(session, "public-session").data()) | 1u;
    impl_->auth_key = derive_key(session, "auth");
  }
  return true;
}

bool PeerTransport::open_join(const std::string& host_ipv4, uint16_t port, uint64_t session,
                              uint32_t local_peer, std::string* error, TransportOptions options) {
  close();
  auto fail = [&](const char* m) { if (error) *error = m; close(); return false; };
  if (!port || !session || !local_peer) return fail("port, session, and peer id must be nonzero");
  const char* msg = nullptr;
  if (!open_socket(impl_->socket, msg)) return fail(msg);
  impl_->endpoint.sin_family = AF_INET;
  impl_->endpoint.sin_port = htons(port);
  const std::string& target = options.relay_ipv4.empty() ? host_ipv4 : options.relay_ipv4;
  if (inet_pton(AF_INET, target.c_str(), &impl_->endpoint.sin_addr) != 1)
    return fail(options.relay_ipv4.empty() ? "invalid host IPv4 address"
                                           : "invalid relay IPv4 address");
  impl_->relay = !options.relay_ipv4.empty();
  impl_->have_endpoint = true;
  if (!set_nonblocking(impl_->socket)) return fail("could not set UDP socket nonblocking");
  impl_->host = false;
  impl_->session = session;
  impl_->peer = local_peer;
  if (options.secure_v2) {
    impl_->secure = true;
    impl_->public_session = get64(derive_key(session, "public-session").data()) | 1u;
    impl_->auth_key = derive_key(session, "auth");
    impl_->client_nonce = random64();
  }
  return true;
}

bool PeerTransport::send(const VehicleState& state) {
  if (!impl_ || impl_->socket == kInvalidSocket || state.session != impl_->session ||
      state.peer != impl_->peer)
    return false;
  if (impl_->host && !impl_->have_endpoint) return false;
  if (!impl_->secure) {
    std::array<uint8_t, kPacketBytes> packet{};
    if (!encode(state, packet)) return false;
    return send_raw(impl_->socket, impl_->endpoint, packet.data(), packet.size());
  }
  if (!impl_->established) return false;
  if (!valid_state_fields(state.x, state.y, state.z, state.heading, state.speed_mps)) return false;
  auto packet = impl_->make_packet(kState, state.sequence, now_us(), 0);
  put32(packet.data() + 40, state.car_key);
  putf(packet.data() + 44, state.x);
  putf(packet.data() + 48, state.y);
  putf(packet.data() + 52, state.z);
  putf(packet.data() + 56, state.heading);
  putf(packet.data() + 60, state.speed_mps);
  return impl_->send_v2(impl_->endpoint, packet, impl_->session_key);
}

void PeerTransport::poll() { poll_at(now_us()); }

void PeerTransport::poll_at(uint64_t now) {
  if (!impl_ || !impl_->secure || impl_->socket == kInvalidSocket) return;
  if (impl_->relay && (!impl_->last_register_us || now - impl_->last_register_us >= 2000000)) {
    auto reg = impl_->make_packet(kRelayRegister, 0, now, 0);
    impl_->send_v2(impl_->endpoint, reg, impl_->auth_key);
    impl_->last_register_us = now;
  }
  if (!impl_->host && !impl_->established) {
    // (Re)handshake: first hello immediately, then every 500 ms. A fresh
    // nonce per attempt makes replayed hellos useless after reconnect.
    if (!impl_->last_hello_us || now - impl_->last_hello_us >= 500000) {
      if (impl_->last_hello_us) impl_->client_nonce = random64();
      auto hello = impl_->make_packet(kHello, 0, impl_->client_nonce, 0);
      impl_->send_v2(impl_->endpoint, hello, impl_->auth_key);
      impl_->last_hello_us = now;
    }
    return;
  }
  if (impl_->established && impl_->have_endpoint) {
    if (!impl_->last_ping_us || now - impl_->last_ping_us >= 1000000) {
      auto ping = impl_->make_packet(kPing, ++impl_->ping_sequence, now, 0);
      impl_->send_v2(impl_->endpoint, ping, impl_->session_key);
      impl_->last_ping_us = now;
    }
    // Join side: peer silent >3 s -> drop to re-handshake (auto-reconnect).
    if (!impl_->host && impl_->last_rx_us && now - impl_->last_rx_us > 3000000) {
      impl_->established = false;
      impl_->linked = false;
      impl_->have_sequence = false;
      impl_->last_hello_us = 0;
    }
  }
}

bool PeerTransport::receive(VehicleState& out) {
  if (!impl_ || impl_->socket == kInvalidSocket) return false;
  const uint64_t now = now_us();
  bool got = false;
  VehicleState newest{};
  // Bound work per frame even if malformed datagrams flood the socket queue.
  for (int i = 0; i < 16; ++i) {
    std::array<uint8_t, kV2Bytes + 1> bytes{};
    sockaddr_in from{};
#if defined(_WIN32)
    int from_len = sizeof(from);
    const int n = recvfrom(impl_->socket, reinterpret_cast<char*>(bytes.data()),
                           int(bytes.size()), 0, reinterpret_cast<sockaddr*>(&from), &from_len);
#else
    socklen_t from_len = sizeof(from);
    const auto n = recvfrom(impl_->socket, bytes.data(), bytes.size(), 0,
                            reinterpret_cast<sockaddr*>(&from), &from_len);
#endif
    if (n < 0) break;
    if (!impl_->secure) {
      VehicleState state{};
      if (!decode(bytes.data(), static_cast<size_t>(n), state) || state.session != impl_->session ||
          state.peer == impl_->peer)
        continue;
      if (impl_->host) {
        if (!impl_->have_endpoint) { impl_->endpoint = from; impl_->have_endpoint = true; }
        else if (!impl_->same_endpoint(from)) continue;
      } else if (!impl_->same_endpoint(from)) continue;
      if (impl_->have_remote_peer && state.peer != impl_->remote_peer) continue;
      if (impl_->have_sequence) {
        const uint32_t delta = state.sequence - impl_->last_sequence;
        if (delta == 0 || delta >= 0x80000000u) continue;
      }
      impl_->remote_peer = state.peer;
      impl_->have_remote_peer = true;
      impl_->last_sequence = state.sequence;
      impl_->have_sequence = true;
      impl_->linked = true;
      newest = state;
      got = true;
      continue;
    }
    // ---- secure v2 ----
    if (n != static_cast<decltype(n)>(kV2Bytes)) continue;
    const uint8_t* p = bytes.data();
    if (get32(p) != kMagic || get16(p + 4) != 2) continue;
    const uint16_t type = get16(p + 6);
    const uint32_t remote_peer = get32(p + 16);
    if (remote_peer == impl_->peer || remote_peer == 0) continue;

    if (type == kDiscover) {
      // LAN discovery: host answers with its public session id only.
      if (!impl_->host) continue;
      if (impl_->last_discover_reply_us && now - impl_->last_discover_reply_us < 250000) continue;
      impl_->last_discover_reply_us = now;
      auto reply = impl_->make_packet(kDiscoverReply, 0, get64(p + 24), 0);
      // Unauthenticated by design (no secret involved); zero the tag.
      send_raw(impl_->socket, from, reply.data(), reply.size());
      ++impl_->tx_packets;
      continue;
    }
    if (get64(p + 8) != impl_->public_session) continue;

    if (type == kHello) {
      if (!impl_->host || !auth_ok(impl_->auth_key, p)) continue;
      const uint64_t client_nonce = get64(p + 24);
      if (!client_nonce) continue;
      const bool same_peer = impl_->established && impl_->have_endpoint &&
                             impl_->same_endpoint(from) && remote_peer == impl_->remote_peer &&
                             client_nonce == impl_->client_nonce;
      if (!same_peer) {
        // New or reconnecting peer (endpoint may have changed): reset state.
        // In relay mode `from` is the relay itself; keep that endpoint.
        if (!impl_->relay) impl_->endpoint = from;
        impl_->have_endpoint = true;
        impl_->remote_peer = remote_peer;
        impl_->have_remote_peer = true;
        impl_->client_nonce = client_nonce;
        impl_->server_nonce = random64();
        impl_->derive_session_key();
        impl_->have_sequence = false;
        impl_->lost_packets = 0;
        impl_->state_packets = 0;
        impl_->rtt_ms = -1.0;
      }
      impl_->established = true;
      impl_->linked = true;
      impl_->last_rx_us = now;
      ++impl_->rx_packets;
      auto welcome = impl_->make_packet(kWelcome, 0, impl_->server_nonce, impl_->client_nonce);
      impl_->send_v2(from, welcome, impl_->auth_key);
      continue;
    }
    if (type == kWelcome) {
      if (impl_->host || !auth_ok(impl_->auth_key, p)) continue;
      if (!impl_->same_endpoint(from)) continue;
      if (get64(p + 32) != impl_->client_nonce) continue;
      impl_->server_nonce = get64(p + 24);
      if (!impl_->server_nonce) continue;
      impl_->derive_session_key();
      impl_->remote_peer = remote_peer;
      impl_->have_remote_peer = true;
      impl_->have_sequence = false;
      impl_->lost_packets = 0;
      impl_->state_packets = 0;
      impl_->established = true;
      impl_->linked = true;
      impl_->last_rx_us = now;
      ++impl_->rx_packets;
      continue;
    }
    // Everything below needs an established, authenticated session.
    if (!impl_->established || !impl_->have_endpoint || !impl_->same_endpoint(from)) continue;
    if (impl_->have_remote_peer && remote_peer != impl_->remote_peer) continue;
    if (!auth_ok(impl_->session_key, p)) continue;
    impl_->last_rx_us = now;
    ++impl_->rx_packets;
    if (type == kPing) {
      auto pong = impl_->make_packet(kPong, get32(p + 20), now, get64(p + 24));
      impl_->send_v2(from, pong, impl_->session_key);
    } else if (type == kPong) {
      const uint64_t sent = get64(p + 32);
      if (sent && now >= sent) {
        const double sample = double(now - sent) / 1000.0;
        impl_->rtt_ms = impl_->rtt_ms < 0 ? sample : impl_->rtt_ms * 0.7 + sample * 0.3;
      }
    } else if (type == kBye) {
      impl_->established = false;
      impl_->linked = false;
      impl_->have_sequence = false;
      if (impl_->host && !impl_->relay) impl_->have_endpoint = false;
      impl_->last_hello_us = 0;
    } else if (type == kState) {
      VehicleState state{};
      state.session = impl_->session;
      state.peer = remote_peer;
      state.sequence = get32(p + 20);
      state.car_key = get32(p + 40);
      state.x = getf(p + 44); state.y = getf(p + 48); state.z = getf(p + 52);
      state.heading = getf(p + 56); state.speed_mps = getf(p + 60);
      if (!valid_state_fields(state.x, state.y, state.z, state.heading, state.speed_mps)) continue;
      if (impl_->have_sequence) {
        const uint32_t delta = state.sequence - impl_->last_sequence;
        if (delta == 0 || delta >= 0x80000000u) continue;
        if (delta > 1) impl_->lost_packets += delta - 1;
      }
      impl_->last_sequence = state.sequence;
      impl_->have_sequence = true;
      ++impl_->state_packets;
      impl_->linked = true;
      newest = state;
      got = true;
    }
  }
  if (got) out = newest;
  return got;
}

bool PeerTransport::connected() const { return impl_ && impl_->linked; }

LinkStats PeerTransport::stats() const {
  LinkStats s;
  if (!impl_ || impl_->socket == kInvalidSocket) return s;
  s.rx_packets = impl_->rx_packets;
  s.tx_packets = impl_->tx_packets;
  s.rtt_ms = impl_->rtt_ms;
  const uint64_t denom = impl_->state_packets + impl_->lost_packets;
  s.loss_pct = denom ? 100.0 * double(impl_->lost_packets) / double(denom) : 0.0;
  const uint64_t now = now_us();
  s.last_rx_age_ms = impl_->last_rx_us && now > impl_->last_rx_us
                         ? (now - impl_->last_rx_us) / 1000 : 0;
  if (!impl_->secure) {
    s.state = impl_->linked ? LinkState::kConnected : LinkState::kWaiting;
  } else if (impl_->established) {
    s.state = (impl_->last_rx_us && now - impl_->last_rx_us > 3000000)
                  ? LinkState::kStale : LinkState::kConnected;
  } else {
    s.state = impl_->host ? LinkState::kWaiting : LinkState::kHandshaking;
  }
  return s;
}

// ---------- LAN discovery ----------
struct HostDiscovery::Impl {
  Socket socket = kInvalidSocket;
  uint16_t port = 0;
  uint64_t probe_nonce = 0, last_send_us = 0, started_us = 0;
  std::vector<DiscoveredHost> seen;
};

HostDiscovery::HostDiscovery() : impl_(std::make_unique<Impl>()) {}
HostDiscovery::~HostDiscovery() { close(); }

bool HostDiscovery::start(uint16_t port, std::string* error) {
  close();
  auto fail = [&](const char* m) { if (error) *error = m; close(); return false; };
  if (!port) return fail("discovery port must be nonzero");
  if (!winsock_ready()) return fail("Winsock initialization failed");
  impl_->socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (impl_->socket == kInvalidSocket) return fail("UDP socket creation failed");
  int yes = 1;
  setsockopt(impl_->socket, SOL_SOCKET, SO_BROADCAST,
             reinterpret_cast<const char*>(&yes), sizeof(yes));
  if (!set_nonblocking(impl_->socket)) return fail("could not set UDP socket nonblocking");
  impl_->port = port;
  impl_->probe_nonce = random64();
  impl_->started_us = now_us();
  impl_->last_send_us = 0;
  return true;
}

std::vector<DiscoveredHost> HostDiscovery::poll() {
  std::vector<DiscoveredHost> fresh;
  if (!impl_ || impl_->socket == kInvalidSocket) return fresh;
  const uint64_t now = now_us();
  if (now - impl_->started_us > 4000000) { close(); return fresh; }
  if (!impl_->last_send_us || now - impl_->last_send_us >= 500000) {
    std::array<uint8_t, kV2Bytes> probe{};
    put32(probe.data(), kMagic);
    put16(probe.data() + 4, 2);
    put16(probe.data() + 6, kDiscover);
    put32(probe.data() + 16, 0xD15C0u);  // probe peer id, never a real player
    put64(probe.data() + 24, impl_->probe_nonce);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(impl_->port);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    send_raw(impl_->socket, to, probe.data(), probe.size());
    // Some networks/runners never loop broadcast back; probe loopback too so
    // a host on the same device is still found.
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    send_raw(impl_->socket, to, probe.data(), probe.size());
    impl_->last_send_us = now;
  }
  for (int i = 0; i < 16; ++i) {
    std::array<uint8_t, kV2Bytes + 1> bytes{};
    sockaddr_in from{};
#if defined(_WIN32)
    int from_len = sizeof(from);
    const int n = recvfrom(impl_->socket, reinterpret_cast<char*>(bytes.data()),
                           int(bytes.size()), 0, reinterpret_cast<sockaddr*>(&from), &from_len);
#else
    socklen_t from_len = sizeof(from);
    const auto n = recvfrom(impl_->socket, bytes.data(), bytes.size(), 0,
                            reinterpret_cast<sockaddr*>(&from), &from_len);
#endif
    if (n < 0) break;
    if (n != static_cast<decltype(n)>(kV2Bytes)) continue;
    const uint8_t* p = bytes.data();
    if (get32(p) != kMagic || get16(p + 4) != 2 || get16(p + 6) != kDiscoverReply) continue;
    if (get64(p + 24) != impl_->probe_nonce) continue;
    char ip[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip))) continue;
    DiscoveredHost host{ip, ntohs(from.sin_port), get64(p + 8)};
    bool dup = false;
    for (const auto& h : impl_->seen)
      if (h.ipv4 == host.ipv4 && h.port == host.port) dup = true;
    if (!dup) {
      impl_->seen.push_back(host);
      fresh.push_back(host);
    }
  }
  return fresh;
}

bool HostDiscovery::active() const { return impl_ && impl_->socket != kInvalidSocket; }

void HostDiscovery::close() {
  if (!impl_) return;
  if (impl_->socket != kInvalidSocket) close_socket(impl_->socket);
  *impl_ = Impl{};
}

}  // namespace drive::netplay
