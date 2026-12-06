"""Data patches management for TekkenOffline server.

Handles storage, validation, zip/index generation, publishing, revert,
and public serving of game data patches.
"""
import hashlib
import json
import os
import shutil
import sys
import zipfile

MAX_FILE_BYTES = 8 * 1024 * 1024  # 8 MB per file
MAX_FILES_COUNT = 20
MAX_NOTE_LEN = 200


def get_now():
    # When server.py runs as a script its module is __main__, not "server".
    for module_name in ("server", "__main__"):
        srv = sys.modules.get(module_name)
        if srv is not None and hasattr(srv, "now"):
            return srv.now()
    import time
    return time.time()


def get_api_error_class():
    # When server.py runs as a script its module is __main__, not "server".
    # Without this, ApiError raised here is not the one the HTTP layer catches
    # and patch_base_missing/invalid input turn into HTTP 500 instead of 503/400.
    for module_name in ("server", "__main__"):
        srv = sys.modules.get(module_name)
        if srv is not None and hasattr(srv, "ApiError"):
            return srv.ApiError
    class FallbackApiError(Exception):
        def __init__(self, status, message, keep=False):
            super().__init__(message)
            self.status = status
            self.message = message
            self.keep = keep
    return FallbackApiError


class RawResponse:
    def __init__(self, data, content_type="application/octet-stream", headers=None, status=200):
        if isinstance(data, str):
            data = data.encode("utf-8")
        self.data = data
        self.content_type = content_type
        self.headers = headers or {}
        self.status = status

    def send(self, handler):
        handler.send_response(self.status)
        handler.send_header("Content-Type", self.content_type)
        handler.send_header("Content-Length", str(len(self.data)))
        for k, v in self.headers.items():
            handler.send_header(k, str(v))
        handler.end_headers()
        handler.wfile.write(self.data)


class StreamFileResponse:
    def __init__(self, filepath, content_type="application/octet-stream", headers=None, status=200):
        self.filepath = filepath
        self.content_type = content_type
        self.headers = headers or {}
        self.status = status

    def send(self, handler):
        size = os.path.getsize(self.filepath)
        handler.send_response(self.status)
        handler.send_header("Content-Type", self.content_type)
        handler.send_header("Content-Length", str(size))
        for k, v in self.headers.items():
            handler.send_header(k, str(v))
        handler.end_headers()
        with open(self.filepath, "rb") as f:
            shutil.copyfileobj(f, handler.wfile, length=64 * 1024)


class PatchManager:
    def __init__(self, store, patch_base=None, patches_dir=None):
        self.store = store
        db_path = getattr(store, "db_path", None)
        if db_path and db_path != ":memory:":
            db_dir = os.path.dirname(os.path.abspath(db_path))
        else:
            db_dir = os.path.dirname(os.path.abspath(__file__))

        if patch_base:
            self.patch_base = os.path.abspath(patch_base)
        else:
            self.patch_base = os.path.join(db_dir, "patch_base")

        if patches_dir:
            self.patches_dir = os.path.abspath(patches_dir)
        else:
            self.patches_dir = os.path.join(db_dir, "patches")

        os.makedirs(self.patches_dir, exist_ok=True)
        self.init_schema()

    def init_schema(self):
        self.store.q("""
            CREATE TABLE IF NOT EXISTS patch_versions (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                note TEXT,
                created_at REAL NOT NULL,
                created_by TEXT NOT NULL,
                min_build INTEGER NOT NULL DEFAULT 2,
                status TEXT NOT NULL
            )
        """)
        self.store.q("""
            CREATE UNIQUE INDEX IF NOT EXISTS idx_patch_versions_active ON patch_versions(status) WHERE status = 'active'
        """)
        self.store.q("""
            CREATE TABLE IF NOT EXISTS patch_files (
                version_id INTEGER NOT NULL,
                name TEXT NOT NULL,
                sha256 TEXT NOT NULL,
                size INTEGER NOT NULL,
                PRIMARY KEY (version_id, name)
            )
        """)

    def has_patch_base(self):
        if not self.patch_base or not os.path.isdir(self.patch_base):
            return False
        meta_dir = os.path.join(self.patch_base, "meta")
        if not os.path.isdir(meta_dir):
            return False
        index_file = os.path.join(meta_dir, "_index.json")
        zip_file = os.path.join(meta_dir, "metadata.zip")
        cat_file = os.path.join(self.patch_base, "catalog.json")
        return os.path.isfile(index_file) and os.path.isfile(zip_file) and os.path.isfile(cat_file)

    def require_patch_base(self):
        if not self.has_patch_base():
            ApiError = get_api_error_class()
            raise ApiError(503, "patch_base_missing")

    def get_base_index(self):
        self.require_patch_base()
        index_file = os.path.join(self.patch_base, "meta", "_index.json")
        with open(index_file, "r", encoding="utf-8") as f:
            return json.load(f)

    def get_valid_table_names(self):
        index_data = self.get_base_index()
        tables = index_data.get("tables", [])
        return {
            t["name"]
            for t in tables
            if isinstance(t, dict) and t.get("path", "").endswith(".json") and not t.get("name", "").startswith("Localization-")
        }

    def get_base_tables_list(self):
        if not self.has_patch_base():
            return []
        try:
            return sorted(list(self.get_valid_table_names()))
        except Exception:
            return []

    def load_base_catalog_item_ids(self):
        self.require_patch_base()
        cat_file = os.path.join(self.patch_base, "catalog.json")
        if not os.path.isfile(cat_file):
            return set()
        with open(cat_file, "r", encoding="utf-8") as f:
            data = json.load(f)
        return self._extract_catalog_item_ids(data)

    @staticmethod
    def _extract_catalog_item_ids(data):
        item_ids = set()
        items_list = data
        if isinstance(data, dict):
            items_list = data.get("Catalog") or data.get("items") or data.get("Items") or []
        if isinstance(items_list, list):
            for elem in items_list:
                if isinstance(elem, dict):
                    iid = elem.get("ItemId")
                    if iid and isinstance(iid, str):
                        item_ids.add(iid)
        return item_ids

    def publish(self, body, admin="local"):
        self.require_patch_base()
        ApiError = get_api_error_class()

        if not isinstance(body, dict):
            raise ApiError(400, "invalid body")

        note = body.get("note", "")
        if note is None:
            note = ""
        if not isinstance(note, str):
            note = str(note)
        if len(note) > MAX_NOTE_LEN:
            raise ApiError(400, f"note too long (max {MAX_NOTE_LEN} chars)")

        raw_min_build = body.get("min_build", 2)
        if raw_min_build is None:
            min_build = 2
        else:
            try:
                min_build = int(raw_min_build)
                if min_build < 0:
                    raise ValueError
            except (ValueError, TypeError):
                raise ApiError(400, "invalid min_build")

        files = body.get("files")
        if files is None or not isinstance(files, list):
            raise ApiError(400, "files must be a list")
        if len(files) > MAX_FILES_COUNT:
            raise ApiError(400, f"too many files (max {MAX_FILES_COUNT})")

        valid_tables = self.get_valid_table_names()

        # Validate each file in request
        validated_files = []
        for item in files:
            if not isinstance(item, dict):
                raise ApiError(400, "invalid file item")
            name = item.get("name")
            if not name or not isinstance(name, str):
                raise ApiError(400, "missing file name")

            if name.startswith("Localization-") or name.endswith(".csv"):
                raise ApiError(400, "localization tables cannot be patched")

            if name != "catalog.json":
                if not name.endswith(".json") or name[:-5] not in valid_tables:
                    raise ApiError(400, f"unknown table: {name}")

            is_remove = bool(item.get("remove"))
            if is_remove:
                validated_files.append({"name": name, "remove": True})
            else:
                content = item.get("content")
                if content is None or not isinstance(content, str):
                    raise ApiError(400, f"missing content for {name}")
                content_bytes = content.encode("utf-8")
                if len(content_bytes) > MAX_FILE_BYTES:
                    raise ApiError(400, f"file {name} exceeds max size 8 MB")

                try:
                    parsed_json = json.loads(content)
                except json.JSONDecodeError as e:
                    raise ApiError(400, f"JSON parse error in {name} at line {e.lineno} column {e.colno} (char {e.pos})")

                validated_files.append({
                    "name": name,
                    "remove": False,
                    "content": content,
                    "content_bytes": content_bytes,
                    "parsed": parsed_json,
                })

        # Cumulative publish: start with files from current active version
        active_row = self.store.q("SELECT id FROM patch_versions WHERE status='active'").fetchone()
        patched_source_files = {}  # name -> bytes

        if active_row:
            active_id = active_row["id"]
            file_rows = self.store.q(
                "SELECT name FROM patch_files WHERE version_id=?", (active_id,)
            ).fetchall()
            for fr in file_rows:
                fname = fr["name"]
                if fname in ("metadata.zip", "_index.json"):
                    continue
                fpath = os.path.join(self.patches_dir, str(active_id), fname)
                if os.path.isfile(fpath):
                    with open(fpath, "rb") as f:
                        patched_source_files[fname] = f.read()

        # Apply new uploads
        for vf in validated_files:
            fname = vf["name"]
            if vf["remove"]:
                patched_source_files.pop(fname, None)
            else:
                patched_source_files[fname] = vf["content_bytes"]

        # Warnings generation
        warnings = []
        base_cat_ids = self.load_base_catalog_item_ids()

        # Determine active catalog for table checks
        if "catalog.json" in patched_source_files:
            try:
                active_cat_data = json.loads(patched_source_files["catalog.json"].decode("utf-8"))
                active_cat_ids = self._extract_catalog_item_ids(active_cat_data)
            except Exception:
                active_cat_ids = base_cat_ids
        else:
            active_cat_ids = base_cat_ids

        # 1. Warnings for catalog.json: up to 20 ItemId values not in base catalog
        cat_file = next((f for f in validated_files if f["name"] == "catalog.json" and not f["remove"]), None)
        if cat_file:
            uploaded_cat_ids = self._extract_catalog_item_ids(cat_file["parsed"])
            new_ids = []
            for iid in uploaded_cat_ids:
                if iid not in base_cat_ids:
                    new_ids.append(iid)
                    if len(new_ids) >= 20:
                        break
            for iid in new_ids:
                warnings.append(f"catalog.json: new ids are dropped or crash the game UI: {iid}")

        # 2. Warnings for tables: list ItemId-like string values ("ItemId", "itemId", "Id") not in active catalog
        for vf in validated_files:
            if vf["name"] == "catalog.json" or vf["remove"]:
                continue
            table_name = vf["name"]
            parsed_data = vf["parsed"]
            unknown_ids = []

            def find_unknown_ids(obj):
                if len(unknown_ids) >= 20:
                    return
                if isinstance(obj, dict):
                    for k in ("ItemId", "itemId", "Id"):
                        if k in obj:
                            val = obj[k]
                            if isinstance(val, str) and val.strip() and val not in active_cat_ids and val not in unknown_ids:
                                unknown_ids.append(val)
                                if len(unknown_ids) >= 20:
                                    return
                    for v in obj.values():
                        find_unknown_ids(v)
                elif isinstance(obj, list):
                    for elem in obj:
                        find_unknown_ids(elem)

            find_unknown_ids(parsed_data)
            for uid in unknown_ids:
                warnings.append(f"{table_name}: ItemId '{uid}' not in active catalog")

        # Create new version in DB (initially 'old')
        t_now = get_now()
        admin_str = str(admin or "local")
        cur = self.store.q(
            "INSERT INTO patch_versions (note, created_at, created_by, min_build, status) VALUES (?, ?, ?, ?, 'old')",
            (note, t_now, admin_str, min_build),
        )
        version_id = cur.lastrowid

        published_files = []

        if patched_source_files:
            # Build files in a temporary folder first
            temp_dir = os.path.join(self.patches_dir, f"{version_id}.tmp")
            if os.path.exists(temp_dir):
                shutil.rmtree(temp_dir)
            os.makedirs(temp_dir, exist_ok=True)

            try:
                # 1. Write patched tables & catalog
                patched_tables = {}
                for fname, fbytes in patched_source_files.items():
                    dest_path = os.path.join(temp_dir, fname)
                    with open(dest_path, "wb") as f:
                        f.write(fbytes)
                    if fname != "catalog.json":
                        patched_tables[fname] = fbytes

                # 2. Build metadata.zip
                base_zip_path = os.path.join(self.patch_base, "meta", "metadata.zip")
                new_zip_path = os.path.join(temp_dir, "metadata.zip")
                with zipfile.ZipFile(base_zip_path, "r") as zin, \
                     zipfile.ZipFile(new_zip_path, "w", compression=zipfile.ZIP_DEFLATED) as zout:
                    for info in zin.infolist():
                        if info.filename in patched_tables:
                            p_bytes = patched_tables[info.filename]
                            p_info = zipfile.ZipInfo(filename=info.filename, date_time=info.date_time)
                            p_info.compress_type = zipfile.ZIP_DEFLATED
                            p_info.external_attr = info.external_attr
                            zout.writestr(p_info, p_bytes)
                        else:
                            raw = zin.read(info.filename)
                            raw_info = zipfile.ZipInfo(filename=info.filename, date_time=info.date_time)
                            raw_info.compress_type = info.compress_type
                            raw_info.external_attr = info.external_attr
                            zout.writestr(raw_info, raw)

                with open(new_zip_path, "rb") as f:
                    zip_sha256 = hashlib.sha256(f.read()).hexdigest().upper()

                # 3. Build _index.json
                base_index_data = self.get_base_index()
                new_tables = []
                for entry in base_index_data.get("tables", []):
                    t_name = entry.get("name")
                    t_filename = f"{t_name}.json"
                    if t_filename in patched_tables:
                        t_bytes = patched_tables[t_filename]
                        t_hash = hashlib.sha256(t_bytes).hexdigest().upper()
                        new_tables.append({
                            "sha256": t_hash,
                            "path": f"{t_name}-{t_hash}.json",
                            "name": t_name
                        })
                    else:
                        new_tables.append({
                            "sha256": entry["sha256"],
                            "path": entry["path"],
                            "name": entry["name"]
                        })

                new_index_data = {
                    "tables": new_tables,
                    "sha256": zip_sha256
                }
                new_index_bytes = json.dumps(new_index_data, separators=(',', ':')).encode("utf-8")
                with open(os.path.join(temp_dir, "_index.json"), "wb") as f:
                    f.write(new_index_bytes)

                # Rename temp_dir to patches/<id>
                target_dir = os.path.join(self.patches_dir, str(version_id))
                if os.path.exists(target_dir):
                    shutil.rmtree(target_dir)
                os.replace(temp_dir, target_dir)

            except Exception:
                if os.path.exists(temp_dir):
                    shutil.rmtree(temp_dir, ignore_errors=True)
                raise

            # Insert patch_files
            for fname in os.listdir(target_dir):
                fpath = os.path.join(target_dir, fname)
                if os.path.isfile(fpath):
                    with open(fpath, "rb") as f:
                        fcontent = f.read()
                    f_sha256 = hashlib.sha256(fcontent).hexdigest().upper()
                    f_size = len(fcontent)
                    self.store.q(
                        "INSERT INTO patch_files (version_id, name, sha256, size) VALUES (?, ?, ?, ?)",
                        (version_id, fname, f_sha256, f_size),
                    )
                    published_files.append({"name": fname, "sha256": f_sha256, "size": f_size})

        else:
            # Everything removed -> no-patch version
            target_dir = os.path.join(self.patches_dir, str(version_id))
            os.makedirs(target_dir, exist_ok=True)

        # Update statuses in one transaction
        self.store.q("UPDATE patch_versions SET status='old' WHERE status='active' AND id != ?", (version_id,))
        self.store.q("UPDATE patch_versions SET status='active' WHERE id=?", (version_id,))

        self.store.admin_log("patch_publish", str(version_id), {
            "note": note,
            "min_build": min_build,
            "files": [f["name"] for f in published_files]
        }, admin=admin_str)

        return {
            "ok": True,
            "version": version_id,
            "warnings": warnings,
            "files": published_files,
        }

    def activate(self, version_id_or_dict, admin="local"):
        self.require_patch_base()
        ApiError = get_api_error_class()
        raw_id = version_id_or_dict.get("version_id") if isinstance(version_id_or_dict, dict) else version_id_or_dict
        try:
            vid = int(raw_id)
        except (ValueError, TypeError):
            raise ApiError(400, "invalid version_id")

        row = self.store.q("SELECT id, status FROM patch_versions WHERE id=?", (vid,)).fetchone()
        if not row:
            raise ApiError(404, "version not found")

        self.store.q("UPDATE patch_versions SET status='old' WHERE status='active'")
        self.store.q("UPDATE patch_versions SET status='active' WHERE id=?", (vid,))

        self.store.admin_log("patch_activate", str(vid), {"version_id": vid}, admin=str(admin or "local"))
        return {"ok": True, "active_version": vid}

    def disable(self, admin="local"):
        self.require_patch_base()
        self.store.q("UPDATE patch_versions SET status='old' WHERE status='active'")
        self.store.admin_log("patch_disable", "all", None, admin=str(admin or "local"))
        return {"ok": True}

    def get_manifest(self, raw_build=None):
        try:
            build = int(raw_build)
            if build < 0:
                build = 0
        except (ValueError, TypeError):
            build = 0

        if not self.has_patch_base():
            return {"version": 0, "files": [], "catalog_hash": ""}

        active_row = self.store.q("SELECT id, min_build FROM patch_versions WHERE status='active'").fetchone()
        if not active_row:
            return {"version": 0, "files": [], "catalog_hash": ""}

        if build < active_row["min_build"]:
            return {"version": 0, "files": [], "catalog_hash": ""}

        version_id = active_row["id"]
        rows = self.store.q(
            "SELECT name, sha256, size FROM patch_files WHERE version_id=? ORDER BY name",
            (version_id,),
        ).fetchall()

        files = [{"name": r["name"], "sha256": r["sha256"], "size": r["size"]} for r in rows]

        catalog_hash = ""
        if any(r["name"] == "catalog.json" for r in rows):
            cat_path = os.path.join(self.patches_dir, str(version_id), "catalog.json")
            if os.path.isfile(cat_path):
                with open(cat_path, "rb") as f:
                    catalog_hash = hashlib.md5(f.read()).hexdigest().lower()

        return {
            "version": version_id,
            "files": files,
            "catalog_hash": catalog_hash,
        }

    def is_file_download_allowed(self, version_id, name):
        if not self.has_patch_base():
            ApiError = get_api_error_class()
            raise ApiError(503, "patch_base_missing")

        if not name or "/" in name or "\\" in name or ".." in name:
            return None

        try:
            vid = int(version_id)
        except (ValueError, TypeError):
            return None

        file_row = self.store.q(
            "SELECT sha256, size FROM patch_files WHERE version_id=? AND name=?",
            (vid, name),
        ).fetchone()
        if not file_row:
            return None

        ver_row = self.store.q(
            "SELECT status, created_at FROM patch_versions WHERE id=?",
            (vid,),
        ).fetchone()
        if not ver_row:
            return None

        t_now = get_now()
        if ver_row["status"] == "active":
            allowed = True
        else:
            # Active in last 24h check
            # Find the latest activation time for this version
            t_act_row = self.store.q(
                "SELECT at FROM admin_log WHERE action IN ('patch_publish', 'patch_activate') AND target=? ORDER BY at DESC LIMIT 1",
                (str(vid),),
            ).fetchone()
            t_active = t_act_row["at"] if t_act_row else ver_row["created_at"]

            # Find first deactivation event after t_active
            t_deact_row = self.store.q(
                "SELECT at FROM admin_log WHERE action IN ('patch_publish', 'patch_activate', 'patch_disable') AND at >= ? AND (action = 'patch_disable' OR target != ?) ORDER BY at ASC LIMIT 1",
                (t_active, str(vid)),
            ).fetchone()

            if not t_deact_row:
                allowed = True
            else:
                deact_at = t_deact_row["at"]
                allowed = (t_now - deact_at) <= 24 * 3600

        if not allowed:
            return None

        file_path = os.path.join(self.patches_dir, str(vid), name)
        if not os.path.isfile(file_path):
            return None

        return {
            "path": file_path,
            "sha256": file_row["sha256"],
            "size": file_row["size"],
        }

    def get_patches_list(self):
        self.require_patch_base()
        rows = self.store.q(
            "SELECT id, note, created_at, created_by, min_build, status FROM patch_versions ORDER BY id DESC"
        ).fetchall()

        versions = []
        for r in rows:
            files = self.store.q(
                "SELECT name, sha256, size FROM patch_files WHERE version_id=? ORDER BY name",
                (r["id"],),
            ).fetchall()
            versions.append({
                "id": r["id"],
                "note": r["note"] or "",
                "created_at": r["created_at"],
                "created_by": r["created_by"],
                "min_build": r["min_build"],
                "status": r["status"],
                "files": [{"name": f["name"], "sha256": f["sha256"], "size": f["size"]} for f in files],
            })

        return {
            "ok": True,
            "versions": versions,
            "base_tables": self.get_base_tables_list(),
        }

    def get_table(self, name, source="base"):
        self.require_patch_base()
        ApiError = get_api_error_class()

        if not name or "/" in name or "\\" in name or ".." in name:
            raise ApiError(400, "invalid table name")

        if name.startswith("Localization-") or name.endswith(".csv"):
            raise ApiError(400, "localization tables cannot be patched")

        if name != "catalog.json":
            if not name.endswith(".json") or name[:-5] not in self.get_valid_table_names():
                raise ApiError(404, "table not found")

        if source == "active":
            active_row = self.store.q("SELECT id FROM patch_versions WHERE status='active'").fetchone()
            if active_row:
                active_id = active_row["id"]
                active_fpath = os.path.join(self.patches_dir, str(active_id), name)
                if os.path.isfile(active_fpath):
                    with open(active_fpath, "rb") as f:
                        return f.read()

        # Fallback to base
        if name == "catalog.json":
            base_path = os.path.join(self.patch_base, "catalog.json")
        else:
            base_path = os.path.join(self.patch_base, "meta", name)

        if os.path.isfile(base_path):
            with open(base_path, "rb") as f:
                return f.read()

        # If meta/<Table>.json is not directly on disk, try metadata.zip
        zip_path = os.path.join(self.patch_base, "meta", "metadata.zip")
        if os.path.isfile(zip_path):
            with zipfile.ZipFile(zip_path, "r") as z:
                if name in z.namelist():
                    return z.read(name)

        raise ApiError(404, "table not found in base")
