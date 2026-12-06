"""Online VS relay over WebSockets (handoff 12, step 2: transport swap).

The game's Local VS used a Bluetooth byte stream (com.ext.networkplugin).
The patched plugin (client/networkplugin/*.smali) opens a WebSocket to
GET /v2/vs/ws on this server instead, so VS runs through the same HTTP
address (and Cloudflare tunnel) as everything else: no extra port, home IP
stays hidden. TCP gives ordering and delivery, so the relay only routes.

Binary frames, first byte = type:
  client -> server  'H' name        host a room (sent again as keepalive)
                    'L'             list open rooms
                    'J' room:u32    join a room
                    'D' data        game bytes, forwarded to the peer
                    'K'             keepalive, ignored
                    'X'             leave
  server -> client  'l' n:u8 {room:u32 len:u8 name}...
                    'P'             paired (sent to host and joiner)
                    'E'             join failed
                    'D' data        game bytes from the peer
                    'X'             peer left
"""

import base64
import hashlib
import os
import secrets
import socket
import struct
import sys
import threading
import time

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
IDLE_TIMEOUT = 30.0   # client keepalive is every 5 s
MAX_FRAME = 4096
MAX_LIST = 20
MAX_NAME = 40
VS_FOUGHT_FRAMES = 300


def is_vs_match_fought(host_frames, guest_frames):
    if host_frames is None or guest_frames is None:
        return False
    return host_frames >= VS_FOUGHT_FRAMES and guest_frames >= VS_FOUGHT_FRAMES


def now():
    main = sys.modules.get("__main__")
    if main is not None and hasattr(main, "now"):
        try:
            return main.now()
        except Exception:
            pass
    try:
        import server
        return server.now()
    except Exception:
        return time.time()


_CID = [0]
_CID_LOCK = threading.Lock()


def new_cid():
    with _CID_LOCK:
        _CID[0] += 1
        return _CID[0]


def d_msg_type(msg):
    """The game's own frame type inside a 'D' payload (u16 LE after the 'D')."""
    if len(msg) < 3:
        return -1
    return msg[1] | (msg[2] << 8)


class Conn:
    def __init__(self, sock, ip, player_no=None):
        self.sock = sock
        self.ip = ip
        self.player_no = player_no
        self.cid = new_cid()
        self.hub = None
        self.auth = player_no is not None
        self.last_d_ms = None      # match-relative time of this side's last 'D'
        self.last_d_type = None
        self.wlock = threading.Lock()
        self.room = None      # room id while hosting
        self.matched_room = None
        self.peer = None      # Conn while matched
        self.name = ""
        self.alive = True
        self.match_id = None
        self.match_start = None
        self.side = None

    def send(self, payload):
        n = len(payload)
        if n < 126:
            head = struct.pack(">BB", 0x82, n)
        else:
            head = struct.pack(">BBH", 0x82, 126, n)
        try:
            with self.wlock:
                self.sock.sendall(head + payload)
        except OSError as e:
            self.alive = False
            if self.hub is not None:
                self.hub.log("vs: conn %d send failed (%d B): %s" % (self.cid, n, e))

    def close_frame(self):
        try:
            with self.wlock:
                self.sock.sendall(b"\x88\x00")
        except OSError:
            pass


class Hub:
    def __init__(self, log=print, store=None):
        self.log = log
        self.store = store
        self.lock = threading.Lock()
        self.log_lock = threading.Lock()
        self.rooms = {}       # room id -> Conn
        self.matches = {}     # match_id -> (host_conn, guest_conn)
        self.matches_total = 0
        self.match_log_bytes = {}
        self.log_files = {}   # match_id -> open file object
        self.log_last_flush = {}  # match_id -> float timestamp
        self.match_frames = {}    # match_id -> {"host": int, "guest": int}
        self.battle_seen = set()  # match ids whose first 1024-byte block was logged

    def get_logs_dir(self):
        if self.store and hasattr(self.store, "db_path") and self.store.db_path != ":memory:":
            base = os.path.dirname(os.path.abspath(self.store.db_path))
        else:
            base = os.path.dirname(os.path.abspath(__file__))
        d = os.path.join(base, "vs_logs")
        os.makedirs(d, exist_ok=True)
        return d

    def close_match_log(self, mid):
        if not mid:
            return
        with self.log_lock:
            f = self.log_files.pop(mid, None)
            self.log_last_flush.pop(mid, None)
            if f is not None:
                try:
                    f.flush()
                    f.close()
                except Exception:
                    pass

    def close_all_logs(self):
        with self.log_lock:
            for mid, f in list(self.log_files.items()):
                try:
                    f.flush()
                    f.close()
                except Exception:
                    pass
            self.log_files.clear()
            self.log_last_flush.clear()

    def log_d_frame(self, c, msg):
        try:
            mid = getattr(c, "match_id", None)
            if not mid:
                return
            mstart = getattr(c, "match_start", None) or 0
            t_now = now()
            ms = max(0, int((t_now - mstart) * 1000))
            side = "h" if getattr(c, "side", "") == "host" else "g"
            body_hex = msg[1:].hex()
            c.last_d_ms = ms
            c.last_d_type = d_msg_type(msg)
            line = f"{ms} {side} {body_hex}\n"
            line_bytes = line.encode("utf-8")

            with self.log_lock:
                cur_size = self.match_log_bytes.get(mid)
                f = self.log_files.get(mid)
                if f is None:
                    logs_dir = self.get_logs_dir()
                    log_path = os.path.join(logs_dir, f"{mid}.log")
                    if cur_size is None:
                        cur_size = os.path.getsize(log_path) if os.path.exists(log_path) else 0
                        self.match_log_bytes[mid] = cur_size
                    if cur_size < 2 * 1024 * 1024:
                        f = open(log_path, "a", encoding="utf-8")
                        self.log_files[mid] = f
                        self.log_last_flush[mid] = 0.0  # flush on first frame
                    else:
                        return

                if cur_size + len(line_bytes) <= 2 * 1024 * 1024:
                    f.write(line)
                    self.match_log_bytes[mid] = cur_size + len(line_bytes)
                    last_flush = self.log_last_flush.get(mid, 0.0)
                    if t_now - last_flush >= 1.0:
                        f.flush()
                        self.log_last_flush[mid] = t_now
                else:
                    if f:
                        f.flush()
        except Exception:
            pass

    def leave(self, c, why):
        with self.lock:
            if c.room is not None and self.rooms.get(c.room) is c:
                del self.rooms[c.room]
                self.log("vs: room %d closed (conn %d, %s)" % (c.room, c.cid, why))
            c.room = None
            peer, c.peer = c.peer, None
            if peer is not None:
                peer.peer = None
            mid = getattr(c, "match_id", None)
            c.match_id = None
            if peer is not None:
                peer.match_id = None
            if mid and mid in self.matches:
                del self.matches[mid]
            counts = self.match_frames.pop(mid, None) if mid else None
            last = None
            if mid:
                def stamp(x):
                    if x is None or x.last_d_ms is None:
                        return "-"
                    return "%.1fs/type%d" % (x.last_d_ms / 1000.0, x.last_d_type)
                h = c if c.side == "host" else peer
                g = c if c.side == "guest" else peer
                last = "host=%s guest=%s" % (stamp(h), stamp(g))
                self.battle_seen.discard(mid)
        if peer is not None:
            peer.send(b"X")
            self.log("vs: match %s ended by conn %d (%s, player %s) why=%s; last D %s"
                     % (mid, c.cid, c.side, c.player_no, why, last or "none"))
        if mid:
            self.close_match_log(mid)
        if mid and self.store:
            try:
                with self.store.lock:
                    h_frames = counts.get("host", 0) if counts else None
                    g_frames = counts.get("guest", 0) if counts else None
                    self.store.record_vs_match_drop_or_end(
                        mid, c, peer, host_frames=h_frames, guest_frames=g_frames
                    )
                    self.store.db.commit()
            except Exception:
                pass

    def on_matches_closed(self, match_ids):
        for mid in match_ids:
            self.on_match_closed(mid)

    def on_match_closed(self, closed_mid):
        if not closed_mid:
            return
        with self.lock:
            counts = self.match_frames.pop(closed_mid, None)
            pair = self.matches.get(closed_mid)
            if pair is None:
                if counts and self.store:
                    try:
                        with self.store.lock:
                            self.store.record_vs_match_frames(
                                closed_mid, counts.get("host", 0), counts.get("guest", 0)
                            )
                            self.store.db.commit()
                    except Exception:
                        pass
                return
            host, guest = pair
            if not (host.alive and guest.alive and host.peer is guest and guest.peer is host and host.match_id == closed_mid and guest.match_id == closed_mid):
                self.matches.pop(closed_mid, None)
                if counts and self.store:
                    try:
                        with self.store.lock:
                            self.store.record_vs_match_frames(
                                closed_mid, counts.get("host", 0), counts.get("guest", 0)
                            )
                            self.store.db.commit()
                    except Exception:
                        pass
                return
            host_no = host.player_no
            guest_no = guest.player_no
            room = getattr(host, "matched_room", 0)
            mstart = now()
            del self.matches[closed_mid]

        self.close_match_log(closed_mid)
        if counts and self.store:
            try:
                with self.store.lock:
                    self.store.record_vs_match_frames(
                        closed_mid, counts.get("host", 0), counts.get("guest", 0)
                    )
                    self.store.db.commit()
            except Exception:
                pass

        new_mid = 0
        if self.store is not None:
            try:
                with self.store.lock:
                    new_mid = self.store.create_vs_match(
                        host_no=host_no,
                        guest_no=guest_no,
                        room=room,
                        started_at=mstart,
                    )
                    self.store.db.commit()
            except Exception:
                new_mid = 0

        with self.lock:
            if host.alive and guest.alive and host.peer is guest and guest.peer is host:
                host.match_id = new_mid
                guest.match_id = new_mid
                host.match_start = mstart
                guest.match_start = mstart
                if new_mid:
                    self.matches[new_mid] = (host, guest)
                    self.match_frames[new_mid] = {"host": 0, "guest": 0}
            else:
                return

        m_frame = b"M" + struct.pack(">I", new_mid)
        host.send(m_frame)
        guest.send(m_frame)
        self.log("vs: rematch created (id %s)" % new_mid)

    def handle(self, c, msg):
        t = msg[:1]
        if t == b"D":
            peer = c.peer
            if peer is not None:
                peer.send(msg)
                mid = getattr(c, "match_id", None)
                if mid:
                    side = getattr(c, "side", None)
                    if side in ("host", "guest"):
                        with self.lock:
                            counts = self.match_frames.setdefault(mid, {"host": 0, "guest": 0})
                            counts[side] += 1
                    typ = d_msg_type(msg)
                    if typ == 2:
                        with self.lock:
                            first = mid not in self.battle_seen
                            if first:
                                self.battle_seen.add(mid)
                        if first:
                            self.log("vs: match %s battle stream started (conn %d, %s)"
                                     % (mid, c.cid, side))
                    self.log_d_frame(c, msg)
            else:
                mid = getattr(c, "match_id", None)
                self.log("vs: conn %d sent %d B of game data with no peer (match %s)"
                         % (c.cid, len(msg), mid))
            return
        if t == b"K":
            return
        if t == b"H":
            with self.lock:
                if c.peer is not None:
                    pair = True
                else:
                    pair = False
                    c.name = msg[1:61].decode("utf-8", "replace").strip()[:MAX_NAME] or "Player"
                    if c.room is None:
                        rid = secrets.randbelow(9000) + 1000
                        while rid in self.rooms:
                            rid = secrets.randbelow(9000) + 1000
                        c.room = rid
                        self.rooms[rid] = c
                        self.log("vs: room %d opened" % rid)
            if pair:
                mid = getattr(c, "match_id", 0) or 0
                c.send(b"P" + struct.pack(">I", mid))
            return
        if t == b"L":
            with self.lock:
                items = [(rid, h) for rid, h in sorted(self.rooms.items()) if h is not c][:MAX_LIST]
                out = bytearray(b"l")
                out.append(len(items))
                for rid, h in items:
                    label = ("#%d %s" % (rid, h.name)).encode("utf-8")[:255]
                    out += struct.pack(">IB", rid, len(label)) + label
            c.send(bytes(out))
            return
        if t == b"J":
            if len(msg) < 5:
                return
            (rid,) = struct.unpack(">I", msg[1:5])
            with self.lock:
                if c.peer is not None:
                    host = c.peer
                    pair_already = True
                else:
                    pair_already = False
                    host = self.rooms.get(rid)
                    if host is None or host is c or not host.alive:
                        host = None
                    else:
                        del self.rooms[rid]
                        host.room = None
                        if c.room is not None:
                            self.rooms.pop(c.room, None)
                            c.room = None
                        host.peer, c.peer = c, host
                        host.side = "host"
                        c.side = "guest"
                        host.matched_room = rid
                        c.matched_room = rid
                        host_no = host.player_no
                        guest_no = c.player_no
            if host is None:
                c.send(b"E")
                return
            if pair_already:
                p_frame = b"P" + struct.pack(">I", host.match_id or 0)
                c.send(p_frame)
                return

            mstart = now()
            mid = 0
            if self.store is not None:
                try:
                    with self.store.lock:
                        mid = self.store.create_vs_match(
                            host_no=host_no,
                            guest_no=guest_no,
                            room=rid,
                            started_at=mstart,
                        )
                        self.store.db.commit()
                except Exception:
                    mid = 0

            with self.lock:
                if host.alive and c.alive and host.peer is c and c.peer is host:
                    host.match_id = mid
                    c.match_id = mid
                    host.match_start = mstart
                    c.match_start = mstart
                    if mid:
                        self.matches[mid] = (host, c)
                        self.match_frames[mid] = {"host": 0, "guest": 0}
                    self.log("vs: match in room %d (id %s)" % (rid, mid))
                else:
                    return

            p_frame = b"P" + struct.pack(">I", mid)
            host.send(p_frame)
            c.send(p_frame)
            return
        if t == b"X":
            self.leave(c, "bye")
            return


def log_line(msg):
    sys.stdout.write("%s %s\n" % (time.strftime("%H:%M:%S"), msg))
    sys.stdout.flush()


HUB = Hub(log=log_line)


def read_exact(rfile, n):
    data = rfile.read(n)
    if data is None or len(data) < n:
        raise ConnectionError("closed")
    return data


def read_frame(rfile):
    b0, b1 = read_exact(rfile, 2)
    op = b0 & 0x0F
    n = b1 & 0x7F
    if n == 126:
        (n,) = struct.unpack(">H", read_exact(rfile, 2))
    elif n == 127:
        (n,) = struct.unpack(">Q", read_exact(rfile, 8))
    if n > MAX_FRAME:
        raise ConnectionError("frame too big")
    mask = read_exact(rfile, 4) if b1 & 0x80 else None
    data = read_exact(rfile, n)
    if mask:
        data = bytes(x ^ mask[i & 3] for i, x in enumerate(data))
    return op, data


def accept_key(key):
    return base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()


def serve(handler, ip, hub=None, store=None):
    """Take over a BaseHTTPRequestHandler connection for GET /v2/vs/ws."""
    hub = hub or HUB
    if store is None:
        store = getattr(handler, "store", getattr(hub, "store", None))
    if store is not None:
        hub.store = store

    key = handler.headers.get("Sec-WebSocket-Key", "")
    if "websocket" not in handler.headers.get("Upgrade", "").lower() or not key:
        data = b'{"error":"websocket only"}'
        handler.send_response(400)
        handler.send_header("Content-Type", "application/json")
        handler.send_header("Content-Length", str(len(data)))
        handler.end_headers()
        handler.wfile.write(data)
        return

    player_no = None
    auth_header = handler.headers.get("Authorization", "")
    if auth_header and store is not None:
        try:
            with store.lock:
                acc = store.auth_v2(auth_header)
                if acc:
                    player_no = acc["player_no"]
                store.db.commit()
        except Exception:
            player_no = None

    handler.send_response(101, "Switching Protocols")
    handler.send_header("Upgrade", "websocket")
    handler.send_header("Connection", "Upgrade")
    handler.send_header("Sec-WebSocket-Accept", accept_key(key))
    handler.end_headers()
    handler.wfile.flush()
    handler.close_connection = True

    sock = handler.connection
    sock.settimeout(IDLE_TIMEOUT)
    try:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    except OSError:
        pass
    c = Conn(sock, ip, player_no=player_no)
    c.hub = hub
    ccf = handler.headers.get("CF-Connecting-IP") or handler.headers.get("X-Forwarded-For") or ""
    cua = (handler.headers.get("User-Agent") or "")[:80]
    hub.log("vs: conn %d open from %s auth=%s player=%s cf=%r ua=%r"
            % (c.cid, ip, "yes" if player_no is not None else "no", player_no, ccf, cua))
    why = "closed"
    try:
        while c.alive:
            op, data = read_frame(handler.rfile)
            if op == 8:
                c.close_frame()
                break
            if op == 9:
                with c.wlock:
                    sock.sendall(struct.pack(">BB", 0x8A, len(data)) + data[:125])
                continue
            if op in (1, 2) and data:
                hub.handle(c, data)
    except socket.timeout:
        why = "timeout"
    except (OSError, ConnectionError, ValueError):
        why = "dropped"
    finally:
        c.alive = False
        hub.leave(c, why)
