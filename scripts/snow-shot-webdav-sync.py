#!/usr/bin/env python3
"""Back up and restore SnowShot configuration through a WebDAV server.

The generated archive uses the same format as SnowShot's built-in
"Export Configuration" / "Import Configuration" feature, so either tool can
read files written by the other. Only the Python standard library is used.
"""

import argparse
import base64
import copy
import getpass
import hashlib
import hmac
import http.client
import io
import json
import math
import os
import re
import socket
import ssl
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile
import zlib
from datetime import datetime, timedelta, timezone
from pathlib import Path

DEFAULT_URL = "https://dav.jianguoyun.com/dav/"
DEFAULT_REMOTE = "SnowShot/snow-shot-configuration.zip"
APP_VERSION = "webdav-sync/1.0"
ARCHIVE_FORMAT = "snow-shot-configuration"
ARCHIVE_FORMAT_VERSION = 1
MAX_RESPONSE_BYTES = 16 * 1024 * 1024
MAX_ARCHIVE_ENTRIES = 16
MAX_MANIFEST_BYTES = 64 * 1024
MAX_CONFIG_BYTES = 8 * 1024 * 1024
USER_AGENT = "snow-shot-webdav-sync/1.0"
LOCAL_DIRECTORY_KEYS = (
    "screenshot/image_save_directory",
    "screen_recording/video_save_directory",
    "screenshot/last_manual_save_directory",
)
EXCLUDED_ARCHIVE_KEYS = frozenset(LOCAL_DIRECTORY_KEYS) | {"storage/schema_version"}
REDIRECT_STATUSES = (301, 302, 303, 307, 308)
REMOTE_SEGMENT_RE = re.compile(r"^[A-Za-z0-9._-]+$")
REMOTE_PATH_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._/-]*$")


class SyncError(Exception):
    """A user-facing failure; the message never contains credentials."""


class Archive:
    def __init__(self, manifest, config):
        self.manifest = manifest
        self.config = config


def default_config_path():
    if sys.platform.startswith("win"):
        base = os.environ.get("APPDATA") or os.path.join(
            os.path.expanduser("~"), "AppData", "Roaming"
        )
    elif sys.platform == "darwin":
        base = os.path.join(os.path.expanduser("~"), "Library", "Application Support")
    else:
        base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(
            os.path.expanduser("~"), ".config"
        )
    return Path(base) / "SnowShot" / "snow_shot" / "config.json"


def normalize_remote(raw):
    if not isinstance(raw, str) or not raw.strip():
        raise SyncError("WebDAV remote path must not be empty.")
    if any(ch.isspace() for ch in raw):
        raise SyncError(
            "Invalid WebDAV remote path: whitespace and control characters are not allowed."
        )
    text = raw.replace("\\", "/")
    segments = [segment for segment in text.split("/") if segment != ""]
    if not segments:
        raise SyncError("WebDAV remote path must not be empty.")
    for segment in segments:
        if segment in (".", ".."):
            raise SyncError(
                "Invalid WebDAV remote path: '.' and '..' segments are not allowed."
            )
        if not REMOTE_SEGMENT_RE.fullmatch(segment):
            raise SyncError(
                "Invalid WebDAV remote path: only letters, digits, '.', '_', '-' and '/' are allowed."
            )
    normalized = "/".join(segments)
    if not REMOTE_PATH_RE.fullmatch(normalized):
        raise SyncError(
            "Invalid WebDAV remote path: must start with a letter or digit and use only [A-Za-z0-9._/-]."
        )
    return normalized


def validate_webdav_url(url):
    if not isinstance(url, str) or not url or any(ch.isspace() for ch in url):
        raise SyncError("WebDAV URL must be a non-empty URL without whitespace.")
    try:
        parsed = urllib.parse.urlsplit(url)
    except ValueError as exc:
        raise SyncError(f"Invalid WebDAV URL: {exc}") from exc
    if parsed.username is not None or parsed.password is not None:
        raise SyncError(
            "WebDAV URL must not contain credentials; use --account and --password instead."
        )
    if parsed.query or parsed.fragment:
        raise SyncError("WebDAV URL must not contain a query string or fragment.")
    scheme = parsed.scheme.lower()
    if scheme not in ("https", "http"):
        raise SyncError(
            "WebDAV URL must use https:// (plain http:// is only allowed for localhost testing)."
        )
    try:
        port = parsed.port
    except ValueError as exc:
        raise SyncError(f"Invalid WebDAV URL port: {exc}") from exc
    host = parsed.hostname
    if not host:
        raise SyncError("WebDAV URL is missing a host name.")
    if scheme == "http":
        if host.lower() not in ("127.0.0.1", "localhost"):
            raise SyncError(
                "WebDAV URL must use https://; plain http:// is only allowed for 127.0.0.1 or localhost."
            )
    if not parsed.netloc or port == 0:
        raise SyncError("WebDAV URL is missing a valid host or port.")
    return url


def validate_credentials(account, password):
    if not isinstance(account, str) or account == "":
        raise SyncError(
            "WebDAV account is required; provide --account or SNOW_SHOT_WEBDAV_ACCOUNT."
        )
    if "\r" in account or "\n" in account:
        raise SyncError("WebDAV account must not contain line breaks.")
    if not isinstance(password, str) or password == "":
        raise SyncError(
            "WebDAV password is required; provide --password, --password-stdin, "
            "SNOW_SHOT_WEBDAV_PASSWORD, or run interactively."
        )
    if "\r" in password or "\n" in password:
        raise SyncError("WebDAV password must not contain line breaks.")
    return account, password


def _reject_json_constant(token):
    raise ValueError(f"unsupported JSON constant {token}")


def parse_json_object(payload, label):
    try:
        text = payload.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise SyncError(f"Invalid configuration archive: {label} is not valid UTF-8.") from exc
    try:
        parsed = json.loads(text, parse_constant=_reject_json_constant)
    except (ValueError, json.JSONDecodeError) as exc:
        raise SyncError(f"Invalid configuration archive: {label} is not valid JSON.") from exc
    if not isinstance(parsed, dict):
        raise SyncError(f"Invalid configuration archive: {label} must contain a JSON object.")
    return parsed


def is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def is_positive_int(value):
    return is_int(value) and value > 0


def schema_version_of(doc):
    storage = doc.get("storage")
    if not isinstance(storage, dict):
        raise SyncError(
            "Local configuration is missing storage.schema_version (expected a positive integer)."
        )
    schema = storage.get("schema_version")
    if not is_positive_int(schema):
        raise SyncError(
            "Local configuration has an invalid storage.schema_version (expected a positive integer)."
        )
    return schema


def flatten_config(doc):
    flat = {}
    for group, value in doc.items():
        if not isinstance(group, str) or group.startswith("_"):
            continue
        if not isinstance(value, dict):
            continue
        for key, setting in value.items():
            if not isinstance(key, str):
                continue
            flat[f"{group}/{key}"] = setting
    return flat


def redact_credentials(flat):
    out = copy.deepcopy(flat)
    omitted = []

    cloud_key = "cloud_upload/configuration"
    cloud = out.get(cloud_key)
    if isinstance(cloud, dict):
        profiles = cloud.get("configurations")
        if isinstance(profiles, list):
            for profile in profiles:
                if not isinstance(profile, dict):
                    continue
                raw_id = profile.get("id")
                profile_id = raw_id if isinstance(raw_id, str) else ""
                omitted.append("cloud:" + profile_id)
                for field in ("access_key_id", "secret_access_key", "session_token"):
                    profile[field] = ""

    api_keys = (
        ("api_configuration/custom_models", ""),
        ("api_configuration/text_translation", "translation:"),
    )
    for key, prefix in api_keys:
        models = out.get(key)
        if not isinstance(models, list):
            continue
        for model in models:
            if not isinstance(model, dict):
                continue
            raw_id = model.get("id")
            model_id = raw_id if isinstance(raw_id, str) else ""
            omitted.append(prefix + model_id)
            model["api_key"] = ""

    return out, omitted


def prepare_archive_config(doc, redact=True):
    schema = schema_version_of(doc)
    flat = flatten_config(doc)
    prepared = {
        key: copy.deepcopy(value)
        for key, value in flat.items()
        if key not in EXCLUDED_ARCHIVE_KEYS
    }
    if redact:
        prepared, redacted = redact_credentials(prepared)
    else:
        redacted = []
    return prepared, schema, redacted


def utc_timestamp_ms():
    now = datetime.now(timezone.utc)
    return now.strftime("%Y-%m-%dT%H:%M:%S.") + f"{now.microsecond // 1000:03d}Z"


def compact_json_bytes(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def build_archive(flat_config, schema_version, redacted_credentials,
                  app_version=APP_VERSION, created=None):
    if not is_positive_int(schema_version):
        raise SyncError("schema_version must be a positive integer.")
    if not isinstance(redacted_credentials, list) or not all(
        isinstance(item, str) for item in redacted_credentials
    ):
        raise SyncError("redacted_credentials must be a list of strings.")
    manifest = {
        "format": ARCHIVE_FORMAT,
        "format_version": ARCHIVE_FORMAT_VERSION,
        "schema_version": schema_version,
        "app_version": app_version,
        "created": created if created is not None else utc_timestamp_ms(),
        "redacted_credentials": list(redacted_credentials),
    }
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("manifest.json", compact_json_bytes(manifest))
        archive.writestr("config.json", compact_json_bytes(flat_config))
    return buffer.getvalue()


def read_archive(data):
    if not isinstance(data, (bytes, bytearray)) or len(data) == 0:
        raise SyncError("Invalid configuration archive: the file is empty.")
    try:
        with zipfile.ZipFile(io.BytesIO(bytes(data))) as archive:
            infos = archive.infolist()
            if len(infos) > MAX_ARCHIVE_ENTRIES:
                raise SyncError("Invalid configuration archive: too many ZIP entries.")
            if len(infos) != 2:
                raise SyncError(
                    "Invalid configuration archive: expected exactly manifest.json and config.json."
                )
            names = []
            for info in infos:
                name = info.filename
                if name not in ("manifest.json", "config.json"):
                    raise SyncError(
                        f"Invalid configuration archive: unexpected entry '{name}'."
                    )
                if name in names:
                    raise SyncError(
                        f"Invalid configuration archive: duplicate entry '{name}'."
                    )
                if info.flag_bits & 0x1:
                    raise SyncError("Invalid configuration archive: encrypted entries are not supported.")
                mode = (info.external_attr >> 16) & 0o170000
                if mode not in (0, 0o100000):
                    raise SyncError(
                        f"Invalid configuration archive: entry '{name}' is not a regular file."
                    )
                names.append(name)
            if set(names) != {"manifest.json", "config.json"}:
                raise SyncError(
                    "Invalid configuration archive: expected exactly manifest.json and config.json."
                )
            limits = {
                "manifest.json": MAX_MANIFEST_BYTES,
                "config.json": MAX_CONFIG_BYTES,
            }
            payloads = {}
            for name in ("manifest.json", "config.json"):
                info = archive.getinfo(name)
                limit = limits[name]
                if info.file_size < 0 or info.file_size > limit:
                    raise SyncError(
                        f"Invalid configuration archive: {name} exceeds the size limit."
                    )
                with archive.open(info) as stream:
                    payload = stream.read(limit + 1)
                if len(payload) > limit or len(payload) != info.file_size:
                    raise SyncError(
                        f"Invalid configuration archive: {name} is truncated or exceeds the size limit."
                    )
                payloads[name] = payload
    except SyncError:
        raise
    except (zipfile.BadZipFile, zlib.error, EOFError, RuntimeError, OSError,
            ValueError, NotImplementedError, OverflowError) as exc:
        raise SyncError(f"Invalid configuration archive: not a readable ZIP file ({exc}).") from exc

    manifest = parse_json_object(payloads["manifest.json"], "manifest.json")
    if manifest.get("format") != ARCHIVE_FORMAT:
        raise SyncError(
            "Invalid configuration archive: not a Snow Shot configuration archive (wrong format)."
        )
    format_version = manifest.get("format_version")
    if not is_int(format_version):
        raise SyncError(
            "Invalid configuration archive: manifest format_version must be an integer."
        )
    if format_version > ARCHIVE_FORMAT_VERSION:
        raise SyncError(
            "Invalid configuration archive: it was created by a newer version of Snow Shot "
            f"(format_version {format_version})."
        )
    if format_version != ARCHIVE_FORMAT_VERSION:
        raise SyncError(
            f"Invalid configuration archive: unsupported format_version {format_version}."
        )
    schema_version = manifest.get("schema_version")
    if not is_positive_int(schema_version):
        raise SyncError(
            "Invalid configuration archive: manifest schema_version must be a positive integer."
        )
    redacted = manifest.get("redacted_credentials")
    if not isinstance(redacted, list) or not all(isinstance(item, str) for item in redacted):
        raise SyncError(
            "Invalid configuration archive: manifest redacted_credentials must be an array of strings."
        )
    config = parse_json_object(payloads["config.json"], "config.json")
    if not config:
        raise SyncError(
            "Invalid configuration archive: config.json contains no settings."
        )
    for key in config:
        if not isinstance(key, str) or "/" not in key:
            raise SyncError(
                "Invalid configuration archive: config.json keys must look like 'group/key'."
            )
        group, rest = key.split("/", 1)
        if not group or not rest:
            raise SyncError(
                "Invalid configuration archive: config.json keys must look like 'group/key'."
            )
    return Archive(manifest, config)


def json_equal(left, right):
    if isinstance(left, bool) or isinstance(right, bool):
        return isinstance(left, bool) and isinstance(right, bool) and left == right
    if isinstance(left, (int, float)) and isinstance(right, (int, float)):
        return left == right
    if isinstance(left, dict) and isinstance(right, dict):
        if set(left.keys()) != set(right.keys()):
            return False
        return all(json_equal(left[key], right[key]) for key in left)
    if isinstance(left, list) and isinstance(right, list):
        return len(left) == len(right) and all(
            json_equal(a, b) for a, b in zip(left, right)
        )
    return type(left) is type(right) and left == right


def _group_member(document, group, rest):
    value = document.get(group)
    if not isinstance(value, dict) or rest not in value:
        return None
    return value[rest]


def _merge_group_member(document, key, value):
    group, rest = key.split("/", 1)
    group_value = document.get(group)
    if not isinstance(group_value, dict):
        group_value = {}
        document[group] = group_value
    group_value[rest] = copy.deepcopy(value)


def _restore_credentials(doc, local_doc, archive_keys, redacted_ids):
    redacted = set(redacted_ids)
    restored = 0

    api_specs = (
        ("api_configuration/custom_models", "", ("base_url",)),
        ("api_configuration/text_translation", "translation:",
         ("endpoint", "provider", "application_id")),
    )
    for key, prefix, match_fields in api_specs:
        if key not in archive_keys:
            continue
        group, rest = key.split("/", 1)
        models = _group_member(doc, group, rest)
        existing = _group_member(local_doc, group, rest)
        if not isinstance(models, list) or not isinstance(existing, list):
            continue
        for model in models:
            if not isinstance(model, dict):
                continue
            model_id = model.get("id")
            if not isinstance(model_id, str):
                continue
            if prefix + model_id not in redacted:
                continue
            for previous in existing:
                if not isinstance(previous, dict):
                    continue
                if not json_equal(previous.get("id"), model_id):
                    continue
                if not all(
                    json_equal(previous.get(field), model.get(field))
                    for field in match_fields
                ):
                    continue
                if "api_key" in previous:
                    model["api_key"] = copy.deepcopy(previous["api_key"])
                    restored += 1
                break

    cloud_key = "cloud_upload/configuration"
    if cloud_key in archive_keys:
        group, rest = cloud_key.split("/", 1)
        cloud = _group_member(doc, group, rest)
        local_cloud = _group_member(local_doc, group, rest)
        if isinstance(cloud, dict) and isinstance(local_cloud, dict):
            profiles = cloud.get("configurations")
            previous_profiles = local_cloud.get("configurations")
            if isinstance(profiles, list) and isinstance(previous_profiles, list):
                match_fields = (
                    "id", "protocol", "endpoint", "region", "bucket", "addressing_style",
                )
                for profile in profiles:
                    if not isinstance(profile, dict):
                        continue
                    profile_id = profile.get("id")
                    id_text = profile_id if isinstance(profile_id, str) else ""
                    if "cloud:" + id_text not in redacted:
                        continue
                    for previous in previous_profiles:
                        if not isinstance(previous, dict):
                            continue
                        if not all(
                            json_equal(previous.get(field), profile.get(field))
                            for field in match_fields
                        ):
                            continue
                        copied = False
                        for field in ("access_key_id", "secret_access_key", "session_token"):
                            if field in previous:
                                profile[field] = copy.deepcopy(previous[field])
                                copied = True
                        if copied:
                            restored += 1
                        break
    return restored


def merge_archive_into_local(local_doc, archive_config, manifest):
    if local_doc is None:
        doc = {}
        applied = 0
        for key, value in archive_config.items():
            group = key.split("/", 1)[0]
            if group.startswith("_"):
                continue
            _merge_group_member(doc, key, value)
            applied += 1
        storage = doc.get("storage")
        if not isinstance(storage, dict):
            storage = {}
            doc["storage"] = storage
        storage["schema_version"] = manifest["schema_version"]
        return doc, applied, 0

    local_schema = schema_version_of(local_doc)
    doc = copy.deepcopy(local_doc)
    applied = 0
    for key, value in archive_config.items():
        group = key.split("/", 1)[0]
        if group.startswith("_"):
            continue
        _merge_group_member(doc, key, value)
        applied += 1
    storage = doc.get("storage")
    if not isinstance(storage, dict):
        storage = {}
        doc["storage"] = storage
    storage["schema_version"] = local_schema
    restored = _restore_credentials(
        doc, local_doc, set(archive_config.keys()), manifest["redacted_credentials"]
    )
    return doc, applied, restored


def load_local_config(path):
    path = Path(path)
    if not path.exists():
        raise SyncError(f"Local SnowShot configuration not found: {path}")
    if not path.is_file():
        raise SyncError(f"Local SnowShot configuration path is not a file: {path}")
    try:
        raw = path.read_bytes()
    except OSError as exc:
        raise SyncError(f"Could not read local configuration {path}: {exc}") from exc
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise SyncError(f"Local configuration is not valid UTF-8: {path}") from exc
    try:
        doc = json.loads(text, parse_constant=_reject_json_constant)
    except (ValueError, json.JSONDecodeError) as exc:
        raise SyncError(f"Local configuration is not valid JSON: {path}") from exc
    if not isinstance(doc, dict):
        raise SyncError(f"Local configuration must be a JSON object: {path}")
    return raw, doc


def _origin(url):
    parsed = urllib.parse.urlsplit(url)
    scheme = parsed.scheme.lower()
    port = parsed.port
    if port is None:
        port = 443 if scheme == "https" else 80 if scheme == "http" else 0
    return (scheme, (parsed.hostname or "").lower(), port)


class _NoRedirectHandler(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


class WebDAVClient:
    def __init__(self, base_url, account, password, timeout=30.0):
        self.base_url = base_url
        self.timeout = float(timeout)
        token = base64.b64encode(f"{account}:{password}".encode("utf-8")).decode("ascii")
        self._auth_header = "Basic " + token
        self._opener = urllib.request.build_opener(_NoRedirectHandler())

    def _url(self, path, collection=False):
        quoted = "/".join(
            urllib.parse.quote(segment, safe="") for segment in path.split("/")
        )
        base = self.base_url.rstrip("/")
        suffix = "/" if collection else ""
        return f"{base}/{quoted}{suffix}"

    def _timeout_text(self):
        return f"{self.timeout:g}"

    def _send(self, method, url, data=None, extra_headers=None):
        headers = {
            "User-Agent": USER_AGENT,
            "Authorization": self._auth_header,
        }
        if extra_headers:
            headers.update(extra_headers)
        request = urllib.request.Request(url, data=data, headers=headers, method=method)
        try:
            with self._opener.open(request, timeout=self.timeout) as response:
                status = response.status
                payload = response.read(MAX_RESPONSE_BYTES + 1)
                if len(payload) > MAX_RESPONSE_BYTES:
                    raise SyncError(
                        "WebDAV response exceeded the 16 MiB response size limit."
                    )
                return status, payload, response.headers
        except urllib.error.HTTPError as exc:
            code = exc.code
            response_headers = exc.headers
            try:
                exc.read(4096)
            except Exception:
                pass
            try:
                exc.close()
            except Exception:
                pass
            return code, None, response_headers
        except urllib.error.URLError as exc:
            reason = exc.reason
            if isinstance(reason, (socket.timeout, TimeoutError)):
                raise SyncError(
                    f"WebDAV request timed out after {self._timeout_text()}s during {method}."
                ) from exc
            if isinstance(reason, ssl.SSLError):
                raise SyncError(f"TLS error during WebDAV {method}: {reason}") from exc
            raise SyncError(f"Network error during WebDAV {method}: {reason}") from exc
        except (socket.timeout, TimeoutError) as exc:
            raise SyncError(
                f"WebDAV request timed out after {self._timeout_text()}s during {method}."
            ) from exc
        except ssl.SSLError as exc:
            raise SyncError(f"TLS error during WebDAV {method}: {exc}") from exc
        except http.client.HTTPException as exc:
            raise SyncError(
                f"Invalid WebDAV response during {method}: {exc.__class__.__name__}"
            ) from exc
        except OSError as exc:
            raise SyncError(f"Network error during WebDAV {method}: {exc}") from exc

    def _raise_status(self, action, status):
        if status in (401, 403):
            raise SyncError(
                f"Authentication failed (HTTP {status}) while trying to {action}: "
                "check the WebDAV account, app password and folder permissions."
            )
        if status == 404:
            raise SyncError(f"Remote path not found (HTTP 404) while trying to {action}.")
        if status in (409, 507):
            raise SyncError(
                f"Remote directory or storage problem (HTTP {status}) while trying to {action}."
            )
        if 500 <= status <= 599:
            raise SyncError(
                f"WebDAV server error (HTTP {status}) while trying to {action}."
            )
        raise SyncError(
            f"Unexpected WebDAV response (HTTP {status}) while trying to {action}."
        )

    def get(self, path):
        url = self._url(path)
        redirects = 0
        current = url
        while True:
            status, payload, headers = self._send("GET", current)
            if status in REDIRECT_STATUSES:
                if redirects >= 3:
                    raise SyncError(
                        "Too many redirects while downloading the remote backup (limit 3)."
                    )
                location = headers.get("Location") if headers is not None else None
                if not location:
                    raise SyncError(
                        "WebDAV redirect response is missing a Location header."
                    )
                target = urllib.parse.urljoin(current, location)
                if _origin(target) != _origin(self.base_url):
                    raise SyncError(
                        "Refusing cross-origin redirect while downloading the remote backup."
                    )
                redirects += 1
                current = target
                continue
            if status == 404:
                return None
            if status == 200:
                return payload
            self._raise_status(f"download {path}", status)

    def put(self, path, data, content_type="application/zip"):
        url = self._url(path)
        headers = {
            "Content-Type": content_type,
            "Content-Length": str(len(data)),
        }
        status, _, _ = self._send("PUT", url, data=data, extra_headers=headers)
        if status in (200, 201, 204):
            return
        if status in REDIRECT_STATUSES:
            raise SyncError(
                f"Refusing to follow redirect (HTTP {status}) while uploading {path}."
            )
        self._raise_status(f"upload {path}", status)

    def mkcol(self, directory):
        url = self._url(directory, collection=True)
        status, _, _ = self._send("MKCOL", url)
        if status in (200, 201, 204, 301, 302, 405):
            return
        if status in (401, 403):
            raise SyncError(
                f"Authentication failed (HTTP {status}) while creating remote directory "
                f"{directory}: check the WebDAV account, app password and folder permissions."
            )
        if status == 409:
            raise SyncError(
                f"Could not create remote directory '{directory}' (HTTP 409): "
                "a parent directory is missing."
            )
        if status == 404:
            raise SyncError(
                f"Could not create remote directory '{directory}' (HTTP 404): parent collection not found."
            )
        if status == 507:
            raise SyncError(
                f"Could not create remote directory '{directory}' (HTTP 507): remote storage is full."
            )
        self._raise_status(f"create remote directory {directory}", status)

    def ensure_parents(self, remote_path):
        segments = remote_path.split("/")
        for count in range(1, len(segments)):
            self.mkcol("/".join(segments[:count]))


def stdin_is_interactive():
    stream = sys.stdin
    if stream is None or not hasattr(stream, "isatty"):
        return False
    try:
        if not stream.isatty():
            return False
    except (OSError, ValueError):
        return False
    if os.name == "nt":
        # On Windows, NUL is a character device and isatty() reports True for it.
        try:
            import ctypes
            import msvcrt
            handle = msvcrt.get_osfhandle(stream.fileno())
            mode = ctypes.c_ulong()
            return bool(
                ctypes.windll.kernel32.GetConsoleMode(
                    ctypes.c_void_p(handle), ctypes.byref(mode)
                )
            )
        except Exception:
            return False
    return True


def resolve_argument(args, name, env_name, default=None):
    value = getattr(args, name, None)
    if value is not None:
        return value
    env_value = os.environ.get(env_name)
    if env_value:
        return env_value
    return default


def resolve_password(args):
    explicit = getattr(args, "password", None)
    use_stdin = getattr(args, "password_stdin", False)
    if explicit is not None and use_stdin:
        raise SyncError("Use either --password or --password-stdin, not both.")
    if explicit is not None:
        password = explicit
    elif use_stdin:
        line = sys.stdin.readline()
        if line == "":
            raise SyncError("No password was provided on standard input.")
        if line.endswith("\n"):
            line = line[:-1]
        if line.endswith("\r"):
            line = line[:-1]
        password = line
    else:
        env_password = os.environ.get("SNOW_SHOT_WEBDAV_PASSWORD")
        if env_password:
            password = env_password
        elif stdin_is_interactive():
            password = getpass.getpass("WebDAV app password: ")
        else:
            raise SyncError(
                "WebDAV password is required; provide --password, --password-stdin, "
                "SNOW_SHOT_WEBDAV_PASSWORD, or run interactively."
            )
    if password == "":
        raise SyncError("WebDAV password must not be empty.")
    return password


def encode_local_document(doc):
    return compact_json_bytes(doc)


def _next_backup_path(target, now_utc):
    moment = now_utc
    while True:
        stamp = moment.strftime("%Y%m%d-%H%M%S")
        candidate = target.with_name(f"{target.name}.pre-webdav-{stamp}.bak")
        if not candidate.exists():
            return candidate
        moment = moment + timedelta(seconds=1)


def create_local_backup(target, raw_bytes):
    now_utc = datetime.now(timezone.utc)
    last_error = None
    for _ in range(10):
        candidate = _next_backup_path(target, now_utc)
        flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_BINARY", 0)
        try:
            fd = os.open(str(candidate), flags, 0o600)
        except FileExistsError:
            now_utc = now_utc + timedelta(seconds=1)
            continue
        except OSError as exc:
            raise SyncError(
                f"Could not create local rollback backup {candidate}: {exc}"
            ) from exc
        try:
            with os.fdopen(fd, "wb") as handle:
                handle.write(raw_bytes)
                handle.flush()
                os.fsync(handle.fileno())
        except OSError as exc:
            last_error = exc
            try:
                candidate.unlink()
            except OSError:
                pass
            raise SyncError(
                f"Could not write local rollback backup {candidate}: {exc}"
            ) from exc
        return candidate
    raise SyncError(
        f"Could not choose a unique local rollback backup name ({last_error})."
    )


def atomic_write_local_config(target, payload, existing_mode=None):
    try:
        target.parent.mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        raise SyncError(f"Could not create configuration directory {target.parent}: {exc}") from exc
    tmp_path = None
    try:
        fd, tmp_name = tempfile.mkstemp(
            prefix=f".{target.name}.", suffix=".tmp", dir=str(target.parent)
        )
        tmp_path = Path(tmp_name)
        with os.fdopen(fd, "wb") as handle:
            handle.write(payload)
            handle.flush()
            os.fsync(handle.fileno())
        if existing_mode is not None:
            try:
                os.chmod(tmp_path, existing_mode)
            except OSError:
                pass
        os.replace(str(tmp_path), str(target))
        tmp_path = None
    except OSError as exc:
        raise SyncError(f"Could not write local configuration {target}: {exc}") from exc
    finally:
        if tmp_path is not None:
            try:
                tmp_path.unlink()
            except OSError:
                pass


def build_client(args):
    url = resolve_argument(args, "url", "SNOW_SHOT_WEBDAV_URL", DEFAULT_URL)
    validate_webdav_url(url)
    remote_raw = resolve_argument(
        args, "remote", "SNOW_SHOT_WEBDAV_REMOTE", DEFAULT_REMOTE
    )
    remote = normalize_remote(remote_raw)
    account = resolve_argument(args, "account", "SNOW_SHOT_WEBDAV_ACCOUNT", "")
    password = resolve_password(args)
    validate_credentials(account, password)
    timeout = getattr(args, "timeout", None)
    if timeout is None:
        timeout = 30.0
    if not math.isfinite(timeout) or timeout <= 0:
        raise SyncError("timeout must be a positive number of seconds.")
    client = WebDAVClient(url, account, password, timeout=timeout)
    return client, remote


def command_status(args):
    config_path = Path(getattr(args, "config", None) or default_config_path())
    client, remote = build_client(args)
    redact = not getattr(args, "include_credentials", False)
    _, doc = load_local_config(config_path)
    prepared, _, _ = prepare_archive_config(doc, redact=redact)
    remote_bytes = client.get(remote)
    if remote_bytes is None:
        print("Remote backup not found (not uploaded yet)")
        return 0
    archive = read_archive(remote_bytes)
    manifest = archive.manifest
    created = manifest.get("created")
    app_version = manifest.get("app_version")
    print(f"Remote backup: {remote}")
    print(f"  created: {created if isinstance(created, str) else 'unknown'}")
    print(f"  app_version: {app_version if isinstance(app_version, str) else 'unknown'}")
    print(f"  schema_version: {manifest['schema_version']}")
    print(f"  size: {len(remote_bytes)} bytes")
    print(f"  settings: {len(archive.config)}")
    print(f"  redacted_credentials: {len(manifest['redacted_credentials'])}")
    if json_equal(archive.config, prepared):
        print("State: In sync")
    else:
        print("State: Different")
    return 0


def command_backup(args):
    config_path = Path(getattr(args, "config", None) or default_config_path())
    client, remote = build_client(args)
    redact = not getattr(args, "include_credentials", False)
    _, doc = load_local_config(config_path)
    prepared, schema, redacted = prepare_archive_config(doc, redact=redact)
    archive_bytes = build_archive(prepared, schema, redacted)
    digest = hashlib.sha256(archive_bytes).hexdigest()

    remote_bytes = client.get(remote)
    remote_config = None
    if remote_bytes is not None:
        try:
            remote_archive = read_archive(remote_bytes)
            remote_config = remote_archive.config
        except SyncError as exc:
            print(
                f"warning: remote archive could not be parsed ({exc}); "
                "backing up the raw remote bytes before overwriting.",
                file=sys.stderr,
            )
    if remote_config is not None and json_equal(remote_config, prepared):
        print(f"Already up to date: {remote} matches the local configuration.")
        return 0

    if remote_bytes is None:
        client.ensure_parents(remote)
    bak_remote = None
    if remote_bytes is not None:
        bak_remote = remote + ".bak"
        client.put(bak_remote, remote_bytes)
    client.put(remote, archive_bytes)

    readback = client.get(remote)
    if readback is None:
        raise SyncError("Upload verification failed: remote backup is missing after upload.")
    readback_digest = hashlib.sha256(readback).hexdigest()
    if readback_digest != digest or readback != archive_bytes:
        raise SyncError(
            "Upload verification failed: remote bytes do not match the uploaded archive (sha256 mismatch)."
        )
    print(f"Uploaded configuration archive: {remote}")
    print(f"  local_archive_size: {len(archive_bytes)} bytes")
    print(f"  remote_size: {len(readback)} bytes")
    print(f"  sha256: {digest}")
    print(f"  schema_version: {schema}")
    print(f"  redacted_credentials: {len(redacted)}")
    print(f"  remote_backup: {bak_remote if bak_remote is not None else 'none'}")
    return 0


def command_restore(args):
    config_path = Path(getattr(args, "config", None) or default_config_path())
    client, remote = build_client(args)
    remote_bytes = client.get(remote)
    if remote_bytes is None:
        raise SyncError(f"Remote backup not found (HTTP 404): {remote}")
    archive = read_archive(remote_bytes)

    local_raw = None
    local_doc = None
    if config_path.exists():
        if not config_path.is_file():
            raise SyncError(f"Local configuration path is not a file: {config_path}")
        local_raw, local_doc = load_local_config(config_path)

    if local_doc is not None:
        local_schema = schema_version_of(local_doc)
        remote_schema = archive.manifest["schema_version"]
        if remote_schema > local_schema:
            raise SyncError(
                "Remote archive was created by a newer version of Snow Shot "
                f"(schema_version {remote_schema}) than the local configuration "
                f"(schema_version {local_schema}). Update Snow Shot before restoring."
            )
        if remote_schema < local_schema:
            raise SyncError(
                f"Remote archive uses schema_version {remote_schema}, but the local "
                f"configuration uses schema_version {local_schema}. Use Snow Shot's built-in "
                "Import Configuration feature to migrate the archive instead of this script."
            )

    doc, applied, restored = merge_archive_into_local(
        local_doc, archive.config, archive.manifest
    )

    if not getattr(args, "yes", False):
        if not stdin_is_interactive():
            raise SyncError(
                f"Refusing to overwrite {config_path} without --yes in a non-interactive session."
            )
        answer = input(f"Overwrite {config_path}? [y/N] ").strip().lower()
        if answer not in ("y", "yes"):
            raise SyncError("Restore cancelled; the local configuration was not changed.")

    backup_path = None
    if local_doc is not None:
        backup_path = create_local_backup(config_path, local_raw)
    existing_mode = None
    if local_doc is not None:
        try:
            existing_mode = os.stat(config_path).st_mode & 0o777
        except OSError:
            existing_mode = None
    atomic_write_local_config(
        config_path, encode_local_document(doc), existing_mode=existing_mode
    )

    if local_doc is None:
        print(
            "Local configuration did not exist; created it from the remote archive: "
            f"{config_path}"
        )
    else:
        print(f"Restored configuration: {config_path}")
    print(f"  applied_settings: {applied}")
    print(f"  restored_credentials: {restored}")
    print(f"  local_backup: {backup_path if backup_path is not None else 'none'}")
    print(
        "Restart SnowShot before changing settings so the old in-memory configuration "
        "is not written back."
    )
    return 0


def _positive_timeout(text):
    try:
        value = float(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("timeout must be a number") from exc
    if not math.isfinite(value) or value <= 0:
        raise argparse.ArgumentTypeError("timeout must be a positive number of seconds")
    return value


def _add_common_arguments(parser):
    parser.add_argument(
        "--config", metavar="PATH", default=argparse.SUPPRESS,
        help="Local SnowShot config.json path (default: platform-specific SnowShot data folder).",
    )
    parser.add_argument(
        "--url", metavar="URL", default=argparse.SUPPRESS,
        help=f"WebDAV base URL (env SNOW_SHOT_WEBDAV_URL; default {DEFAULT_URL}).",
    )
    parser.add_argument(
        "--account", metavar="ACCOUNT", default=argparse.SUPPRESS,
        help="WebDAV account, e.g. the Jianguoyun email (env SNOW_SHOT_WEBDAV_ACCOUNT).",
    )
    parser.add_argument(
        "--password", metavar="PASSWORD", default=argparse.SUPPRESS,
        help="WebDAV app password (env SNOW_SHOT_WEBDAV_PASSWORD). Prefer --password-stdin or the env var.",
    )
    parser.add_argument(
        "--password-stdin", action="store_true", default=argparse.SUPPRESS,
        help="Read the WebDAV app password from the first line of standard input.",
    )
    parser.add_argument(
        "--remote", metavar="PATH", default=argparse.SUPPRESS,
        help=f"Remote archive path on the WebDAV server (env SNOW_SHOT_WEBDAV_REMOTE; default {DEFAULT_REMOTE}).",
    )
    parser.add_argument(
        "--timeout", metavar="SECONDS", type=_positive_timeout, default=argparse.SUPPRESS,
        help="Network timeout in seconds (default 30).",
    )


def build_parser():
    parser = argparse.ArgumentParser(
        prog="snow-shot-webdav-sync.py",
        description=(
            "Back up and restore SnowShot configuration through WebDAV "
            "(default: Jianguoyun / 坚果云). Archives match SnowShot's built-in "
            "Export/Import Configuration format."
        ),
        epilog=(
            "Quit SnowShot before backing up so pending changes are flushed. "
            "After restoring, restart SnowShot before changing settings."
        ),
    )
    _add_common_arguments(parser)
    subparsers = parser.add_subparsers(dest="command", required=True)

    status_parser = subparsers.add_parser(
        "status", help="Compare the remote archive with the local configuration."
    )
    _add_common_arguments(status_parser)
    status_parser.add_argument(
        "--include-credentials", action="store_true",
        help="Compare unredacted credentials too (only matches archives uploaded with --include-credentials).",
    )
    status_parser.set_defaults(handler=command_status)

    backup_parser = subparsers.add_parser(
        "backup", help="Upload the local configuration archive (redacted by default)."
    )
    _add_common_arguments(backup_parser)
    backup_parser.add_argument(
        "--include-credentials", action="store_true",
        help="Upload API keys and cloud credentials instead of redacting them.",
    )
    backup_parser.set_defaults(handler=command_backup)

    restore_parser = subparsers.add_parser(
        "restore", help="Download and apply the remote archive to the local configuration."
    )
    _add_common_arguments(restore_parser)
    restore_parser.add_argument(
        "--yes", action="store_true", help="Confirm overwriting the local configuration without prompting."
    )
    restore_parser.set_defaults(handler=command_restore)
    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.handler(args)
    except SyncError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("error: interrupted", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
