#!/bin/bash
# Shift Engine netplay relay installer for a fresh Ubuntu EC2 instance.
# Run as the default ubuntu user:  bash install-relay-aws.sh
# Requires: security group inbound UDP 38741 from 0.0.0.0/0.
set -euo pipefail

sudo tee /usr/local/bin/netplay_relay.py >/dev/null <<'PYEOF'
#!/usr/bin/env python3
"""Shift Engine online relay: dumb UDP forwarder for netplay v2 sessions.
Both phones connect outbound; packets are forwarded between the two endpoints
registered for the same public session id. The relay never sees the session
code and cannot forge packets (clients HMAC-authenticate everything)."""
import argparse, socket, struct, sys, time

MAGIC = 0x53484E50
PACKET_BYTES = 88
TYPE_REGISTER = 9
SESSION_TTL_S = 30.0
MAX_SESSIONS = 4096
RATE_PER_S = 120.0
RATE_BURST = 240.0

class RelayCore:
    def __init__(self):
        self.sessions = {}
    def _prune(self, now):
        dead = [sid for sid, peers in self.sessions.items()
                if all(now - seen > SESSION_TTL_S for _, seen, _, _ in peers.values())]
        for sid in dead:
            del self.sessions[sid]
    def handle(self, data, endpoint, now=None):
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

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=38741)
    ap.add_argument("--bind", default="0.0.0.0")
    args = ap.parse_args()
    serve(args.bind, args.port)
PYEOF

sudo tee /etc/systemd/system/shift-relay.service >/dev/null <<'UNITEOF'
[Unit]
Description=Shift Engine netplay relay
After=network.target

[Service]
ExecStart=/usr/bin/python3 /usr/local/bin/netplay_relay.py --port 38741
Restart=always
RestartSec=2
DynamicUser=yes

[Install]
WantedBy=multi-user.target
UNITEOF

sudo systemctl daemon-reload
sudo systemctl enable --now shift-relay
sleep 1
sudo systemctl --no-pager status shift-relay | head -n 5
echo
echo "Relay pronto. No jogo: Relay IPv4 = IP publico desta instancia (Elastic IP)."
echo "Confira o security group: inbound UDP 38741 de 0.0.0.0/0."
