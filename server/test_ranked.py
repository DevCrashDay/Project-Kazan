"""Public /ranked page: accounts with a login name, level + XP from the cloud save, VS record."""
import os
import sys
import threading
import unittest
import urllib.request
from http.server import ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ranked
import server
from test_accounts import dev
from test_admin_saves import AdminSavesBase, save_obj


def obj(level, xp):
    o = save_obj(xp=xp)
    o["lastLevel"] = level
    return o


class TestRanked(AdminSavesBase):
    def setUp(self):
        super().setUp()
        ranked.clear_cache()

    def test_only_accounts_with_login_ordered_by_level_then_xp(self):
        a, _ = self.account_with_save("Alpha", obj(5, 900))
        b, _ = self.account_with_save("Bravo", obj(9, 100))
        c, _ = self.account_with_save("Charlie", obj(5, 2000))
        self.store.auth_device({"device": dev()})          # device-only account, no login
        self.store.q("UPDATE accounts SET vs_wins=3, vs_losses=1 WHERE id=?", (a,))
        with self.store.lock:
            rows = ranked.rows(self.store)
        self.assertEqual([r["name"] for r in rows], ["Bravo", "Charlie", "Alpha"])
        self.assertEqual([r["rank"] for r in rows], [1, 2, 3])
        alpha = rows[2]
        self.assertEqual((alpha["level"], alpha["xp"], alpha["vs_wins"], alpha["vs_losses"], alpha["win_pct"]),
                         (5, 900, 3, 1, 75.0))
        self.assertIsNone(rows[0]["win_pct"])

    def test_banned_left_out_default_name_and_no_save(self):
        r = self.register(name="NoSave")
        self.store.q("UPDATE accounts SET name='Player' WHERE id=?", (r["account_id"],))
        x, _ = self.account_with_save("Banned", obj(30, 1))
        self.store.q("UPDATE accounts SET status='banned' WHERE id=?", (x,))
        with self.store.lock:
            rows = ranked.rows(self.store)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["name"], f"Player #{r['player_no']}")
        self.assertEqual((rows[0]["level"], rows[0]["xp"]), (0, 0))

    def test_page_escapes_names(self):
        a, _ = self.account_with_save("Evil", obj(2, 10))
        self.store.q("UPDATE accounts SET name='<script>x</script>' WHERE id=?", (a,))
        page = ranked.render(self.store, now=1.0)
        self.assertIn("&lt;script&gt;x&lt;/script&gt;", page)
        self.assertNotIn("<script>x", page)
        self.assertIn("Tekken Ranking", page)

    def test_http_route(self):
        self.account_with_save("Alpha", obj(4, 50))
        httpd = ThreadingHTTPServer(("127.0.0.1", 0), server.make_handler(self.store, trust_proxy=True))
        th = threading.Thread(target=httpd.serve_forever, daemon=True)
        th.start()
        try:
            url = f"http://127.0.0.1:{httpd.server_address[1]}/ranked"
            with urllib.request.urlopen(url, timeout=5) as resp:
                self.assertEqual(resp.status, 200)
                self.assertIn("text/html", resp.headers["Content-Type"])
                self.assertIn(">Alpha<", resp.read().decode("utf-8"))
        finally:
            httpd.shutdown()
            httpd.server_close()


if __name__ == "__main__":
    unittest.main()
