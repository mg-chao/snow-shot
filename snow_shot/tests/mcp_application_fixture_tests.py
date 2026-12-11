"""Production ApplicationController router coverage with isolated temporary storage.

Exercises real media models, file outputs, and a local HTTP translation fixture
without external providers or recording devices by default. --recording adds a
brief native desktop region recording with both audio inputs disabled.
"""
import argparse
import base64
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import threading
import time
import zlib
import zipfile

from mcp_fixture_tests import Client


class LocalProvider:
    """Exercise the actual asynchronous network provider with bounded loopback replies."""
    def __enter__(self):
        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_GET(self):
                if not self.path.startswith("/api/v2/chat/models"):
                    self.send_error(404)
                    return
                body = json.dumps({"data": [{"model": "fixture", "name": "Local fixture",
                                             "translation_mode": "default"}]}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_POST(self):
                size = int(self.headers.get("Content-Length", "0"))
                if self.path != "/api/v1/chat/completions" or size > 65536:
                    self.send_error(400)
                    return
                json.loads(self.rfile.read(size))
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Connection", "close")
                self.end_headers()
                for content in ("Local ", "translation"):
                    self.wfile.write(b"data: " + json.dumps(
                        {"choices": [{"delta": {"content": content}}]}).encode() + b"\n\n")
                    self.wfile.flush()
                    time.sleep(.025)
                self.wfile.write(b"data: [DONE]\n\n")
                self.close_connection = True

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        return f"http://127.0.0.1:{self.server.server_port}"

    def __exit__(self, *_):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2)


def exercise_administration(client, directory):
    permissions = client.tool("snow_shot_permissions_get")["result"]["permissions"]
    screen_recording = next(item for item in permissions if item["id"] == "screen-recording")
    assert all(item["status"] != "checking" for item in permissions), permissions
    # Requesting a missing permission can display a macOS prompt. This fixture
    # exercises the request route only when it is already granted.
    if screen_recording["status"] == "granted":
        requested = client.tool("snow_shot_permissions_request", {
            "permission": "screen-recording", "open_settings": False})["result"]["permissions"]
        assert any(item["id"] == "screen-recording" for item in requested)
    # Cancel is a successful no-op when the updater has no active operation.
    assert client.tool("snow_shot_updates_action", {"action": "cancel"})["result"]["state"]
    target = directory / "settings-action-export.zip"
    assert client.tool("snow_shot_settings_action", {
        "field_id": "configuration.export", "path": str(target),
        "expected_revision": client.tool("snow_shot_settings_get")["revision"]})["result"]["credentials_redacted"]
    assert target.is_file()
    deadline = time.monotonic() + 10
    while True:
        catalog = client.tool("snow_shot_translation_catalog")["result"]
        if any(model["id"] == "fixture" for model in catalog["models"]):
            break
        assert time.monotonic() < deadline, catalog
        time.sleep(.02)
    assert catalog["languages"]
    job = await_job(client, client.tool("snow_shot_translation_start", {
        "texts": ["hello"], "model_id": "fixture", "source_language": "en", "target_language": "ja"}))
    assert job["result"]["units"][0]["text"] == "Local translation", job
    retry = await_job(client, client.tool("snow_shot_translation_start", {"retry_job_id": job["job_id"]}))
    assert retry["result"]["units"][0]["text"] == "Local translation", retry


def exercise_modern_administration(bridge, descriptor):
    client = Client(bridge, descriptor, tasks=True)
    try:
        created = client.tool("snow_shot_translation_start", {
            "texts": ["hello"], "model_id": "fixture", "source_language": "en", "target_language": "ja"})
        assert created["resultType"] == "task", created
        deadline = time.monotonic() + 10
        while True:
            task = client.request("tasks/get", {"taskId": created["taskId"]})
            if task["status"] != "working":
                break
            assert time.monotonic() < deadline, task
            time.sleep(.025)
        assert task["status"] == "completed" and "Local translation" in json.dumps(task), task
    finally:
        client.close()


def png(path, width=80, height=60):
    def chunk(kind, payload):
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))
    pixels = b"".join(b"\0" + bytes((40, 150, 210, 255)) * width for _ in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(pixels)) + chunk(b"IEND", b""))


def dimensions(path):
    data = path.read_bytes()
    assert data.startswith(b"\x89PNG\r\n\x1a\n"), path
    return struct.unpack(">II", data[16:24])


def animated_image(path, kind, width, height):
    if kind == "gif":
        data = bytearray(base64.b64decode(
            "R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACwAAAAAAgAC"
            "AAAIBgABCAQQEAAh+QQBFAABACwAAAAAAgACAIEAgAAAAAAAAAAAAAAIBgABCAQQEAA7"))
        data[6:10] = struct.pack("<HH", width, height)
    elif kind == "webp":
        data = bytearray(base64.b64decode(
            "UklGRsYAAABXRUJQVlA4WAoAAAACAAAAAQAAAQAAQU5JTQYAAAAAAAAAAABBTk1GSgAAAAAAAAAAAAEA"
            "AAEAAGQAAAJWUDggMgAAADABAJ0BKgIAAgABQCYloAADcAD+8ut///mwP/bz/wR6Af//0uD//pcH//S4"
            "P/SkAAAAQU5NRkgAAAAAAAAAAAABAAABAADIAAAAVlA4IDAAAAA0AQCdASoCAAIAAAAmJaAAA3AA/vNpl"
            "//5sD/yD/5B9/v//00j/+mkf/00j5TQAAA="))
        data[24:30] = (width - 1).to_bytes(3, "little") + (height - 1).to_bytes(3, "little")
    else:
        assert kind == "apng", kind

        def chunk(chunk_type, payload):
            return (struct.pack(">I", len(payload)) + chunk_type + payload +
                    struct.pack(">I", zlib.crc32(chunk_type + payload)))

        data = b"\x89PNG\r\n\x1a\n" + chunk(
            b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
        data += chunk(b"acTL", struct.pack(">II", 2, 0))
        for index, color in enumerate(((255, 0, 0, 255), (0, 0, 255, 255))):
            data += chunk(b"fcTL", struct.pack(
                ">IIIIIHHBB", index, width, height, 0, 0, index + 1, 10, 0, 0))
            pixels = b"".join(b"\0" + bytes(color) * width for _ in range(height))
            compressed = zlib.compress(pixels)
            data += chunk(b"IDAT", compressed) if index == 0 else chunk(
                b"fdAT", struct.pack(">I", 2) + compressed)
        data += chunk(b"IEND", b"")
    path.write_bytes(data)


def assert_static_png(path, expected_size):
    assert dimensions(path) == expected_size, (path, dimensions(path), expected_size)
    data = path.read_bytes()
    position = 8
    while position < len(data):
        length = struct.unpack(">I", data[position:position + 4])[0]
        kind = data[position + 4:position + 8]
        assert kind != b"acTL", (path, "Export unexpectedly contains animation control")
        assert position + length + 12 <= len(data), path
        position += length + 12
        if kind == b"IEND":
            break
    assert position == len(data), path


def await_job(client, response):
    identifier = response["result"]["job_id"]
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        job = client.tool("snow_shot_job_get", {"job_id": identifier})["result"]
        if job["status"] != "running":
            assert job["status"] == "completed", job
            return job
        time.sleep(.02)
    raise AssertionError(f"job {identifier} did not complete")


def resource(client, uri):
    response = client.request("resources/read", {"uri": uri})
    contents = response["contents"]
    assert len(contents) == 1 and contents[0]["uri"] == uri, response
    result = json.loads(contents[0]["text"])
    assert result["ok"], result
    return result


def exercise_native_capture(client, directory):
    begun = client.tool("snow_shot_screenshot_begin", {
        "presentation": "silent", "target": "current_monitor", "capture_cursor": False})
    session_id = begun["result"]["session_id"]
    state = client.tool("snow_shot_screenshot_state", {"session_id": session_id})
    assert state["result"]["active"] and state["result"]["presentation"] == "silent", state
    x, y, width, height = state["result"]["canvas_bounds"]
    assert width >= 100 and height >= 100, state
    selected = client.tool("snow_shot_screenshot_set_selection", {
        "session_id": session_id, "expected_revision": begun["result"]["revision"],
        "type": "rectangle", "bounds": [x + 10, y + 10, 90, 90]})
    revision = selected["result"]["revision"]
    rendered = client.request("tools/call", {"name": "snow_shot_screenshot_render", "arguments": {
        "session_id": session_id, "expected_revision": revision}})
    assert not rendered.get("isError"), rendered
    image = next(block for block in rendered["content"] if block["type"] == "image")
    data = base64.b64decode(image["data"], validate=True)
    assert data.startswith(b"\x89PNG\r\n\x1a\n"), image
    result = rendered["structuredContent"]["result"]
    assert hashlib.sha256(data).hexdigest() == result["sha256"], result
    revision = result.get("revision", rendered["structuredContent"].get("revision", revision))
    target = directory / "native-screenshot.png"
    saved = client.tool("snow_shot_screenshot_save", {
        "session_id": session_id, "expected_revision": revision,
        "path": str(target), "format": "png"})
    assert target.is_file() and hashlib.sha256(target.read_bytes()).hexdigest() == \
        saved["result"]["sha256"], saved
    client.tool("snow_shot_screenshot_cancel", {"session_id": session_id})
    direct = client.request("tools/call", {"name": "snow_shot_screenshot_direct_capture",
                                          "arguments": {"target": "current_monitor", "output": "render",
                                                        "capture_cursor": False}})
    assert not direct.get("isError") and direct["structuredContent"]["result"]["finished"], direct
    assert any(block["type"] == "image" for block in direct["content"]), direct
    direct_target = directory / "native-direct.png"
    direct_save = client.tool("snow_shot_screenshot_direct_capture", {
        "target": "current_monitor", "output": "save", "path": str(direct_target),
        "capture_cursor": False})
    assert direct_target.is_file() and direct_target.stat().st_size > 32 and \
        direct_save["result"]["finished"], direct_save


def exercise_recording(client, directory, bridge, descriptor):
    display = client.tool("snow_shot_app_displays")["result"]["displays"][0]
    bounds = display.get("physical_bounds", display["logical_bounds"])
    target = directory / "fixture-recording.mp4"

    def start(path, post_processing):
        return client.tool("snow_shot_recording_start", {
            "region": [bounds[0] + 10, bounds[1] + 10, 160, 120],
            "options": {"path": str(path), "format": "mp4", "frame_rate": 5,
                        "clarity": "480p", "encoder": "h264", "encoding_preset": "ultrafast",
                        "microphone": False, "system_audio": False, "show_cursor": False,
                        "show_keyboard": False, "start_delay_seconds": 0,
                        "post_processing": post_processing}})

    def state(task_id=None):
        value = client.tool("snow_shot_recording_state", {"task_id": task_id} if task_id else {})
        assert not value["result"].get("error"), value
        return value

    def wait_for(predicate, task_id=None):
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            value = state(task_id)
            if predicate(value["result"]):
                return value
            time.sleep(.05)
        raise AssertionError(f"recording did not reach expected state: {value}")

    def control(action, **arguments):
        value = state()
        return client.tool("snow_shot_recording_control", {
            "recording_id": value["result"]["recording_id"],
            "expected_revision": value["revision"], "action": action, **arguments})

    start(target, post_processing=True)
    wait_for(lambda value: value["state"] == "recording" and not value["busy"])
    # Recording, capture acquisition and background editing have distinct leases.
    captured = await_job(client, client.tool("snow_shot_document_open", {
        "source": "capture", "target": "current_monitor", "as_job": True}))["result"]
    client.tool("snow_shot_document_close", {"document_id": captured["document_id"],
                "expected_revision": captured["revision"]})
    time.sleep(.35)
    control("pause")
    wait_for(lambda value: value["state"] == "paused")
    control("annotations", payload={"version": 1, "operations": [
        {"type": "rectangle", "bounds": [bounds[0] + 25, bounds[1] + 25, 30, 20]}]})
    control("resume")
    time.sleep(.35)
    stopped = control("stop")["result"]
    task_id = stopped["task_id"]
    recording_id = stopped["recording_id"]
    wait_for(lambda value: value["state"] == "idle" and value.get("render_phase") != "preparing_source")
    next_target = directory / "next-recording.mp4"
    start(next_target, post_processing=False)
    active = wait_for(lambda value: value["state"] == "recording" and not value["busy"])
    assert active["result"]["recording_id"] != recording_id
    assert task_id in {task["task_id"] for task in active["result"]["export_tasks"]}, active
    task = wait_for(lambda value: value["finalized"] and value.get("artifact_status") == "ready", task_id)
    assert task["result"]["recording_id"] == recording_id and task["result"]["render_duration_ms"] > 0
    assert task["result"]["render_phase"] == "succeeded" and not task["result"]["available_actions"]
    assert target.is_file() and target.stat().st_size > 32
    artifact = task["result"]["artifact"]
    assert artifact["mime_type"] == "video/mp4" and artifact["byte_count"] == target.stat().st_size
    request = {"recording_id": recording_id, "task_id": task_id, "action": "retry",
               "expected_revision": task["revision"]}
    client.tool("snow_shot_recording_control", {**request, "expected_revision": 1}, error="stale_revision")
    client.tool("snow_shot_recording_control", request, error="invalid_state")
    other = Client(bridge, descriptor)
    try:
        assert other.tool("snow_shot_recording_state")["result"]["export_tasks"] == []
        other.tool("snow_shot_recording_state", {"task_id": task_id}, error="task_not_found")
        other.tool("snow_shot_recording_control", request, error="task_not_found")
    finally:
        other.close()
    expected = hashlib.sha256(target.read_bytes()).hexdigest()
    assert artifact["sha256"] == expected
    # The retained artifact must not change if the user's destination is replaced.
    target.write_bytes(b"changed after finalization")
    read = client.request("tools/call", {"name": "snow_shot_artifact_read", "arguments": {
        "artifact_id": artifact["artifact_id"], "offset": 0, "max_bytes": 64}})
    assert not read.get("isError"), read
    assert read["structuredContent"]["result"]["sha256"] == expected
    wait_for(lambda value: value["duration_ms"] > 0)
    control("stop")
    final = wait_for(lambda value: value["finalized"] and value.get("artifact_status") == "ready")
    assert final["result"]["duration_ms"] > 0 and Path(final["result"]["path"]) == next_target, final
    assert final["result"]["task_id"] != task_id and len(final["result"]["export_tasks"]) == 2
    control("close")


def exercise_application(client, directory):
    exercise_administration(client, directory)
    assert client.tool("snow_shot_app_status")["result"]["storage"]["write_available"]
    assert client.tool("snow_shot_app_displays")["result"]["displays"]
    assert len(client.tool("snow_shot_permissions_get")["result"]["permissions"]) == 4
    assert client.tool("snow_shot_updates_status")["result"]["state"]
    client.sequence += 1
    canceled_request = client.sequence
    client.send({"jsonrpc": "2.0", "id": canceled_request, "method": "tools/call", "params": {
        "name": "snow_shot_document_open", "arguments": {
            "source": "capture", "target": "current_monitor", "delay_seconds": 2,
            "as_job": False}}})
    time.sleep(.1)
    client.send({"jsonrpc": "2.0", "method": "notifications/cancelled",
                 "params": {"requestId": canceled_request}})
    time.sleep(2.2)
    assert not client.tool("snow_shot_document_list")["result"]["documents"]
    scheduled = client.tool("snow_shot_document_open", {
        "source": "capture", "target": "current_monitor", "delay_seconds": 2, "as_job": True})
    job_id = scheduled["result"]["job_id"]
    client.tool("snow_shot_job_cancel", {"job_id": job_id})
    assert client.tool("snow_shot_job_get", {"job_id": job_id})["result"]["status"] == "canceled"
    time.sleep(2.2)
    assert not client.tool("snow_shot_document_list")["result"]["documents"]
    settings = client.tool("snow_shot_settings_get")
    # Provider-backed imports use the same preallocation admission as files.
    # A rejected provider must release its reservation so a later import works.
    text_documents = [client.tool("snow_shot_document_open", {
        "source": "text", "text": f"Source budget fixture {index}"}) for index in range(4)]
    client.tool("snow_shot_document_open", {"source": "html", "html": "<b>Limited</b>"},
                error="resource_limit")
    first = text_documents.pop()
    client.tool("snow_shot_document_close", {"document_id": first["result"]["document_id"],
                "expected_revision": first["revision"]})
    text_documents.append(client.tool("snow_shot_document_open", {
        "source": "html", "html": "<b>Released provider budget</b>"}))
    for document in text_documents:
        client.tool("snow_shot_document_close", {"document_id": document["result"]["document_id"],
                    "expected_revision": document["revision"]})
    fields = {field["id"]: field for field in settings["result"]["fields"]}
    automatic_ocr = fields["pin-to-screen.automatic-text-recognition"]

    def revision():
        return client.tool("snow_shot_settings_get")["revision"]

    initial = settings["revision"]
    client.tool("snow_shot_settings_update", {"expected_revision": initial,
                "values": {automatic_ocr["id"]: True}})
    client.tool("snow_shot_settings_update", {"expected_revision": initial,
                "values": {automatic_ocr["id"]: False}}, error="stale_revision")
    client.tool("snow_shot_settings_reset", {"expected_revision": revision(),
                "page_id": automatic_ocr["page_id"], "section_id": automatic_ocr["section_id"]})
    client.tool("snow_shot_settings_update", {"expected_revision": revision(),
                "values": {automatic_ocr["id"]: False}})
    delay = next(field for field in fields.values() if field["id"].endswith(".seconds"))
    client.tool("snow_shot_settings_update", {"expected_revision": revision(),
                "values": {delay["id"]: 3}})
    updated = client.tool("snow_shot_settings_get")["result"]["fields"]
    assert next(field for field in updated if field["id"] == delay["id"])["value"] == 3
    # Whole-patch structural validation must run before any field is applied.
    client.tool("snow_shot_settings_update", {"expected_revision": revision(),
                "values": {delay["id"]: 5, "unknown.fixture.setting": True}}, error="invalid_parameters")
    updated = client.tool("snow_shot_settings_get")["result"]["fields"]
    assert next(field for field in updated if field["id"] == delay["id"])["value"] == 3

    binding_fields = ("quick.screenshot-delay", "quick.screenshot-copy")
    original_bindings = {field_id: fields[field_id]["value"] for field_id in binding_fields}
    assigned_bindings = {
        binding_fields[0]: [{"portable": "Ctrl+Shift+F17"}],
        binding_fields[1]: [{"portable": "Ctrl+Shift+F18"}],
    }
    swapped_bindings = {
        binding_fields[0]: assigned_bindings[binding_fields[1]],
        binding_fields[1]: assigned_bindings[binding_fields[0]],
    }
    before = revision()
    for invalid in ([{"portable": f"Ctrl+Shift+F{i}"} for i in (17, 19, 20)],
                    [{"portable": "Ctrl+Shift+F17"}, {"portable": "UnknownFutureKey"}]):
        client.tool("snow_shot_settings_update", {"expected_revision": before, "values": {
            binding_fields[0]: invalid, binding_fields[1]: assigned_bindings[binding_fields[1]],
        }}, error="invalid_parameters")
        snapshot = client.tool("snow_shot_settings_get")
        assert snapshot["revision"] == before
        assert {field["id"]: field["value"] for field in snapshot["result"]["fields"]
                if field["id"] in binding_fields} == original_bindings
    for bindings in (assigned_bindings, swapped_bindings, original_bindings):
        applied = client.tool("snow_shot_settings_update", {
            "expected_revision": revision(), "values": bindings})["result"]["applied_fields"]
        assert set(applied) == set(bindings)
        current = {field["id"]: field["value"] for field in
                   client.tool("snow_shot_settings_get")["result"]["fields"]}
        actual = {field_id: current[field_id] for field_id in binding_fields}
        assert actual == bindings, (actual, bindings)

    model = {"id": "95ca84ed-5dcb-42ea-bf6c-c47bf6e87d4b", "name": "Fixture model",
             "base_url": "https://example.invalid/v1", "model": "fixture",
             "supports_vision": False, "supports_reasoning": True}
    client.tool("snow_shot_models_update", {"expected_revision": revision(), "models": [model]})
    secret = "fixture-only-secret-do-not-expose"
    client.tool("snow_shot_credentials_set", {"expected_revision": revision(),
                "provider": model["id"], "secret": secret})
    listed = client.tool("snow_shot_models_list")
    assert listed["result"]["models"][0]["credential_set"]
    assert secret not in json.dumps(listed) and "api_key" not in json.dumps(listed)
    model["name"] = "Renamed fixture model"
    client.tool("snow_shot_models_update", {"expected_revision": revision(), "models": [model]})
    assert client.tool("snow_shot_models_list")["result"]["models"][0]["credential_set"]
    archive = directory / "configuration.zip"
    assert client.tool("snow_shot_configuration_export", {"path": str(archive)})["result"]["credentials_redacted"]
    with zipfile.ZipFile(archive) as contents:
        assert all(secret.encode() not in contents.read(name) for name in contents.namelist())
    await_job(client, client.tool("snow_shot_configuration_import", {
        "expected_revision": revision(), "path": str(archive)}))
    assert client.tool("snow_shot_models_list")["result"]["models"][0]["credential_set"]
    assert secret not in json.dumps(client.tool("snow_shot_settings_get"))
    client.tool("snow_shot_models_update", {"expected_revision": revision(), "models": []})

    client.tool("snow_shot_templates_update", {"expected_revision": revision(),
                "kind": "watermark", "templates": [{"name": "Fixture", "text": "Owned fixture"}]})
    assert client.tool("snow_shot_templates_list", {"kind": "watermark"})["result"]["templates"] == [
        {"name": "Fixture", "text": "Owned fixture"}]
    client.tool("snow_shot_templates_list", {"kind": "drawing"})

    history = client.tool("snow_shot_history_list", {"limit": 1})
    assert history["result"]["records"], history
    history_id = history["result"]["records"][0]["history_id"]
    assert resource(client, "snow-shot://history/" + history_id)["result"]["history_id"] == history_id
    previous_pins = {pin["id"] for pin in client.tool("snow_shot_pinned_list")["result"]["windows"]}
    client.tool("snow_shot_history_action", {"history_id": history_id, "action": "pin"})
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        pinned = [pin for pin in client.tool("snow_shot_pinned_list")["result"]["windows"]
                  if pin["id"] not in previous_pins]
        if pinned:
            break
        time.sleep(.05)
    assert len(pinned) == 1, pinned
    pinned_id = pinned[0]["id"]
    pinned_state = resource(client, "snow-shot://pinned/" + pinned_id)
    assert pinned_state["result"]["id"] == pinned_id
    client.tool("snow_shot_pinned_action", {"id": pinned_id,
                "expected_revision": pinned_state["revision"], "action": "destroy"})
    item = client.tool("snow_shot_history_get", {"history_id": history_id, "include_image": True})
    artifact = item["result"]["artifact"]
    assert artifact["mime_type"] == "image/png"
    chunks = client.request("tools/call", {"name": "snow_shot_artifact_read", "arguments": {
        "artifact_id": artifact["artifact_id"], "offset": 0, "max_bytes": 262144}})
    assert not chunks.get("isError"), chunks
    payload = base64.b64decode(chunks["structuredContent"]["result"]["data_base64"])
    assert payload.startswith(b"\x89PNG\r\n\x1a\n")
    assert hashlib.sha256(payload).hexdigest() == chunks["structuredContent"]["result"]["sha256"]
    assert client.tool("snow_shot_artifact_list")["result"]["artifacts"]
    client.tool("snow_shot_artifact_release", {"artifact_id": artifact["artifact_id"]})
    document = client.tool("snow_shot_document_open", {"source": "history", "source_id": history_id})
    client.tool("snow_shot_document_close", {"document_id": document["result"]["document_id"],
                "expected_revision": document["revision"]})
    await_job(client, client.tool("snow_shot_history_delete", {
        "history_id": history_id, "expected_revision": history["revision"]}))
    assert not client.tool("snow_shot_history_list")["result"]["records"]
    current_history = client.tool("snow_shot_history_list")
    await_job(client, client.tool("snow_shot_history_clear", {
        "expected_revision": current_history["revision"]}))
    # Empty caches are disabled in the shared settings action model.
    client.tool("snow_shot_storage_cleanup", {
        "kind": "thumbnail_cache", "expected_revision": revision()}, error="busy")
    await_job(client, client.tool("snow_shot_storage_cleanup", {
        "kind": "history", "expected_revision": revision()}))
    assert client.tool("snow_shot_storage_status")["result"]["write_available"]
    client.tool("snow_shot_settings_action", {"field_id": "unknown.fixture.action",
                "expected_revision": revision()}, error="invalid_parameters")


def exercise(client, directory):
    tools = {tool["name"] for tool in client.request("tools/list")["tools"]}
    assert "snow_shot_pinned_create" in tools and "snow_shot_recording_start" in tools
    exercise_application(client, directory)
    state = client.tool("snow_shot_recording_state")
    assert state["result"]["state"] == "idle" and not state["result"]["open"], state
    client.tool("snow_shot_recording_control", {"recording_id": "missing", "expected_revision": 1,
                "action": "stop"}, error="recording_not_found")
    groups = client.tool("snow_shot_group_list")
    original_group = groups["result"]["active_group_id"]
    created = client.tool("snow_shot_group_update", {"expected_revision": groups["revision"],
                          "action": "create", "name": "MCP fixture", "idempotency_key": "group-create"})
    custom = next(group["id"] for group in created["result"]["groups"] if group["name"] == "MCP fixture")
    client.tool("snow_shot_group_update", {"expected_revision": groups["revision"],
                "action": "activate", "group_id": custom}, error="stale_revision")
    created = client.tool("snow_shot_group_update", {"expected_revision": created["revision"],
                          "action": "activate", "group_id": custom})

    source = directory / "source.png"
    png(source)
    arguments = {"source": {"kind": "file", "path": str(source)}, "group_id": custom,
                 "idempotency_key": "pin-file"}
    pin = client.tool("snow_shot_pinned_create", arguments)
    identifier = pin["result"]["id"]
    repeated = client.tool("snow_shot_pinned_create", arguments)
    assert repeated["result"]["id"] == identifier
    assert pin["result"]["group_id"] == custom and pin["result"]["ready"]

    def pin_state():
        return client.tool("snow_shot_pinned_get", {"id": identifier})

    def mutate(tool, **kwargs):
        # Appearance events may finish asynchronously after showing a native pin.
        # The server must reject stale requests; a caller can explicitly re-read.
        for _ in range(5):
            current = pin_state()
            result = client.request("tools/call", {"name": tool, "arguments": dict(
                id=identifier, expected_revision=current["revision"], **kwargs)})
            content = result["structuredContent"]
            if not result.get("isError", False):
                return content
            assert content["error"]["code"] == "stale_revision", result
            time.sleep(.05)
        raise AssertionError("pin never reached a stable revision")

    initial = pin_state()
    mutate("snow_shot_pinned_edit", action="tool", payload={"tool": "arrow"})
    assert pin_state()["result"]["editing"] and pin_state()["result"]["active_tool"] == "arrow"
    mutate("snow_shot_pinned_edit", action="tool_style", payload={
        "target": "arrow", "style": {"arrow_shaft_type": "tapered", "arrow_ratio": 2.0}})
    mutate("snow_shot_pinned_edit", action="editing", payload={"enabled": False})
    assert not pin_state()["result"]["editing"]
    changed = mutate("snow_shot_pinned_update", properties={"opacity_percent": 70,
                     "rotation": "clockwise", "show_border": False})
    assert changed["revision"] > initial["revision"] and changed["result"]["quarter_turns"] == 1
    client.tool("snow_shot_pinned_update", {"id": identifier, "expected_revision": initial["revision"],
                "properties": {"opacity_percent": 50}}, error="stale_revision")
    # Cancellation suppresses artifact completion callbacks. Admission must be
    # released by cancellation itself, otherwise eight canceled saves fill the
    # client's queue permanently and the following normal save is rejected.
    for index in range(9):
        current = pin_state()
        client.sequence += 1
        request_id = client.sequence
        client.send({"jsonrpc": "2.0", "id": request_id, "method": "tools/call", "params": {
            "name": "snow_shot_pinned_export", "arguments": {
                "id": identifier, "expected_revision": current["revision"], "output": "save",
                "path": str(directory / f"cancelled-{index}.png")}}})
        client.send({"jsonrpc": "2.0", "method": "notifications/cancelled",
                     "params": {"requestId": request_id}})
        pin_state()
    original_path = directory / "pin-original.png"
    rendered_path = directory / "pin-rendered.png"
    mutate("snow_shot_pinned_export", output="save", original=True, path=str(original_path))
    mutate("snow_shot_pinned_export", output="save", path=str(rendered_path))
    assert dimensions(original_path) == (80, 60), dimensions(original_path)
    assert dimensions(rendered_path) == (60, 80), dimensions(rendered_path)
    assert original_path.read_bytes() != rendered_path.read_bytes()

    # Importing a live pin and pinning an edited background document must retain
    # an actual editable canvas, including undo, rather than baking its pixels.
    document = client.tool("snow_shot_document_open", {"source": "pinned", "source_id": identifier})
    assert document["result"]["document_id"]
    assert document["result"]["canvas_bounds"][2:] == [60, 80], document
    imported_path = directory / "rotated-pin-document.png"
    client.tool("snow_shot_document_save", {"document_id": document["result"]["document_id"],
                "expected_revision": document["revision"], "path": str(imported_path)})
    assert dimensions(imported_path) == (60, 80)
    client.tool("snow_shot_document_close", {"document_id": document["result"]["document_id"],
                "expected_revision": document["revision"]})
    document = client.tool("snow_shot_document_open", {"path": str(source)})
    document_id = document["result"]["document_id"]
    document = client.tool("snow_shot_document_apply_annotations", {
        "document_id": document_id, "expected_revision": document["revision"],
        "operations": [{"type": "rectangle", "bounds": [10, 10, 30, 20],
                        "style": {"stroke": [255, 0, 0, 255], "stroke_width": 3}}]})
    existing = {pin["id"] for pin in client.tool("snow_shot_pinned_list")["result"]["windows"]}
    client.tool("snow_shot_document_pin", {"document_id": document_id,
                "expected_revision": document["revision"]})
    imported_pin = next(pin["id"] for pin in client.tool("snow_shot_pinned_list")["result"]["windows"]
                        if pin["id"] not in existing)
    prior_identifier = identifier
    identifier = imported_pin
    assert pin_state()["result"]["can_undo"], pin_state()
    mutate("snow_shot_pinned_edit", action="undo")
    assert pin_state()["result"]["can_redo"], pin_state()
    mutate("snow_shot_pinned_edit", action="redo")
    assert pin_state()["result"]["can_undo"], pin_state()
    mutate("snow_shot_pinned_action", action="destroy")
    identifier = prior_identifier
    client.tool("snow_shot_document_close", {"document_id": document_id,
                "expected_revision": document["revision"]})
    for kind, value in (("text", "MCP fixture text"), ("html", "<b>MCP fixture HTML</b>")):
        imported = client.tool("snow_shot_pinned_create", {"source": {"kind": kind, kind: value}})
        imported_id = imported["result"]["id"]
        assert imported["result"]["ready"]
        current_import = client.tool("snow_shot_pinned_get", {"id": imported_id})
        client.tool("snow_shot_pinned_action", {"id": imported_id,
                    "expected_revision": current_import["revision"], "action": "destroy"})
    mutate("snow_shot_pinned_action", action="hide")
    assert not pin_state()["result"]["visible"]
    mutate("snow_shot_pinned_action", action="show")
    # Show acknowledges admission; an unloaded pin restores its payload on a worker and
    # presents its first frame later, just like the animated restore fixture below.
    deadline = time.monotonic() + 10
    while True:
        restored = pin_state()["result"]
        if restored.get("ready", False) and restored["visible"]:
            break
        assert time.monotonic() < deadline, restored
        time.sleep(.025)
    replacement = directory / "replacement.png"
    png(replacement, 100, 70)
    mutate("snow_shot_pinned_replace", source={"kind": "file", "path": str(replacement)})
    replaced_path = directory / "pin-replaced.png"
    mutate("snow_shot_pinned_export", output="save", original=True, path=str(replaced_path))
    assert dimensions(replaced_path) == (100, 70)
    mutate("snow_shot_pinned_action", action="destroy")
    def mutate_group(action, group_id):
        for _ in range(5):
            groups = client.tool("snow_shot_group_list")
            response = client.request("tools/call", {"name": "snow_shot_group_update", "arguments": {
                "expected_revision": groups["revision"], "action": action, "group_id": group_id}})
            if not response.get("isError"):
                return response["structuredContent"]
            assert response["structuredContent"]["error"]["code"] == "stale_revision", response
            time.sleep(.05)
        raise AssertionError("group never reached a stable revision")
    mutate_group("activate", original_group)
    mutate_group("delete", custom)
    return {"domains": ["production_router", "recording_state", "groups", "pin_file_text_html",
                        "pin_transforms", "original_rendered_export", "pin_document_source",
                        "editable_document_pin", "pin_replace", "revision_conflicts", "idempotency",
                        "settings_update_reset", "auxiliary_settings", "models_credentials",
                        "redacted_archive_roundtrip", "history", "artifacts", "storage_cleanup",
                        "templates", "permission_status", "updater_cancel", "settings_action",
                        "local_translation_and_tasks", "provider_source_admission",
                        "quit_acknowledgement"],
            "scope": "Isolated app storage and local HTTP provider; no external providers or recording devices"}


def mutate_pin(client, identifier, tool, expected_error=None, **kwargs):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        current = client.tool("snow_shot_pinned_get", {"id": identifier})
        response = client.request("tools/call", {"name": tool, "arguments": dict(
            id=identifier, expected_revision=current["revision"], **kwargs)})
        result = response["structuredContent"]
        if not response.get("isError", False):
            assert expected_error is None, (expected_error, response)
            return result
        error = result["error"]["code"]
        if error == expected_error:
            return result
        assert error in ("stale_revision", "busy"), response
        time.sleep(.025)
    raise AssertionError("pin never reached a stable revision")


def exercise_pin_actions(client, directory):
    source = directory / "pin.png"
    png(source, 240, 180)
    created = client.tool("snow_shot_pinned_create", {"source": {"kind": "file", "path": str(source)}})
    identifier = created["result"]["id"]

    def update(**properties):
        return mutate_pin(client, identifier, "snow_shot_pinned_update", properties=properties)["result"]

    def edit(action, **payload):
        return mutate_pin(client, identifier, "snow_shot_pinned_edit", action=action, payload=payload)["result"]

    original = created["result"]["geometry"]
    assert not edit("editing", enabled=False)["editing"]
    assert update(thumbnail=True)["thumbnail"]
    for _ in range(2):
        reply = edit("editing", enabled=True)
        assert reply["editing"] and not reply["thumbnail"] and reply["geometry"] == original, reply
    assert update(click_through=True)["click_through"]
    reply = edit("tool", tool="arrow")
    assert reply["editing"] and not reply["click_through"] and reply["active_tool"] == "arrow", reply
    assert update(thumbnail=True)["thumbnail"]
    reply = edit("tool", tool="rectangle")
    assert reply["editing"] and not reply["thumbnail"] and reply["geometry"] == original, reply
    state = client.tool("snow_shot_pinned_get", {"id": identifier})["result"]
    assert state["active_tool"] == reply["active_tool"] and state["editing"]
    assert not edit("editing", enabled=False)["editing"]
    for key, value in (("scale_percent", 501), ("opacity_percent", 9)):
        current = client.tool("snow_shot_pinned_get", {"id": identifier})
        client.request("tools/call", {"name": "snow_shot_pinned_update", "arguments": {
            "id": identifier, "expected_revision": current["revision"],
            "properties": {key: value, "thumbnail": True}}}, expected_rpc_error=-32602)
        assert not client.tool("snow_shot_pinned_get", {"id": identifier})["result"]["thumbnail"]
    assert update(click_through_opacity_percent=0)["click_through_opacity_percent"] == 0
    mutate_pin(client, identifier, "snow_shot_pinned_action", action="destroy")
    return {"domains": ["pinned_editing", "pinned_tools", "pinned_geometry", "quit_acknowledgement"],
            "scope": "Pinned action replies and subsequent reads through the local MCP bridge"}


def exercise_animation(client, directory):
    for kind in ("gif", "webp", "apng"):
        source = directory / f"animation-source.{kind}"
        animated_image(source, kind, 320, 180)
        pin = client.tool("snow_shot_pinned_create", {
            "source": {"kind": "file", "path": str(source)}})
        identifier = pin["result"]["id"]
        assert pin["result"]["ready"], pin
        source.unlink()

        def state():
            return client.tool("snow_shot_pinned_get", {"id": identifier})

        def mutate(tool, **kwargs):
            return mutate_pin(client, identifier, tool, **kwargs)

        # Disabling editing verifies that imports retained animation identity,
        # rather than silently pinning only the first decoded frame.
        mutate("snow_shot_pinned_edit", expected_error="action_unavailable",
               action="editing", payload={"enabled": True})
        mutate("snow_shot_pinned_update", properties={"rotation": "clockwise",
               "show_border": False, "show_shadow": False})
        deadline = time.monotonic() + 10
        while state()["result"]["quarter_turns"] != 1:
            assert time.monotonic() < deadline, state()
            time.sleep(.025)
        original = directory / f"animation-original-{kind}.png"
        rendered = directory / f"animation-rendered-{kind}.png"
        mutate("snow_shot_pinned_export", output="save", original=True, path=str(original))
        mutate("snow_shot_pinned_export", output="save", path=str(rendered))
        assert_static_png(original, (320, 180))
        assert_static_png(rendered, (180, 320))

        # Management hide unloads the live window. Restoring must use the
        # retained encoded source after its input file has been removed.
        mutate("snow_shot_pinned_action", action="hide")
        hidden = state()["result"]
        assert hidden["hidden"] and not hidden["open"], hidden
        replacement = directory / f"animation-replacement.{kind}"
        animated_image(replacement, kind, 400, 220)
        mutate("snow_shot_pinned_replace", expected_error="window_closed",
               source={"kind": "file", "path": str(replacement)})
        mutate("snow_shot_pinned_action", action="show")
        deadline = time.monotonic() + 10
        while not state()["result"].get("ready", False):
            assert time.monotonic() < deadline, state()
            time.sleep(.025)
        restored = state()["result"]
        assert restored["quarter_turns"] == 1 and restored["visible"], restored

        # Rotated replacement prepares its first display raster on the import
        # worker and retains the new animation independently of its input file.
        mutate("snow_shot_pinned_replace", source={"kind": "file", "path": str(replacement)})
        replacement.unlink()
        replaced = state()["result"]
        assert replaced["quarter_turns"] == 1 and replaced["visible"], replaced
        mutate("snow_shot_pinned_edit", expected_error="action_unavailable",
               action="editing", payload={"enabled": True})
        original = directory / f"animation-replaced-original-{kind}.png"
        rendered = directory / f"animation-replaced-rendered-{kind}.png"
        mutate("snow_shot_pinned_export", output="save", original=True, path=str(original))
        mutate("snow_shot_pinned_export", output="save", path=str(rendered))
        assert_static_png(original, (400, 220))
        assert_static_png(rendered, (220, 400))
        mutate("snow_shot_pinned_action", action="destroy")
    return {"domains": ["animated_file_import", "animated_transform_worker",
                        "rotated_animation_replacement", "retained_encoded_source",
                         "hidden_record_restore", "unloaded_replacement_rejection",
                        "current_original_static_export", "quit_acknowledgement"],
            "scope": "Isolated production router with GIF, WebP and APNG sources"}


def exercise_clipboard(client, directory):
    source = directory / "clipboard-source.png"
    png(source)
    pins = []
    for kind, value in (("file", str(source)), ("text", "Scoped clipboard publication")):
        key = "path" if kind == "file" else kind
        pin = client.tool("snow_shot_pinned_create", {"source": {"kind": kind, key: value}})
        identifier = pin["result"]["id"]
        pins.append(identifier)

        def arguments(original):
            current = client.tool("snow_shot_pinned_get", {"id": identifier})
            return {"id": identifier, "expected_revision": current["revision"],
                    "output": "copy", "original": original}

        def copy(original):
            for _ in range(5):
                response = client.request("tools/call", {"name": "snow_shot_pinned_export",
                                          "arguments": arguments(original)})
                result = response["structuredContent"]
                if not response.get("isError", False):
                    assert result["result"]["copied"], result
                    return
                assert result["error"]["code"] == "stale_revision", response
            raise AssertionError("clipboard pin never reached a stable revision")

        # Exercise both direct MIME publication and rendered image publication
        # beyond the former 32-handle retention cap on a persistent connection.
        for cycle in range(36):
            original = kind == "text" or cycle % 2 == 0
            copy(original)

        for cycle in range(9):
            params = arguments(kind == "text")
            client.sequence += 1
            request_id = client.sequence
            client.send({"jsonrpc": "2.0", "id": request_id, "method": "tools/call", "params": {
                "name": "snow_shot_pinned_export", "arguments": params}})
            client.send({"jsonrpc": "2.0", "method": "notifications/cancelled",
                         "params": {"requestId": request_id}})
            client.tool("snow_shot_pinned_get", {"id": identifier})
        copy(kind == "text")

    for identifier in pins:
        current = client.tool("snow_shot_pinned_get", {"id": identifier})
        client.tool("snow_shot_pinned_action", {"id": identifier,
                    "expected_revision": current["revision"], "action": "destroy"})
    return {"domains": ["scoped_mime_publication", "scoped_image_publication",
                        "clipboard_cancellation", "clipboard_scope_reuse", "quit_acknowledgement"],
            "scope": "Isolated production router with repeated clipboard exports and cancellation"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bridge", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("application", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--platform", default="offscreen", choices=("offscreen", "windows", "cocoa"))
    parser.add_argument("--recording-only", action="store_true",
                        help="run only the native recording and export-task checks")
    parser.add_argument("--recording", action="store_true",
                        help="Also record a small native region with microphone and system audio disabled; requires a native platform")
    parser.add_argument("--native-capture", action="store_true",
                        help="Capture, render and save native screenshots without changing the clipboard")
    parser.add_argument("--disable-mcp", action="store_true",
                        help="Verify disabling acknowledges before private IPC teardown")
    parser.add_argument("--clipboard-only", action="store_true",
                        help="Exercise only repeated media clipboard publication and cancellation")
    parser.add_argument("--pin-actions-only", action="store_true")
    parser.add_argument("--animation-only", action="store_true",
                        help="Exercise only animated media imports, transforms, replacement and exports")
    args = parser.parse_args()
    if (args.recording or args.recording_only or args.native_capture) and args.platform == "offscreen":
        parser.error("native capture and recording require --platform windows or --platform cocoa")
    with LocalProvider() as provider, tempfile.TemporaryDirectory(prefix="snow-shot-mcp-app-") as temporary:
        directory = Path(temporary)
        descriptor = directory / "descriptor.json"
        environment = dict(os.environ, QT_QPA_PLATFORM=args.platform, SNOW_SHOT_API_BASE_URL=provider)
        native_libraries = Path(__file__).resolve().parents[2] / ".tools/vcpkg/installed/dynamic/x64-windows/bin"
        if native_libraries.is_dir():
            environment["PATH"] = str(native_libraries) + os.pathsep + environment.get("PATH", "")
        with (directory / "application.log").open("w", encoding="utf-8") as log:
            app = subprocess.Popen([str(args.application), "--mcp-fixture", str(directory)],
                                   env=environment, stdout=log, stderr=log)
            try:
                deadline = time.monotonic() + 30
                while not descriptor.is_file() and app.poll() is None and time.monotonic() < deadline:
                    time.sleep(.05)
                assert descriptor.is_file(), (app.poll(), list(directory.iterdir()),
                                              (directory / "application.log").read_text(encoding="utf-8"))
                client = Client(args.bridge, descriptor)
                try:
                    if args.recording_only:
                        report = {"domains": []}
                    elif args.pin_actions_only:
                        report = exercise_pin_actions(client, directory)
                    elif args.animation_only:
                        report = exercise_animation(client, directory)
                    elif args.clipboard_only:
                        report = exercise_clipboard(client, directory)
                    else:
                        report = exercise(client, directory)
                        exercise_modern_administration(args.bridge, descriptor)
                    if args.native_capture:
                        exercise_native_capture(client, directory)
                        report["domains"].append("native_screenshot_render_save_and_direct_capture")
                    if args.recording or args.recording_only:
                        exercise_recording(client, directory, args.bridge, descriptor)
                        report["domains"].append("native_recording_finalized_immutable_artifact")
                        report["scope"] = "Isolated storage, local HTTP provider, native region recording; no audio or external providers"
                    if args.disable_mcp:
                        settings = client.tool("snow_shot_settings_get")
                        mcp_field = next(field for field in settings["result"]["fields"]
                                         if field["id"].endswith("mcp-enabled"))
                        response = client.tool("snow_shot_settings_update", {
                            "expected_revision": settings["revision"],
                            "values": {mcp_field["id"]: False}})
                        assert mcp_field["id"] in response["result"]["applied_fields"], response
                        deadline = time.monotonic() + 10
                        while descriptor.exists() and time.monotonic() < deadline:
                            time.sleep(.025)
                        assert not descriptor.exists() and app.poll() is None
                        status_call = client.request("tools/call", {
                            "name": "snow_shot_mcp_status", "arguments": {}})
                        status = status_call["structuredContent"]
                        assert status["reachable"] is False and \
                            status["error"]["code"] == "unavailable", status
                        report["domains"].remove("quit_acknowledgement")
                        report["domains"].append("disable_acknowledgement_before_teardown")
                    else:
                        response = client.tool("snow_shot_app_action", {"action": "quit"})
                        assert response["result"]["accepted"]
                        assert app.wait(timeout=15) == 0, app.returncode
                    report["executed_tools"] = sorted(Client.executed_tools)
                    report["read_resources"] = sorted(Client.read_resources)
                finally:
                    client.close()
                print(json.dumps(report, indent=2))
            except Exception:
                print((directory / "application.log").read_text(encoding="utf-8"))
                raise
            finally:
                if app.poll() is None:
                    app.terminate()
                    app.wait(timeout=10)


if __name__ == "__main__":
    main()
