#!/usr/bin/env python3
"""Shift Engine online relay: dumb UDP forwarder for netplay v2 sessions.

Both phones connect outbound to this server (works behind CGNAT/NAT, no port
forwarding). Packets are forwarded between the two endpoints registered for
the same public session id. The relay never sees the session code and cannot
forge packets: clients authenticate every packet with HMAC-SHA256.

Usage: netplay_relay.py [--port 38741] [--bind 0.0.0.0]
Self-test (no sockets): netplay_relay.py --self-test
"""
import argparse
import socket
import struct
import sys
import time

MAGIC = 0x53484E50  # 'SHNP'
PACKET_BYTES = 88
TYPE_REGISTER = 9
SESSION_TTL_S = 30.0
MAX_SESSIONS = 4096
# Per-endpoint token bucket: state is 20 Hz + ping; 120 pkt/s is generous.
RATE_PER_S = 120.0
RATE_BURST = 240.0


class RelayCore:
    """Forwarding logic, separated from sockets so it is unit-testable."""

    def __init__(self):
        # public_session -> {peer_id: (endpoint, last_seen, tokens, last_refill)}
        self.sessions = {}

    def _prune(self, now):
        dead = [sid for sid, peers in self.sessions.items()
                if all(now - seen > SESSION_TTL_S for _, seen, _, _ in peers.values())]
        for sid in dead:
            del self.sessions[sid]

    def handle(self, data, endpoint, now=None):
        """Returns list of (endpoint, packet) to forward."""
        now = time.monotonic() if now is None else now
        if len(data) != PACKET_BYTES:
            return []
        magic, version, ptype = struct.unpack_from(">IHH", data, 0)
        if magic != MAGIC or version != 2:
            return []
        (public_session,) = struct.unpack_from(">Q", data, 8)
        (peer_id,) = struct.unpack_from(">I", data, 16)
        if not public_session or not peer_id:
            return []
        self._prune(now)
        peers = self.sessions.get(public_session)
        if peers is None:
            if len(self.sessions) >= MAX_SESSIONS:
                return []
            peers = self.sessions[public_session] = {}
        entry = peers.get(peer_id)
        if entry is None:
            # Two players per session; a third peer id is ignored. The same
            # peer id may re-register from a new endpoint (IP change).
            if len(peers) >= 2:
                return []
            entry = (endpoint, now, RATE_BURST, now)
        else:
            _, _, tokens, last_refill = entry
            tokens = min(RATE_BURST, tokens + (now - last_refill) * RATE_PER_S)
            if tokens < 1.0:
                peers[peer_id] = (endpoint, now, tokens, now)
                return []
            entry = (endpoint, now, tokens - 1.0, now)
        peers[peer_id] = entry
        if ptype == TYPE_REGISTER:
            return []
        return [(ep, data) for pid, (ep, seen, _, _) in peers.items()
                if pid != peer_id and now - seen <= SESSION_TTL_S]


def serve(bind, port):
    core = RelayCore()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((bind, port))
    print(f"shift netplay relay listening on udp/{port}", flush=True)
    while True:
        try:
            data, endpoint = sock.recvfrom(2048)
        except OSError:
            continue
        for target, packet in core.handle(data, endpoint):
            try:
                sock.sendto(packet, target)
            except OSError:
                pass


def packet(ptype, session, peer):
    buf = bytearray(PACKET_BYTES)
    struct.pack_into(">IHH", buf, 0, MAGIC, 2, ptype)
    struct.pack_into(">Q", buf, 8, session)
    struct.pack_into(">I", buf, 16, peer)
    return bytes(buf)


def self_test():
    core = RelayCore()
    a, b, c = ("1.2.3.4", 1000), ("5.6.7.8", 2000), ("9.9.9.9", 3000)
    t = 1000.0
    assert core.handle(packet(9, 42, 1), a, t) == []          # register host
    assert core.handle(packet(3, 42, 1), a, t) == []          # nobody to forward to
    out = core.handle(packet(1, 42, 2), b, t)                  # joiner hello
    assert out == [(a, packet(1, 42, 2))], out
    out = core.handle(packet(2, 42, 1), a, t)                  # host welcome
    assert out == [(b, packet(2, 42, 1))], out
    assert core.handle(packet(3, 42, 3), c, t) == []          # third peer rejected
    assert core.handle(b"junk", a, t) == []                   # malformed dropped
    assert core.handle(packet(3, 99, 1), a, t) == []          # other session isolated
    # Endpoint change for same peer id re-registers.
    a2 = ("1.2.3.4", 5555)
    core.handle(packet(9, 42, 1), a2, t + 1)
    out = core.handle(packet(3, 42, 2), b, t + 1)
    assert out[0][0] == a2, out
    # Session expires after TTL of silence.
    assert core.handle(packet(3, 42, 2), b, t + SESSION_TTL_S + 2) == []
    print("relay self-test OK")
    return 0


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=38741)
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    sys.exit(self_test() if args.self_test else serve(args.bind, args.port))
