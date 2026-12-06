"""Admin save management: search by login name, list, view, edit, upload, copy, delete."""
import json
import os
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import saves
import server
from server import ApiError
from test_accounts import AccountTestBase
from test_saves import blob


def save_obj(pfid="ab12", coins=1000, xp=50):
    return {"v": 1, "playFabId": pfid, "wallet": {"SC": coins, "XC": xp, "WC": 7}, "lastLevel": 2,
            "chars": {"c1": {}, "c2": {}}, "dojo": {"guid": "dojo-" + pfid}, "stats": {"StoryFights": 3}}


class AdminSavesBase(AccountTestBase):
    def setUp(self):
        super().setUp()
        self.clock = 1_000_000.0
        self._t = patch.object(server, "now", lambda: self.clock)
        self._t.start()

    def tearDown(self):
        self._t.stop()
        super().tearDown()

    def register(self, name="Jin", **k):
        r = super().register(name=name, **k)
        r["account_id"] = self.store.q("SELECT account_id FROM logins WHERE name=?", (name,)).fetchone()[0]
        return r

    def account_with_save(self, name, obj):
        r = self.register(name=name)
        auth = "Bearer " + r["token"]
        self.clock += 6
        saves.put_save(self.store, dict(blob(obj), base_rev=0), auth)
        return r["account_id"], auth

    def current(self, acc_id):
        v = saves.admin_view(self.store, acc_id)
        return json.loads(v["text"])

    def raises(self, fn, *a, **k):
        with self.assertRaises(ApiError) as cm:
            fn(*a, **k)
        return cm.exception


class TestSearchByLogin(AdminSavesBase):
    def test_search_finds_account_by_login_name(self):
        r = self.register(name="JinTest1")
        # the in-game name differs from the login name (as on the live server: "Fighter")
        self.store.q("UPDATE accounts SET name='Fighter' WHERE id=?", (r["account_id"],))
        res = self.store.admin_search_players(q="jintest")
        ids = [p["id"] for p in res["players"]]
        self.assertIn(r["account_id"], ids)

    def test_open_account_by_login_name(self):
        self.clock = 1_794_000_000.0   # admin_account builds a 30-day chart: needs a real date
        r = self.register(name="JinTest1")
        self.store.q("UPDATE accounts SET name='Fighter' WHERE id=?", (r["account_id"],))
        acc = self.store.admin_account("jintest1")
        self.assertEqual(acc["id"], r["account_id"])

    def test_search_results_carry_login_name(self):
        r = self.register(name="JinTest1")
        res = self.store.admin_search_players(q="JinTest1")
        row = [p for p in res["players"] if p["id"] == r["account_id"]][0]
        self.assertEqual(row["login_name"], "JinTest1")


class TestAdminSaves(AdminSavesBase):
    def test_list_shows_accounts_with_saves_and_summary(self):
        a, _ = self.account_with_save("JinTest1", save_obj(coins=48000, xp=2710))
        self.register(name="NoSave11")
        res = saves.admin_list(self.store)
        self.assertEqual(len(res["saves"]), 1)
        row = res["saves"][0]
        self.assertEqual(row["account_id"], a)
        self.assertEqual(row["login_name"], "JinTest1")
        self.assertEqual((row["coins"], row["xp"], row["fighters"], row["rev"]), (48000, 2710, 2, 1))

    def test_list_search_by_login_name(self):
        self.account_with_save("JinTest1", save_obj())
        self.account_with_save("Other111", save_obj(pfid="cd34"))
        names = [r["login_name"] for r in saves.admin_list(self.store, q="other")["saves"]]
        self.assertEqual(names, ["Other111"])

    def test_view_current_and_old_revision(self):
        a, auth = self.account_with_save("JinTest1", save_obj(coins=1))
        self.clock += 6
        saves.put_save(self.store, dict(blob(save_obj(coins=2)), base_rev=1), auth)
        self.assertEqual(self.current(a)["wallet"]["SC"], 2)
        old = [h for h in saves.list_history(self.store, a) if h["rev"] == 1][0]
        v = saves.admin_view(self.store, a, history_id=old["id"])
        self.assertEqual(json.loads(v["text"])["wallet"]["SC"], 1)
        self.assertEqual(v["rev"], 1)

    def test_view_without_save_is_404(self):
        r = self.register(name="NoSave11")
        self.assertEqual(self.raises(saves.admin_view, self.store, r["account_id"]).status, 404)

    def test_edit_wallet_makes_admin_revision(self):
        a, _ = self.account_with_save("JinTest1", save_obj(coins=1000))
        res = saves.admin_edit(self.store, a, {"wallet": {"SC": 99999}}, admin="tester")
        self.assertEqual(res["rev"], 2)
        cur = self.current(a)
        self.assertEqual(cur["wallet"]["SC"], 99999)
        self.assertEqual(cur["wallet"]["XC"], 50)
        self.assertEqual(saves.list_history(self.store, a)[0]["kind"], "admin")

    def test_edit_rejects_unknown_wallet_key_and_bad_values(self):
        a, _ = self.account_with_save("JinTest1", save_obj())
        self.assertEqual(self.raises(saves.admin_edit, self.store, a, {"wallet": {"ZZ": 1}}).status, 400)
        self.assertEqual(self.raises(saves.admin_edit, self.store, a, {"wallet": {"SC": -1}}).status, 400)
        self.assertEqual(self.raises(saves.admin_edit, self.store, a, {"wallet": {"SC": "lots"}}).status, 400)
        self.assertEqual(self.raises(saves.admin_edit, self.store, a, {"wallet": {"SC": 3_000_000_000}}).status, 400)

    def test_edit_raw_json_keeps_identity(self):
        a, _ = self.account_with_save("JinTest1", save_obj(pfid="ab12"))
        obj = save_obj(pfid="evil", coins=5)
        saves.admin_edit(self.store, a, {"json": json.dumps(obj)})
        cur = self.current(a)
        self.assertEqual((cur["playFabId"], cur["dojo"]["guid"], cur["wallet"]["SC"]), ("ab12", "dojo-ab12", 5))

    def test_edit_raw_json_must_look_like_a_save(self):
        a, _ = self.account_with_save("JinTest1", save_obj())
        for bad in ("not json", "[1,2]", json.dumps({"v": 1, "playFabId": "ab12"})):
            self.assertEqual(self.raises(saves.admin_edit, self.store, a, {"json": bad}).status, 400, bad)

    def test_upload_to_account_without_save_uses_account_id(self):
        r = self.register(name="NoSave11")
        res = saves.admin_upload(self.store, r["account_id"], json.dumps(save_obj(pfid="someoneelse")))
        self.assertEqual(res["rev"], 1)
        cur = self.current(r["account_id"])
        self.assertEqual(cur["playFabId"], r["account_id"])
        self.assertEqual(cur["dojo"]["guid"], "dojo-" + r["account_id"])

    def test_upload_too_large_is_rejected(self):
        a, _ = self.account_with_save("JinTest1", save_obj())
        big = save_obj()
        big["pad"] = "x" * (saves.MAX_PLAIN + 1)
        self.assertEqual(self.raises(saves.admin_upload, self.store, a, json.dumps(big)).status, 413)

    def test_copy_by_login_name_rewrites_identity(self):
        src, _ = self.account_with_save("JinTest1", save_obj(pfid="ab12", coins=777))
        dst, _ = self.account_with_save("Other111", save_obj(pfid="cd34", coins=1))
        res = saves.admin_copy(self.store, src, "other111")
        self.assertEqual(res["account_id"], dst)
        cur = self.current(dst)
        self.assertEqual((cur["wallet"]["SC"], cur["playFabId"], cur["dojo"]["guid"]), (777, "cd34", "dojo-cd34"))
        self.assertEqual(self.current(src)["playFabId"], "ab12")

    def test_copy_by_player_number(self):
        src, _ = self.account_with_save("JinTest1", save_obj())
        r = self.register(name="Other111")
        res = saves.admin_copy(self.store, src, "#%d" % r["player_no"])
        self.assertEqual(res["account_id"], r["account_id"])

    def test_copy_to_unknown_or_same_account_fails(self):
        src, _ = self.account_with_save("JinTest1", save_obj())
        self.assertEqual(self.raises(saves.admin_copy, self.store, src, "nobody99").status, 404)
        self.assertEqual(self.raises(saves.admin_copy, self.store, src, "JinTest1").status, 400)

    def test_delete_keeps_history_restorable(self):
        a, _ = self.account_with_save("JinTest1", save_obj(coins=5))
        saves.admin_delete(self.store, a)
        self.assertIsNone(saves.admin_saves(self.store, a)["current"])
        h = saves.list_history(self.store, a)[-1]
        saves.restore(self.store, a, h["id"])
        self.assertEqual(self.current(a)["wallet"]["SC"], 5)

    def test_phone_upload_after_admin_edit_conflicts(self):
        a, auth = self.account_with_save("JinTest1", save_obj())
        saves.admin_edit(self.store, a, {"wallet": {"SC": 5}})
        self.clock += 6
        with self.assertRaises(ApiError) as cm:
            saves.put_save(self.store, dict(blob(save_obj(coins=6)), base_rev=1), auth)
        self.assertEqual((cm.exception.status, cm.exception.extra), (409, {"rev": 2}))

    def test_admin_saves_includes_summary(self):
        a, _ = self.account_with_save("JinTest1", save_obj(coins=48000))
        s = saves.admin_saves(self.store, a)
        self.assertEqual(s["summary"]["wallet"]["SC"], 48000)
        self.assertEqual(s["summary"]["fighters"], 2)


def deck_save(cards, pfid="ab12"):
    """Nina (FIGH-4005, card pool 1005) owning n1..n10, Lili (FIGH-3008, pool 1008) owning l1..l10."""
    obj = save_obj(pfid=pfid)
    obj["chars"] = {"nina": {"type": "FIGH-4005"}, "lili": {"type": "FIGH-3008"}}
    obj["pools"] = {"1005": {"n%d" % i: "CARD-50%02d" % i for i in range(1, 11)},
                    "1008": {"l%d" % i: "CARD-80%02d" % i for i in range(1, 11)}}
    obj["decks"] = {"nina": [{"guid": "d-1", "id": 0, "name": "NINA2", "fighter": "nina", "active": True,
                              "cards": cards}],
                    "lili": [{"guid": "d-2", "id": 0, "name": "Lili", "fighter": "lili", "active": True,
                              "cards": ["l%d" % i for i in range(1, 10)]}]}
    return obj


class TestAdminDeckCheck(AdminSavesBase):
    """An admin edit must not put cards into a deck that its fighter can't use: the game hides them
    and the deck can't be edited any more (Abel15: Lili cards in a Nina deck)."""
    NINE = ["n%d" % i for i in range(1, 10)]

    def edit(self, cards):
        a, _ = self.account_with_save("JinTest1", deck_save(self.NINE))
        return a, (lambda: saves.admin_edit(self.store, a, {"json": json.dumps(deck_save(cards))}))

    def test_card_of_another_fighter_is_rejected(self):
        a, run = self.edit(self.NINE[:8] + ["l1"])
        e = self.raises(run)
        self.assertEqual(e.status, 400)
        self.assertIn("NINA2", str(e))
        self.assertIn("l1", str(e))
        self.assertEqual(self.current(a)["decks"]["nina"][0]["cards"], self.NINE)

    def test_unknown_card_id_is_rejected(self):
        _, run = self.edit(self.NINE[:8] + ["AC07DC70000FFFFF"])
        self.assertEqual(self.raises(run).status, 400)

    def test_more_than_nine_cards_is_rejected(self):
        _, run = self.edit(self.NINE + ["n10"])
        self.assertEqual(self.raises(run).status, 400)

    def test_upload_is_checked_too(self):
        a, _ = self.account_with_save("JinTest1", deck_save(self.NINE))
        bad = json.dumps(deck_save(self.NINE[:8] + ["l1"]))
        self.assertEqual(self.raises(saves.admin_upload, self.store, a, bad).status, 400)

    def test_short_empty_and_repeated_decks_are_allowed(self):
        # the client fills short and empty decks; repeated cards are left alone on purpose
        for cards in ([], self.NINE[:5], self.NINE[:8] + ["n1"]):
            _, run = self.edit(cards)
            self.assertTrue(run()["ok"], cards)
            self.store.q("DELETE FROM logins")

    def test_fighter_without_known_pool_is_not_checked(self):
        a, _ = self.account_with_save("JinTest1", deck_save(self.NINE))
        obj = deck_save(self.NINE)
        obj["chars"]["odd"] = {"type": "SOMETHING"}
        obj["decks"]["odd"] = [{"name": "X", "cards": ["zz"]}]
        self.assertTrue(saves.admin_edit(self.store, a, {"json": json.dumps(obj)})["ok"])

    def test_wallet_edit_ignores_existing_bad_decks(self):
        a, _ = self.account_with_save("JinTest1", deck_save(self.NINE[:8] + ["l1"]))
        self.assertTrue(saves.admin_edit(self.store, a, {"wallet": {"SC": 5}})["ok"])


class TestAdminSaveRoutes(AdminSavesBase):
    def setUp(self):
        super().setUp()
        import threading
        from http.server import ThreadingHTTPServer
        self.src, _ = self.account_with_save("JinTest1", save_obj(coins=10))
        self.dst = self.register(name="Other111")["account_id"]
        self.store.db.commit()
        srv = ThreadingHTTPServer(("127.0.0.1", 0), server.make_handler(self.store, False))
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.shutdown)
        self.base = "http://127.0.0.1:%d" % srv.server_address[1]

    def admin(self, method, path, body=None):
        import urllib.error, urllib.request
        req = urllib.request.Request(self.base + path, data=None if body is None else json.dumps(body).encode(),
                                     method=method, headers={"X-Admin": "1", "Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                return r.status, json.loads(r.read())
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read())

    def test_routes(self):
        st, out = self.admin("GET", "/admin/api/saves?q=jin")
        self.assertEqual((st, [r["login_name"] for r in out["saves"]]), (200, ["JinTest1"]))
        st, out = self.admin("GET", "/admin/api/account/save/view?id=" + self.src)
        self.assertEqual((st, json.loads(out["text"])["wallet"]["SC"]), (200, 10))
        st, out = self.admin("POST", "/admin/api/account/save/edit", {"account_id": self.src, "wallet": {"SC": 20}})
        self.assertEqual((st, out["rev"]), (200, 2))
        st, out = self.admin("POST", "/admin/api/account/save/copy", {"account_id": self.src, "target": "Other111"})
        self.assertEqual((st, out["account_id"]), (200, self.dst))
        st, out = self.admin("POST", "/admin/api/account/save/upload",
                             {"account_id": self.dst, "text": json.dumps(save_obj(coins=30))})
        self.assertEqual((st, out["rev"]), (200, 2))
        st, out = self.admin("POST", "/admin/api/account/save/delete", {"account_id": self.dst})
        self.assertEqual(st, 200)
        st, out = self.admin("POST", "/admin/api/account/save/edit", {"account_id": self.src, "wallet": {"SC": -5}})
        self.assertEqual(st, 400)


class TestAdminGateLocking(AdminSavesBase):
    """The admin gate reads the shared SQLite connection: it must hold store.lock like every
    other request (unlocked, a concurrent query made admin_count() see no row -> TypeError)."""

    def test_admin_count_runs_under_store_lock(self):
        import threading, urllib.request
        from http.server import ThreadingHTTPServer
        seen = []
        real = self.store.admin_count

        def spy():
            seen.append(self.store.lock.locked())
            return real()
        self.store.admin_count = spy
        srv = ThreadingHTTPServer(("127.0.0.1", 0), server.make_handler(self.store, False))
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.shutdown)
        base = "http://127.0.0.1:%d" % srv.server_address[1]
        for method, path, body in (("GET", "/admin/api/saves", None),
                                   ("POST", "/admin/api/account/save/delete", b'{"account_id": "x"}')):
            req = urllib.request.Request(base + path, data=body, method=method,
                                         headers={"X-Admin": "1", "Content-Type": "application/json"})
            try:
                urllib.request.urlopen(req, timeout=10).read()
            except urllib.error.HTTPError:
                pass
        self.assertEqual(len(seen), 2)
        self.assertTrue(all(seen), seen)


    def test_public_pages_and_maintenance_read_under_store_lock(self):
        import threading, urllib.request
        from http.server import ThreadingHTTPServer
        seen = {}
        for name in ("render_cup_html", "render_hall_of_fame_html", "is_maintenance"):
            real = getattr(self.store, name)

            def spy(*a, _real=real, _name=name, **k):
                seen[_name] = self.store.lock.locked()
                return _real(*a, **k)
            setattr(self.store, name, spy)
        srv = ThreadingHTTPServer(("127.0.0.1", 0), server.make_handler(self.store, False))
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.shutdown)
        base = "http://127.0.0.1:%d" % srv.server_address[1]
        for method, path, body in (("GET", "/cup", None), ("GET", "/halloffame", None),
                                   ("POST", "/admin/api/maintenance", b"{}")):
            req = urllib.request.Request(base + path, data=body, method=method,
                                         headers={"X-Admin": "1", "Content-Type": "application/json"})
            try:
                urllib.request.urlopen(req, timeout=10).read()
            except urllib.error.HTTPError:
                pass
        self.assertEqual(seen, {"render_cup_html": True, "render_hall_of_fame_html": True, "is_maintenance": True})


if __name__ == "__main__":
    unittest.main()
