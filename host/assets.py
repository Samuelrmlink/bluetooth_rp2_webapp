"""Web apps the host serves itself.

An embedded directory is read-only and ships with the app. An imports
directory is where a zip upload is unpacked. Each child folder is one app,
served at /apps/<id>/. The printer app is also served at /printer/.
"""

import json
import os
import shutil
import tempfile
import threading
import zipfile

LABEL_MAX = 40
IMPORT_MAX = 32 * 1024 * 1024
FILE_IN_ZIP_MAX = 8 * 1024 * 1024
MAX_FILES = 4000

# URL prefix -> app id. The printer page has always lived at /printer/.
ALIASES = {"printer": "printer"}


class AssetError(Exception):
    pass


def default_imports():
    base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "btgw", "web-imports")


def _valid_id(text):
    if not isinstance(text, str) or not text:
        return False
    for ch in text:
        ok = ("A" <= ch <= "Z") or ("a" <= ch <= "z") or ("0" <= ch <= "9") or ch in "_-"
        if not ok:
            return False
    return True


def clean_label(raw, app_id):
    if not isinstance(raw, str):
        return app_id
    text = "".join(ch for ch in raw if ch >= " " and ch != "\x7f").strip()
    text = text[:LABEL_MAX].strip()
    return text or app_id


def _bad_part(part):
    return part in ("", ".", "..") or "/" in part or "\\" in part or "\x00" in part


def _safe_join(root, parts):
    root_real = os.path.realpath(root)
    cand = root_real
    for part in parts:
        if _bad_part(part):
            return None
        cand = os.path.join(cand, part)
    cand_real = os.path.realpath(cand)
    try:
        if os.path.commonpath([root_real, cand_real]) != root_real:
            return None
    except ValueError:
        return None
    return cand_real


def _read_json(path):
    try:
        with open(path, "rb") as handle:
            raw = handle.read(64 * 1024)
    except OSError:
        return None
    try:
        obj = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None
    if not isinstance(obj, dict):
        return None
    return obj


def _label_of(directory, app_id):
    obj = _read_json(os.path.join(directory, "app.json"))
    if not obj:
        return app_id
    raw = obj.get("label") if isinstance(obj.get("label"), str) else obj.get("title")
    return clean_label(raw, app_id)


class AssetStore:
    def __init__(self, embedded, imports):
        self.embedded = embedded or None
        self.imports = imports or None
        self.lock = threading.Lock()

    def root_for(self, app_id):
        """Directory for this id. An import hides the embedded copy."""
        if not _valid_id(app_id):
            return None
        with self.lock:
            imported = self._child(self.imports, app_id)
            if imported:
                return imported
            return self._child(self.embedded, app_id)

    def _child(self, root, app_id):
        if not root:
            return None
        path = _safe_join(root, [app_id])
        if path and os.path.isdir(path) and os.path.isfile(os.path.join(path, "index.html")):
            return path
        return None

    def list_apps(self):
        with self.lock:
            found = {}
            self._collect(self.embedded, "embedded", found)
            self._collect(self.imports, "imported", found)
        apps = []
        for app_id in sorted(found):
            source, directory = found[app_id]
            row = {
                "id": app_id,
                "label": _label_of(directory, app_id),
                "href": f"/apps/{app_id}/",
                "source": source,
            }
            if ALIASES.get(app_id) == app_id:
                row["alias"] = f"/{app_id}/"
            apps.append(row)
        return apps

    def _collect(self, root, source, found):
        if not root or not os.path.isdir(root):
            return
        try:
            names = os.listdir(root)
        except OSError:
            return
        for name in names:
            if not _valid_id(name):
                continue
            path = self._child(root, name)
            if path:
                found[name] = (source, path)

    def resolve(self, parts):
        """('ok', path), ('bad', None), or ('miss', None) for a decoded URL path."""
        if not parts:
            return "miss", None
        app_id = None
        rel = None
        if parts[0] == "apps" and len(parts) >= 2:
            app_id = parts[1]
            rel = parts[2:]
        else:
            app_id = ALIASES.get(parts[0])
            if app_id:
                rel = parts[1:]
        if not app_id:
            return "miss", None
        if not _valid_id(app_id):
            return "bad", None
        root = self.root_for(app_id)
        if not root:
            return "miss", None
        if not rel:
            rel = ["index.html"]
        full = _safe_join(root, rel)
        if full is None:
            return "bad", None
        if os.path.isdir(full):
            full = _safe_join(full, ["index.html"])
            if full is None:
                return "bad", None
        if not os.path.isfile(full):
            return "miss", None
        return "ok", full

    def import_zip(self, raw, filename):
        if not self.imports:
            raise AssetError("import directory is not configured")
        if not raw:
            raise AssetError("empty upload")
        if len(raw) > IMPORT_MAX:
            raise AssetError("zip is too large")
        try:
            return self._import_zip(raw, filename or "")
        except zipfile.BadZipFile as exc:
            raise AssetError("not a zip file") from exc

    def _import_zip(self, raw, filename):
        # ZipFile needs a file on this Python. A spooled temp stays in memory
        # until it crosses the spool size, which is the whole cap.
        spool = tempfile.SpooledTemporaryFile(max_size=IMPORT_MAX)
        try:
            spool.write(raw)
            spool.seek(0)
            with zipfile.ZipFile(spool) as zf:
                members = _zip_members(zf)
                root_parts, files = _package_root(members)
                obj = _app_json(zf, files)
        finally:
            spool.close()
        app_id = _choose_id(obj, root_parts, filename)
        label = clean_label(_label_raw(obj), app_id)
        with self.lock:
            self._install(app_id, label, raw, files)
        return {"id": app_id, "label": label, "href": f"/apps/{app_id}/", "source": "imported"}

    def _install(self, app_id, label, raw, files):
        os.makedirs(self.imports, exist_ok=True)
        staging = os.path.join(self.imports, f".{app_id}.incoming")
        if os.path.isdir(staging):
            shutil.rmtree(staging)
        os.makedirs(staging)
        spool = tempfile.SpooledTemporaryFile(max_size=IMPORT_MAX)
        try:
            spool.write(raw)
            spool.seek(0)
            with zipfile.ZipFile(spool) as zf:
                for info, parts in files:
                    rel = parts
                    dest = _safe_join(staging, rel)
                    if dest is None:
                        raise AssetError("zip path escapes the package")
                    os.makedirs(os.path.dirname(dest), exist_ok=True)
                    with zf.open(info) as src, open(dest, "wb") as out:
                        shutil.copyfileobj(src, out)
        finally:
            spool.close()
        if not os.path.isfile(os.path.join(staging, "app.json")):
            with open(os.path.join(staging, "app.json"), "w", encoding="utf-8") as handle:
                json.dump({"label": label}, handle)
                handle.write("\n")
        if not os.path.isfile(os.path.join(staging, "index.html")):
            shutil.rmtree(staging, ignore_errors=True)
            raise AssetError("zip needs an index.html")
        final = os.path.join(self.imports, app_id)
        backup = os.path.join(self.imports, f".{app_id}.old")
        if os.path.isdir(backup):
            shutil.rmtree(backup)
        if os.path.isdir(final):
            os.rename(final, backup)
        try:
            os.rename(staging, final)
        except OSError:
            if os.path.isdir(backup) and not os.path.isdir(final):
                os.rename(backup, final)
            shutil.rmtree(staging, ignore_errors=True)
            raise
        if os.path.isdir(backup):
            shutil.rmtree(backup)

    def delete(self, app_id):
        if not _valid_id(app_id):
            raise AssetError("bad app id")
        if not self.imports:
            raise AssetError("import directory is not configured")
        path = _safe_join(self.imports, [app_id])
        if path is None or not os.path.isdir(path):
            return False
        with self.lock:
            shutil.rmtree(path)
        return True


def _zip_members(zf):
    total = 0
    files = []
    for info in zf.infolist():
        name = info.filename.replace("\\", "/")
        if name.startswith("/") or (len(name) >= 2 and name[1] == ":"):
            raise AssetError("zip path escapes the package")
        parts = [p for p in name.split("/") if p not in ("", ".")]
        if any(p == ".." or "\x00" in p for p in parts):
            raise AssetError("zip path escapes the package")
        mode = (info.external_attr >> 16) & 0o170000
        if mode == 0o120000:
            raise AssetError("zip contains a symlink")
        if not parts or info.is_dir() or name.endswith("/"):
            continue
        if parts[0] in ("__MACOSX", ".DS_Store"):
            continue
        if info.file_size > FILE_IN_ZIP_MAX:
            raise AssetError("a file in the zip is too large")
        total += info.file_size
        if total > IMPORT_MAX or len(files) >= MAX_FILES:
            raise AssetError("zip is too large")
        files.append((info, parts))
    if not files:
        raise AssetError("zip has no files")
    return files


def _package_root(files):
    """Return (stripped prefix parts, files relative to the package root)."""
    tops = {parts[0] for _info, parts in files}
    has_index = any(parts == ["index.html"] for _info, parts in files)
    if has_index:
        return [], files
    if len(tops) == 1:
        top = next(iter(tops))
        stripped = []
        for info, parts in files:
            rel = parts[1:]
            if not rel:
                continue
            stripped.append((info, rel))
        if any(parts == ["index.html"] for _info, parts in stripped):
            return [top], stripped
    raise AssetError("zip needs an index.html")


def _app_json(zf, files):
    for info, parts in files:
        if parts == ["app.json"]:
            with zf.open(info) as handle:
                raw = handle.read(64 * 1024)
            try:
                obj = json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                raise AssetError("bad app.json") from exc
            if not isinstance(obj, dict):
                raise AssetError("bad app.json")
            return obj
    return None


def _label_raw(obj):
    if not obj:
        return None
    if isinstance(obj.get("label"), str):
        return obj["label"]
    if isinstance(obj.get("title"), str):
        return obj["title"]
    return None


def _stem(filename):
    base = filename.replace("\\", "/").rsplit("/", 1)[-1]
    if base.lower().endswith(".zip"):
        base = base[:-4]
    return base


def _choose_id(obj, root_parts, filename):
    if obj and _valid_id(obj.get("id")):
        return obj["id"]
    if len(root_parts) == 1 and _valid_id(root_parts[0]):
        return root_parts[0]
    stem = _stem(filename)
    if _valid_id(stem):
        return stem
    raise AssetError("zip needs an app id (app.json id, one folder, or the file name)")


def open_store(apps, imports):
    if apps:
        apps = os.path.abspath(apps)
        if not os.path.isdir(apps):
            raise AssetError(f"apps directory does not exist: {apps}")
    else:
        apps = None
    if imports:
        imports = os.path.abspath(imports)
        try:
            os.makedirs(imports, exist_ok=True)
        except OSError as exc:
            raise AssetError(f"could not create {imports} ({exc})") from exc
    else:
        imports = None
    return AssetStore(apps, imports)
