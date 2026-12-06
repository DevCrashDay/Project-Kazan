"""Tests for the Linux deployment behaviour (secret handling, CLI, shutdown).

These complement test_server.py: they cover the changes made so the server can
run unattended under systemd on a Linux host.
"""

import io
import json
import os
import signal
import socket
import sqlite3
import stat
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.request
from unittest.mock import patch

import server
from server import Store, load_or_create_secret, verify_admin_password


def _free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def _wait_health(url, timeout=20.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=1) as response:
                if json.load(response).get("ok") is True:
                    return True
        except (OSError, ValueError):
            pass
        time.sleep(0.1)
    return False


class SecretFileTests(unittest.TestCase):
    def test_existing_secret_is_reused(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "secret.key")
            first = load_or_create_secret(path)
            second = load_or_create_secret(path)
            self.assertEqual(len(first), 32)
            self.assertEqual(first, second)

    @unittest.skipUnless(os.name == "posix", "file modes are a POSIX concept")
    def test_secret_file_is_private(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "secret.key")
            load_or_create_secret(path)
            self.assertEqual(stat.S_IMODE(os.stat(path).st_mode), 0o600)

    def test_unreadable_secret_is_not_overwritten(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "secret.key")
            with open(path, "wb") as fh:
                fh.write(b"short")
            with self.assertRaises(RuntimeError):
                load_or_create_secret(path)
            with open(path, "rb") as fh:
                self.assertEqual(fh.read(), b"short")

    def test_store_creates_missing_database_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            secret = os.path.join(tmp, "secret.key")
            db_path = os.path.join(tmp, "nested", "deeper", "tekken.db")
            store = Store(db_path, secret=secret)
            try:
                self.assertTrue(os.path.isfile(db_path))
            finally:
                store.close()

    @unittest.skipUnless(os.name == "posix", "file modes are a POSIX concept")
    def test_database_file_is_private(self):
        with tempfile.TemporaryDirectory() as tmp:
            db_path = os.path.join(tmp, "tekken.db")
            store = Store(db_path, secret=os.path.join(tmp, "secret.key"))
            try:
                self.assertEqual(stat.S_IMODE(os.stat(db_path).st_mode), 0o600)
            finally:
                store.close()


class AdminCliTests(unittest.TestCase):
    def test_add_admin_reads_password_from_stdin(self):
        with tempfile.TemporaryDirectory() as tmp:
            db_path = os.path.join(tmp, "tekken.db")
            secret = os.path.join(tmp, "secret.key")
            argv = ["server.py", "--db", db_path, "--secret", secret,
                    "--add-admin", "linuxcli", "--password-stdin"]
            with patch("sys.argv", argv), patch("sys.stdin", io.StringIO("s3cret-pass\n")):
                server.main()

            store = Store(db_path, secret=secret)
            try:
                row = store.q("SELECT * FROM admins WHERE name='linuxcli'").fetchone()
                self.assertIsNotNone(row)
                self.assertTrue(verify_admin_password("s3cret-pass", row["pw_hash"], row["salt"]))
            finally:
                store.close()

    def test_unknown_ban_is_a_clean_cli_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            db_path = os.path.join(tmp, "tekken.db")
            secret = os.path.join(tmp, "secret.key")
            argv = ["server.py", "--db", db_path, "--secret", secret, "--ban", "999999"]
            err = io.StringIO()
            with patch("sys.argv", argv), patch("sys.stderr", err):
                with self.assertRaises(SystemExit) as caught:
                    server.main()
            self.assertEqual(caught.exception.code, 1)
            output = err.getvalue()
            self.assertIn("account not found", output)
            self.assertNotIn("Traceback", output)


class StartupTests(unittest.TestCase):
    @unittest.skipUnless(os.name == "posix", "SO_REUSEADDR semantics differ on Windows")
    def test_port_in_use_is_reported_cleanly(self):
        port = _free_port()
        blocker = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        blocker.bind(("127.0.0.1", port))
        blocker.listen(1)
        try:
            with tempfile.TemporaryDirectory() as tmp:
                proc = subprocess.run(
                    [sys.executable, server.__file__,
                     "--host", "127.0.0.1", "--port", str(port),
                     "--db", os.path.join(tmp, "tekken.db"),
                     "--secret", os.path.join(tmp, "secret.key")],
                    capture_output=True, text=True, timeout=30,
                )
            self.assertEqual(proc.returncode, 1)
            self.assertIn("cannot listen", proc.stderr)
            self.assertNotIn("Traceback", proc.stderr)
        finally:
            blocker.close()

    @unittest.skipUnless(os.name == "posix", "SIGTERM test is POSIX specific")
    def test_sigterm_shuts_down_cleanly(self):
        port = _free_port()
        with tempfile.TemporaryDirectory() as tmp:
            db_path = os.path.join(tmp, "tekken.db")
            secret = os.path.join(tmp, "secret.key")
            proc = subprocess.Popen(
                [sys.executable, "-u", server.__file__,
                 "--host", "127.0.0.1", "--port", str(port),
                 "--db", db_path, "--secret", secret],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            )
            try:
                self.assertTrue(_wait_health(f"http://127.0.0.1:{port}/v1/health"),
                                "server did not start")
                proc.send_signal(signal.SIGTERM)
                output, _ = proc.communicate(timeout=25)
                self.assertEqual(proc.returncode, 0, output)
                self.assertIn("server stopped", output)
                self.assertTrue(os.path.isfile(db_path))
                wal = db_path + "-wal"
                self.assertTrue(not os.path.exists(wal) or os.path.getsize(wal) == 0,
                                "WAL was not checkpointed")
                conn = sqlite3.connect(db_path)
                try:
                    self.assertEqual(conn.execute("PRAGMA integrity_check").fetchone()[0], "ok")
                finally:
                    conn.close()
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=10)


if __name__ == "__main__":
    unittest.main()
