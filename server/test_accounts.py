import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import passwords


class TestPasswords(unittest.TestCase):
    def test_name_rules(self):
        self.assertFalse(passwords.valid_name("ab"))
        self.assertFalse(passwords.valid_name("a" * 17))
        self.assertFalse(passwords.valid_name("a b"))
        self.assertFalse(passwords.valid_name(None))
        self.assertTrue(passwords.valid_name("Jin_99"))
        self.assertTrue(passwords.valid_name("x-y"))

    def test_name_key_is_case_insensitive(self):
        self.assertEqual(passwords.name_key("JiN"), passwords.name_key("jin"))

    def test_short_password_rejected(self):
        with self.assertRaises(ValueError):
            passwords.check_password("jin", "short")

    def test_common_password_rejected(self):
        with self.assertRaises(ValueError):
            passwords.check_password("jin", "qwertyuiop")
        with self.assertRaises(ValueError):
            passwords.check_password("jin", "QwertyUiop")

    def test_password_equal_to_name_rejected(self):
        with self.assertRaises(ValueError):
            passwords.check_password("Jin_revival", "jin_REVIVAL")

    def test_too_long_password_rejected(self):
        with self.assertRaises(ValueError):
            passwords.check_password("jin", "x" * 129)

    def test_good_password_accepted(self):
        passwords.check_password("jin", "kazama-dojo-2026")

    def test_hash_format_and_verify(self):
        h = passwords.hash_password("kazama-dojo-2026")
        self.assertTrue(h.startswith("scrypt$17$8$1$"))
        self.assertEqual(len(h.split("$")), 6)
        self.assertTrue(passwords.verify_password("kazama-dojo-2026", h))
        self.assertFalse(passwords.verify_password("kazama-dojo-2027", h))
        self.assertFalse(passwords.needs_rehash(h))

    def test_two_hashes_use_different_salts(self):
        self.assertNotEqual(passwords.hash_password("kazama-dojo-2026"),
                            passwords.hash_password("kazama-dojo-2026"))

    def test_weaker_params_need_rehash(self):
        self.assertTrue(passwords.needs_rehash("scrypt$14$8$1$00$00"))
        self.assertTrue(passwords.needs_rehash("garbage"))

    def test_verify_rejects_malformed(self):
        self.assertFalse(passwords.verify_password("x" * 10, "garbage"))

    def test_dummy_verify_runs(self):
        passwords.dummy_verify("whatever-password")


import secrets as _secrets
import tempfile
from unittest.mock import patch

import accounts
import server
from server import ApiError, Store

PW = "kazama-dojo-2026"


def dev():
    return _secrets.token_hex(32)


class AccountTestBase(unittest.TestCase):
    def setUp(self):
        self.tmpdir = tempfile.mkdtemp()
        self.store = Store(os.path.join(self.tmpdir, "t.db"), secret=b"k" * 32)
        # fast hashes for tests
        self._p = patch.object(passwords, "LOG_N", 10)
        self._p.start()

    def tearDown(self):
        self._p.stop()
        self.store.db.close()

    def call(self, fn, body, auth="", secure=True, ip="1.2.3.4"):
        return fn(self.store, body, ip, auth, secure)

    def err(self, fn, body, auth="", secure=True, ip="1.2.3.4"):
        with self.assertRaises(ApiError) as cm:
            self.call(fn, body, auth, secure, ip)
        return cm.exception

    def register(self, name="Jin", device=None, pw=PW):
        return self.call(accounts.register, {"name": name, "password": pw, "device": device or dev()})


class TestAccounts(AccountTestBase):
    def test_register_creates_usable_session(self):
        r = self.register()
        self.assertTrue(r["token"] and r["recovery_code"])
        me = self.store.me_v2("Bearer " + r["token"])
        self.assertEqual(me["login_name"], "Jin")
        self.assertEqual(me["player_no"], r["player_no"])

    def test_register_requires_https(self):
        e = self.err(accounts.register, {"name": "Jin", "password": PW, "device": dev()}, secure=False)
        self.assertEqual((e.status, e.message), (403, "https required"))

    def test_register_on_device_with_account_conflicts(self):
        d = dev()
        self.store.auth_device({"device": d})
        e = self.err(accounts.register, {"name": "Jin", "password": PW, "device": d})
        self.assertEqual((e.status, e.message), (409, "device has an account"))

    def test_name_case_collides_and_logs_in(self):
        self.register("Jin")
        e = self.err(accounts.register, {"name": "jin", "password": PW, "device": dev()})
        self.assertEqual((e.status, e.message), (409, "name taken"))
        r = self.call(accounts.login, {"name": "JIN", "password": PW, "device": dev()})
        self.assertIn("token", r)

    def test_bad_name_and_weak_password(self):
        e = self.err(accounts.register, {"name": "a b", "password": PW, "device": dev()})
        self.assertEqual(e.message, "bad name")
        e = self.err(accounts.register, {"name": "Jin", "password": "qwertyuiop", "device": dev()})
        self.assertEqual(e.message, "weak password")

    def test_wrong_password_and_unknown_name_same_error(self):
        self.register()
        e1 = self.err(accounts.login, {"name": "Jin", "password": "wrong-password-1", "device": dev()})
        e2 = self.err(accounts.login, {"name": "Nobody", "password": PW, "device": dev()})
        self.assertEqual((e1.status, e1.message), (401, "wrong name or password"))
        self.assertEqual((e2.status, e2.message), (401, "wrong name or password"))

    def test_throttle_after_five_failures(self):
        self.register()
        for _ in range(5):
            self.err(accounts.login, {"name": "Jin", "password": "wrong-password-1", "device": dev()})
        e = self.err(accounts.login, {"name": "Jin", "password": PW, "device": dev()})
        self.assertEqual((e.status, e.message), (429, "try again later"))
        self.assertGreater(e.extra["retry_after"], 0)

    def test_unknown_name_throttled_like_a_real_one(self):
        # otherwise 429-vs-401 after five tries tells an attacker which names exist
        for _ in range(5):
            self.err(accounts.login, {"name": "Ghost", "password": PW, "device": dev()}, ip="5.5.5.%d" % _)
        e = self.err(accounts.login, {"name": "Ghost", "password": PW, "device": dev()}, ip="5.5.5.9")
        self.assertEqual((e.status, e.message), (429, "try again later"))
        self.assertGreater(e.extra["retry_after"], 0)

    def test_ip_limit_on_login_attempts(self):
        self.register()
        for i in range(20):
            self.err(accounts.login, {"name": "N%d" % i, "password": PW, "device": dev()}, ip="9.9.9.9")
        e = self.err(accounts.login, {"name": "Jin", "password": PW, "device": dev()}, ip="9.9.9.9")
        self.assertEqual((e.status, e.message), (429, "try again later"))

    def test_login_on_second_phone_signs_first_out(self):
        da, db_ = dev(), dev()
        ra = self.register(device=da)
        rb = self.call(accounts.login, {"name": "Jin", "password": PW, "device": db_})
        with self.assertRaises(ApiError) as cm:
            self.store.me_v2("Bearer " + ra["token"])
        self.assertEqual(cm.exception.status, 401)
        with self.assertRaises(ApiError) as cm:
            self.store.auth_device({"device": da})
        self.assertEqual((cm.exception.status, cm.exception.message), (401, "signed_out"))
        self.assertEqual(self.store.me_v2("Bearer " + rb["token"])["login_name"], "Jin")
        # logging back in on phone A clears its signed-out state
        self.call(accounts.login, {"name": "Jin", "password": PW, "device": da})
        self.assertIn("token", self.store.auth_device({"device": da}))

    def test_login_returns_v1_identity(self):
        r = self.register()
        out = self.call(accounts.login, {"name": "Jin", "password": PW, "device": dev()})
        acc = self.store.q("SELECT account_id FROM logins").fetchone()[0]
        p = self.store.q("SELECT token FROM players WHERE id=?", (acc,)).fetchone()
        self.assertEqual((out["v1_id"], out["v1_token"]), (acc, p["token"]))
        out2 = self.call(accounts.reset, {"name": "Jin", "code": r["recovery_code"],
                                          "new_password": "reset-dojo-pass", "device": dev()})
        self.assertEqual(out2["v1_id"], acc)

    def test_claim_existing_device_account(self):
        d = dev()
        r = self.store.auth_device({"device": d})
        out = self.call(accounts.claim, {"name": "Jin", "password": PW}, auth="Bearer " + r["token"])
        self.assertEqual(out["name"], "Jin")
        self.assertEqual(self.store.me_v2("Bearer " + r["token"])["login_name"], "Jin")
        e = self.err(accounts.claim, {"name": "Other", "password": PW}, auth="Bearer " + r["token"])
        self.assertEqual(e.status, 409)

    def test_change_password_revokes_other_sessions(self):
        r = self.register()
        out = self.call(accounts.change_password, {"old_password": PW, "new_password": "new-dojo-pass-1"},
                        auth="Bearer " + r["token"])
        with self.assertRaises(ApiError):
            self.store.me_v2("Bearer " + r["token"])
        self.store.me_v2("Bearer " + out["token"])
        e = self.err(accounts.login, {"name": "Jin", "password": PW, "device": dev()})
        self.assertEqual(e.status, 401)
        self.call(accounts.login, {"name": "Jin", "password": "new-dojo-pass-1", "device": dev()})

    def test_reset_with_recovery_code_once(self):
        r = self.register()
        body = {"name": "Jin", "code": r["recovery_code"], "new_password": "reset-dojo-pass", "device": dev()}
        out = self.call(accounts.reset, body)
        self.assertNotEqual(out["recovery_code"], r["recovery_code"])
        e = self.err(accounts.reset, dict(body, new_password="again-dojo-pass"))
        self.assertEqual(e.status, 401)
        self.call(accounts.login, {"name": "Jin", "password": "reset-dojo-pass", "device": dev()})

    def test_new_recovery_code_needs_password(self):
        r = self.register()
        e = self.err(accounts.new_recovery_code, {"password": "wrong-password-1"}, auth="Bearer " + r["token"])
        self.assertEqual(e.status, 401)
        out = self.call(accounts.new_recovery_code, {"password": PW}, auth="Bearer " + r["token"])
        self.call(accounts.reset, {"name": "Jin", "code": out["recovery_code"],
                                   "new_password": "reset-dojo-pass", "device": dev()})

    def test_logout_signs_device_out(self):
        d = dev()
        r = self.register(device=d)
        self.call(accounts.logout, {}, auth="Bearer " + r["token"])
        with self.assertRaises(ApiError):
            self.store.me_v2("Bearer " + r["token"])
        with self.assertRaises(ApiError) as cm:
            self.store.auth_device({"device": d})
        self.assertEqual(cm.exception.message, "signed_out")

    def test_no_create_for_unknown_device(self):
        with self.assertRaises(ApiError) as cm:
            self.store.auth_device({"device": dev(), "no_create": True})
        self.assertEqual((cm.exception.status, cm.exception.message), (404, "unknown_device"))

    def test_me_without_login_has_null_login_name(self):
        r = self.store.auth_device({"device": dev()})
        self.assertIsNone(self.store.me_v2("Bearer " + r["token"])["login_name"])


import json as _json
import threading as _threading
import urllib.request as _ur
import urllib.error as _ue
from http.server import ThreadingHTTPServer


class TestAccountHttp(AccountTestBase):
    def serve(self, trust_proxy, allow_insecure=False):
        h = server.make_handler(self.store, trust_proxy, allow_insecure_login=allow_insecure)
        srv = ThreadingHTTPServer(("127.0.0.1", 0), h)
        _threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.shutdown)
        return "http://127.0.0.1:%d" % srv.server_address[1]

    def post(self, base, path, body, headers=None):
        req = _ur.Request(base + path, data=_json.dumps(body).encode(), method="POST",
                          headers=dict({"Content-Type": "application/json"}, **(headers or {})))
        try:
            with _ur.urlopen(req, timeout=10) as r:
                return r.status, _json.loads(r.read())
        except _ue.HTTPError as e:
            return e.code, _json.loads(e.read())

    def test_plain_http_is_refused(self):
        base = self.serve(trust_proxy=True)
        st, out = self.post(base, "/v2/account/register", {"name": "Jin", "password": PW, "device": dev()})
        self.assertEqual((st, out["error"]), (403, "https required"))

    def test_https_through_trusted_proxy_works(self):
        base = self.serve(trust_proxy=True)
        st, out = self.post(base, "/v2/account/register", {"name": "Jin", "password": PW, "device": dev()},
                            {"X-Forwarded-Proto": "https"})
        self.assertEqual(st, 200)
        self.assertIn("token", out)

    def test_forwarded_proto_ignored_without_trust_proxy(self):
        base = self.serve(trust_proxy=False)
        st, out = self.post(base, "/v2/account/register", {"name": "Jin", "password": PW, "device": dev()},
                            {"X-Forwarded-Proto": "https"})
        self.assertEqual(st, 403)

    def test_allow_insecure_login_flag(self):
        base = self.serve(trust_proxy=False, allow_insecure=True)
        st, out = self.post(base, "/v2/account/register", {"name": "Jin", "password": PW, "device": dev()})
        self.assertEqual(st, 200)

    def test_retry_after_in_json(self):
        base = self.serve(trust_proxy=False, allow_insecure=True)
        self.post(base, "/v2/account/register", {"name": "Jin", "password": PW, "device": dev()})
        for _ in range(5):
            self.post(base, "/v2/account/login", {"name": "Jin", "password": "wrong-password-1", "device": dev()})
        st, out = self.post(base, "/v2/account/login", {"name": "Jin", "password": PW, "device": dev()})
        self.assertEqual((st, out["error"]), (429, "try again later"))
        self.assertGreater(out["retry_after"], 0)


if __name__ == "__main__":
    unittest.main()
