"""Unit tests for data patches (server side, task P1).

Tests use synthetic base folders in temp directories and mock clocks.
Never touches production game files.
"""
import hashlib
import http.client
import json
import os
import shutil
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
import zipfile

# Ensure tekken-server directory is on sys.path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import server
from server import Store, ThreadingHTTPServer, make_handler


def create_synthetic_base(base_dir):
    meta_dir = os.path.join(base_dir, "meta")
    os.makedirs(meta_dir, exist_ok=True)

    # 1. Base tables
    featured_stores_data = [
        {"ItemId": "item_sword", "Price": 100},
        {"ItemId": "item_shield", "Price": 50},
    ]
    featured_stores_bytes = json.dumps(featured_stores_data, indent=3).encode("utf-8")
    with open(os.path.join(meta_dir, "FeaturedStores.json"), "wb") as f:
        f.write(featured_stores_bytes)

    constants_data = {"MaxLevel": 50, "StartingGold": 1000}
    constants_bytes = json.dumps(constants_data, indent=3).encode("utf-8")
    with open(os.path.join(meta_dir, "Constants.json"), "wb") as f:
        f.write(constants_bytes)

    achievements_data = [{"Id": "ach_1", "Name": "First Win"}]
    achievements_bytes = json.dumps(achievements_data, indent=3).encode("utf-8")
    with open(os.path.join(meta_dir, "Achievements.json"), "wb") as f:
        f.write(achievements_bytes)

    loc_csv_bytes = b"Id,Text\nach_1,First Win\n"

    # 2. Base metadata.zip
    zip_path = os.path.join(meta_dir, "metadata.zip")
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as z:
        z.writestr("FeaturedStores.json", featured_stores_bytes)
        z.writestr("Constants.json", constants_bytes)
        z.writestr("Achievements.json", achievements_bytes)
        z.writestr("Localization-en.csv", loc_csv_bytes)

    with open(zip_path, "rb") as f:
        zip_sha256 = hashlib.sha256(f.read()).hexdigest().upper()

    # 3. Base _index.json
    fs_sha256 = hashlib.sha256(featured_stores_bytes).hexdigest().upper()
    c_sha256 = hashlib.sha256(constants_bytes).hexdigest().upper()
    ach_sha256 = hashlib.sha256(achievements_bytes).hexdigest().upper()
    loc_sha256 = hashlib.sha256(loc_csv_bytes).hexdigest().upper()

    index_data = {
        "tables": [
            {"sha256": fs_sha256, "path": f"FeaturedStores-{fs_sha256}.json", "name": "FeaturedStores"},
            {"sha256": c_sha256, "path": f"Constants-{c_sha256}.json", "name": "Constants"},
            {"sha256": ach_sha256, "path": f"Achievements-{ach_sha256}.json", "name": "Achievements"},
            {"sha256": loc_sha256, "path": f"Localization-en-{loc_sha256}.csv", "name": "Localization-en"},
        ],
        "sha256": zip_sha256,
    }
    index_bytes = json.dumps(index_data, separators=(",", ":")).encode("utf-8")
    with open(os.path.join(meta_dir, "_index.json"), "wb") as f:
        f.write(index_bytes)

    # 4. Base catalog.json
    catalog_data = [
        {"ItemId": "item_sword", "DisplayName": "Base Sword"},
        {"ItemId": "item_shield", "DisplayName": "Base Shield"},
        {"ItemId": "item_potion", "DisplayName": "Health Potion"},
    ]
    catalog_bytes = json.dumps(catalog_data, indent=3).encode("utf-8")
    with open(os.path.join(base_dir, "catalog.json"), "wb") as f:
        f.write(catalog_bytes)


class TestPatches(unittest.TestCase):
    def setUp(self):
        self.tmp_dir = tempfile.mkdtemp()
        self.base_dir = os.path.join(self.tmp_dir, "patch_base")
        create_synthetic_base(self.base_dir)

        self.patches_dir = os.path.join(self.tmp_dir, "patches")
        self.db_path = os.path.join(self.tmp_dir, "test.db")
        self.store = Store(self.db_path, patch_base=self.base_dir, patches_dir=self.patches_dir)
        self.now_ts = [1000000.0]

    def tearDown(self):
        self.store.db.close()
        shutil.rmtree(self.tmp_dir, ignore_errors=True)

    def fake_now(self):
        return self.now_ts[0]

    def test_publish_one_table(self):
        """Publish one table -> folder has <Table>.json, metadata.zip, _index.json; zip entry bytes match; index sha256 matches; untouched entries byte-identical; top-level zip sha matches."""
        with patch("server.now", side_effect=self.fake_now):
            patched_content = json.dumps([{"ItemId": "item_sword", "Price": 999}], indent=3)
            res = self.store.patch_publish({
                "note": "Update sword price",
                "min_build": 2,
                "files": [{"name": "FeaturedStores.json", "content": patched_content}]
            }, admin="testadmin")

            self.assertTrue(res["ok"])
            self.assertEqual(res["version"], 1)
            self.assertEqual(res["warnings"], [])

            version_folder = os.path.join(self.patches_dir, "1")
            self.assertTrue(os.path.isdir(version_folder))
            self.assertTrue(os.path.isfile(os.path.join(version_folder, "FeaturedStores.json")))
            self.assertTrue(os.path.isfile(os.path.join(version_folder, "metadata.zip")))
            self.assertTrue(os.path.isfile(os.path.join(version_folder, "_index.json")))
            self.assertFalse(os.path.exists(os.path.join(version_folder, "catalog.json")))

            # Check raw file bytes
            with open(os.path.join(version_folder, "FeaturedStores.json"), "rb") as f:
                saved_bytes = f.read()
            self.assertEqual(saved_bytes, patched_content.encode("utf-8"))

            # Check zip entry bytes equal uploaded bytes
            zip_path = os.path.join(version_folder, "metadata.zip")
            with zipfile.ZipFile(zip_path, "r") as z:
                zip_entry_bytes = z.read("FeaturedStores.json")
                self.assertEqual(zip_entry_bytes, patched_content.encode("utf-8"))

                # Untouched zip entries byte-identical to base
                base_zip_path = os.path.join(self.base_dir, "meta", "metadata.zip")
                with zipfile.ZipFile(base_zip_path, "r") as base_z:
                    self.assertEqual(z.read("Constants.json"), base_z.read("Constants.json"))
                    self.assertEqual(z.read("Achievements.json"), base_z.read("Achievements.json"))
                    self.assertEqual(z.read("Localization-en.csv"), base_z.read("Localization-en.csv"))

            # Check _index.json
            with open(os.path.join(version_folder, "_index.json"), "r", encoding="utf-8") as f:
                index_data = json.load(f)

            fs_entry = next(e for e in index_data["tables"] if e["name"] == "FeaturedStores")
            expected_sha = hashlib.sha256(patched_content.encode("utf-8")).hexdigest().upper()
            self.assertEqual(fs_entry["sha256"], expected_sha)
            self.assertEqual(fs_entry["path"], f"FeaturedStores-{expected_sha}.json")

            # Check index top-level sha256 matches the new zip
            with open(zip_path, "rb") as f:
                new_zip_sha256 = hashlib.sha256(f.read()).hexdigest().upper()
            self.assertEqual(index_data["sha256"], new_zip_sha256)

            # Check DB rows
            v_row = self.store.q("SELECT * FROM patch_versions WHERE id=1").fetchone()
            self.assertEqual(v_row["status"], "active")
            self.assertEqual(v_row["min_build"], 2)
            self.assertEqual(v_row["note"], "Update sword price")
            self.assertEqual(v_row["created_by"], "testadmin")

            file_rows = self.store.q("SELECT * FROM patch_files WHERE version_id=1").fetchall()
            names = {r["name"] for r in file_rows}
            self.assertEqual(names, {"FeaturedStores.json", "metadata.zip", "_index.json"})

    def test_cumulative_publish_and_remove(self):
        """Cumulative publish keeps earlier tables; remove:true returns a table to base."""
        with patch("server.now", side_effect=self.fake_now):
            # Version 1: patch FeaturedStores
            fs_content = json.dumps([{"ItemId": "item_sword", "Price": 500}])
            self.store.patch_publish({
                "note": "v1",
                "files": [{"name": "FeaturedStores.json", "content": fs_content}]
            })

            # Version 2: patch Constants
            const_content = json.dumps({"MaxLevel": 99})
            self.store.patch_publish({
                "note": "v2",
                "files": [{"name": "Constants.json", "content": const_content}]
            })

            # Version 2 must contain BOTH FeaturedStores and Constants
            v2_files = {r["name"] for r in self.store.q("SELECT name FROM patch_files WHERE version_id=2").fetchall()}
            self.assertIn("FeaturedStores.json", v2_files)
            self.assertIn("Constants.json", v2_files)
            self.assertIn("metadata.zip", v2_files)
            self.assertIn("_index.json", v2_files)

            # In v2 zip, both are patched
            v2_zip_path = os.path.join(self.patches_dir, "2", "metadata.zip")
            with zipfile.ZipFile(v2_zip_path, "r") as z:
                self.assertEqual(z.read("FeaturedStores.json"), fs_content.encode("utf-8"))
                self.assertEqual(z.read("Constants.json"), const_content.encode("utf-8"))

            # Version 3: remove FeaturedStores
            self.store.patch_publish({
                "note": "v3 remove FeaturedStores",
                "files": [{"name": "FeaturedStores.json", "remove": True}]
            })

            v3_files = {r["name"] for r in self.store.q("SELECT name FROM patch_files WHERE version_id=3").fetchall()}
            self.assertNotIn("FeaturedStores.json", v3_files)
            self.assertIn("Constants.json", v3_files)

            v3_zip_path = os.path.join(self.patches_dir, "3", "metadata.zip")
            with zipfile.ZipFile(v3_zip_path, "r") as z:
                # Constants is still patched
                self.assertEqual(z.read("Constants.json"), const_content.encode("utf-8"))
                # FeaturedStores returned to base bytes
                with open(os.path.join(self.base_dir, "meta", "FeaturedStores.json"), "rb") as f:
                    base_fs = f.read()
                self.assertEqual(z.read("FeaturedStores.json"), base_fs)

            # Version 4: remove Constants (all removed -> no patch)
            self.store.patch_publish({
                "note": "v4 empty",
                "files": [{"name": "Constants.json", "remove": True}]
            })
            v4_files = self.store.q("SELECT name FROM patch_files WHERE version_id=4").fetchall()
            self.assertEqual(len(v4_files), 0)

            manifest = self.store.get_patch_manifest(2)
            self.assertEqual(manifest["version"], 4)
            self.assertEqual(manifest["files"], [])
            self.assertEqual(manifest["catalog_hash"], "")

    def test_catalog_patch_and_md5_hash(self):
        """Catalog patch gives md5 catalog_hash; catalog.json present only when patched."""
        with patch("server.now", side_effect=self.fake_now):
            # Publish catalog
            new_cat = [{"ItemId": "item_sword", "DisplayName": "Legendary Blade"}]
            new_cat_bytes = json.dumps(new_cat).encode("utf-8")
            expected_md5 = hashlib.md5(new_cat_bytes).hexdigest().lower()

            res = self.store.patch_publish({
                "note": "New catalog",
                "files": [{"name": "catalog.json", "content": json.dumps(new_cat)}]
            })
            self.assertEqual(res["version"], 1)

            # Verify manifest
            manifest = self.store.get_patch_manifest(2)
            self.assertEqual(manifest["version"], 1)
            self.assertEqual(manifest["catalog_hash"], expected_md5)
            self.assertTrue(any(f["name"] == "catalog.json" for f in manifest["files"]))

            # Verify file on disk
            cat_on_disk = os.path.join(self.patches_dir, "1", "catalog.json")
            self.assertTrue(os.path.isfile(cat_on_disk))

    def test_refusals(self):
        """Refusals for unknown table, Localization csv, bad JSON, too big."""
        with patch("server.now", side_effect=self.fake_now):
            # Unknown table
            with self.assertRaises(server.ApiError) as cm:
                self.store.patch_publish({
                    "files": [{"name": "NonExistentTable.json", "content": "{}"}]
                })
            self.assertEqual(cm.exception.status, 400)
            self.assertIn("unknown table", cm.exception.message)

            # Localization csv / json
            with self.assertRaises(server.ApiError) as cm:
                self.store.patch_publish({
                    "files": [{"name": "Localization-en.csv", "content": "hello"}]
                })
            self.assertEqual(cm.exception.status, 400)
            self.assertIn("localization", cm.exception.message)

            with self.assertRaises(server.ApiError) as cm:
                self.store.patch_publish({
                    "files": [{"name": "Localization-en.json", "content": "{}"}]
                })
            self.assertEqual(cm.exception.status, 400)

            # Bad JSON
            with self.assertRaises(server.ApiError) as cm:
                self.store.patch_publish({
                    "files": [{"name": "Constants.json", "content": '{"broken": '}]
                })
            self.assertEqual(cm.exception.status, 400)
            self.assertIn("JSON parse error", cm.exception.message)
            self.assertIn("column", cm.exception.message)

            # Too big file (> 8 MB)
            huge_content = " " * (8 * 1024 * 1024 + 10)
            with self.assertRaises(server.ApiError) as cm:
                self.store.patch_publish({
                    "files": [{"name": "Constants.json", "content": huge_content}]
                })
            self.assertEqual(cm.exception.status, 400)
            self.assertIn("8 MB", cm.exception.message)

            # Too many files (> 20)
            many_files = [{"name": "Constants.json", "content": "{}"} for _ in range(21)]
            with self.assertRaises(server.ApiError) as cm:
                self.store.patch_publish({"files": many_files})
            self.assertEqual(cm.exception.status, 400)

    def test_warnings_for_unknown_item_ids(self):
        """Warnings for catalog.json unknown ItemIds and table ItemIds not in active catalog."""
        with patch("server.now", side_effect=self.fake_now):
            # 1. Catalog warning: new id not in base catalog
            new_cat_data = [
                {"ItemId": "item_sword", "DisplayName": "Base Sword"},
                {"ItemId": "custom_item_999", "DisplayName": "Crash Item"},
            ]
            res = self.store.patch_publish({
                "note": "Cat with new ID",
                "files": [{"name": "catalog.json", "content": json.dumps(new_cat_data)}]
            })
            self.assertEqual(len(res["warnings"]), 1)
            self.assertIn("new ids are dropped or crash the game UI", res["warnings"][0])
            self.assertIn("custom_item_999", res["warnings"][0])

            # 2. Table warning: item not in active catalog
            bad_table_data = [
                {"ItemId": "item_sword", "Price": 10},
                {"ItemId": "item_ghost_weapon", "Price": 100},
                {"Id": "item_alien_armor", "Price": 200},
            ]
            res2 = self.store.patch_publish({
                "note": "Table with bad IDs",
                "files": [{"name": "FeaturedStores.json", "content": json.dumps(bad_table_data)}]
            })
            self.assertEqual(len(res2["warnings"]), 2)
            self.assertTrue(any("item_ghost_weapon" in w for w in res2["warnings"]))
            self.assertTrue(any("item_alien_armor" in w for w in res2["warnings"]))

    def test_manifest_by_build(self):
        """Manifest by build (min_build gate, missing build = 0)."""
        with patch("server.now", side_effect=self.fake_now):
            # No version active yet
            m0 = self.store.get_patch_manifest()
            self.assertEqual(m0["version"], 0)
            self.assertEqual(m0["files"], [])

            # Publish version with min_build = 3
            self.store.patch_publish({
                "note": "v1",
                "min_build": 3,
                "files": [{"name": "Constants.json", "content": '{"MaxLevel": 60}'}]
            })

            # Build 0 (or missing) -> rejected by min_build (returns version 0)
            self.assertEqual(self.store.get_patch_manifest(None)["version"], 0)
            self.assertEqual(self.store.get_patch_manifest("0")["version"], 0)
            self.assertEqual(self.store.get_patch_manifest("2")["version"], 0)

            # Build >= 3 -> returns version 1
            m3 = self.store.get_patch_manifest("3")
            self.assertEqual(m3["version"], 1)
            self.assertGreater(len(m3["files"]), 0)

            m5 = self.store.get_patch_manifest(5)
            self.assertEqual(m5["version"], 1)

    def test_activate_and_disable(self):
        """Activate older version and disable all patches."""
        with patch("server.now", side_effect=self.fake_now):
            self.store.patch_publish({
                "note": "v1",
                "files": [{"name": "Constants.json", "content": '{"MaxLevel": 60}'}]
            })
            self.store.patch_publish({
                "note": "v2",
                "files": [{"name": "Constants.json", "content": '{"MaxLevel": 70}'}]
            })

            # v2 is active
            self.assertEqual(self.store.get_patch_manifest(2)["version"], 2)

            # Activate v1
            act_res = self.store.patch_activate(1, admin="adminA")
            self.assertTrue(act_res["ok"])
            self.assertEqual(act_res["active_version"], 1)
            self.assertEqual(self.store.get_patch_manifest(2)["version"], 1)

            # Check admin_log
            log_row = self.store.q("SELECT * FROM admin_log WHERE action='patch_activate'").fetchone()
            self.assertEqual(log_row["target"], "1")
            self.assertEqual(log_row["admin"], "adminA")

            # Disable all
            dis_res = self.store.patch_disable(admin="adminB")
            self.assertTrue(dis_res["ok"])
            self.assertEqual(self.store.get_patch_manifest(2)["version"], 0)

            dis_log = self.store.q("SELECT * FROM admin_log WHERE action='patch_disable'").fetchone()
            self.assertEqual(dis_log["target"], "all")
            self.assertEqual(dis_log["admin"], "adminB")

    def test_base_folder_missing(self):
        """Base folder missing -> 503 error on patch actions, rest of server works."""
        # Point store to a non-existent base folder
        bad_store = Store(os.path.join(self.tmp_dir, "bad.db"), patch_base=os.path.join(self.tmp_dir, "missing_base"))
        try:
            with self.assertRaises(server.ApiError) as cm:
                bad_store.patch_publish({"files": [{"name": "Constants.json", "content": "{}"}]})
            self.assertEqual(cm.exception.status, 503)
            self.assertEqual(cm.exception.message, "patch_base_missing")

            with self.assertRaises(server.ApiError) as cm:
                bad_store.patch_activate(1)
            self.assertEqual(cm.exception.status, 503)

            with self.assertRaises(server.ApiError) as cm:
                bad_store.patch_disable()
            self.assertEqual(cm.exception.status, 503)

            with self.assertRaises(server.ApiError) as cm:
                bad_store.get_patches_list()
            self.assertEqual(cm.exception.status, 503)

            with self.assertRaises(server.ApiError) as cm:
                bad_store.get_patch_table("Constants.json")
            self.assertEqual(cm.exception.status, 503)

            # Manifest returns version 0 and empty files
            m = bad_store.get_patch_manifest()
            self.assertEqual(m["version"], 0)
            self.assertEqual(m["files"], [])

            # Normal server methods still work without breaking
            health_news = bad_store.get_news_v2()
            self.assertIn("messages", health_news)
        finally:
            bad_store.db.close()


class TestPatchesHttp(unittest.TestCase):
    def setUp(self):
        self.tmp_dir = tempfile.mkdtemp()
        self.base_dir = os.path.join(self.tmp_dir, "patch_base")
        create_synthetic_base(self.base_dir)

        self.patches_dir = os.path.join(self.tmp_dir, "patches")
        self.db_path = os.path.join(self.tmp_dir, "test_http.db")
        self.store = Store(self.db_path, patch_base=self.base_dir, patches_dir=self.patches_dir)
        self.now_ts = [1000000.0]

        # HTTP Server on random port
        handler = make_handler(self.store, trust_proxy=False, admin_remote=False)
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self.server_thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.server_thread.start()
        self.port = self.server.server_address[1]
        self.conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)

    def tearDown(self):
        self.conn.close()
        self.server.shutdown()
        self.server.server_close()
        self.store.db.close()
        shutil.rmtree(self.tmp_dir, ignore_errors=True)

    def fake_now(self):
        return self.now_ts[0]

    def test_file_endpoint_serves_bytes_and_grace_period(self):
        """GET /v2/patch/file serves raw bytes + X-Sha256, 404s bad names/versions, and respects 24h grace period."""
        with patch("server.now", side_effect=self.fake_now):
            # Version 1 published at t = 1000000
            content_v1 = json.dumps({"MaxLevel": 55})
            self.store.patch_publish({
                "note": "v1",
                "files": [{"name": "Constants.json", "content": content_v1}]
            })

            # Check downloading Constants.json for v1
            self.conn.request("GET", "/v2/patch/file?v=1&name=Constants.json")
            resp = self.conn.getresponse()
            data = resp.read()
            self.assertEqual(resp.status, 200)
            self.assertEqual(resp.getheader("Content-Type"), "application/octet-stream")
            self.assertEqual(resp.getheader("Content-Length"), str(len(content_v1.encode("utf-8"))))
            v1_sha = hashlib.sha256(content_v1.encode("utf-8")).hexdigest().upper()
            self.assertEqual(resp.getheader("X-Sha256"), v1_sha)
            self.assertEqual(data, content_v1.encode("utf-8"))

            # 404 on unpatched/forbidden name
            self.conn.request("GET", "/v2/patch/file?v=1&name=Secret.json")
            r_unp = self.conn.getresponse()
            self.assertEqual(r_unp.status, 404)
            r_unp.read()

            # 404 on directory traversal attempt
            self.conn.request("GET", "/v2/patch/file?v=1&name=../../secret.key")
            r_trav = self.conn.getresponse()
            self.assertEqual(r_trav.status, 404)
            r_trav.read()

            # Version 2 published at t = 1001000 (1000s later)
            self.now_ts[0] = 1001000.0
            content_v2 = json.dumps({"MaxLevel": 77})
            self.store.patch_publish({
                "note": "v2",
                "files": [{"name": "Constants.json", "content": content_v2}]
            })

            # v1 is now 'old'.
            # Test within 24h grace: at t = 1001000 + 3600 (1 hour after v2 published)
            self.now_ts[0] = 1001000.0 + 3600.0
            self.conn.request("GET", "/v2/patch/file?v=1&name=Constants.json")
            resp_grace = self.conn.getresponse()
            self.assertEqual(resp_grace.status, 200)
            self.assertEqual(resp_grace.read(), content_v1.encode("utf-8"))

            # Test after 24h grace: at t = 1001000 + 86401 (24h + 1s after v2 published)
            self.now_ts[0] = 1001000.0 + 86401.0
            self.conn.request("GET", "/v2/patch/file?v=1&name=Constants.json")
            resp_expired = self.conn.getresponse()
            self.assertEqual(resp_expired.status, 404)
            resp_expired.read()

            # Active version (v2) still serves fine at this time
            self.conn.request("GET", "/v2/patch/file?v=2&name=Constants.json")
            resp_v2 = self.conn.getresponse()
            self.assertEqual(resp_v2.status, 200)
            self.assertEqual(resp_v2.read(), content_v2.encode("utf-8"))

    def test_admin_api_endpoints_auth_and_audit(self):
        """Admin endpoints require X-Admin: 1 and record admin_log entries."""
        with patch("server.now", side_effect=self.fake_now):
            # 1. POST without X-Admin: 1 -> 403 Forbidden
            self.conn.request("POST", "/admin/api/patch/publish", b"{}", headers={"Content-Type": "application/json"})
            r_noadmin = self.conn.getresponse()
            self.assertEqual(r_noadmin.status, 403)
            r_noadmin.read()

            # 2. POST with X-Admin: 1 -> Success
            payload = json.dumps({
                "note": "Auth test publish",
                "files": [{"name": "Constants.json", "content": '{"MaxLevel": 88}'}]
            }).encode("utf-8")
            self.conn.request("POST", "/admin/api/patch/publish", payload, headers={
                "Content-Type": "application/json",
                "X-Admin": "1"
            })
            resp = self.conn.getresponse()
            self.assertEqual(resp.status, 200)
            data = json.loads(resp.read().decode("utf-8"))
            self.assertEqual(data["version"], 1)

            # Check admin_log
            log_row = self.store.q("SELECT * FROM admin_log WHERE action='patch_publish'").fetchone()
            self.assertIsNotNone(log_row)
            self.assertEqual(log_row["target"], "1")

            # 3. GET /admin/api/patches
            self.conn.request("GET", "/admin/api/patches")
            resp_list = self.conn.getresponse()
            self.assertEqual(resp_list.status, 200)
            list_data = json.loads(resp_list.read().decode("utf-8"))
            self.assertEqual(len(list_data["versions"]), 1)
            self.assertEqual(list_data["versions"][0]["note"], "Auth test publish")
            self.assertIn("FeaturedStores", list_data["base_tables"])

            # 4. GET /admin/api/patch/table
            self.conn.request("GET", "/admin/api/patch/table?name=Constants.json&source=active")
            resp_tbl = self.conn.getresponse()
            self.assertEqual(resp_tbl.status, 200)
            self.assertEqual(resp_tbl.getheader("Content-Disposition"), 'attachment; filename="Constants.json"')
            self.assertIn(b"88", resp_tbl.read())

    def test_http_manifest_and_build(self):
        """GET /v2/patch/manifest over HTTP with ?build=N and X-Client-Build header."""
        with patch("server.now", side_effect=self.fake_now):
            self.store.patch_publish({
                "note": "v1",
                "min_build": 3,
                "files": [{"name": "Constants.json", "content": '{"MaxLevel": 90}'}]
            })

            # Without build -> version 0
            self.conn.request("GET", "/v2/patch/manifest")
            r = self.conn.getresponse()
            self.assertEqual(r.status, 200)
            m = json.loads(r.read().decode("utf-8"))
            self.assertEqual(m["version"], 0)

            # With build=2 -> version 0
            self.conn.request("GET", "/v2/patch/manifest?build=2")
            r = self.conn.getresponse()
            self.assertEqual(r.status, 200)
            m = json.loads(r.read().decode("utf-8"))
            self.assertEqual(m["version"], 0)

            # With build=3 -> version 1
            self.conn.request("GET", "/v2/patch/manifest?build=3")
            r = self.conn.getresponse()
            self.assertEqual(r.status, 200)
            m = json.loads(r.read().decode("utf-8"))
            self.assertEqual(m["version"], 1)
            self.assertGreater(len(m["files"]), 0)

            # With header X-Client-Build: 4 -> version 1
            self.conn.request("GET", "/v2/patch/manifest", headers={"X-Client-Build": "4"})
            r = self.conn.getresponse()
            self.assertEqual(r.status, 200)
            m = json.loads(r.read().decode("utf-8"))
            self.assertEqual(m["version"], 1)

    def test_http_large_publish_body(self):
        """Publishing a payload > 1.2 MB is allowed by MAX_PATCH_BODY limit."""
        with patch("server.now", side_effect=self.fake_now):
            # 1.5 MB JSON string
            big_str = "A" * (1_500_000)
            big_json = json.dumps({"MaxLevel": 50, "Padding": big_str})
            payload = json.dumps({
                "note": "Big patch",
                "files": [{"name": "Constants.json", "content": big_json}]
            }).encode("utf-8")
            self.assertGreater(len(payload), 1_200_000)

            self.conn.request("POST", "/admin/api/patch/publish", payload, headers={
                "Content-Type": "application/json",
                "X-Admin": "1"
            })
            resp = self.conn.getresponse()
            self.assertEqual(resp.status, 200)
            data = json.loads(resp.read().decode("utf-8"))
            self.assertEqual(data["version"], 1)

    def test_http_activate_and_disable(self):
        """POST /admin/api/patch/activate and disable over HTTP."""
        with patch("server.now", side_effect=self.fake_now):
            self.store.patch_publish({"note": "v1", "files": [{"name": "Constants.json", "content": '{"v":1}'}]})
            self.store.patch_publish({"note": "v2", "files": [{"name": "Constants.json", "content": '{"v":2}'}]})

            # Activate v1
            body = json.dumps({"version_id": 1}).encode("utf-8")
            self.conn.request("POST", "/admin/api/patch/activate", body, headers={"Content-Type": "application/json", "X-Admin": "1"})
            r = self.conn.getresponse()
            self.assertEqual(r.status, 200)
            self.assertEqual(json.loads(r.read().decode("utf-8"))["active_version"], 1)

            # Disable all
            self.conn.request("POST", "/admin/api/patch/disable", b"{}", headers={"Content-Type": "application/json", "X-Admin": "1"})
            r = self.conn.getresponse()
            self.assertEqual(r.status, 200)
            self.assertTrue(json.loads(r.read().decode("utf-8"))["ok"])

    def test_table_counts_includes_patches(self):
        """get_table_counts includes patch_versions and patch_files."""
        self.store.patch_publish({"note": "v1", "files": [{"name": "Constants.json", "content": '{"v":1}'}]})
        counts = self.store.get_table_counts()
        self.assertIn("patch_versions", counts)
        self.assertIn("patch_files", counts)
        self.assertEqual(counts["patch_versions"], 1)
        self.assertGreater(counts["patch_files"], 0)

    def test_admin_page_node_check(self):
        """Admin page script passes node --check when node is on PATH (it is dev-only)."""
        import shutil, subprocess, re

        if not shutil.which("node"):
            raise unittest.SkipTest("node not on PATH")
        script_pattern = re.compile(r"<script>(.*?)</script>", re.DOTALL)
        match = script_pattern.search(server.ADMIN_HTML)
        self.assertIsNotNone(match, "ADMIN_HTML does not contain <script>")
        js_code = match.group(1)

        tmp_js = os.path.join(self.tmp_dir, "admin_check.js")
        with open(tmp_js, "w", encoding="utf-8") as f:
            f.write(js_code)

        res = subprocess.run(["node", "--check", tmp_js], capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, f"node --check failed: {res.stderr}")



if __name__ == "__main__":
    unittest.main()
