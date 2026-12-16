#!/usr/bin/env python3
"""Tests for scripts/snow-shot-webdav-sync.py using a local fake WebDAV server."""

import base64
import hashlib
import hmac
import importlib.util
import io
import json
import os
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.parse
import warnings
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "snow-shot-webdav-sync.py"

spec = importlib.util.spec_from_file_location("snow_shot_webdav_sync", SCRIPT)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

ACCOUNT = "sync-user@example.test"
PASSWORD = "-".join(("Jg", "App", "Pass", "2026", "Test"))


def sample_config(schema=13):
    return {
        "_cloud_settings_sync": {"version": 1, "token": "local-only-meta"},
        "storage": {"schema_version": schema, "some_setting": 1},
        "interface": {"theme": "dark", "language": "zh_CN"},
        "screenshot": {
            "image_save_directory": "D:/shots",
            "last_manual_save_directory": "D:/shots/manual",
            "format": "png",
            "quality": 90,
        },
        "screen_recording": {
            "video_save_directory": "D:/videos",
            "fps": 30,
        },
        "drawing": {"pen_width": 3, "tools": ["pen", "arrow"]},
        "global_shortcuts": {"capture": [{"key": "F1"}]},
        "api_configuration": {
            "custom_models": [
                {
                    "id": "model-a",
                    "base_url": "https://api.example.test/v1",
                    "api_key": "sk-local-a",
                    "model": "m1",
                },
                {
                    "id": "model-b",
                    "base_url": "https://api.example.test/v1",
                    "api_key": "sk-local-b",
                },
            ],
            "text_translation": [
                {
                    "id": "trans-a",
                    "endpoint": "https://translate.example.test",
                    "provider": "openai",
                    "application_id": "app-1",
                    "api_key": "tk-local-a",
                },
            ],
        },
        "cloud_upload": {
            "configuration": {
                "configurations": [
                    {
                        "id": "s3-a",
                        "protocol": "s3",
                        "endpoint": "https://s3.example.test",
                        "region": "us-east-1",
                        "bucket": "b1",
                        "addressing_style": "path",
                        "access_key_id": "AKIA-LOCAL",
                        "secret_access_key": "SECRET-LOCAL",
                        "session_token": "TOKEN-LOCAL",
                    },
                    {
                        "id": "s3-b",
                        "protocol": "s3",
                        "endpoint": "https://s3b.example.test",
                        "region": "auto",
                        "bucket": "b2",
                        "addressing_style": "virtual",
                        "access_key_id": "AKIA-B",
                        "secret_access_key": "SECRET-B",
                        "session_token": "",
                    },
                ],
                "enabled": True,
            },
            "other": "keep",
        },
        "non_object_top_level": "ignored-value",
        "another_non_dict": 42,
    }


def write_config(path, doc):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = json.dumps(doc, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    path.write_bytes(payload)


def json_bytes(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def make_zip(entries, compression=zipfile.ZIP_DEFLATED):
    buffer = io.BytesIO()
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        with zipfile.ZipFile(buffer, "w", compression=compression) as archive:
            for name, payload in entries:
                archive.writestr(name, payload)
    return buffer.getvalue()


def base_manifest(overrides=None):
    manifest = {
        "format": "snow-shot-configuration",
        "format_version": 1,
        "schema_version": 13,
        "app_version": "test-suite",
        "created": "2026-12-16T12:00:00.000Z",
        "redacted_credentials": [],
    }
    if overrides:
        manifest.update(overrides)
    return manifest


def archive_with(manifest=None, config=None, extra_entries=()):
    entries = []
    if manifest is not None:
        entries.append(("manifest.json", json_bytes(manifest)))
    if config is not None:
        entries.append(("config.json", json_bytes(config)))
    entries.extend(extra_entries)
    return make_zip(entries)


def invalid_archive_cases():
    manifest = base_manifest()
    config = {"interface/theme": "dark"}
    cases = [
        ("html_page", b"<!DOCTYPE html><html><body>gateway error</body></html>"),
        ("empty_bytes", b""),
        ("corrupt_zip", b"PK\x03\x04" + b"\x00" * 32),
        (
            "manifest_not_json",
            make_zip([
                ("manifest.json", b"{not json"),
                ("config.json", json_bytes(config)),
            ]),
        ),
        (
            "manifest_not_object",
            make_zip([
                ("manifest.json", b"[]"),
                ("config.json", json_bytes(config)),
            ]),
        ),
        ("wrong_format", archive_with(base_manifest({"format": "other"}), config)),
        ("format_version_two", archive_with(base_manifest({"format_version": 2}), config)),
        ("format_version_string", archive_with(base_manifest({"format_version": "1"}), config)),
        ("schema_version_string", archive_with(base_manifest({"schema_version": "13"}), config)),
        ("schema_version_zero", archive_with(base_manifest({"schema_version": 0}), config)),
        (
            "redacted_missing",
            archive_with(
                {
                    "format": "snow-shot-configuration",
                    "format_version": 1,
                    "schema_version": 13,
                    "app_version": "test-suite",
                    "created": "2026-12-16T12:00:00.000Z",
                },
                config,
            ),
        ),
        ("redacted_string", archive_with(base_manifest({"redacted_credentials": "none"}), config)),
        ("redacted_non_string", archive_with(base_manifest({"redacted_credentials": [1]}), config)),
        (
            "config_not_json",
            make_zip([
                ("manifest.json", json_bytes(manifest)),
                ("config.json", b"not json"),
            ]),
        ),
        (
            "config_not_object",
            make_zip([
                ("manifest.json", json_bytes(manifest)),
                ("config.json", b"[]"),
            ]),
        ),
        (
            "config_empty",
            make_zip([
                ("manifest.json", json_bytes(manifest)),
                ("config.json", b"{}"),
            ]),
        ),
        ("config_bad_key", archive_with(manifest, {"no_slash": 1})),
        ("extra_entry", archive_with(manifest, config, [("extra.txt", b"x")])),
        (
            "duplicate_manifest",
            make_zip([
                ("manifest.json", json_bytes(manifest)),
                ("manifest.json", json_bytes(manifest)),
                ("config.json", json_bytes(config)),
            ]),
        ),
        (
            "missing_config",
            make_zip([("manifest.json", json_bytes(manifest))]),
        ),
        (
            "directory_entry",
            make_zip([
                ("manifest.json", json_bytes(manifest)),
                ("config.json", json_bytes(config)),
                ("subdir/", b""),
            ]),
        ),
        (
            "oversized_manifest",
            archive_with(base_manifest({"app_version": "x" * 70000}), config),
        ),
    ]
    return cases


class FakeWebDAVState:
    def __init__(self, account, password):
        self.account = account
        self.password = password
        self.files = {}
        self.collections = {"/dav"}
        self.log = []
        self.forced = {}
        self.mkcol_405 = set()
        self.append_on_put = None

    def reset(self):
        self.files.clear()
        self.collections.clear()
        self.collections.add("/dav")
        self.log.clear()
        self.forced.clear()
        self.mkcol_405.clear()
        self.append_on_put = None


class FakeWebDAVHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args):
        return

    @property
    def state(self):
        return self.server.fake_state

    def _authorized(self):
        header = self.headers.get("Authorization")
        if not header or not header.startswith("Basic "):
            return False
        token = header[len("Basic "):]
        expected = base64.b64encode(
            f"{self.state.account}:{self.state.password}".encode("utf-8")
        ).decode("ascii")
        return hmac.compare_digest(token, expected)

    def _respond(self, status, body=b"", extra_headers=None):
        headers = dict(extra_headers or {})
        self.send_response(status)
        if status not in (204, 304):
            self.send_header("Content-Length", str(len(body)))
        content_type = headers.pop("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Type", content_type)
        for key, value in headers.items():
            self.send_header(key, value)
        self.send_header("Connection", "close")
        self.end_headers()
        if body:
            try:
                self.wfile.write(body)
            except OSError:
                pass
        self.close_connection = True

    def _handle(self, method):
        path = urllib.parse.unquote(urllib.parse.urlsplit(self.path).path)
        straight_path = self.headers.get("Authorization")
        self.state.log.append({
            "method": method,
            "path": path,
            "raw_target": self.path,
            "authorized": self._authorized(),
            "has_auth": bool(straight_path),
            "content_type": self.headers.get("Content-Type"),
            "content_length": self.headers.get("Content-Length"),
            "user_agent": self.headers.get("User-Agent"),
        })
        body = b""
        if method == "PUT":
            length = int(self.headers.get("Content-Length") or "0")
            body = self.rfile.read(length)

        forced = self.state.forced.get((method, path))
        if forced is None and method == "MKCOL":
            forced = self.state.forced.get((method, path.rstrip("/")))
        if forced is not None:
            status, forced_body, headers = forced
            self._respond(status, forced_body, headers)
            return

        if not self._authorized():
            self._respond(401, b"authentication required")
            return

        if method == "GET":
            data = self.state.files.get(path)
            if data is None:
                self._respond(404, b"not found")
                return
            self._respond(200, data, {"Content-Type": "application/zip"})
            return

        if method == "PUT":
            if path.endswith("/") or path in self.state.collections:
                self._respond(405, b"cannot overwrite a collection")
                return
            parent = path.rsplit("/", 1)[0] or "/"
            if parent not in self.state.collections:
                self._respond(409, b"parent collection does not exist")
                return
            data = body
            if self.state.append_on_put is not None:
                data = data + self.state.append_on_put
            self.state.files[path] = data
            self._respond(201, b"")
            return

        if method == "MKCOL":
            clean = path.rstrip("/")
            if clean in self.state.mkcol_405:
                self._respond(405, b"already exists")
                return
            if clean in self.state.collections:
                self._respond(405, b"already exists")
                return
            parent = clean.rsplit("/", 1)[0] or "/"
            if parent not in self.state.collections:
                self._respond(409, b"parent collection does not exist")
                return
            self.state.collections.add(clean)
            self._respond(201, b"")
            return

        self._respond(405, b"method not allowed")

    def do_GET(self):
        self._handle("GET")

    def do_PUT(self):
        self._handle("PUT")

    def do_MKCOL(self):
        self._handle("MKCOL")


class FakeWebDAVServer:
    def __init__(self, account=ACCOUNT, password=PASSWORD):
        self.state = FakeWebDAVState(account, password)
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), FakeWebDAVHandler)
        self.httpd.fake_state = self.state
        self.httpd.daemon_threads = True
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()
        port = self.httpd.server_address[1]
        self.base_url = f"http://127.0.0.1:{port}/dav/"

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        self.thread.join(timeout=5)


class UnitTests(unittest.TestCase):
    def test_normalize_remote(self):
        self.assertEqual(module.normalize_remote("SnowShot/file.zip"), "SnowShot/file.zip")
        self.assertEqual(
            module.normalize_remote("SnowShot\\sub\\file.zip"), "SnowShot/sub/file.zip"
        )
        self.assertEqual(module.normalize_remote("/SnowShot//file.zip/"), "SnowShot/file.zip")
        for bad in ("", "   ", "/", ".", "..", "a/../b", "SnowShot/./file.zip",
                    "a b/file.zip", "SnowShot/f?x.zip", "SnowShot/文件.zip",
                    "SnowShot/file.zip\n", "-leading/file.zip"):
            with self.subTest(bad=bad):
                with self.assertRaises(module.SyncError):
                    module.normalize_remote(bad)

    def test_validate_webdav_url(self):
        for good in (
            "https://dav.jianguoyun.com/dav/",
            "https://example.test/webdav",
            "http://127.0.0.1:1234/dav/",
            "http://localhost:8080/",
            "http://localhost/",
        ):
            with self.subTest(good=good):
                self.assertEqual(module.validate_webdav_url(good), good)
        for bad in (
            "http://example.com/dav/",
            "http://192.168.1.10/dav/",
            "ftp://example.test/dav/",
            "https://user:pass@example.test/dav/",
            "https://example.test/dav/?x=1",
            "https://example.test/dav/#frag",
            "not a url",
            "",
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(module.SyncError):
                    module.validate_webdav_url(bad)

    def test_validate_credentials(self):
        module.validate_credentials(ACCOUNT, PASSWORD)
        for account, password in (
            ("", PASSWORD),
            (ACCOUNT, ""),
            ("bad\naccount", PASSWORD),
            ("bad\raccount", PASSWORD),
            (ACCOUNT, "bad\npassword"),
            (ACCOUNT, "bad\rpassword"),
        ):
            with self.subTest(account=account, password=password):
                with self.assertRaises(module.SyncError):
                    module.validate_credentials(account, password)

    def test_flatten_config_excludes_metadata_and_non_object_values(self):
        doc = sample_config()
        flat = module.flatten_config(doc)
        self.assertEqual(flat["interface/theme"], "dark")
        self.assertEqual(flat["storage/schema_version"], 13)
        self.assertEqual(flat["storage/some_setting"], 1)
        self.assertEqual(flat["drawing/tools"], ["pen", "arrow"])
        self.assertIn("cloud_upload/configuration", flat)
        self.assertFalse(any(key.startswith("_") for key in flat))
        self.assertFalse(any(key.startswith("non_object_top_level") for key in flat))
        self.assertFalse(any(key.startswith("another_non_dict") for key in flat))

    def test_prepare_archive_config_excludes_local_keys_and_redacts(self):
        doc = sample_config()
        snapshot = json.loads(json.dumps(doc))
        flat, schema, redacted = module.prepare_archive_config(doc, redact=True)
        self.assertEqual(schema, 13)
        for key in module.LOCAL_DIRECTORY_KEYS:
            self.assertNotIn(key, flat)
        self.assertNotIn("storage/schema_version", flat)
        self.assertNotIn("_cloud_settings_sync/version", flat)
        self.assertEqual(
            redacted,
            ["cloud:s3-a", "cloud:s3-b", "model-a", "model-b", "translation:trans-a"],
        )
        models = flat["api_configuration/custom_models"]
        self.assertEqual([item["api_key"] for item in models], ["", ""])
        translation = flat["api_configuration/text_translation"]
        self.assertEqual(translation[0]["api_key"], "")
        cloud = flat["cloud_upload/configuration"]
        profiles = cloud["configurations"]
        self.assertEqual(profiles[0]["access_key_id"], "")
        self.assertEqual(profiles[0]["secret_access_key"], "")
        self.assertEqual(profiles[0]["session_token"], "")
        self.assertEqual(profiles[1]["access_key_id"], "")
        self.assertEqual(cloud["enabled"], True)
        self.assertEqual(flat["interface/theme"], "dark")
        self.assertEqual(doc, snapshot)

    def test_prepare_archive_config_include_credentials(self):
        flat, schema, redacted = module.prepare_archive_config(sample_config(), redact=False)
        self.assertEqual(schema, 13)
        self.assertEqual(redacted, [])
        self.assertEqual(
            flat["api_configuration/custom_models"][0]["api_key"], "sk-local-a"
        )
        self.assertEqual(
            flat["cloud_upload/configuration"]["configurations"][0]["access_key_id"],
            "AKIA-LOCAL",
        )

    def test_prepare_archive_config_redaction_without_optional_sections(self):
        doc = {"storage": {"schema_version": 13}, "interface": {"theme": "dark"}}
        flat, schema, redacted = module.prepare_archive_config(doc, redact=True)
        self.assertEqual(schema, 13)
        self.assertEqual(redacted, [])
        self.assertEqual(flat, {"interface/theme": "dark"})

    def test_build_archive_layout_and_manifest_fields(self):
        prepared, schema, redacted = module.prepare_archive_config(sample_config())
        created = "2026-12-16T12:34:56.789Z"
        data = module.build_archive(prepared, schema, redacted, created=created)
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            infos = archive.infolist()
            self.assertEqual([info.filename for info in infos], ["manifest.json", "config.json"])
            for info in infos:
                self.assertEqual(info.compress_type, zipfile.ZIP_DEFLATED)
            manifest_bytes = archive.read("manifest.json")
            config_bytes = archive.read("config.json")
        manifest = json.loads(manifest_bytes.decode("utf-8"))
        self.assertEqual(set(manifest.keys()), {
            "format", "format_version", "schema_version",
            "app_version", "created", "redacted_credentials",
        })
        self.assertEqual(manifest["format"], "snow-shot-configuration")
        self.assertIs(type(manifest["format_version"]), int)
        self.assertEqual(manifest["format_version"], 1)
        self.assertIs(type(manifest["schema_version"]), int)
        self.assertEqual(manifest["schema_version"], 13)
        self.assertEqual(manifest["app_version"], module.APP_VERSION)
        self.assertEqual(manifest["created"], created)
        self.assertEqual(manifest["redacted_credentials"], redacted)
        self.assertNotIn(b"\n", manifest_bytes)
        self.assertNotIn(b": ", manifest_bytes)
        self.assertEqual(json.loads(config_bytes.decode("utf-8")), prepared)
        parsed = module.read_archive(data)
        self.assertEqual(parsed.manifest["schema_version"], 13)
        self.assertEqual(parsed.manifest["redacted_credentials"], redacted)
        self.assertEqual(parsed.config, prepared)

        generated = module.build_archive(prepared, schema, redacted)
        default_created = module.read_archive(generated).manifest["created"]
        self.assertRegex(
            default_created,
            r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z$",
        )

    def test_read_archive_accepts_valid_archive(self):
        data = archive_with(base_manifest(), {"interface/theme": "light"})
        parsed = module.read_archive(data)
        self.assertEqual(parsed.config, {"interface/theme": "light"})
        self.assertEqual(parsed.manifest["redacted_credentials"], [])

    def test_read_archive_rejects_invalid_variants(self):
        for label, data in invalid_archive_cases():
            with self.subTest(case=label):
                with self.assertRaises(module.SyncError) as context:
                    module.read_archive(data)
                self.assertIn("Invalid configuration archive", str(context.exception))


class CliTestBase(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="snow-shot-webdav-sync-test-")
        self.addCleanup(self.temp.cleanup)
        self.dir = Path(self.temp.name)
        self.server = FakeWebDAVServer()
        self.addCleanup(self.server.close)
        self.remote = "SnowShot/snow-shot-configuration.zip"
        self.remote_path = "/dav/" + self.remote

    def run_cli(self, args, stdin_text=None, env_extra=None):
        env = os.environ.copy()
        for key in list(env):
            if key.startswith("SNOW_SHOT_"):
                env.pop(key, None)
        for key in (
            "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY",
            "http_proxy", "https_proxy", "all_proxy",
        ):
            env.pop(key, None)
        env["NO_PROXY"] = "127.0.0.1,localhost"
        env["no_proxy"] = "127.0.0.1,localhost"
        if env_extra:
            for key, value in env_extra.items():
                if value is None:
                    env.pop(key, None)
                else:
                    env[key] = value
        kwargs = {
            "capture_output": True,
            "text": True,
            "encoding": "utf-8",
            "errors": "replace",
            "env": env,
            "timeout": 30,
        }
        if stdin_text is None:
            kwargs["stdin"] = subprocess.DEVNULL
        else:
            kwargs["input"] = stdin_text
        return subprocess.run(
            [sys.executable, str(SCRIPT)] + [str(arg) for arg in args], **kwargs
        )

    def options(self, config=None, password=PASSWORD, remote=None, url=None):
        args = ["--url", url or self.server.base_url, "--account", ACCOUNT]
        if password is not None:
            args += ["--password", password]
        if remote is not None:
            args += ["--remote", remote]
        if config is not None:
            args += ["--config", str(config)]
        return args

    def backup(self, config, *extra, **kwargs):
        return self.run_cli(["backup"] + self.options(config=config) + list(extra), **kwargs)

    def status(self, config, *extra, **kwargs):
        return self.run_cli(["status"] + self.options(config=config) + list(extra), **kwargs)

    def restore(self, config, *extra, **kwargs):
        return self.run_cli(["restore"] + self.options(config=config) + list(extra), **kwargs)

    def remote_archive_bytes(self, config, schema=None, redact=True):
        prepared, schema_version, redacted = module.prepare_archive_config(
            config, redact=redact
        )
        return module.build_archive(
            prepared,
            schema if schema is not None else schema_version,
            redacted,
        )

    def put_remote(self, data):
        parent = self.remote_path.rsplit("/", 1)[0]
        self.server.state.collections.add(parent)
        self.server.state.files[self.remote_path] = data

    def temp_leftovers(self):
        return [
            path.name for path in self.dir.iterdir()
            if path.name.startswith(".config.json.") or path.suffix == ".tmp"
        ]


class CliTests(CliTestBase):
    def test_help_and_usage_errors(self):
        helper = self.run_cli(["--help"])
        self.assertEqual(helper.returncode, 0)
        self.assertIn("backup", helper.stdout)
        self.assertIn("restore", helper.stdout)
        self.assertIn("status", helper.stdout)
        bad = self.run_cli(["no-such-command"])
        self.assertEqual(bad.returncode, 2)
        bad_timeout = self.run_cli(["status", "--timeout", "-1"])
        self.assertEqual(bad_timeout.returncode, 2)

    def test_backup_to_empty_remote_creates_collections_and_uploads(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        remote = "SnowShot/team/config.zip"
        result = self.run_cli(["backup"] + self.options(config=config_path, remote=remote))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn(PASSWORD, result.stdout + result.stderr)

        remote_path = "/dav/" + remote
        self.assertIn(remote_path, self.server.state.files)
        uploaded = self.server.state.files[remote_path]
        parsed = module.read_archive(uploaded)
        prepared, schema, redacted = module.prepare_archive_config(sample_config())
        self.assertEqual(parsed.config, prepared)
        self.assertEqual(parsed.manifest["schema_version"], schema)
        self.assertEqual(parsed.manifest["redacted_credentials"], redacted)
        self.assertIn("/dav/SnowShot", self.server.state.collections)
        self.assertIn("/dav/SnowShot/team", self.server.state.collections)
        self.assertNotIn(remote_path + ".bak", self.server.state.files)

        digest = hashlib.sha256(uploaded).hexdigest()
        self.assertIn(f"local_archive_size: {len(uploaded)} bytes", result.stdout)
        self.assertIn(f"remote_size: {len(uploaded)} bytes", result.stdout)
        self.assertIn(f"sha256: {digest}", result.stdout)
        self.assertIn("schema_version: 13", result.stdout)
        self.assertIn(f"redacted_credentials: {len(redacted)}", result.stdout)
        self.assertIn("remote_backup: none", result.stdout)

        log = self.server.state.log
        self.assertEqual(
            [(entry["method"], entry["path"]) for entry in log],
            [
                ("GET", remote_path),
                ("MKCOL", "/dav/SnowShot/"),
                ("MKCOL", "/dav/SnowShot/team/"),
                ("PUT", remote_path),
                ("GET", remote_path),
            ],
        )
        self.assertTrue(all(entry["authorized"] for entry in log))
        self.assertEqual(log[3]["content_type"], "application/zip")
        self.assertEqual(log[3]["content_length"], str(len(uploaded)))
        self.assertEqual(
            log[3]["user_agent"], "snow-shot-webdav-sync/1.0"
        )

    def test_backup_with_environment_and_password_stdin(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        result = self.run_cli(
            ["backup", "--config", str(config_path), "--password-stdin",
             "--remote", "Stdin/config.zip"],
            stdin_text=PASSWORD + "\n",
            env_extra={"SNOW_SHOT_WEBDAV_URL": self.server.base_url,
                       "SNOW_SHOT_WEBDAV_ACCOUNT": ACCOUNT},
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("/dav/Stdin/config.zip", self.server.state.files)
        self.assertNotIn(PASSWORD, result.stdout + result.stderr)

        result = self.run_cli(
            ["backup", "--config", str(config_path)],
            env_extra={
                "SNOW_SHOT_WEBDAV_URL": self.server.base_url,
                "SNOW_SHOT_WEBDAV_ACCOUNT": ACCOUNT,
                "SNOW_SHOT_WEBDAV_PASSWORD": PASSWORD,
                "SNOW_SHOT_WEBDAV_REMOTE": "Env/config.zip",
            },
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("/dav/Env/config.zip", self.server.state.files)
        self.assertNotIn(PASSWORD, result.stdout + result.stderr)

        global_placed = self.run_cli(
            ["--config", str(config_path), "status"],
            env_extra={
                "SNOW_SHOT_WEBDAV_URL": self.server.base_url,
                "SNOW_SHOT_WEBDAV_ACCOUNT": ACCOUNT,
                "SNOW_SHOT_WEBDAV_PASSWORD": PASSWORD,
                "SNOW_SHOT_WEBDAV_REMOTE": "Env/config.zip",
            },
        )
        self.assertEqual(global_placed.returncode, 0, global_placed.stderr)
        self.assertIn("In sync", global_placed.stdout)

    def test_status_missing_in_sync_different(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())

        missing = self.status(config_path)
        self.assertEqual(missing.returncode, 0, missing.stderr)
        self.assertIn("Remote backup not found (not uploaded yet)", missing.stdout)

        backup = self.backup(config_path)
        self.assertEqual(backup.returncode, 0, backup.stderr)

        synced = self.status(config_path)
        self.assertEqual(synced.returncode, 0, synced.stderr)
        self.assertIn("In sync", synced.stdout)
        self.assertIn("schema_version: 13", synced.stdout)
        self.assertIn("app_version: webdav-sync/1.0", synced.stdout)
        self.assertIn("settings:", synced.stdout)

        modified = sample_config()
        modified["interface"]["theme"] = "light"
        write_config(config_path, modified)
        different = self.status(config_path)
        self.assertEqual(different.returncode, 0, different.stderr)
        self.assertIn("Different", different.stdout)
        self.assertNotIn("In sync", different.stdout)

    def test_backup_second_run_reports_up_to_date_without_put(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        first = self.backup(config_path)
        self.assertEqual(first.returncode, 0, first.stderr)
        remote_bytes = self.server.state.files[self.remote_path]
        self.server.state.log.clear()

        second = self.backup(config_path)
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertIn("Already up to date", second.stdout)
        self.assertEqual(
            [entry["method"] for entry in self.server.state.log], ["GET"]
        )
        self.assertEqual(self.server.state.files[self.remote_path], remote_bytes)
        self.assertNotIn(self.remote_path + ".bak", self.server.state.files)

    def test_backup_updates_remote_and_backs_up_previous_bytes(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        first = self.backup(config_path)
        self.assertEqual(first.returncode, 0, first.stderr)
        old_bytes = self.server.state.files[self.remote_path]
        self.server.state.log.clear()

        modified = sample_config()
        modified["interface"]["theme"] = "light"
        write_config(config_path, modified)
        second = self.backup(config_path)
        self.assertEqual(second.returncode, 0, second.stderr)
        new_bytes = self.server.state.files[self.remote_path]
        self.assertNotEqual(new_bytes, old_bytes)
        self.assertEqual(self.server.state.files[self.remote_path + ".bak"], old_bytes)
        self.assertIn(f"remote_backup: {self.remote}.bak", second.stdout)
        parsed = module.read_archive(new_bytes)
        self.assertEqual(parsed.config["interface/theme"], "light")
        puts = [entry for entry in self.server.state.log if entry["method"] == "PUT"]
        self.assertEqual(
            [entry["path"] for entry in puts],
            [self.remote_path + ".bak", self.remote_path],
        )

    def test_backup_include_credentials(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        result = self.backup(config_path, "--include-credentials")
        self.assertEqual(result.returncode, 0, result.stderr)
        parsed = module.read_archive(self.server.state.files[self.remote_path])
        self.assertEqual(parsed.manifest["redacted_credentials"], [])
        models = parsed.config["api_configuration/custom_models"]
        self.assertEqual(models[0]["api_key"], "sk-local-a")
        cloud = parsed.config["cloud_upload/configuration"]["configurations"][0]
        self.assertEqual(cloud["access_key_id"], "AKIA-LOCAL")
        self.assertEqual(cloud["secret_access_key"], "SECRET-LOCAL")
        self.assertIn("redacted_credentials: 0", result.stdout)

        status_default = self.status(config_path)
        self.assertEqual(status_default.returncode, 0, status_default.stderr)
        self.assertIn("Different", status_default.stdout)
        status_credentials = self.status(config_path, "--include-credentials")
        self.assertEqual(status_credentials.returncode, 0, status_credentials.stderr)
        self.assertIn("In sync", status_credentials.stdout)

    def test_backup_with_unparseable_remote_backs_up_raw_bytes(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        garbage = b"<!DOCTYPE html><html><body>not a zip</body></html>"
        self.put_remote(garbage)
        result = self.backup(config_path)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("warning", result.stderr.lower())
        self.assertIn("could not be parsed", result.stderr)
        self.assertEqual(self.server.state.files[self.remote_path + ".bak"], garbage)
        self.assertNotEqual(self.server.state.files[self.remote_path], garbage)
        module.read_archive(self.server.state.files[self.remote_path])

    def test_restore_overwrites_local_preserves_local_fields_and_restores_credentials(self):
        source_path = self.dir / "source-config.json"
        write_config(source_path, sample_config())
        upload = self.backup(source_path)
        self.assertEqual(upload.returncode, 0, upload.stderr)
        archived = module.read_archive(self.server.state.files[self.remote_path])

        local = sample_config()
        local["interface"]["theme"] = "modified-theme"
        local["interface"]["local_only_setting"] = "keep-me"
        local["local_extra_group"] = {"flag": True}
        local["_cloud_settings_sync"] = {"version": 1, "token": "new-local-meta"}
        local["screenshot"]["image_save_directory"] = "E:/local/shots"
        local["screenshot"]["last_manual_save_directory"] = "E:/local/manual"
        local["screen_recording"]["video_save_directory"] = "E:/local/videos"
        local["storage"]["some_setting"] = 99
        local["api_configuration"]["custom_models"][0]["api_key"] = "sk-current-a"
        local["api_configuration"]["custom_models"][1]["base_url"] = (
            "https://different.example.test/v1"
        )
        local["api_configuration"]["custom_models"][1]["api_key"] = "sk-not-restored"
        local["api_configuration"]["text_translation"][0]["api_key"] = "tk-current-a"
        profile_a = local["cloud_upload"]["configuration"]["configurations"][0]
        profile_a["access_key_id"] = "AKIA-CURRENT"
        profile_a["secret_access_key"] = "SECRET-CURRENT"
        profile_a["session_token"] = "TOKEN-CURRENT"
        profile_b = local["cloud_upload"]["configuration"]["configurations"][1]
        profile_b["region"] = "eu-west-1"
        profile_b["access_key_id"] = "AKIA-NOT-RESTORED"
        local_path = self.dir / "config.json"
        write_config(local_path, local)
        old_bytes = local_path.read_bytes()

        result = self.restore(local_path, "--yes")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn(PASSWORD, result.stdout + result.stderr)
        restored = json.loads(local_path.read_text(encoding="utf-8"))

        self.assertEqual(restored["interface"]["theme"], "dark")
        self.assertEqual(restored["interface"]["local_only_setting"], "keep-me")
        self.assertEqual(restored["local_extra_group"], {"flag": True})
        self.assertEqual(
            restored["_cloud_settings_sync"], {"version": 1, "token": "new-local-meta"}
        )
        self.assertEqual(restored["screenshot"]["image_save_directory"], "E:/local/shots")
        self.assertEqual(
            restored["screenshot"]["last_manual_save_directory"], "E:/local/manual"
        )
        self.assertEqual(
            restored["screen_recording"]["video_save_directory"], "E:/local/videos"
        )
        self.assertEqual(restored["storage"]["schema_version"], 13)
        self.assertEqual(restored["storage"]["some_setting"], 1)

        models = restored["api_configuration"]["custom_models"]
        self.assertEqual(models[0]["api_key"], "sk-current-a")
        self.assertEqual(models[1]["api_key"], "")
        self.assertEqual(models[1]["base_url"], "https://api.example.test/v1")
        translation = restored["api_configuration"]["text_translation"]
        self.assertEqual(translation[0]["api_key"], "tk-current-a")
        profiles = restored["cloud_upload"]["configuration"]["configurations"]
        self.assertEqual(profiles[0]["access_key_id"], "AKIA-CURRENT")
        self.assertEqual(profiles[0]["secret_access_key"], "SECRET-CURRENT")
        self.assertEqual(profiles[0]["session_token"], "TOKEN-CURRENT")
        self.assertEqual(profiles[1]["access_key_id"], "")
        self.assertEqual(profiles[1]["secret_access_key"], "")
        self.assertEqual(profiles[1]["session_token"], "")
        self.assertEqual(profiles[1]["region"], "auto")
        self.assertEqual(profiles[1]["bucket"], "b2")

        self.assertIn(f"applied_settings: {len(archived.config)}", result.stdout)
        self.assertIn("restored_credentials: 3", result.stdout)
        self.assertIn(
            "Restart SnowShot before changing settings so the old in-memory "
            "configuration is not written back.",
            result.stdout,
        )
        backup_files = list(self.dir.glob("config.json.pre-webdav-*.bak"))
        self.assertEqual(len(backup_files), 1)
        self.assertEqual(backup_files[0].read_bytes(), old_bytes)
        self.assertIn(f"local_backup: {backup_files[0]}", result.stdout)
        self.assertEqual(self.temp_leftovers(), [])

    def test_restore_creates_missing_local_config(self):
        source_path = self.dir / "source-config.json"
        write_config(source_path, sample_config())
        upload = self.backup(source_path)
        self.assertEqual(upload.returncode, 0, upload.stderr)
        source_path.unlink()

        new_path = self.dir / "fresh" / "SnowShot" / "snow_shot" / "config.json"
        result = self.restore(new_path, "--yes")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(new_path.is_file())
        self.assertIn("did not exist", result.stdout)
        self.assertIn("created it from the remote archive", result.stdout)
        self.assertIn("restored_credentials: 0", result.stdout)
        self.assertIn("local_backup: none", result.stdout)
        self.assertIn(
            "Restart SnowShot before changing settings so the old in-memory "
            "configuration is not written back.",
            result.stdout,
        )
        created = json.loads(new_path.read_text(encoding="utf-8"))
        self.assertEqual(created["interface"]["theme"], "dark")
        self.assertEqual(created["storage"]["schema_version"], 13)
        self.assertNotIn("_cloud_settings_sync", created)
        self.assertNotIn("image_save_directory", created["screenshot"])
        self.assertNotIn("video_save_directory", created["screen_recording"])
        models = created["api_configuration"]["custom_models"]
        self.assertEqual([item["api_key"] for item in models], ["", ""])
        self.assertEqual(list(new_path.parent.glob("*.bak")), [])
        self.assertEqual(list(new_path.parent.glob("*.tmp")), [])

    def test_restore_requires_yes_when_non_interactive(self):
        source_path = self.dir / "source-config.json"
        write_config(source_path, sample_config())
        upload = self.backup(source_path)
        self.assertEqual(upload.returncode, 0, upload.stderr)
        remote_bytes = self.server.state.files[self.remote_path]

        local_path = self.dir / "config.json"
        local = sample_config()
        local["interface"]["theme"] = "keep-local"
        write_config(local_path, local)
        old_bytes = local_path.read_bytes()

        result = self.restore(local_path, stdin_text="")
        self.assertEqual(result.returncode, 1)
        self.assertIn("--yes", result.stderr)
        self.assertEqual(local_path.read_bytes(), old_bytes)
        self.assertEqual(list(self.dir.glob("config.json.pre-webdav-*.bak")), [])
        self.assertEqual(self.temp_leftovers(), [])
        self.assertEqual(self.server.state.files[self.remote_path], remote_bytes)

    def test_restore_rejects_newer_schema_version(self):
        data = self.remote_archive_bytes(sample_config(), schema=14)
        self.put_remote(data)
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config(schema=13))
        old_bytes = local_path.read_bytes()
        result = self.restore(local_path, "--yes")
        self.assertEqual(result.returncode, 1)
        self.assertIn("created by a newer version of Snow Shot", result.stderr)
        self.assertEqual(local_path.read_bytes(), old_bytes)
        self.assertEqual(list(self.dir.glob("config.json.pre-webdav-*.bak")), [])

    def test_restore_rejects_older_schema_version(self):
        data = self.remote_archive_bytes(sample_config(), schema=12)
        self.put_remote(data)
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config(schema=13))
        old_bytes = local_path.read_bytes()
        result = self.restore(local_path, "--yes")
        self.assertEqual(result.returncode, 1)
        self.assertIn("Import Configuration", result.stderr)
        self.assertEqual(local_path.read_bytes(), old_bytes)
        self.assertEqual(list(self.dir.glob("config.json.pre-webdav-*.bak")), [])

    def test_restore_rejects_invalid_remote_archives(self):
        local_path = self.dir / "config.json"
        for label, data in invalid_archive_cases():
            with self.subTest(case=label):
                self.server.state.reset()
                write_config(local_path, sample_config())
                old_bytes = local_path.read_bytes()
                self.put_remote(data)
                result = self.restore(local_path, "--yes")
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("Invalid configuration archive", result.stderr)
                self.assertEqual(local_path.read_bytes(), old_bytes)
                self.assertEqual(list(self.dir.glob("config.json.pre-webdav-*.bak")), [])
                self.assertEqual(self.temp_leftovers(), [])

    def test_restore_remote_missing_fails(self):
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config())
        old_bytes = local_path.read_bytes()
        result = self.restore(local_path, "--yes")
        self.assertEqual(result.returncode, 1)
        self.assertIn("not found", result.stderr.lower())
        self.assertEqual(local_path.read_bytes(), old_bytes)

    def test_status_rejects_corrupt_remote_archive(self):
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config())
        self.put_remote(b"<html>broken gateway page</html>")
        result = self.status(local_path)
        self.assertEqual(result.returncode, 1)
        self.assertIn("Invalid configuration archive", result.stderr)

    def test_invalid_credentials_fail_for_all_commands(self):
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config(schema=13))
        self.put_remote(self.remote_archive_bytes(sample_config(schema=13)))
        old_bytes = local_path.read_bytes()
        old_remote = self.server.state.files[self.remote_path]
        wrong = "Wrong-Secret-Pw-12345"

        cases = [
            ("backup", ["backup"] + self.options(config=local_path, password=wrong)),
            ("status", ["status"] + self.options(config=local_path, password=wrong)),
            (
                "restore",
                ["restore"] + self.options(config=local_path, password=wrong) + ["--yes"],
            ),
        ]
        for label, args in cases:
            with self.subTest(command=label):
                result = self.run_cli(args)
                self.assertEqual(result.returncode, 1)
                self.assertIn("Authentication failed", result.stderr)
                self.assertNotIn(wrong, result.stdout + result.stderr)
                self.assertEqual(local_path.read_bytes(), old_bytes)
                self.assertEqual(self.server.state.files[self.remote_path], old_remote)
                self.assertEqual(list(self.dir.glob("config.json.pre-webdav-*.bak")), [])
                self.assertEqual(self.temp_leftovers(), [])

    def test_missing_account_or_password_fails(self):
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config())

        no_account = self.run_cli([
            "backup", "--url", self.server.base_url, "--config", str(local_path),
            "--password", PASSWORD,
        ])
        self.assertEqual(no_account.returncode, 1)
        self.assertIn("account", no_account.stderr.lower())
        self.assertEqual(self.server.state.log, [])

        no_password = self.run_cli([
            "backup", "--url", self.server.base_url, "--config", str(local_path),
            "--account", ACCOUNT,
        ])
        self.assertEqual(no_password.returncode, 1)
        self.assertIn("password", no_password.stderr.lower())
        self.assertEqual(self.server.state.log, [])

        empty_password = self.run_cli([
            "backup", "--url", self.server.base_url, "--config", str(local_path),
            "--account", ACCOUNT, "--password", "",
        ])
        self.assertEqual(empty_password.returncode, 1)
        self.assertIn("password", empty_password.stderr.lower())

    def test_password_never_printed_in_outputs(self):
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config())
        wrong = "Another-Secret-Pw-98765"
        outputs = []
        success = self.backup(local_path)
        self.assertEqual(success.returncode, 0, success.stderr)
        outputs.append(success.stdout + success.stderr)
        restored = self.restore(local_path, "--yes")
        self.assertEqual(restored.returncode, 0, restored.stderr)
        outputs.append(restored.stdout + restored.stderr)
        status = self.status(local_path)
        self.assertEqual(status.returncode, 0, status.stderr)
        outputs.append(status.stdout + status.stderr)
        failure = self.run_cli(
            ["backup"] + self.options(config=local_path, password=wrong)
        )
        self.assertEqual(failure.returncode, 1)
        outputs.append(failure.stdout + failure.stderr)
        for output in outputs:
            self.assertNotIn(PASSWORD, output)
            self.assertNotIn(wrong, output)

    def test_remote_path_traversal_rejected(self):
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config())
        result = self.run_cli(
            ["backup"] + self.options(config=local_path, remote="SnowShot/../../evil.zip")
        )
        self.assertEqual(result.returncode, 1)
        self.assertIn("remote path", result.stderr.lower())
        self.assertEqual(self.server.state.log, [])
        self.assertEqual(self.server.state.files, {})
        self.assertEqual(list(self.dir.iterdir()), [local_path])

    def test_plain_http_non_loopback_rejected(self):
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config())
        result = self.run_cli(
            ["backup"] + self.options(config=local_path, url="http://example.com/dav/")
        )
        self.assertEqual(result.returncode, 1)
        self.assertIn("https", result.stderr.lower())
        self.assertEqual(self.server.state.log, [])

    def test_local_config_errors(self):
        missing_path = self.dir / "missing.json"
        result = self.backup(missing_path)
        self.assertEqual(result.returncode, 1)
        self.assertIn("not found", result.stderr)
        self.assertEqual(self.server.state.log, [])

        bad_json = self.dir / "bad.json"
        bad_json.write_text("{oops", encoding="utf-8")
        result = self.backup(bad_json)
        self.assertEqual(result.returncode, 1)
        self.assertIn("not valid JSON", result.stderr)
        self.assertEqual(self.server.state.log, [])

        array_json = self.dir / "array.json"
        array_json.write_text("[]", encoding="utf-8")
        result = self.backup(array_json)
        self.assertEqual(result.returncode, 1)
        self.assertIn("JSON object", result.stderr)

        missing_schema = self.dir / "no-schema.json"
        write_config(missing_schema, {"interface": {"theme": "dark"}})
        result = self.backup(missing_schema)
        self.assertEqual(result.returncode, 1)
        self.assertIn("schema_version", result.stderr)

        bad_schema = self.dir / "bad-schema.json"
        write_config(bad_schema, {"storage": {"schema_version": "13"}})
        result = self.status(bad_schema)
        self.assertEqual(result.returncode, 1)
        self.assertIn("schema_version", result.stderr)

    def test_mkcol_405_is_treated_as_existing(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        self.server.state.collections.add("/dav/SnowShot")
        self.server.state.mkcol_405.add("/dav/SnowShot")
        result = self.backup(config_path)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(self.remote_path, self.server.state.files)

    def test_server_errors_are_reported_without_leaking_html(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())

        self.server.state.forced[("PUT", self.remote_path)] = (507, b"insufficient storage", None)
        result = self.backup(config_path)
        self.assertEqual(result.returncode, 1)
        self.assertIn("507", result.stderr)
        self.assertEqual(self.server.state.files, {})

        self.server.state.reset()
        self.server.state.forced[("PUT", self.remote_path)] = (
            500, b"<html><body>secret server error page</body></html>", None
        )
        result = self.backup(config_path)
        self.assertEqual(result.returncode, 1)
        self.assertIn("500", result.stderr)
        self.assertNotIn("secret server error page", result.stdout + result.stderr)

        self.server.state.reset()
        self.server.state.forced[("MKCOL", "/dav/SnowShot")] = (409, b"conflict", None)
        result = self.backup(config_path)
        self.assertEqual(result.returncode, 1)
        self.assertIn("409", result.stderr)
        self.assertEqual(self.server.state.files, {})

        self.server.state.reset()
        self.put_remote(self.remote_archive_bytes(sample_config()))
        self.server.state.forced[("GET", self.remote_path)] = (
            500, b"<html>gateway failure page</html>", None
        )
        result = self.status(config_path)
        self.assertEqual(result.returncode, 1)
        self.assertIn("500", result.stderr)
        self.assertNotIn("gateway failure page", result.stdout + result.stderr)

    def test_put_readback_mismatch_detected(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        self.server.state.append_on_put = b"corrupted"
        result = self.backup(config_path)
        self.assertEqual(result.returncode, 1)
        self.assertIn("verification failed", result.stderr.lower())
        self.assertIn("sha256", result.stderr.lower())

    def test_get_redirects_same_origin_and_limits(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        alias = "/dav/moved-archive.zip"
        self.server.state.collections.add("/dav")
        self.server.state.files[alias] = self.remote_archive_bytes(sample_config())
        self.server.state.forced[("GET", self.remote_path)] = (
            302, b"", {"Location": alias}
        )
        result = self.status(config_path)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("In sync", result.stdout)
        self.assertEqual(
            [entry["path"] for entry in self.server.state.log],
            [self.remote_path, alias],
        )

        self.server.state.reset()
        self.server.state.forced[("GET", self.remote_path)] = (
            302, b"", {"Location": "http://example.com/evil.zip"}
        )
        cross = self.status(config_path)
        self.assertEqual(cross.returncode, 1)
        self.assertIn("cross-origin", cross.stderr.lower())

        self.server.state.reset()
        self.server.state.forced[("GET", self.remote_path)] = (
            302, b"", {"Location": self.remote_path}
        )
        looped = self.status(config_path)
        self.assertEqual(looped.returncode, 1)
        self.assertIn("too many redirects", looped.stderr.lower())
        self.assertEqual(len(self.server.state.log), 4)

    def test_put_redirect_is_refused(self):
        config_path = self.dir / "config.json"
        write_config(config_path, sample_config())
        self.server.state.forced[("PUT", self.remote_path)] = (
            307, b"", {"Location": "/dav/other.zip"}
        )
        result = self.backup(config_path)
        self.assertEqual(result.returncode, 1)
        self.assertIn("redirect", result.stderr.lower())
        self.assertNotIn("/dav/other.zip", self.server.state.files)

    def test_repeated_restore_does_not_overwrite_rollback_backup(self):
        source_path = self.dir / "source-config.json"
        write_config(source_path, sample_config())
        self.assertEqual(self.backup(source_path).returncode, 0)
        local_path = self.dir / "config.json"
        write_config(local_path, sample_config())
        local = sample_config()
        local["interface"]["theme"] = "before-first-restore"
        write_config(local_path, local)
        first = self.restore(local_path, "--yes")
        self.assertEqual(first.returncode, 0, first.stderr)
        second = self.restore(local_path, "--yes")
        self.assertEqual(second.returncode, 0, second.stderr)
        backup_files = sorted(self.dir.glob("config.json.pre-webdav-*.bak"))
        self.assertEqual(len(backup_files), 2)
        first_saved = json.loads(backup_files[0].read_text(encoding="utf-8"))
        self.assertEqual(first_saved["interface"]["theme"], "before-first-restore")


if __name__ == "__main__":
    unittest.main()
