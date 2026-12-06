import base64
import gzip
import hashlib
import json
import os
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import accounts
import saves
import server
from server import ApiError
from test_accounts import AccountTestBase, PW, dev


def blob(obj=None, raw=None):
    text = raw if raw is not None else json.dumps(obj if obj is not None else {"playFabId": "ab12", "v": 1})
    b = text.encode("utf-8")
    return {"sha256": hashlib.sha256(b).hexdigest(), "data": base64.b64encode(gzip.compress(b)).decode()}


class TestSaves(AccountTestBase):
    def setUp(self):
        super().setUp()
        self.reg = self.register()
        self.auth = "Bearer " + self.reg["token"]
        self.clock = 1_000_000.0
        self._t = patch.object(server, "now", lambda: self.clock)
        self._t.start()

    def tearDown(self):
        self._t.stop()
        super().tearDown()

    def put(self, base_rev, obj=None, raw=None, auth=None):
        self.clock += 6
        return saves.put_save(self.store, dict(blob(obj, raw), base_rev=base_rev), auth or self.auth)

    def put_err(self, *a, **k):
        with self.assertRaises(ApiError) as cm:
            self.put(*a, **k)
        return cm.exception

    def test_empty_save(self):
        self.assertEqual(saves.get_save(self.store, self.auth), {"rev": 0})

    def test_put_and_get_round_trip(self):
        self.assertEqual(self.put(0)["rev"], 1)
        self.assertEqual(self.put(1, {"playFabId": "ab12", "v": 2})["rev"], 2)
        got = saves.get_save(self.store, self.auth)
        self.assertEqual(got["rev"], 2)
        text = gzip.decompress(base64.b64decode(got["data"]))
        self.assertEqual(json.loads(text)["v"], 2)
        self.assertEqual(got["sha256"], hashlib.sha256(text).hexdigest())

    def test_same_content_makes_no_new_rev(self):
        self.put(0)
        self.assertEqual(self.put(1)["rev"], 1)

    def test_stale_base_rev_conflicts(self):
        self.put(0, {"playFabId": "a", "n": 1})
        self.put(1, {"playFabId": "a", "n": 2})
        e = self.put_err(1, {"playFabId": "a", "n": 3})
        self.assertEqual((e.status, e.message, e.extra["rev"]), (409, "conflict", 2))

    def test_bad_sha(self):
        body = dict(blob(), base_rev=0)
        body["sha256"] = "0" * 64
        with self.assertRaises(ApiError) as cm:
            saves.put_save(self.store, body, self.auth)
        self.assertEqual((cm.exception.status, cm.exception.message), (400, "bad sha256"))

    def test_bad_save_content(self):
        self.assertEqual(self.put_err(0, raw="not json").message, "bad save")
        self.assertEqual(self.put_err(0, {"v": 1}).message, "bad save")
        self.assertEqual(self.put_err(0, raw="[1,2]").message, "bad save")

    def test_too_large(self):
        big = {"playFabId": "x", "pad": os.urandom(320_000).hex()}  # hex of random bytes gzips to ~half: > 256 KB
        self.assertEqual(self.put_err(0, big).status, 413)
        huge = {"playFabId": "x", "pad": "a" * 2_200_000}  # compresses well but > 2 MB text
        self.assertEqual(self.put_err(0, huge).status, 413)

    def test_upload_rate_limit(self):
        rev = 0
        for _ in range(3):
            rev = saves.put_save(self.store, dict(blob({"playFabId": "a", "r": rev}), base_rev=rev), self.auth)["rev"]
        with self.assertRaises(ApiError) as cm:
            saves.put_save(self.store, dict(blob({"playFabId": "a", "r": 9}), base_rev=rev), self.auth)
        self.assertEqual(cm.exception.status, 429)

    def test_history_pruned(self):
        rev = 0
        for i in range(30):
            rev = self.put(rev, {"playFabId": "a", "i": i})["rev"]
        hist = saves.list_history(self.store, self.reg_account())
        uploads = [h for h in hist if h["kind"] == "upload"]
        self.assertLessEqual(len(uploads), 21)  # 20 newest + newest of the (single) day
        self.assertEqual(uploads[0]["rev"], 30)

    def test_old_days_keep_one_per_day_for_30_days(self):
        rev = 0
        for day in range(40):
            for i in range(2):
                self.clock = 1_000_000.0 + day * 86400 + i * 10
                rev = saves.put_save(self.store, dict(blob({"playFabId": "a", "d": day, "i": i}), base_rev=rev),
                                     self.auth)["rev"]
        hist = saves.list_history(self.store, self.reg_account())
        days = {int((h["created"] - 1_000_000.0) // 86400) for h in hist}
        self.assertNotIn(0, days)       # older than 30 days: gone
        self.assertIn(15, days)         # within 30 days: one kept

    def test_stash_is_history_not_current(self):
        self.put(0)
        saves.stash_save(self.store, blob({"playFabId": "ab12", "old": True}), self.auth)
        self.assertEqual(saves.get_save(self.store, self.auth)["rev"], 1)
        kinds = [h["kind"] for h in saves.list_history(self.store, self.reg_account())]
        self.assertIn("stash", kinds)

    def test_admin_restore_creates_new_rev(self):
        self.put(0, {"playFabId": "ab12", "v": "first"})
        self.put(1, {"playFabId": "ab12", "v": "second"})
        hist = saves.list_history(self.store, self.reg_account())
        first = [h for h in hist if h["rev"] == 1][0]
        out = saves.restore(self.store, self.reg_account(), first["id"], admin="t")
        self.assertEqual(out["rev"], 3)
        got = saves.get_save(self.store, self.auth)
        self.assertEqual(json.loads(gzip.decompress(base64.b64decode(got["data"])))["v"], "first")

    def test_signed_out_phone_cannot_upload(self):
        self.put(0)
        accounts.login(self.store, {"name": "Jin", "password": PW, "device": dev()}, "1.2.3.4", "", True)
        e = self.put_err(1)
        self.assertEqual(e.status, 401)

    def reg_account(self):
        return self.store.q("SELECT account_id FROM logins").fetchone()[0]


if __name__ == "__main__":
    unittest.main()


import threading as _threading
import urllib.request as _ur
import urllib.error as _ue
from http.server import ThreadingHTTPServer


class TestSavesHttp(AccountTestBase):
    def test_get_and_put_over_http(self):
        reg = self.register()
        h = server.make_handler(self.store, True)
        srv = ThreadingHTTPServer(("127.0.0.1", 0), h)
        _threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.shutdown)
        base = "http://127.0.0.1:%d" % srv.server_address[1]
        hdr = {"Authorization": "Bearer " + reg["token"], "Content-Type": "application/json"}

        def call(method, path, body=None):
            req = _ur.Request(base + path, data=None if body is None else json.dumps(body).encode(),
                              method=method, headers=hdr)
            try:
                with _ur.urlopen(req, timeout=10) as r:
                    return r.status, json.loads(r.read())
            except _ue.HTTPError as e:
                return e.code, json.loads(e.read())

        self.assertEqual(call("GET", "/v2/save"), (200, {"rev": 0}))
        st, out = call("POST", "/v2/save/put", dict(blob(), base_rev=0))
        self.assertEqual((st, out["rev"]), (200, 1))
        st, out = call("POST", "/v2/save/put", dict(blob({"playFabId": "z"}), base_rev=0))
        self.assertEqual((st, out["error"], out["rev"]), (409, "conflict", 1))
        st, out = call("POST", "/v2/save/stash", blob({"playFabId": "z"}))
        self.assertEqual(st, 200)
        st, out = call("GET", "/v2/save")
        self.assertEqual(out["rev"], 1)


class TestAdminAccountTools(AccountTestBase):
    def setUp(self):
        super().setUp()
        self.reg = self.register()
        self.acc = self.store.q("SELECT account_id FROM logins").fetchone()[0]
        h = server.make_handler(self.store, False)
        srv = ThreadingHTTPServer(("127.0.0.1", 0), h)
        _threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.shutdown)
        self.base = "http://127.0.0.1:%d" % srv.server_address[1]

    def admin(self, method, path, body=None):
        req = _ur.Request(self.base + path, data=None if body is None else json.dumps(body).encode(),
                          method=method, headers={"X-Admin": "1", "Content-Type": "application/json"})
        try:
            with _ur.urlopen(req, timeout=10) as r:
                return r.status, json.loads(r.read())
        except _ue.HTTPError as e:
            return e.code, json.loads(e.read())

    def test_saves_list_and_restore(self):
        auth = "Bearer " + self.reg["token"]
        saves.put_save(self.store, dict(blob({"playFabId": "a", "v": 1}), base_rev=0), auth)
        saves.put_save(self.store, dict(blob({"playFabId": "a", "v": 2}), base_rev=1), auth)
        self.store.db.commit()
        st, out = self.admin("GET", "/admin/api/account/saves?id=" + self.acc)
        self.assertEqual((st, out["current"]["rev"]), (200, 2))
        first = [h for h in out["history"] if h["rev"] == 1][0]
        st, out = self.admin("POST", "/admin/api/account/save/restore",
                             {"account_id": self.acc, "history_id": first["id"]})
        self.assertEqual((st, out["rev"]), (200, 3))

    def test_reset_code_works_once(self):
        st, out = self.admin("POST", "/admin/api/account/reset-code", {"account_id": self.acc})
        self.assertEqual(st, 200)
        code = out["code"]
        body = {"name": "Jin", "code": code, "new_password": "admin-reset-pass", "device": dev()}
        accounts.reset(self.store, body, "1.2.3.4", "", True)
        with self.assertRaises(ApiError):
            accounts.reset(self.store, dict(body, new_password="admin-reset-two"), "1.2.3.4", "", True)

    def test_reset_code_expires(self):
        out = accounts.issue_reset_code(self.store, self.acc, admin="t")
        later = server.now() + 24 * 3600 + 5
        with patch.object(server, "now", lambda: later):
            with self.assertRaises(ApiError):
                accounts.reset(self.store, {"name": "Jin", "code": out["code"], "new_password": "admin-reset-pass",
                                            "device": dev()}, "1.2.3.4", "", True)

    def test_account_detail_page_has_saves_block(self):
        self.assertTrue("loadAccountSaves" in server.ADMIN_HTML)
        self.assertTrue("issueResetCode" in server.ADMIN_HTML)


class TestPlainSaves(AccountTestBase):
    def setUp(self):
        super().setUp()
        self.auth = "Bearer " + self.register()["token"]

    def plain(self, obj, base_rev):
        b = json.dumps(obj).encode()
        return {"gzip": False, "data": base64.b64encode(b).decode(), "sha256": hashlib.sha256(b).hexdigest(),
                "base_rev": base_rev}

    def test_plain_upload_and_plain_download(self):
        out = saves.put_save(self.store, self.plain({"playFabId": "p", "v": 1}, 0), self.auth)
        self.assertEqual(out["rev"], 1)
        got = saves.get_save(self.store, self.auth, plain=True)
        text = base64.b64decode(got["data"])
        self.assertEqual(json.loads(text)["v"], 1)
        self.assertFalse(got["gzip"])
        self.assertEqual(hashlib.sha256(text).hexdigest(), got["sha256"])

    def test_plain_size_limit(self):
        e = None
        with self.assertRaises(ApiError) as cm:
            saves.put_save(self.store, self.plain({"playFabId": "p", "pad": "a" * 800_000}, 0), self.auth)
        self.assertEqual(cm.exception.status, 413)
