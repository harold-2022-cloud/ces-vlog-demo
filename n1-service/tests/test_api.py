#!/usr/bin/env python3

import http.client
import json
import tempfile
import threading
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from server import VisitorService, build_handler  # noqa: E402
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer  # noqa: E402


JPEG_A = b"\xff\xd8demo-full-body\xff\xd9"
JPEG_B = b"\xff\xd8demo-portrait\xff\xd9"
JPEG_C = b"\xff\xd8demo-portrait-retake\xff\xd9"


class ApiTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="ces-vlog-api-")
        root = Path(self.temp.name)
        schema = Path(__file__).resolve().parents[1] / "schema.sql"
        self.service = VisitorService(root, schema)
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), build_handler(self.service))
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.host, self.port = self.server.server_address

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2)
        self.temp.cleanup()

    def request(self, method, path, body=None, headers=None):
        headers = dict(headers or {})
        if isinstance(body, (dict, list)):
            body = json.dumps(body, separators=(",", ":")).encode("utf-8")
            headers.setdefault("Content-Type", "application/json")
        connection = http.client.HTTPConnection(self.host, self.port, timeout=5)
        connection.request(method, path, body=body, headers=headers)
        response = connection.getresponse()
        raw = response.read()
        response_headers = dict(response.getheaders())
        connection.close()
        if response_headers.get("Content-Type", "").startswith("application/json"):
            return response.status, json.loads(raw), response_headers
        return response.status, raw, response_headers

    def create_registration(self):
        payload = {
            "display_name": "API Test Visitor",
            "email": "visitor@example.test",
            "consent": {
                "photo_allowed": True,
                "vlog_allowed": True,
                "notice_version": "ces-demo-2026-12-01",
                "notice_sha256": "a" * 64,
            },
        }
        status, result, _ = self.request(
            "POST", "/registrations", payload, {"Idempotency-Key": "registration-test-1"}
        )
        self.assertEqual(status, 201)
        self.assertTrue(result["registration_id"].startswith("reg_"))
        self.assertTrue(result["deletion_token"])
        retry_status, retry, _ = self.request(
            "POST", "/registrations", payload, {"Idempotency-Key": "registration-test-1"}
        )
        self.assertEqual(retry_status, 201)
        self.assertEqual(retry, result)
        return result

    @staticmethod
    def multipart_body(boundary, metadata, full_body, portrait):
        parts = []
        for name, filename, content_type, value in (
            ("metadata", None, "application/json", json.dumps(metadata).encode("utf-8")),
            ("full_body", "full-body.jpg", "image/jpeg", full_body),
            ("portrait", "portrait.jpg", "image/jpeg", portrait),
        ):
            disposition = f'form-data; name="{name}"'
            if filename:
                disposition += f'; filename="{filename}"'
            parts.extend(
                [
                    f"--{boundary}\r\n".encode(),
                    f"Content-Disposition: {disposition}\r\n".encode(),
                    f"Content-Type: {content_type}\r\n\r\n".encode(),
                    value,
                    b"\r\n",
                ]
            )
        parts.append(f"--{boundary}--\r\n".encode())
        return b"".join(parts)

    def test_cv75_multipart_upload(self):
        registration = self.create_registration()
        auth = {"X-Deletion-Token": registration["deletion_token"]}
        status, requested, _ = self.request(
            "POST",
            f"/registrations/{registration['registration_id']}/captures",
            {"capture_types": ["full_body", "portrait"]},
            auth,
        )
        self.assertEqual(status, 202)
        capture_ids = {
            item["capture_kind"]: item["capture_id"] for item in requested["captures"]
        }
        boundary = "ces-vlog-test-boundary"
        body = self.multipart_body(boundary, {"captures": capture_ids}, JPEG_A, JPEG_B)
        content_type = f"multipart/form-data; boundary={boundary}"

        denied, _, _ = self.request(
            "POST",
            "/v1/visitors",
            body,
            {"Content-Type": content_type, "X-Device-Key": "wrong"},
        )
        self.assertEqual(denied, 403)

        status, stored, _ = self.request(
            "POST",
            "/v1/visitors",
            body,
            {"Content-Type": content_type, "X-Device-Key": self.service.device_key},
        )
        self.assertEqual(status, 201)
        self.assertEqual(stored["state"], "ready")
        self.assertEqual(len(stored["captures"]), 2)
        status, deletion, _ = self.request(
            "DELETE", f"/visitors/{stored['visitor_id']}", headers=auth
        )
        self.assertEqual(status, 202)
        self.assertEqual(deletion["state"], "completed")

    def test_n1_to_cv75_capture_contract(self):
        received = {}

        class Cv75Handler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                received["path"] = self.path
                received["headers"] = dict(self.headers.items())
                received["body"] = json.loads(self.rfile.read(length))
                self.send_response(202)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(b'{"state":"queued"}')

            def log_message(self, *_):
                pass

        cv75_server = ThreadingHTTPServer(("127.0.0.1", 0), Cv75Handler)
        cv75_thread = threading.Thread(target=cv75_server.serve_forever, daemon=True)
        cv75_thread.start()
        try:
            host, port = cv75_server.server_address
            self.service.cv75_capture_url = (
                f"http://{host}:{port}/device/v1/registrations/capture"
            )
            self.service.cv75_bearer_token = "control-test-secret"
            self.service.n1_public_base_url = "https://n1.local"

            registration = self.create_registration()
            status, result, _ = self.request(
                "POST",
                f"/registrations/{registration['registration_id']}/captures",
                {"capture_types": ["full_body", "portrait"]},
                {"X-Deletion-Token": registration["deletion_token"]},
            )
            self.assertEqual(status, 202)
            self.assertEqual(result["cv75"]["state"], "accepted")
            self.assertEqual(received["path"], "/device/v1/registrations/capture")
            self.assertEqual(
                received["headers"]["Authorization"],
                "Bearer control-test-secret",
            )
            self.assertNotIn("X-Device-Key", received["headers"])
            self.assertEqual(received["body"]["schema_version"], 1)
            self.assertEqual(received["body"]["label"]["display_name"], "API Test Visitor")
            self.assertEqual(
                received["body"]["upload"]["url"],
                "https://n1.local/api/v1/visitors",
            )
            self.assertEqual(len(received["body"]["captures"]), 2)
            self.assertNotIn("email", json.dumps(received["body"]))
        finally:
            cv75_server.shutdown()
            cv75_server.server_close()
            cv75_thread.join(timeout=2)

    def test_web_conversation_controls_convoai_and_cv75_audio_gate(self):
        calls = []

        class ControlHandler(BaseHTTPRequestHandler):
            def _payload(self):
                length = int(self.headers.get("Content-Length", "0"))
                return json.loads(self.rfile.read(length))

            def do_POST(self):
                payload = self._payload()
                calls.append((self.path, payload, dict(self.headers.items())))
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                if self.path == "/start":
                    self.wfile.write(b'{"code":"0","data":{"agent_id":"agent_test_001"}}')
                else:
                    self.wfile.write(b'{"code":"0","data":{}}')

            def do_PUT(self):
                payload = self._payload()
                calls.append((self.path, payload, dict(self.headers.items())))
                self.send_response(204)
                self.end_headers()

            def log_message(self, *_):
                pass

        control_server = ThreadingHTTPServer(("127.0.0.1", 0), ControlHandler)
        control_thread = threading.Thread(target=control_server.serve_forever, daemon=True)
        control_thread.start()
        try:
            host, port = control_server.server_address
            base_url = f"http://{host}:{port}"
            self.service.convoai_api_url = base_url
            self.service.cv75_audio_uplink_url = f"{base_url}/device/v1/audio/uplink"
            self.service.cv75_bearer_token = "control-test-secret"

            registration = self.create_registration()
            registration_id = registration["registration_id"]
            auth = {"X-Deletion-Token": registration["deletion_token"]}
            status, started, _ = self.request(
                "POST", f"/registrations/{registration_id}/conversation", headers=auth
            )
            self.assertEqual(status, 201)
            self.assertEqual(started["state"], "active")
            self.assertTrue(started["audio_uplink_enabled"])
            self.assertEqual(started["agent_id"], "agent_test_001")
            self.assertEqual(calls[0][0], "/start")
            self.assertEqual(calls[0][1]["channel_name"], "ces-vlog-live")
            self.assertEqual(calls[0][1]["user_uid"], 4001)
            self.assertEqual(calls[1][0], "/device/v1/audio/uplink")
            self.assertTrue(calls[1][1]["enabled"])
            self.assertEqual(
                calls[1][2]["Authorization"], "Bearer control-test-secret"
            )

            status, current, _ = self.request(
                "GET", f"/registrations/{registration_id}/conversation", headers=auth
            )
            self.assertEqual(status, 200)
            self.assertEqual(current["conversation_id"], started["conversation_id"])

            status, stopped, _ = self.request(
                "DELETE", f"/registrations/{registration_id}/conversation", headers=auth
            )
            self.assertEqual(status, 200)
            self.assertEqual(stopped["state"], "stopped")
            self.assertFalse(stopped["audio_uplink_enabled"])
            self.assertEqual(calls[2][0], "/device/v1/audio/uplink")
            self.assertFalse(calls[2][1]["enabled"])
            self.assertEqual(calls[3][0], "/stop")
        finally:
            control_server.shutdown()
            control_server.server_close()
            control_thread.join(timeout=2)

    def test_conversation_start_rolls_back_agent_when_cv75_gate_fails(self):
        calls = []

        class FailingGateHandler(BaseHTTPRequestHandler):
            def _payload(self):
                length = int(self.headers.get("Content-Length", "0"))
                return json.loads(self.rfile.read(length))

            def do_POST(self):
                payload = self._payload()
                calls.append((self.path, payload))
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                if self.path == "/start":
                    self.wfile.write(b'{"code":"0","data":{"agent_id":"agent_rollback"}}')
                else:
                    self.wfile.write(b'{"code":"0","data":{}}')

            def do_PUT(self):
                payload = self._payload()
                calls.append((self.path, payload))
                self.send_response(503)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(b'{"error":"device_unavailable"}')

            def log_message(self, *_):
                pass

        control_server = ThreadingHTTPServer(("127.0.0.1", 0), FailingGateHandler)
        control_thread = threading.Thread(target=control_server.serve_forever, daemon=True)
        control_thread.start()
        try:
            host, port = control_server.server_address
            base_url = f"http://{host}:{port}"
            self.service.convoai_api_url = base_url
            self.service.cv75_audio_uplink_url = f"{base_url}/device/v1/audio/uplink"
            self.service.cv75_bearer_token = "rollback-test-secret"

            registration = self.create_registration()
            registration_id = registration["registration_id"]
            auth = {"X-Deletion-Token": registration["deletion_token"]}
            status, failed, _ = self.request(
                "POST", f"/registrations/{registration_id}/conversation", headers=auth
            )
            self.assertEqual(status, 502)
            self.assertEqual(failed["error"]["code"], "conversation_start_failed")
            self.assertEqual(
                [call[0] for call in calls],
                [
                    "/start",
                    "/device/v1/audio/uplink",
                    "/stop",
                    "/device/v1/audio/uplink",
                ],
            )
            self.assertTrue(calls[1][1]["enabled"])
            self.assertFalse(calls[3][1]["enabled"])

            status, current, _ = self.request(
                "GET", f"/registrations/{registration_id}/conversation", headers=auth
            )
            self.assertEqual(status, 200)
            self.assertEqual(current["state"], "failed")
            self.assertFalse(current["audio_uplink_enabled"])
            self.assertEqual(current["failure_code"], "conversation_start_failed")
        finally:
            control_server.shutdown()
            control_server.server_close()
            control_thread.join(timeout=2)

    def test_conversation_stop_keeps_cv75_state_and_can_retry_reset(self):
        calls = []
        disable_attempts = 0

        class RetryStopHandler(BaseHTTPRequestHandler):
            def _payload(self):
                length = int(self.headers.get("Content-Length", "0"))
                return json.loads(self.rfile.read(length))

            def do_POST(self):
                payload = self._payload()
                calls.append((self.path, payload))
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                if self.path == "/start":
                    self.wfile.write(b'{"code":"0","data":{"agent_id":"agent_retry"}}')
                else:
                    self.wfile.write(b'{"code":"0","data":{}}')

            def do_PUT(self):
                nonlocal disable_attempts
                payload = self._payload()
                calls.append((self.path, payload))
                if not payload["enabled"]:
                    disable_attempts += 1
                if not payload["enabled"] and disable_attempts == 1:
                    self.send_response(503)
                    self.end_headers()
                    return
                self.send_response(204)
                self.end_headers()

            def log_message(self, *_):
                pass

        control_server = ThreadingHTTPServer(("127.0.0.1", 0), RetryStopHandler)
        control_thread = threading.Thread(target=control_server.serve_forever, daemon=True)
        control_thread.start()
        try:
            host, port = control_server.server_address
            base_url = f"http://{host}:{port}"
            self.service.convoai_api_url = base_url
            self.service.cv75_audio_uplink_url = f"{base_url}/device/v1/audio/uplink"
            self.service.cv75_bearer_token = "retry-stop-secret"

            registration = self.create_registration()
            registration_id = registration["registration_id"]
            auth = {"X-Deletion-Token": registration["deletion_token"]}
            status, _, _ = self.request(
                "POST", f"/registrations/{registration_id}/conversation", headers=auth
            )
            self.assertEqual(status, 201)

            status, failed, _ = self.request(
                "DELETE", f"/registrations/{registration_id}/conversation", headers=auth
            )
            self.assertEqual(status, 502)
            self.assertEqual(failed["error"]["code"], "conversation_stop_failed")
            status, current, _ = self.request(
                "GET", f"/registrations/{registration_id}/conversation", headers=auth
            )
            self.assertEqual(status, 200)
            self.assertEqual(current["state"], "failed")
            self.assertTrue(current["audio_uplink_enabled"])
            self.assertEqual(current["failure_code"], "conversation_stop_failed")

            status, stopped, _ = self.request(
                "DELETE", f"/registrations/{registration_id}/conversation", headers=auth
            )
            self.assertEqual(status, 200)
            self.assertEqual(stopped["state"], "stopped")
            self.assertFalse(stopped["audio_uplink_enabled"])
            self.assertEqual(disable_attempts, 2)
            self.assertEqual([path for path, _ in calls].count("/stop"), 2)
        finally:
            control_server.shutdown()
            control_server.server_close()
            control_thread.join(timeout=2)

    def test_complete_visitor_lifecycle(self):
        registration = self.create_registration()
        registration_id = registration["registration_id"]
        token = registration["deletion_token"]
        auth = {"X-Deletion-Token": token}

        denied_status, _, _ = self.request(
            "POST",
            f"/registrations/{registration_id}/captures",
            {"capture_types": ["full_body", "portrait"]},
        )
        self.assertEqual(denied_status, 401)

        status, requested, _ = self.request(
            "POST",
            f"/registrations/{registration_id}/captures",
            {"capture_types": ["full_body", "portrait"]},
            auth,
        )
        self.assertEqual(status, 202)
        captures = {item["capture_kind"]: item for item in requested["captures"]}

        bad_status, bad_result, _ = self.request(
            "POST",
            captures["full_body"]["upload_url"],
            b"not a jpeg",
            {**auth, "Content-Type": "image/jpeg"},
        )
        self.assertEqual(bad_status, 415)
        self.assertEqual(bad_result["error"]["code"], "invalid_jpeg")

        status, first_upload, _ = self.request(
            "POST",
            captures["full_body"]["upload_url"],
            JPEG_A,
            {**auth, "Content-Type": "image/jpeg"},
        )
        self.assertEqual(status, 201)
        self.assertEqual(first_upload["state"], "capture_pending")

        status, second_upload, _ = self.request(
            "POST",
            captures["portrait"]["upload_url"],
            JPEG_B,
            {**auth, "Content-Type": "image/jpeg"},
        )
        self.assertEqual(status, 201)
        self.assertEqual(second_upload["state"], "ready")
        visitor_id = second_upload["visitor_id"]

        status, saved, _ = self.request("GET", f"/registrations/{registration_id}", headers=auth)
        self.assertEqual(status, 200)
        self.assertEqual(saved["visitor"]["visitor_id"], visitor_id)
        self.assertEqual({item["state"] for item in saved["captures"]}, {"stored"})

        status, retake, _ = self.request(
            "POST",
            f"/registrations/{registration_id}/captures",
            {"capture_types": ["portrait"]},
            auth,
        )
        self.assertEqual(status, 202)
        new_portrait = retake["captures"][0]
        self.assertEqual(new_portrait["revision"], 2)
        status, _, _ = self.request(
            "POST",
            new_portrait["upload_url"],
            JPEG_C,
            {**auth, "Content-Type": "image/jpeg"},
        )
        self.assertEqual(status, 201)

        metadata = {
            "source_capture_id": new_portrait["capture_id"],
            "model_name": "test-face",
            "model_version": "1",
            "vector_dimension": 4,
            "quality_score": 0.99,
        }
        status, embedding, _ = self.request(
            "POST",
            f"/v1/visitors/{visitor_id}/artifacts/embedding",
            b"\x00\x00\x80?" * 4,
            {
                "Content-Type": "application/octet-stream",
                "X-Device-Key": self.service.device_key,
                "X-Artifact-Metadata": json.dumps(metadata, separators=(",", ":")),
            },
        )
        self.assertEqual(status, 201)
        self.assertEqual(embedding["kind"], "embedding")

        status, tracking, _ = self.request(
            "POST",
            f"/v1/visitors/{visitor_id}/tracking-events",
            {
                "events": [
                    {
                        "started_at_ms": 1000,
                        "ended_at_ms": 2500,
                        "confidence": 0.96,
                        "bbox": [0.1, 0.2, 0.3, 0.4],
                        "semantic_tags": ["arrival"],
                    }
                ]
            },
            {"X-Device-Key": self.service.device_key},
        )
        self.assertEqual(status, 201)
        self.assertEqual(tracking["stored"], 1)

        status, _, _ = self.request(
            "POST",
            f"/v1/visitors/{visitor_id}/artifacts/clip",
            b"fake-mp4-clip",
            {
                "Content-Type": "video/mp4",
                "X-Device-Key": self.service.device_key,
                "X-Artifact-Metadata": json.dumps(
                    {
                        "started_at_ms": 1000,
                        "ended_at_ms": 4000,
                        "score": 0.9,
                        "source_recording_ref": "demo-recording-1",
                    },
                    separators=(",", ":"),
                ),
            },
        )
        self.assertEqual(status, 201)

        for kind, body, content_type in (
            ("vlog_timeline", b'{"clips":[]}', "application/json"),
            ("vlog_final", b"fake-final-mp4", "video/mp4"),
        ):
            status, _, _ = self.request(
                "POST",
                f"/v1/visitors/{visitor_id}/artifacts/{kind}",
                body,
                {
                    "Content-Type": content_type,
                    "X-Device-Key": self.service.device_key,
                    "X-Artifact-Metadata": '{"target_duration_ms":30000,"actual_duration_ms":3000}',
                },
            )
            self.assertEqual(status, 201)

        status, vlog, _ = self.request("GET", f"/visitors/{visitor_id}/vlog", headers=auth)
        self.assertEqual(status, 200)
        self.assertEqual(vlog["vlog"]["state"], "ready")
        final_object = next(item for item in vlog["objects"] if item["object_kind"] == "vlog_final")
        status, final_bytes, _ = self.request(
            "GET", final_object["url"], headers={**auth, "Range": "bytes=0-3"}
        )
        self.assertEqual(status, 206)
        self.assertEqual(final_bytes, b"fake")

        status, deletion, _ = self.request("DELETE", f"/visitors/{visitor_id}", headers=auth)
        self.assertEqual(status, 202)
        self.assertEqual(deletion["state"], "completed")
        self.assertGreaterEqual(deletion["deleted_object_count"], 7)
        self.assertFalse((self.service.data_root / "objects" / visitor_id).exists())

        status, _, _ = self.request("GET", f"/registrations/{registration_id}", headers=auth)
        self.assertEqual(status, 404)
        status, job, _ = self.request("GET", f"/deletions/{deletion['deletion_job_id']}")
        self.assertEqual(status, 200)
        self.assertEqual(job["state"], "completed")

        with self.service.connect() as connection:
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM registrations").fetchone()[0], 0)
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM visitors").fetchone()[0], 0)
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM media_objects").fetchone()[0], 0)
            self.assertEqual(connection.execute("PRAGMA foreign_key_check").fetchall(), [])

        log_text = (self.service.data_root / "logs" / "visitor-service.jsonl").read_text()
        self.assertNotIn("API Test Visitor", log_text)
        self.assertNotIn("visitor@example.test", log_text)
        self.assertNotIn(token, log_text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
