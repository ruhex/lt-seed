#!/usr/bin/env python3
"""
Tracker-side BitTorrent Anti-Cheat & Anomaly Detection Prototype.

Evaluates incoming tracker announces across 6 independent defensive signals:
  1. Protocol & Counter Invariants (counter rollback / monotonic uploaded & downloaded)
  2. Leecher Presence Correlation (upload reported while 0 leechers active in window)
  3. Swarm Conservation Balance (peer delta_up vs total swarm delta_down)
  4. 16 KiB Block-Alignment Heuristic (BitTorrent payload block modulus statistics)
  5. Velocity Ceiling & Spike Detection (rate vs link ceiling & peer EWMA)
  6. Client Fingerprint Consistency (peer_id prefix vs HTTP User-Agent)

Usage:
  python3 tools/anticheat_detector.py --selftest
  python3 tools/anticheat_detector.py --log announces.jsonl
  python3 tools/anticheat_detector.py --serve 18888
"""

from __future__ import annotations

import argparse
import dataclasses
import http.server
import json
import socket
import socketserver
import struct
import sys
import time
import urllib.parse
from collections import defaultdict, deque
from typing import Any, Deque, Dict, List, Optional, Tuple

BLOCK_SIZE = 16384  # Standard BitTorrent request block size (16 KiB)


@dataclasses.dataclass
class AnnounceEvent:
    timestamp: float
    info_hash: str
    peer_id: str
    key: str
    ip: str
    port: int
    user_agent: str
    uploaded: int
    downloaded: int
    left: int
    event: str = ""  # "", "started", "completed", "stopped"


@dataclasses.dataclass
class Finding:
    rule: str
    points: int
    detail: str


@dataclasses.dataclass
class PeerSessionState:
    first_seen: float
    last_seen: float
    last_uploaded: int
    last_downloaded: int
    last_left: int
    ewma_up_rate: float = 0.0
    nonzero_up_announces: int = 0
    unaligned_up_announces: int = 0
    cumulative_score: int = 0


# Minimal known legitimate prefix -> expected User-Agent substring mapping
KNOWN_FINGERPRINTS: Dict[str, str] = {
    "-qB": "qBittorrent/",
    "-TR": "Transmission/",
    "-DE": "Deluge/",
    "-UT": "uTorrent/",
    "-lt": "rtorrent/",
    "-KT": "KTorrent/",
    "-LT": "libtorrent",
}


class TrackerAntiCheat:
    def __init__(
        self,
        max_upload_bps: float = 125_000_000.0,  # 1 Gbps default ceiling
        swarm_window_sec: float = 1800.0,       # 30-minute conservation window
        conservation_margin: float = 1.25,      # 25% slack for retransmits / timing skew
        conservation_slack_bytes: int = 512 * 1024,
    ) -> None:
        self.max_upload_bps = max_upload_bps
        self.swarm_window_sec = swarm_window_sec
        self.conservation_margin = conservation_margin
        self.conservation_slack_bytes = conservation_slack_bytes

        # (info_hash, peer_id, key) -> PeerSessionState
        self.sessions: Dict[Tuple[str, str, str], PeerSessionState] = {}

        # info_hash -> deque of (timestamp, peer_id, delta_up, delta_down, was_leecher)
        self.swarm_ledger: Dict[str, Deque[Tuple[float, str, int, int, bool]]] = defaultdict(deque)

    def _prune_swarm(self, info_hash: str, now: float) -> None:
        q = self.swarm_ledger[info_hash]
        cutoff = now - self.swarm_window_sec
        while q and q[0][0] < cutoff:
            q.popleft()

    @staticmethod
    def _check_fingerprint(peer_id: str, user_agent: str) -> Optional[Finding]:
        if len(peer_id) < 3 or not user_agent:
            return None
        prefix = peer_id[:3]
        expected_ua = KNOWN_FINGERPRINTS.get(prefix)
        if expected_ua and expected_ua.lower() not in user_agent.lower():
            return Finding(
                rule="FINGERPRINT_MISMATCH",
                points=35,
                detail=f"peer_id prefix '{peer_id[:8]}' expects UA containing '{expected_ua}', got '{user_agent}'",
            )
        return None

    def process_announce(self, ev: AnnounceEvent) -> Dict[str, Any]:
        findings: List[Finding] = []
        sess_key = (ev.info_hash, ev.peer_id, ev.key)
        self._prune_swarm(ev.info_hash, ev.timestamp)

        # 6. Client fingerprint consistency
        fp_finding = self._check_fingerprint(ev.peer_id, ev.user_agent)
        if fp_finding:
            findings.append(fp_finding)

        prev = self.sessions.get(sess_key)
        if prev is None:
            delta_up = max(0, ev.uploaded)
            delta_down = max(0, ev.downloaded)
            dt = 0.0
            state = PeerSessionState(
                first_seen=ev.timestamp,
                last_seen=ev.timestamp,
                last_uploaded=ev.uploaded,
                last_downloaded=ev.downloaded,
                last_left=ev.left,
            )
            self.sessions[sess_key] = state
        else:
            dt = max(0.0, ev.timestamp - prev.last_seen)
            raw_delta_up = ev.uploaded - prev.last_uploaded
            raw_delta_down = ev.downloaded - prev.last_downloaded

            # 1. Counter rollback invariant
            if raw_delta_up < 0:
                findings.append(
                    Finding(
                        rule="COUNTER_ROLLBACK",
                        points=60,
                        detail=f"uploaded decreased from {prev.last_uploaded} to {ev.uploaded} within same session",
                    )
                )
            if raw_delta_down < 0:
                findings.append(
                    Finding(
                        rule="COUNTER_ROLLBACK",
                        points=50,
                        detail=f"downloaded decreased from {prev.last_downloaded} to {ev.downloaded} within same session",
                    )
                )

            delta_up = max(0, raw_delta_up)
            delta_down = max(0, raw_delta_down)
            state = prev
            prev_ts = prev.last_seen

            # Record current event into swarm ledger before conservation checks
            was_leecher = (ev.left > 0) or (delta_down > 0)
            self.swarm_ledger[ev.info_hash].append(
                (ev.timestamp, ev.peer_id, delta_up, delta_down, was_leecher)
            )

            if delta_up > 0:
                # 2. Leecher presence check in [prev_ts, ev.timestamp]
                had_other_leecher = any(
                    (ts >= prev_ts - 60.0 and pid != ev.peer_id and is_leecher)
                    for (ts, pid, _du, _dd, is_leecher) in self.swarm_ledger[ev.info_hash]
                )
                if not had_other_leecher:
                    findings.append(
                        Finding(
                            rule="UPLOAD_WITHOUT_LEECHERS",
                            points=55,
                            detail=f"reported +{delta_up} B uploaded while 0 other leechers were active in swarm",
                        )
                    )

                # 3. Swarm conservation balance (peer upload vs total swarm download in window)
                peer_window_up = sum(
                    du for (_ts, pid, du, _dd, _l) in self.swarm_ledger[ev.info_hash] if pid == ev.peer_id
                )
                swarm_window_down = sum(
                    dd for (_ts, pid, _du, dd, _l) in self.swarm_ledger[ev.info_hash] if pid != ev.peer_id
                )
                allowed_up = int(swarm_window_down * self.conservation_margin) + self.conservation_slack_bytes
                if peer_window_up > allowed_up:
                    ratio = peer_window_up / max(1, swarm_window_down)
                    findings.append(
                        Finding(
                            rule="SWARM_CONSERVATION_EXCEEDED",
                            points=50,
                            detail=(
                                f"peer window uploaded {peer_window_up:,} B > swarm downloaded "
                                f"{swarm_window_down:,} B (ratio {ratio:.2f}x, limit {allowed_up:,} B)"
                            ),
                        )
                    )

                # 4. 16 KiB BitTorrent block-alignment heuristic
                state.nonzero_up_announces += 1
                if (delta_up % BLOCK_SIZE) != 0:
                    state.unaligned_up_announces += 1
                if state.nonzero_up_announces >= 2:
                    unaligned_ratio = state.unaligned_up_announces / state.nonzero_up_announces
                    if unaligned_ratio >= 0.75:
                        findings.append(
                            Finding(
                                rule="BLOCK_ALIGNMENT_ANOMALY",
                                points=35,
                                detail=(
                                    f"{state.unaligned_up_announces}/{state.nonzero_up_announces} upload deltas "
                                    f"not aligned to {BLOCK_SIZE} B block size (last delta={delta_up})"
                                ),
                            )
                        )

                # 5. Velocity ceiling & spike check
                if dt >= 1.0:
                    rate = delta_up / dt
                    if rate > self.max_upload_bps:
                        findings.append(
                            Finding(
                                rule="SPEED_CEILING_EXCEEDED",
                                points=45,
                                detail=f"implied upload rate {rate / 1e6:.1f} MB/s exceeds ceiling {self.max_upload_bps / 1e6:.1f} MB/s",
                            )
                        )
                    elif state.ewma_up_rate > 0 and delta_up > 10 * 1024 * 1024 and rate > state.ewma_up_rate * 10.0:
                        findings.append(
                            Finding(
                                rule="SPEED_SPIKE",
                                points=25,
                                detail=f"rate jumped to {rate / 1e6:.1f} MB/s vs EWMA {state.ewma_up_rate / 1e6:.1f} MB/s",
                            )
                        )
                    state.ewma_up_rate = rate if state.ewma_up_rate == 0 else (0.3 * rate + 0.7 * state.ewma_up_rate)

            state.last_seen = ev.timestamp
            state.last_uploaded = ev.uploaded
            state.last_downloaded = ev.downloaded
            state.last_left = ev.left

            if ev.event == "stopped":
                self.sessions.pop(sess_key, None)

        if prev is None:
            was_leecher = (ev.left > 0) or (delta_down > 0)
            self.swarm_ledger[ev.info_hash].append(
                (ev.timestamp, ev.peer_id, delta_up, delta_down, was_leecher)
            )

        event_score = min(100, sum(f.points for f in findings))
        state.cumulative_score = min(100, max(event_score, int(state.cumulative_score * 0.7 + event_score)))

        if state.cumulative_score >= 60:
            verdict = "FLAGGED"
        elif state.cumulative_score >= 30:
            verdict = "SUSPICIOUS"
        else:
            verdict = "CLEAN"

        return {
            "verdict": verdict,
            "event_score": event_score,
            "session_score": state.cumulative_score,
            "peer_id": ev.peer_id[:12],
            "info_hash": ev.info_hash[:10],
            "findings": [dataclasses.asdict(f) for f in findings],
        }


def run_selftest() -> int:
    print("Running TrackerAntiCheat synthetic scenario suite...\n")
    scenarios = []

    # Scenario 1: Honest seeder + honest leecher (10 MiB each announce)
    ac = TrackerAntiCheat()
    ih = "1111111111111111111111111111111111111111"
    ac.process_announce(AnnounceEvent(1000, ih, "-qB5040-seed11111111", "k1", "10.0.0.1", 51413, "qBittorrent/5.0.4", 0, 0, 0, "started"))
    ac.process_announce(AnnounceEvent(1001, ih, "-qB5040-leech1111111", "k2", "10.0.0.2", 51413, "qBittorrent/5.0.4", 0, 0, 100 * 1024 * 1024, "started"))
    ac.process_announce(AnnounceEvent(1060, ih, "-qB5040-leech1111111", "k2", "10.0.0.2", 51413, "qBittorrent/5.0.4", 0, 10 * 1024 * 1024, 90 * 1024 * 1024))
    r1 = ac.process_announce(AnnounceEvent(1061, ih, "-qB5040-seed11111111", "k1", "10.0.0.1", 51413, "qBittorrent/5.0.4", 10 * 1024 * 1024, 0, 0))
    scenarios.append(("1. Honest seeder + leecher", r1, "CLEAN"))

    # Scenario 2: Ghost upload with 0 leechers in swarm
    ac = TrackerAntiCheat()
    ih = "2222222222222222222222222222222222222222"
    ac.process_announce(AnnounceEvent(1000, ih, "-qB5040-ghost1111111", "k1", "10.0.0.3", 51413, "qBittorrent/5.0.4", 0, 0, 0, "started"))
    r2 = ac.process_announce(AnnounceEvent(1060, ih, "-qB5040-ghost1111111", "k1", "10.0.0.3", 51413, "qBittorrent/5.0.4", 20 * 1024 * 1024, 0, 0))
    scenarios.append(("2. Upload with 0 leechers", r2, "FLAGGED"))

    # Scenario 3: Fractional Upload Multiplier (1.37x) -> breaks 16 KiB alignment + swarm balance
    ac = TrackerAntiCheat()
    ih = "3333333333333333333333333333333333333333"
    ac.process_announce(AnnounceEvent(1000, ih, "-qB5040-mult13711111", "k1", "10.0.0.4", 51413, "qBittorrent/5.0.4", 0, 0, 0, "started"))
    ac.process_announce(AnnounceEvent(1001, ih, "-TR4060-leech3333333", "k2", "10.0.0.5", 51413, "Transmission/4.0.6", 0, 0, 100 * 1024 * 1024, "started"))
    real_chunk = 5 * 1024 * 1024
    mult_chunk = int(real_chunk * 1.37)
    ac.process_announce(AnnounceEvent(1060, ih, "-TR4060-leech3333333", "k2", "10.0.0.5", 51413, "Transmission/4.0.6", 0, real_chunk, 95 * 1024 * 1024))
    ac.process_announce(AnnounceEvent(1061, ih, "-qB5040-mult13711111", "k1", "10.0.0.4", 51413, "qBittorrent/5.0.4", mult_chunk, 0, 0))
    ac.process_announce(AnnounceEvent(1120, ih, "-TR4060-leech3333333", "k2", "10.0.0.5", 51413, "Transmission/4.0.6", 0, 2 * real_chunk, 90 * 1024 * 1024))
    r3 = ac.process_announce(AnnounceEvent(1121, ih, "-qB5040-mult13711111", "k1", "10.0.0.4", 51413, "qBittorrent/5.0.4", 2 * mult_chunk, 0, 0))
    scenarios.append(("3. Fractional multiplier (1.37x)", r3, "FLAGGED"))

    # Scenario 4: Integer Upload Multiplier (3.0x) -> 16 KiB aligned, still caught by Swarm Conservation
    ac = TrackerAntiCheat()
    ih = "4444444444444444444444444444444444444444"
    ac.process_announce(AnnounceEvent(1000, ih, "-qB5040-mult30011111", "k1", "10.0.0.6", 51413, "qBittorrent/5.0.4", 0, 0, 0, "started"))
    ac.process_announce(AnnounceEvent(1001, ih, "-qB5040-leech4444444", "k2", "10.0.0.7", 51413, "qBittorrent/5.0.4", 0, 0, 100 * 1024 * 1024, "started"))
    ac.process_announce(AnnounceEvent(1060, ih, "-qB5040-leech4444444", "k2", "10.0.0.7", 51413, "qBittorrent/5.0.4", 0, 4 * 1024 * 1024, 96 * 1024 * 1024))
    r4 = ac.process_announce(AnnounceEvent(1061, ih, "-qB5040-mult30011111", "k1", "10.0.0.6", 51413, "qBittorrent/5.0.4", 12 * 1024 * 1024, 0, 0))
    scenarios.append(("4. Integer multiplier (3.0x, aligned)", r4, "SUSPICIOUS"))

    # Scenario 5: Counter rollback (e.g. naive multiplier lowered without delta state)
    ac = TrackerAntiCheat()
    ih = "5555555555555555555555555555555555555555"
    ac.process_announce(AnnounceEvent(1000, ih, "-qB5040-roll11111111", "k1", "10.0.0.8", 51413, "qBittorrent/5.0.4", 0, 0, 0, "started"))
    ac.process_announce(AnnounceEvent(1001, ih, "-qB5040-leech5555555", "k2", "10.0.0.9", 51413, "qBittorrent/5.0.4", 0, 50 * 1024 * 1024, 50 * 1024 * 1024, "started"))
    ac.process_announce(AnnounceEvent(1060, ih, "-qB5040-roll11111111", "k1", "10.0.0.8", 51413, "qBittorrent/5.0.4", 50 * 1024 * 1024, 0, 0))
    r5 = ac.process_announce(AnnounceEvent(1120, ih, "-qB5040-roll11111111", "k1", "10.0.0.8", 51413, "qBittorrent/5.0.4", 30 * 1024 * 1024, 0, 0))
    scenarios.append(("5. Counter rollback (50M -> 30M)", r5, "FLAGGED"))

    # Scenario 6: Client fingerprint mismatch (-qB5040- with Transmission UA)
    ac = TrackerAntiCheat()
    ih = "6666666666666666666666666666666666666666"
    r6 = ac.process_announce(AnnounceEvent(1000, ih, "-qB5040-spoof1111111", "k1", "10.0.0.10", 51413, "Transmission/4.0.6", 0, 0, 0, "started"))
    scenarios.append(("6. Peer-ID / User-Agent mismatch", r6, "SUSPICIOUS"))

    ok = True
    for name, res, expected in scenarios:
        rules = ", ".join(f["rule"] for f in res["findings"]) or "none"
        status = "PASS" if res["verdict"] == expected else f"FAIL (expected {expected})"
        if res["verdict"] != expected:
            ok = False
        print(f"[{status:4s}] {name:38s} | verdict={res['verdict']:10s} score={res['session_score']:3d} | rules={rules}")
        for f in res["findings"]:
            print(f"       -> {f['rule']} (+{f['points']}): {f['detail']}")

    return 0 if ok else 1


def run_log_file(path: str) -> int:
    ac = TrackerAntiCheat()
    with open(path, "r", encoding="utf-8") as f:
        for line_no, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            d = json.loads(line)
            ev = AnnounceEvent(
                timestamp=float(d["timestamp"]),
                info_hash=str(d["info_hash"]),
                peer_id=str(d["peer_id"]),
                key=str(d.get("key", "")),
                ip=str(d.get("ip", "")),
                port=int(d.get("port", 0)),
                user_agent=str(d.get("user_agent", "")),
                uploaded=int(d.get("uploaded", 0)),
                downloaded=int(d.get("downloaded", 0)),
                left=int(d.get("left", 0)),
                event=str(d.get("event", "")),
            )
            res = ac.process_announce(ev)
            if res["verdict"] != "CLEAN":
                print(f"line {line_no}: {json.dumps(res, ensure_ascii=False)}")
    return 0


def bencode(obj: Any) -> bytes:
    if isinstance(obj, int):
        return f"i{obj}e".encode()
    if isinstance(obj, bytes):
        return f"{len(obj)}:".encode() + obj
    if isinstance(obj, str):
        b = obj.encode("utf-8")
        return f"{len(b)}:".encode() + b
    if isinstance(obj, list):
        return b"l" + b"".join(bencode(x) for x in obj) + b"e"
    if isinstance(obj, dict):
        items = sorted((k.encode() if isinstance(k, str) else k, v) for k, v in obj.items())
        return b"d" + b"".join(bencode(k) + bencode(v) for k, v in items) + b"e"
    raise TypeError(type(obj))


def run_live_tracker(port: int) -> int:
    ac = TrackerAntiCheat()
    swarms: Dict[str, Dict[Tuple[str, int], bytes]] = defaultdict(dict)

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args: Any) -> None:
            pass

        def do_GET(self) -> None:
            parsed = urllib.parse.urlsplit(self.path)
            if not parsed.path.startswith("/announce"):
                self.send_response(404)
                self.end_headers()
                return

            raw_pairs = dict(p.split("=", 1) for p in parsed.query.split("&") if "=" in p)
            qs = urllib.parse.parse_qs(parsed.query, keep_blank_values=True)
            ih = urllib.parse.unquote_to_bytes(raw_pairs.get("info_hash", "")).hex()
            pid = urllib.parse.unquote_to_bytes(raw_pairs.get("peer_id", "")).decode("latin1")
            p_port = int(qs.get("port", ["0"])[0])
            ip = self.client_address[0]

            ev = AnnounceEvent(
                timestamp=time.time(),
                info_hash=ih,
                peer_id=pid,
                key=qs.get("key", [""])[0],
                ip=ip,
                port=p_port,
                user_agent=self.headers.get("User-Agent", ""),
                uploaded=int(qs.get("uploaded", ["0"])[0]),
                downloaded=int(qs.get("downloaded", ["0"])[0]),
                left=int(qs.get("left", ["0"])[0]),
                event=qs.get("event", [""])[0],
            )
            res = ac.process_announce(ev)
            print(
                f"[{res['verdict']:10s} score={res['session_score']:3d}] ih={ih[:8]} pid={pid[:8]} "
                f"up={ev.uploaded} dn={ev.downloaded} left={ev.left} ua='{ev.user_agent}' "
                f"findings={[f['rule'] for f in res['findings']]}",
                flush=True,
            )

            if ev.event == "stopped":
                swarms[ih].pop((ip, p_port), None)
            elif p_port > 0:
                try:
                    swarms[ih][(ip, p_port)] = socket.inet_aton(ip) + struct.pack("!H", p_port)
                except OSError:
                    pass

            compact = b"".join(v for k, v in swarms[ih].items() if k != (ip, p_port))
            resp = bencode({"interval": 60, "min interval": 10, "peers": compact})
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(resp)))
            self.end_headers()
            self.wfile.write(resp)

    class Server(socketserver.ThreadingMixIn, socketserver.TCPServer):
        allow_reuse_address = True

    print(f"Anti-cheat test tracker listening on http://0.0.0.0:{port}/announce", flush=True)
    with Server(("0.0.0.0", port), Handler) as srv:
        try:
            srv.serve_forever()
        except KeyboardInterrupt:
            pass
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="BitTorrent Tracker Anti-Cheat Prototype")
    parser.add_argument("--selftest", action="store_true", help="Run built-in synthetic scenarios")
    parser.add_argument("--log", type=str, help="Analyze JSONL announce log file")
    parser.add_argument("--serve", type=int, help="Start local test HTTP tracker on PORT")
    args = parser.parse_args()

    if args.selftest:
        return run_selftest()
    if args.log:
        return run_log_file(args.log)
    if args.serve:
        return run_live_tracker(args.serve)

    parser.print_help()
    return 0


if __name__ == "__main__":
    sys.exit(main())
