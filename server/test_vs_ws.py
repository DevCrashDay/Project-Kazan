import http.client
import json
import os
import shutil
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest
from http.server import ThreadingHTTPServer
from unittest.mock import patch

import vs_ws
from server import Store, make_handler


class WsClient:
    """Minimal client that frames like the game plugin (mask key 0)."""

    def __init__(self, port, auth=None):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=3)
        req = (
            b"GET /v2/vs/ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\n"
            b"Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
            b"Sec-WebSocket-Version: 13\r\n"
        )
        if auth:
            req += f"Authorization: {auth}\r\n".encode("utf-8")
        req += b"\r\n"
        self.s.sendall(req)
        head = b""
        while b"\r\n\r\n" not in head:
            head += self.s.recv(1)
        self.status = head.split(b"\r\n")[0]
        self.head = head

    def send(self, payload):
        n = len(payload)
        hdr = struct.pack(">BB", 0x82, 0x80 | n) if n < 126 else struct.pack(">BBH", 0x82, 0xFE, n)
        self.s.sendall(hdr + b"\0\0\0\0" + payload)

    def recv(self):
        f = self.s.makefile("rb")
        op, data = vs_ws.read_frame(f)
        return data

    def rooms(self):
        self.send(b"L")
        data = self.recv()
        out, pos = [], 2
        for _ in range(data[1]):
            rid, n = struct.unpack(">IB", data[pos:pos + 5])
            out.append((rid, data[pos + 5:pos + 5 + n].decode()))
            pos += 5 + n
        return out


class VsWsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        fd, cls.db = tempfile.mkstemp(suffix=".db")
        os.close(fd)
        cls.store = Store(cls.db)
        cls.logs = []
        vs_ws.HUB.log = cls.logs.append
        vs_ws.HUB.store = cls.store
        cls.srv = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(cls.store, False))
        cls.port = cls.srv.server_address[1]
        threading.Thread(target=cls.srv.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.srv.shutdown()
        cls.srv.server_close()
        cls.store.db.close()
        for p in (cls.db, cls.db + "-wal", cls.db + "-shm"):
            try:
                os.remove(p)
            except OSError:
                pass
        logs_dir = os.path.join(os.path.dirname(os.path.abspath(cls.db)), "vs_logs")
        if os.path.isdir(logs_dir):
            shutil.rmtree(logs_dir, ignore_errors=True)

    def test_handshake(self):
        c = WsClient(self.port)
        self.assertIn(b"101", c.status)
        self.assertIn(b"s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", c.head)  # RFC 6455 sample key

    def test_plain_get_rejected(self):
        s = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        s.sendall(b"GET /v2/vs/ws HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n")
        self.assertIn(b"400", s.recv(200))

    def test_host_join_forward_leave(self):
        host, guest = WsClient(self.port), WsClient(self.port)
        host.send(b"HLDPlayer")
        time.sleep(0.1)
        mine = [r for r in guest.rooms() if r[1].endswith("LDPlayer")]
        self.assertEqual(len(mine), 1)
        self.assertNotIn(mine[0], host.rooms())     # own room hidden
        guest.send(b"J" + struct.pack(">I", mine[0][0]))
        h_p = host.recv()
        g_p = guest.recv()
        self.assertEqual(h_p[:1], b"P")
        self.assertEqual(g_p[:1], b"P")
        self.assertEqual(len(h_p), 5)
        self.assertEqual(len(g_p), 5)
        (h_mid,) = struct.unpack(">I", h_p[1:5])
        (g_mid,) = struct.unpack(">I", g_p[1:5])
        self.assertEqual(h_mid, g_mid)
        self.assertGreater(h_mid, 0)
        self.assertNotIn(mine[0][0], [r[0] for r in WsClient(self.port).rooms()])

        big = b"D" + bytes(range(256)) * 4             # 1025 bytes: 16-bit length
        guest.send(big)
        self.assertEqual(host.recv(), big)
        host.send(b"Dhi")
        self.assertEqual(guest.recv(), b"Dhi")

        host.send(b"X")
        self.assertEqual(guest.recv(), b"X")

    def test_peer_drop_notifies(self):
        host, guest = WsClient(self.port), WsClient(self.port)
        host.send(b"Hdrop")
        time.sleep(0.1)
        rid = [r for r in guest.rooms() if r[1].endswith("drop")][0][0]
        guest.send(b"J" + struct.pack(">I", rid))
        host.recv(), guest.recv()
        host.s.close()
        self.assertEqual(guest.recv(), b"X")

    def test_join_unknown_room(self):
        g = WsClient(self.port)
        g.send(b"J" + struct.pack(">I", 1))
        self.assertEqual(g.recv(), b"E")

    def test_host_leaves_before_join(self):
        h, g = WsClient(self.port), WsClient(self.port)
        h.send(b"Hbye")
        time.sleep(0.1)
        self.assertTrue(any(n.endswith("bye") for _, n in g.rooms()))
        h.send(b"X")
        time.sleep(0.1)
        self.assertFalse(any(n.endswith("bye") for _, n in g.rooms()))

    def test_auth_socket_and_match_row(self):
        # Create two v2 accounts in store
        dev_h = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
        dev_g = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210"
        with self.store.lock:
            h_auth = self.store.auth_device({"device": dev_h, "build": 100}, ip="127.0.0.1")
            g_auth = self.store.auth_device({"device": dev_g, "build": 100}, ip="127.0.0.1")
            self.store.db.commit()

        host = WsClient(self.port, auth=f"Bearer {h_auth['token']}")
        guest = WsClient(self.port, auth=f"Bearer {g_auth['token']}")

        host.send(b"Hauthhost")
        time.sleep(0.1)
        rooms = [r for r in guest.rooms() if r[1].endswith("authhost")]
        self.assertEqual(len(rooms), 1)
        rid = rooms[0][0]
        guest.send(b"J" + struct.pack(">I", rid))

        hp = host.recv()
        gp = guest.recv()
        self.assertEqual(hp[:1], b"P")
        self.assertEqual(gp[:1], b"P")
        mid = struct.unpack(">I", hp[1:5])[0]

        # Check match row in database
        with self.store.lock:
            row = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
            self.assertIsNotNone(row)
            self.assertEqual(row["host_no"], h_auth["player_no"])
            self.assertEqual(row["guest_no"], g_auth["player_no"])
            self.assertEqual(row["status"], "live")
            self.assertIsNone(row["ended_at"])
            self.assertIsNone(row["dropped_no"])

        host.send(b"X")
        guest.s.close()
        host.s.close()

    def test_unauthenticated_socket_can_play(self):
        # Bad token or no token connects and plays, but host_no/guest_no is None
        host = WsClient(self.port, auth="Bearer badtoken12345")
        guest = WsClient(self.port)  # no token

        host.send(b"Hunauth")
        time.sleep(0.1)
        rooms = [r for r in guest.rooms() if r[1].endswith("unauth")]
        self.assertEqual(len(rooms), 1)
        rid = rooms[0][0]
        guest.send(b"J" + struct.pack(">I", rid))

        hp = host.recv()
        gp = guest.recv()
        mid = struct.unpack(">I", hp[1:5])[0]

        with self.store.lock:
            row = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
            self.assertIsNotNone(row)
            self.assertIsNone(row["host_no"])
            self.assertIsNone(row["guest_no"])

        host.send(b"X")
        guest.s.close()
        host.s.close()

    def test_drop_records_dropped_no(self):
        dev_h = "1111111111111111111111111111111111111111111111111111111111111111"
        dev_g = "2222222222222222222222222222222222222222222222222222222222222222"
        with self.store.lock:
            h_auth = self.store.auth_device({"device": dev_h, "build": 100}, ip="192.168.10.1")
            g_auth = self.store.auth_device({"device": dev_g, "build": 100}, ip="192.168.10.2")
            self.store.db.commit()

        host = WsClient(self.port, auth=f"Bearer {h_auth['token']}")
        guest = WsClient(self.port, auth=f"Bearer {g_auth['token']}")

        host.send(b"Hdroptest")
        time.sleep(0.1)
        rid = [r for r in guest.rooms() if r[1].endswith("droptest")][0][0]
        guest.send(b"J" + struct.pack(">I", rid))
        hp = host.recv()
        guest.recv()
        mid = struct.unpack(">I", hp[1:5])[0]

        # Host sends 'X' (leaves/quits) while guest is still connected and host hasn't reported
        host.send(b"X")
        time.sleep(0.1)

        with self.store.lock:
            row = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
            self.assertIsNotNone(row["ended_at"])
            self.assertEqual(row["dropped_no"], h_auth["player_no"])

        guest.s.close()
        host.s.close()

    def test_input_log_written_and_capped(self):
        host, guest = WsClient(self.port), WsClient(self.port)
        host.send(b"Hlogtest")
        time.sleep(0.1)
        rid = [r for r in guest.rooms() if r[1].endswith("logtest")][0][0]
        guest.send(b"J" + struct.pack(">I", rid))
        hp = host.recv()
        guest.recv()
        mid = struct.unpack(">I", hp[1:5])[0]
        logs_dir = vs_ws.HUB.get_logs_dir()
        log_file = os.path.join(logs_dir, f"{mid}.log")
        if os.path.exists(log_file):
            try:
                os.remove(log_file)
            except OSError:
                pass
        vs_ws.HUB.match_log_bytes.pop(mid, None)

        # Forward a D frame from host
        host.send(b"Dhello123")
        self.assertEqual(guest.recv(), b"Dhello123")
        time.sleep(0.05)

        self.assertTrue(os.path.exists(log_file))

        with open(log_file, "r", encoding="utf-8") as f:
            lines = f.readlines()
        self.assertEqual(len(lines), 1)
        parts = lines[0].strip().split()
        self.assertEqual(len(parts), 3)
        self.assertTrue(parts[0].isdigit())
        self.assertEqual(parts[1], "h")
        self.assertEqual(parts[2], b"hello123".hex())

        # Test capping at 2 MB
        # Write ~2.1 MB
        chunk = b"D" + (b"A" * 4000)
        # 550 chunks of 4000 bytes = 2.2 MB
        for _ in range(550):
            host.send(chunk)
            guest.recv()
        time.sleep(0.05)

        size = os.path.getsize(log_file)
        self.assertLessEqual(size, 2 * 1024 * 1024 + 4100)
        prev_size = size
        # Sending more frames should not increase file size past cap
        for _ in range(5):
            host.send(chunk)
            guest.recv()
        self.assertEqual(os.path.getsize(log_file), prev_size)

        host.s.close()
        guest.s.close()

    def _post_json(self, path, body, auth=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.port)
        headers = {"Content-Type": "application/json"}
        if auth:
            headers["Authorization"] = auth
        conn.request("POST", path, json.dumps(body).encode("utf-8"), headers)
        r = conn.getresponse()
        data = r.read().decode("utf-8")
        conn.close()
        return r.status, json.loads(data) if data else {}

    def test_rematch_two_fights_two_match_ids_both_rated(self):
        dev_h = "3333333333333333333333333333333333333333333333333333333333333333"
        dev_g = "4444444444444444444444444444444444444444444444444444444444444444"
        with self.store.lock:
            h_auth = self.store.auth_device({"device": dev_h, "build": 100}, ip="192.168.20.1")
            g_auth = self.store.auth_device({"device": dev_g, "build": 100}, ip="192.168.20.2")
            self.store.db.commit()

        host = WsClient(self.port, auth=f"Bearer {h_auth['token']}")
        guest = WsClient(self.port, auth=f"Bearer {g_auth['token']}")

        host.send(b"Hrematch1")
        time.sleep(0.1)
        rooms = [r for r in guest.rooms() if r[1].endswith("rematch1")]
        self.assertEqual(len(rooms), 1)
        rid = rooms[0][0]
        guest.send(b"J" + struct.pack(">I", rid))

        hp1 = host.recv()
        gp1 = guest.recv()
        self.assertEqual(hp1[:1], b"P")
        self.assertEqual(gp1[:1], b"P")
        mid1 = struct.unpack(">I", hp1[1:5])[0]
        self.assertGreater(mid1, 0)

        # Both report match 1
        st_h1, res_h1 = self._post_json("/v2/vs/result", {
            "match_id": mid1,
            "won": True,
            "my_hp": 4000,
            "opp_hp": 0,
            "rounds_won": 2,
            "rounds_lost": 0,
        }, auth=f"Bearer {h_auth['token']}")
        self.assertEqual(st_h1, 200)

        st_g1, res_g1 = self._post_json("/v2/vs/result", {
            "match_id": mid1,
            "won": False,
            "my_hp": 0,
            "opp_hp": 4000,
            "rounds_won": 0,
            "rounds_lost": 2,
        }, auth=f"Bearer {g_auth['token']}")
        self.assertEqual(st_g1, 200)
        self.assertEqual(res_g1["status"], "rated")

        # Both receive 'M' + new match id
        hm2 = host.recv()
        gm2 = guest.recv()
        self.assertEqual(hm2[:1], b"M")
        self.assertEqual(gm2[:1], b"M")
        mid2 = struct.unpack(">I", hm2[1:5])[0]
        self.assertGreater(mid2, 0)
        self.assertNotEqual(mid1, mid2)
        self.assertEqual(mid2, struct.unpack(">I", gm2[1:5])[0])

        # Second fight (rematch) on the same WebSocket connection: both report match 2
        st_h2, res_h2 = self._post_json("/v2/vs/result", {
            "match_id": mid2,
            "won": False,
            "my_hp": 1000,
            "opp_hp": 5000,
            "rounds_won": 1,
            "rounds_lost": 2,
        }, auth=f"Bearer {h_auth['token']}")
        self.assertEqual(st_h2, 200)

        st_g2, res_g2 = self._post_json("/v2/vs/result", {
            "match_id": mid2,
            "won": True,
            "my_hp": 5000,
            "opp_hp": 1000,
            "rounds_won": 2,
            "rounds_lost": 1,
        }, auth=f"Bearer {g_auth['token']}")
        self.assertEqual(st_g2, 200)
        self.assertEqual(res_g2["status"], "rated")

        # Check database: both matches are rated
        with self.store.lock:
            m1_row = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid1,)).fetchone()
            m2_row = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid2,)).fetchone()
            self.assertEqual(m1_row["status"], "rated")
            self.assertEqual(m1_row["winner_no"], h_auth["player_no"])
            self.assertEqual(m2_row["status"], "rated")
            self.assertEqual(m2_row["winner_no"], g_auth["player_no"])

        # Also verify both receive 'M' + mid3 for a 3rd match
        hm3 = host.recv()
        gm3 = guest.recv()
        self.assertEqual(hm3[:1], b"M")
        self.assertEqual(gm3[:1], b"M")

        host.send(b"X")
        guest.s.close()
        host.s.close()

    def test_match_creation_fails_gives_match_id_0(self):
        host = WsClient(self.port)
        guest = WsClient(self.port)
        host.send(b"Hfailtest")
        time.sleep(0.1)
        rid = [r for r in guest.rooms() if r[1].endswith("failtest")][0][0]

        with patch.object(self.store, "create_vs_match", side_effect=RuntimeError("db error")):
            guest.send(b"J" + struct.pack(">I", rid))
            hp = host.recv()
            gp = guest.recv()
            self.assertEqual(hp[:1], b"P")
            self.assertEqual(gp[:1], b"P")
            h_mid = struct.unpack(">I", hp[1:5])[0]
            g_mid = struct.unpack(">I", gp[1:5])[0]
            self.assertEqual(h_mid, 0)
            self.assertEqual(g_mid, 0)

        host.send(b"X")
        guest.s.close()
        host.s.close()

    def test_now_uses_main_module_now(self):
        fake_time = 1234567.89
        main_mod = sys.modules.get("__main__")
        old_now = getattr(main_mod, "now", None)
        try:
            main_mod.now = lambda: fake_time
            self.assertEqual(vs_ws.now(), fake_time)
        finally:
            if old_now is not None:
                main_mod.now = old_now
            elif hasattr(main_mod, "now"):
                delattr(main_mod, "now")

    def test_rematch_daily_cap_applies(self):
        dev_h = "5555555555555555555555555555555555555555555555555555555555555555"
        dev_g = "6666666666666666666666666666666666666666666666666666666666666666"
        with self.store.lock:
            h_auth = self.store.auth_device({"device": dev_h, "build": 100}, ip="192.168.30.1")
            g_auth = self.store.auth_device({"device": dev_g, "build": 100}, ip="192.168.30.2")
            # Insert 4 already rated matches for today between h and g
            t = vs_ws.now()
            for i in range(4):
                mid_old = self.store.create_vs_match(h_auth["player_no"], g_auth["player_no"], "old_room", t - 100 - i)
                self.store.q(
                    "UPDATE vs_matches SET status='rated', winner_no=?, ended_at=? WHERE id=?",
                    (h_auth["player_no"], t - 90 - i, mid_old),
                )
            self.store.db.commit()

        host = WsClient(self.port, auth=f"Bearer {h_auth['token']}")
        guest = WsClient(self.port, auth=f"Bearer {g_auth['token']}")

        host.send(b"Hcaptest")
        time.sleep(0.1)
        rid = [r for r in guest.rooms() if r[1].endswith("captest")][0][0]
        guest.send(b"J" + struct.pack(">I", rid))
        hp = host.recv()
        guest.recv()
        mid1 = struct.unpack(">I", hp[1:5])[0]

        # 5th match of the day -> rated
        self._post_json("/v2/vs/result", {
            "match_id": mid1, "won": True, "my_hp": 3000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0,
        }, auth=f"Bearer {h_auth['token']}")
        st, res = self._post_json("/v2/vs/result", {
            "match_id": mid1, "won": False, "my_hp": 0, "opp_hp": 3000, "rounds_won": 0, "rounds_lost": 2,
        }, auth=f"Bearer {g_auth['token']}")
        self.assertEqual(res["status"], "rated")

        # Receive rematch M frame
        hm = host.recv()
        guest.recv()
        mid2 = struct.unpack(">I", hm[1:5])[0]

        # 6th match of the day (rematch) -> unrated
        self._post_json("/v2/vs/result", {
            "match_id": mid2, "won": True, "my_hp": 3000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0,
        }, auth=f"Bearer {h_auth['token']}")
        st, res = self._post_json("/v2/vs/result", {
            "match_id": mid2, "won": False, "my_hp": 0, "opp_hp": 3000, "rounds_won": 0, "rounds_lost": 2,
        }, auth=f"Bearer {g_auth['token']}")
        self.assertEqual(res["status"], "unrated")

        host.send(b"X")
        guest.s.close()
        host.s.close()

    def test_sweep_triggers_rematch_when_paired(self):
        dev_h = "7777777777777777777777777777777777777777777777777777777777777777"
        dev_g = "8888888888888888888888888888888888888888888888888888888888888888"
        with self.store.lock:
            h_auth = self.store.auth_device({"device": dev_h, "build": 100}, ip="192.168.40.1")
            g_auth = self.store.auth_device({"device": dev_g, "build": 100}, ip="192.168.40.2")
            self.store.db.commit()

        host = WsClient(self.port, auth=f"Bearer {h_auth['token']}")
        guest = WsClient(self.port, auth=f"Bearer {g_auth['token']}")

        host.send(b"Hsweeptest")
        time.sleep(0.1)
        rid = [r for r in guest.rooms() if r[1].endswith("sweeptest")][0][0]
        guest.send(b"J" + struct.pack(">I", rid))
        hp = host.recv()
        guest.recv()
        mid1 = struct.unpack(">I", hp[1:5])[0]

        # Simulate timeout on mid1 by setting started_at way back
        with self.store.lock:
            self.store.q("UPDATE vs_matches SET started_at=? WHERE id=?", (vs_ws.now() - 1500, mid1))
            self.store.db.commit()

        # Call sweep through store + hub
        with self.store.lock:
            closed_ids = self.store.sweep_vs_matches(return_ids=True)
            self.store.db.commit()
        vs_ws.HUB.on_matches_closed(closed_ids)

        hm = host.recv()
        gm = guest.recv()
        self.assertEqual(hm[:1], b"M")
        self.assertEqual(gm[:1], b"M")
        mid2 = struct.unpack(">I", hm[1:5])[0]
        self.assertNotEqual(mid1, mid2)

        host.send(b"X")
        guest.s.close()
        host.s.close()

    def test_frame_counts_stored_on_match_end(self):
        host, guest = WsClient(self.port), WsClient(self.port)
        host.send(b"Hframestest")
        time.sleep(0.1)
        rid = [r for r in guest.rooms() if r[1].endswith("framestest")][0][0]
        guest.send(b"J" + struct.pack(">I", rid))
        hp = host.recv()
        guest.recv()
        mid = struct.unpack(">I", hp[1:5])[0]

        for _ in range(10):
            host.send(b"Dhframe")
            self.assertEqual(guest.recv(), b"Dhframe")
        for _ in range(6):
            guest.send(b"Dgframe")
            self.assertEqual(host.recv(), b"Dgframe")

        host.send(b"X")
        time.sleep(0.1)

        with self.store.lock:
            row = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid,)).fetchone()
            self.assertEqual(row["host_frames"], 10)
            self.assertEqual(row["guest_frames"], 6)

        guest.s.close()
        host.s.close()

    def test_frame_counts_stored_on_rematch(self):
        dev_h = "aa" * 32
        dev_g = "bb" * 32
        with self.store.lock:
            h_auth = self.store.auth_device({"device": dev_h, "build": 100}, ip="192.168.60.1")
            g_auth = self.store.auth_device({"device": dev_g, "build": 100}, ip="192.168.60.2")
            self.store.db.commit()

        host = WsClient(self.port, auth=f"Bearer {h_auth['token']}")
        guest = WsClient(self.port, auth=f"Bearer {g_auth['token']}")

        host.send(b"Hrematchframes")
        time.sleep(0.1)
        rid = [r for r in guest.rooms() if r[1].endswith("rematchframes")][0][0]
        guest.send(b"J" + struct.pack(">I", rid))
        hp = host.recv()
        guest.recv()
        mid1 = struct.unpack(">I", hp[1:5])[0]

        for _ in range(5):
            host.send(b"Dh1")
            guest.recv()
            guest.send(b"Dg1")
            host.recv()

        self._post_json("/v2/vs/result", {
            "match_id": mid1, "won": True, "my_hp": 3000, "opp_hp": 0, "rounds_won": 2, "rounds_lost": 0,
        }, auth=f"Bearer {h_auth['token']}")
        self._post_json("/v2/vs/result", {
            "match_id": mid1, "won": False, "my_hp": 0, "opp_hp": 3000, "rounds_won": 0, "rounds_lost": 2,
        }, auth=f"Bearer {g_auth['token']}")

        hm = host.recv()
        guest.recv()
        mid2 = struct.unpack(">I", hm[1:5])[0]

        with self.store.lock:
            row1 = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid1,)).fetchone()
            self.assertEqual(row1["host_frames"], 5)
            self.assertEqual(row1["guest_frames"], 5)

        for _ in range(4):
            host.send(b"Dh2")
            guest.recv()
        for _ in range(2):
            guest.send(b"Dg2")
            host.recv()

        guest.send(b"X")
        time.sleep(0.1)

        with self.store.lock:
            row2 = self.store.q("SELECT * FROM vs_matches WHERE id=?", (mid2,)).fetchone()
            self.assertEqual(row2["host_frames"], 4)
            self.assertEqual(row2["guest_frames"], 2)

        guest.s.close()
        host.s.close()


if __name__ == "__main__":
    unittest.main()
