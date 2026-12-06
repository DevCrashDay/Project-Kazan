#!/usr/bin/env python3
"""End-to-end smoke test for the Tekken shared server.

Starts a throwaway instance on a free port in a temporary directory and checks
the pieces a deployment needs: health, player registration, admin login, the
admin pages, player management (search, profile, notes, ban, unban), backups,
maintenance mode, file permissions and a clean SIGTERM shutdown.

    python3 deploy/linux/smoke_test.py
    python3 deploy/linux/smoke_test.py --server /opt/tekken-server/server.py
    python3 deploy/linux/smoke_test.py --patch-base /var/lib/tekken-server/patch_base
    python3 deploy/linux/smoke_test.py --keep --verbose

Exit code 0 means every check passed. No network access is needed and no live
data is touched.
"""

import argparse
import http.cookiejar
import json
import os
import shutil
import signal
import socket
import sqlite3
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

ADMIN_NAME = "smoke-admin"
ADMIN_PASSWORD = "smoke-pass-1742"
PLAYER_A = "a" * 64
PLAYER_B = "b" * 64


class CheckFailed(Exception):
    pass


class Smoke:
    def __init__(self, server_py, python, verbose=False, patch_base=None):
        self.server_py = os.path.abspath(server_py)
        self.python = python
        self.verbose = verbose
        self.patch_base = os.path.abspath(patch_base) if patch_base else None
        self.checks = 0
        self.base = ""
        self.proc = None
        self.tmpdir = None
        self.log_path = None
        self.keep = False
        self.cookies = http.cookiejar.CookieJar()
        self.opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.cookies))
        self.cookie_headers = ""

    # -- plumbing -----------------------------------------------------------
    def check(self, name, condition, detail=""):
        self.checks += 1
        if condition:
            print(f"ok    {name}")
            return
        raise CheckFailed(f"{name}{(': ' + detail) if detail else ''}")

    def request(self, method, path, body=None, headers=None, auth=None, raw=False):
        url = self.base + path
        data = None
        hdrs = dict(headers or {})
        if body is not None and not raw:
            data = json.dumps(body).encode("utf-8")
            hdrs.setdefault("Content-Type", "application/json")
        elif body is not None:
            data = body
        if auth:
            hdrs["Authorization"] = auth
        req = urllib.request.Request(url, data=data, headers=hdrs, method=method)
        try:
            with self.opener.open(req, timeout=10) as response:
                payload = response.read()
                status = response.status
                resp_headers = dict(response.headers.items())
        except urllib.error.HTTPError as exc:
            payload = exc.read()
            status = exc.code
            resp_headers = dict(exc.headers.items())
        if self.verbose:
            preview = payload[:200].decode("utf-8", "replace")
            print(f"      {method} {path} -> {status} {preview}")
        return status, resp_headers, payload

    def json_request(self, method, path, body=None, headers=None, auth=None):
        status, resp_headers, payload = self.request(method, path, body, headers, auth)
        try:
            parsed = json.loads(payload.decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            parsed = None
        return status, resp_headers, parsed

    def http(self, method, path, body=None, headers=None, auth=None):
        status, resp_headers, payload = self.request(method, path, body, headers, auth)
        return status, resp_headers, payload

    def admin_get(self, path):
        return self.json_request("GET", path)

    def admin_post(self, path, body):
        return self.json_request("POST", path, body, headers={"X-Admin": "1"})

    # -- lifecycle ----------------------------------------------------------
    def start(self):
        script_dir = os.path.dirname(os.path.abspath(__file__))
        candidates = [
            self.server_py,
            os.path.join(script_dir, "..", "..", "server.py"),
            os.path.join(script_dir, "..", "server.py"),
        ]
        for candidate in candidates:
            if os.path.isfile(candidate):
                self.server_py = os.path.abspath(candidate)
                break
        else:
            raise CheckFailed(f"server.py not found (tried {candidates})")

        self.tmpdir = tempfile.mkdtemp(prefix="tekken-smoke-")
        db_path = os.path.join(self.tmpdir, "tekken.db")
        secret_path = os.path.join(self.tmpdir, "secret.key")
        self.log_path = os.path.join(self.tmpdir, "server.log")

        add_admin = subprocess.run(
            [
                self.python, self.server_py,
                "--db", db_path,
                "--secret", secret_path,
                *(["--patch-base", self.patch_base] if self.patch_base else []),
                "--add-admin", ADMIN_NAME,
                "--password-stdin",
            ],
            input=ADMIN_PASSWORD + "\n",
            text=True,
            capture_output=True,
        )
        if add_admin.returncode != 0:
            raise CheckFailed(f"--add-admin failed: {add_admin.stderr.strip()}")

        self.check("secret key created with mode 0600", self._mode(secret_path) == 0o600, oct(self._mode(secret_path)))
        self.check("--add-admin needs no terminal", "added" in add_admin.stdout)

        port = self._free_port()
        self.base = f"http://127.0.0.1:{port}"
        log_file = open(self.log_path, "wb")
        self.proc = subprocess.Popen(
            [
                self.python, "-u", self.server_py,
                "--host", "127.0.0.1",
                "--port", str(port),
                "--db", db_path,
                "--secret", secret_path,
                *(["--patch-base", self.patch_base] if self.patch_base else []),
            ],
            stdout=log_file,
            stderr=subprocess.STDOUT,
        )
        self.log_file = log_file
        self.db_path = db_path
        self.secret_path = secret_path
        self._wait_health()

    def _free_port(self):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
            sock.bind(("127.0.0.1", 0))
            return sock.getsockname()[1]

    def _wait_health(self, timeout=20):
        deadline = time.time() + timeout
        last = ""
        while time.time() < deadline:
            if self.proc.poll() is not None:
                last = self._log_tail()
                raise CheckFailed(f"server exited during startup:\n{last}")
            try:
                status, _, payload = self.json_request("GET", "/v1/health")
                if status == 200 and (payload or {}).get("ok") is True:
                    return
                last = f"status={status} body={payload}"
            except OSError as exc:
                last = str(exc)
            time.sleep(0.25)
        raise CheckFailed(f"server did not become healthy: {last}\n{self._log_tail()}")

    def _log_tail(self, lines=30):
        try:
            with open(self.log_path, "r", encoding="utf-8", errors="replace") as fh:
                return "".join(fh.readlines()[-lines:])
        except OSError:
            return "<no log>"

    @staticmethod
    def _mode(path):
        try:
            return stat.S_IMODE(os.stat(path).st_mode)
        except OSError:
            return None

    def stop(self, graceful=True):
        if self.proc is None or self.proc.poll() is not None:
            return
        if graceful:
            self.proc.send_signal(signal.SIGTERM)
        else:
            self.proc.kill()
        try:
            self.proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=10)
        try:
            self.log_file.close()
        except Exception:
            pass

    def cleanup(self):
        self.stop()
        if self.tmpdir and not self.keep:
            shutil.rmtree(self.tmpdir, ignore_errors=True)

    # -- the actual checks --------------------------------------------------
    def run(self):
        print(f"== Tekken server smoke test ==\nserver: {self.server_py}\npython: {self.python}\n")
        self.start()
        try:
            self.check_health_and_pages()
            tokens = self.check_players()
            self.check_admin_login()
            self.check_player_management(tokens)
            self.check_settings_and_backup()
            self.check_shutdown()
        finally:
            self.cleanup()
        print(f"\nPASS: {self.checks} checks")
        return 0

    def check_health_and_pages(self):
        status, _, payload = self.json_request("GET", "/v1/health")
        self.check("health endpoint", status == 200 and (payload or {}).get("ok") is True, str(payload))
        self.check("health reports a version", "version" in (payload or {}), str(payload))

        status, _, payload = self.http("GET", "/admin/login")
        self.check("admin login page", status == 200 and b"Admin Login" in payload, f"status={status}")
        status, _, _ = self.http("GET", "/cup")
        self.check("public cup page", status == 200, f"status={status}")
        status, _, _ = self.http("GET", "/halloffame")
        self.check("public hall of fame page", status == 200, f"status={status}")
        status, _, payload = self.json_request("GET", "/history")
        self.check("history page needs a token", status == 401, f"status={status} {payload}")

    def check_players(self):
        status, _, payload = self.json_request("POST", "/v2/auth/device", {"device": PLAYER_A, "name": "Smoke Alpha"})
        self.check("register player A", status == 200 and payload.get("token"), f"status={status} {payload}")
        token_a, no_a = payload["token"], payload["player_no"]
        status, _, payload = self.json_request("POST", "/v2/auth/device", {"device": PLAYER_B, "name": "Smoke Beta"})
        self.check("register player B", status == 200 and payload.get("token"), f"status={status} {payload}")
        token_b, no_b = payload["token"], payload["player_no"]

        status, _, payload = self.json_request("GET", "/v2/me", auth=f"Bearer {token_a}")
        self.check("player profile", status == 200 and payload.get("player_no") == no_a, f"status={status} {payload}")

        status, _, payload = self.json_request("POST", "/v2/leaderboard", {}, auth=f"Bearer {token_a}")
        self.check("leaderboard", status == 200 and payload.get("ok") is not False, f"status={status} {payload}")

        status, _, payload = self.json_request("GET", "/v2/news?build=2")
        self.check("news endpoint", status == 200 and "messages" in (payload or {}), f"status={status} {payload}")

        status, _, payload = self.json_request("POST", "/v2/history/token", {}, auth=f"Bearer {token_a}")
        self.check("history page token", status == 200 and payload.get("token"), f"status={status} {payload}")
        page_token = payload["token"]
        status, _, payload = self.http("GET", f"/history?t={urllib.parse.quote(page_token)}")
        self.check("history web page", status == 200 and b"<html" in payload.lower(), f"status={status}")

        return {"a": (token_a, no_a), "b": (token_b, no_b)}

    ADMIN_READ_ENDPOINTS = [
        "/admin/api/dashboard",
        "/admin/api/flags",
        "/admin/api/suspicious-pairs",
        "/admin/api/bursts",
        "/admin/api/players?page=1",
        "/admin/api/settings",
        "/admin/api/maintenance",
        "/admin/api/motd",
        "/admin/api/messages",
        "/admin/api/client-update",
        "/admin/api/seasons",
        "/admin/api/cups",
        "/admin/api/vs/matches",
        "/admin/api/patches",
        "/admin/api/backups",
        "/admin/api/logs",
    ]

    def check_admin_login(self):
        status, headers, payload = self.http(
            "GET", "/admin", headers={"Accept": "text/html"}
        )
        self.check(
            "admin page needs a login",
            status in (302, 401) or (status == 200 and b"Admin Login" in payload),
            f"status={status}",
        )

        status, headers, payload = self.json_request(
            "POST", "/admin/api/login", {"name": ADMIN_NAME, "password": ADMIN_PASSWORD}
        )
        self.check("admin login", status == 200 and payload.get("ok") is True, f"status={status} {payload}")
        self.cookie_headers = headers.get("Set-Cookie", "")
        self.check("login cookie is HttpOnly", "HttpOnly" in self.cookie_headers, self.cookie_headers)
        self.check("login cookie is SameSite", "SameSite=Strict" in self.cookie_headers, self.cookie_headers)
        self.check("login cookie is scoped to /admin", "Path=/admin" in self.cookie_headers, self.cookie_headers)

        status, _, payload = self.http("GET", "/admin", headers={"Accept": "text/html"})
        self.check("admin panel loads", status == 200 and b"Player" in payload, f"status={status}")

        status, _, payload = self.admin_get("/admin/api/dashboard")
        self.check("dashboard API", status == 200 and payload.get("ok") is not False, f"status={status} {payload}")

        for endpoint in self.ADMIN_READ_ENDPOINTS:
            status, _, payload = self.admin_get(endpoint)
            if endpoint == "/admin/api/patches" and not self.patch_base:
                # Without patch_base the tab must degrade to a clear 503, not a 500.
                self.check(
                    "admin data patches degrades cleanly without patch_base",
                    status == 503 and (payload or {}).get("error") == "patch_base_missing",
                    f"status={status} {payload}",
                )
                continue
            self.check(f"admin tab data {endpoint}", status == 200, f"status={status} {payload}")

        if self.patch_base:
            status, _, payload = self.admin_get("/admin/api/patches")
            self.check("data patches tab sees the base tables",
                       status == 200 and len((payload or {}).get("base_tables", [])) > 0,
                       f"status={status} {payload}")
            status, _, payload = self.json_request("GET", "/v2/patch/manifest?build=2")
            self.check("patch manifest", status == 200 and (payload or {}).get("version") == 0,
                       f"status={status} {payload}")

        status, _, payload = self.json_request(
            "POST", "/admin/api/login", {"name": ADMIN_NAME, "password": "wrong-password"}
        )
        self.check("wrong admin password rejected", status == 401, f"status={status}")

    def check_player_management(self, tokens):
        token_a, no_a = tokens["a"]
        token_b, no_b = tokens["b"]

        status, _, payload = self.admin_get("/admin/api/players?q=Smoke&page=1")
        names = [p.get("name") for p in (payload or {}).get("players", [])]
        self.check("player search finds both players", status == 200 and set(names) >= {"Smoke Alpha", "Smoke Beta"},
                   f"status={status} names={names}")
        row = next((p for p in payload["players"] if p["player_no"] == no_a), None)
        self.check("player search returns the player number", row is not None and row.get("player_number") == f"#{no_a:06d}",
                   str(row))

        status, _, payload = self.admin_get(f"/admin/api/account?id={no_a}")
        self.check("player profile API", status == 200 and payload.get("name") == "Smoke Alpha", f"status={status} {payload}")
        account_id = payload["id"]

        status, _, payload = self.admin_get(f"/admin/api/account?id={urllib.parse.quote(f'#{no_a:06d}')}")
        self.check("player profile by #number", status == 200 and payload.get("id") == account_id, f"status={status}")

        status, _, payload = self.admin_get(f"/admin/api/notes?id={account_id}")
        self.check("notes empty", status == 200 and payload.get("notes") == [], f"status={status} {payload}")

        status, _, payload = self.admin_post("/admin/api/notes", {"account_id": account_id, "text": "smoke note"})
        self.check("add admin note", status == 200 and payload.get("ok") is True, f"status={status} {payload}")
        status, _, payload = self.admin_get(f"/admin/api/notes?id={account_id}")
        texts = [n.get("text") for n in payload.get("notes", [])]
        self.check("read admin note back", status == 200 and "smoke note" in texts, f"status={status} {texts}")

        status, _, payload = self.admin_post(
            "/admin/api/ban",
            {"account_id": account_id, "reason_code": "cheating", "reason_text": "smoke test", "length": "1h"},
        )
        self.check("ban player", status == 200 and payload.get("status") == "banned", f"status={status} {payload}")

        status, _, payload = self.json_request("POST", "/v2/auth/device", {"device": PLAYER_A})
        self.check("banned device is refused", status == 403, f"status={status} {payload}")

        status, _, payload = self.admin_post("/admin/api/unban", {"account_id": account_id, "reason": "smoke test over"})
        self.check("unban player", status == 200, f"status={status} {payload}")

        status, _, payload = self.json_request("POST", "/v2/auth/device", {"device": PLAYER_A})
        self.check("unbanned device can log in again", status == 200 and payload.get("token"), f"status={status} {payload}")
        token_a = payload["token"]

        status, _, payload = self.admin_post("/admin/api/rename", {"account_id": account_id})
        self.check("reset player name", status == 200 and payload.get("ok") is True, f"status={status} {payload}")
        status, _, payload = self.admin_get(f"/admin/api/account?id={account_id}")
        self.check("reset name is visible", payload.get("name") == f"Fighter #{no_a}", str(payload.get("name")))

        status, _, payload = self.admin_post("/admin/api/rating/reset", {"account_id": account_id, "rating": 1234, "reason": "smoke"})
        self.check("reset rating", status == 200, f"status={status} {payload}")

        status, _, payload = self.admin_post("/admin/api/sessions/revoke", {"account_id": account_id})
        self.check("revoke player sessions", status == 200, f"status={status} {payload}")
        status, _, payload = self.json_request("GET", "/v2/me", auth=f"Bearer {token_a}")
        self.check("revoked token is refused", status == 401, f"status={status}")

        status, _, payload = self.json_request("GET", f"/v2/me", auth=f"Bearer {tokens['b'][0]}")
        self.check("other player is unaffected", status == 200, f"status={status}")

        status, _, payload = self.admin_post(
            "/admin/api/account/delete", {"account_id": no_b, "confirm_player_no": no_b}
        )
        self.check("GDPR delete player", status == 200 and payload.get("ok") is True, f"status={status} {payload}")
        status, _, payload = self.json_request("GET", "/v2/me", auth=f"Bearer {tokens['b'][0]}")
        self.check("deleted player token is refused", status == 401, f"status={status}")
        status, _, payload = self.admin_get(f"/admin/api/account?id={no_b}")
        self.check("deleted player is gone", status == 404, f"status={status} {payload}")

    def check_settings_and_backup(self):
        status, _, payload = self.admin_get("/admin/api/settings")
        self.check("settings API", status == 200 and payload.get("ok") is not False, f"status={status} {payload}")

        status, _, payload = self.admin_post("/admin/api/maintenance", {"enabled": True})
        self.check("enable maintenance", status == 200, f"status={status} {payload}")
        status, _, payload = self.admin_get("/admin/api/maintenance")
        self.check("maintenance reads back", payload.get("maintenance") is True, str(payload))
        status, _, payload = self.admin_post("/admin/api/maintenance", {"enabled": False})
        self.check("disable maintenance", status == 200, f"status={status} {payload}")

        status, _, payload = self.admin_post("/admin/api/backup", {})
        self.check("backup via admin", status == 200 and payload.get("ok") is True, f"status={status} {payload}")
        backup_path = payload.get("path", "")
        self.check("backup file exists", os.path.isfile(backup_path), backup_path)
        conn = sqlite3.connect(backup_path)
        try:
            check = conn.execute("PRAGMA integrity_check").fetchone()[0]
            accounts = conn.execute("SELECT COUNT(*) FROM accounts").fetchone()[0]
        finally:
            conn.close()
        self.check("backup is a valid database", check == "ok" and accounts == 1, f"{check}/{accounts}")

        status, _, payload = self.admin_get("/admin/api/logs?level=error")
        self.check("log endpoint", status == 200 and "logs" in payload, f"status={status}")

    def check_shutdown(self):
        if os.name == "posix":
            self.check("database file is private", self._mode(self.db_path) == 0o600, oct(self._mode(self.db_path)))
            self.stop(graceful=True)
            code = self.proc.returncode
            self.check("SIGTERM exits cleanly", code == 0, f"exit={code}\n{self._log_tail()}")
            log = self._log_tail(80)
            self.check("shutdown is logged", "server stopped" in log, log[-500:])

            wal = self.db_path + "-wal"
            self.check("WAL is checkpointed on shutdown", not os.path.exists(wal) or os.path.getsize(wal) == 0,
                       f"{wal}: {os.path.getsize(wal) if os.path.exists(wal) else 'missing'}")
        else:
            # Windows has no graceful SIGTERM for a child process; just stop it.
            self.stop(graceful=False)

        conn = sqlite3.connect(self.db_path)
        try:
            check = conn.execute("PRAGMA integrity_check").fetchone()[0]
            accounts = conn.execute("SELECT COUNT(*) FROM accounts").fetchone()[0]
        finally:
            conn.close()
        self.check("data survived the shutdown", check == "ok" and accounts == 1, f"{check}/{accounts}")


def main(argv=None):
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(description="Smoke-test a Tekken server instance.")
    parser.add_argument("--server", default=os.path.join(here, "..", "..", "server.py"),
                        help="path to server.py (default: the checkout this script lives in)")
    parser.add_argument("--python", default=sys.executable, help="python interpreter to run the server with")
    parser.add_argument("--patch-base", default=None,
                        help="patch_base directory to enable the data patches checks (optional)")
    parser.add_argument("--keep", action="store_true", help="keep the temporary directory")
    parser.add_argument("--verbose", action="store_true", help="print every HTTP response")
    args = parser.parse_args(argv)

    smoke = Smoke(args.server, args.python, verbose=args.verbose, patch_base=args.patch_base)
    smoke.keep = args.keep
    try:
        return smoke.run()
    except CheckFailed as exc:
        print(f"\nFAIL: {exc}")
        if smoke.tmpdir:
            print(f"temp dir kept for inspection: {smoke.tmpdir}")
            smoke.keep = True
        return 1
    except KeyboardInterrupt:
        print("\ninterrupted")
        return 130


if __name__ == "__main__":
    sys.exit(main())
