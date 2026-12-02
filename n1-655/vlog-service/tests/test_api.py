#!/usr/bin/env python3

import http.client
import importlib.util
import json
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import sys


SERVICE_DIR = Path(__file__).resolve().parents[1]
N1_DIR = SERVICE_DIR.parent
sys.path.insert(0, str(SERVICE_DIR))

from server import VisitorService, build_handler  # noqa: E402


def load_cv75_simulator_module():
    path = N1_DIR / "cv75-simulator" / "server.py"
    spec = importlib.util.spec_from_file_location("cv75_simulator_server", path)
    module = importlib.util.module_from_spec(spec)
    assert spec and spec.loader
    spec.loader.exec_module(module)
    return module


CV75 = load_cv75_simulator_module()
JPEG_BODY = b"\xff\xd8simulated-full-body\xff\xd9"
JPEG_PORTRAIT = b"\xff\xd8simulated-portrait\xff\xd9"


class ConvoAiStubHandler(BaseHTTPRequestHandler):
    requests = []

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length) or b"{}")
        self.__class__.requests.append(
            {
                "path": self.path,
                "authorization": self.headers.get("Authorization", ""),
                "body": body,
            }
        )
        payload = (
            {"agent_id": "agent-from-convoai-stub"}
            if self.path == "/start"
            else {"state": "stopped"}
        )
        encoded = json.dumps(payload).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(encoded)))
        self.end_headers()
        self.wfile.write(encoded)

    def log_message(self, _format, *args):
        return


class ArchitectureFlowTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="ces-vlog-flow-")
        root = Path(self.temp.name)
        self.body_fixture = root / "full-body.jpg"
        self.portrait_fixture = root / "portrait.jpg"
        self.body_fixture.write_bytes(JPEG_BODY)
        self.portrait_fixture.write_bytes(JPEG_PORTRAIT)
        self.audio_runner = root / "audio-runner.sh"
        self.audio_runner.write_text(
            "#!/bin/sh\nsleep 30\n", encoding="utf-8"
        )
        self.audio_runner.chmod(0o700)

        self.control_token = "unit-test-control-token"
        self.convoai_token = "unit-test-convoai-token"
        ConvoAiStubHandler.requests = []
        self.convoai_server = ThreadingHTTPServer(
            ("127.0.0.1", 0), ConvoAiStubHandler
        )
        self.convoai_thread = threading.Thread(
            target=self.convoai_server.serve_forever, daemon=True
        )
        self.convoai_thread.start()
        self.convoai_host, self.convoai_port = self.convoai_server.server_address
        self.n1_service = VisitorService(
            root / "data",
            SERVICE_DIR / "schema.sql",
            cv75_base_url="",
            cv75_bearer_token=self.control_token,
            n1_public_base_url="",
        )
        self.n1_server = ThreadingHTTPServer(
            ("127.0.0.1", 0), build_handler(self.n1_service)
        )
        self.n1_thread = threading.Thread(
            target=self.n1_server.serve_forever, daemon=True
        )
        self.n1_thread.start()
        self.n1_host, self.n1_port = self.n1_server.server_address
        self.n1_service.n1_public_base_url = (
            f"http://{self.n1_host}:{self.n1_port}"
        )

        self.cv75_service = CV75.Cv75Simulator(
            bearer_token=self.control_token,
            device_key=self.n1_service.device_key,
            log_path=root / "cv75-simulator.jsonl",
            portrait_jpeg=self.portrait_fixture,
            full_body_jpeg=self.body_fixture,
            convoai_base_url=(
                f"http://{self.convoai_host}:{self.convoai_port}"
            ),
            convoai_access_token=self.convoai_token,
            audio_runner=self.audio_runner,
        )
        self.cv75_server = ThreadingHTTPServer(
            ("127.0.0.1", 0), CV75.build_handler(self.cv75_service)
        )
        self.cv75_thread = threading.Thread(
            target=self.cv75_server.serve_forever, daemon=True
        )
        self.cv75_thread.start()
        self.cv75_host, self.cv75_port = self.cv75_server.server_address
        self.n1_service.cv75_base_url = (
            f"http://{self.cv75_host}:{self.cv75_port}"
        )

    def tearDown(self):
        self.cv75_server.shutdown()
        self.cv75_server.server_close()
        self.cv75_thread.join(timeout=2)
        self.convoai_server.shutdown()
        self.convoai_server.server_close()
        self.convoai_thread.join(timeout=2)
        self.n1_server.shutdown()
        self.n1_server.server_close()
        self.n1_thread.join(timeout=2)
        self.n1_service.close()
        self.temp.cleanup()

    @staticmethod
    def request(host, port, method, path, body=None, headers=None):
        headers = dict(headers or {})
        if isinstance(body, dict):
            body = json.dumps(body, separators=(",", ":")).encode("utf-8")
            headers.setdefault("Content-Type", "application/json")
        connection = http.client.HTTPConnection(host, port, timeout=5)
        connection.request(method, path, body=body, headers=headers)
        response = connection.getresponse()
        raw = response.read()
        content_type = response.getheader("Content-Type", "")
        connection.close()
        parsed = json.loads(raw) if content_type.startswith("application/json") else raw
        return response.status, parsed

    def n1_request(self, method, path, body=None, headers=None):
        return self.request(
            self.n1_host, self.n1_port, method, path, body, headers
        )

    def cv75_request(self, method, path, body=None):
        return self.request(
            self.cv75_host,
            self.cv75_port,
            method,
            path,
            body,
            {"Authorization": f"Bearer {self.control_token}"},
        )

    def register(self):
        status, registration = self.n1_request(
            "POST",
            "/registrations",
            {
                "display_name": "Demo Visitor",
                "email": "visitor@example.test",
                "consent": {
                    "photo_allowed": True,
                    "vlog_allowed": True,
                    "notice_version": "ces-demo-2026-12-02",
                    "notice_sha256": "a" * 64,
                },
            },
            {"Idempotency-Key": "flow-registration-1"},
        )
        self.assertEqual(status, 201)
        self.assertTrue(registration["visitor_id"].startswith("vis_"))
        self.assertEqual(registration["cv75"]["state"], "accepted")
        return registration

    def wait_capture_state(self, registration, kind, expected):
        headers = {"X-Deletion-Token": registration["deletion_token"]}
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            status, current = self.n1_request(
                "GET",
                f"/registrations/{registration['registration_id']}",
                headers=headers,
            )
            self.assertEqual(status, 200)
            capture = next(
                (item for item in current["captures"] if item["capture_kind"] == kind),
                None,
            )
            if capture and capture["state"] == expected:
                return capture
            time.sleep(0.05)
        self.fail(f"{kind} did not reach {expected}")

    def test_n1_cv75_capture_quality_and_conversation_boundaries(self):
        registration = self.register()
        auth = {"X-Deletion-Token": registration["deletion_token"]}

        status, requested = self.n1_request(
            "POST",
            f"/registrations/{registration['registration_id']}/captures",
            {"capture_types": ["full_body", "portrait"]},
            auth,
        )
        self.assertEqual(status, 202)
        self.assertEqual(requested["cv75"]["state"], "accepted")
        body = self.wait_capture_state(registration, "full_body", "stored")
        portrait = self.wait_capture_state(registration, "portrait", "stored")
        self.assertEqual(body["quality"]["state"], "accepted")
        self.assertEqual(portrait["quality"]["state"], "accepted")

        self.cv75_service.portrait_jpeg = None
        status, retake = self.n1_request(
            "POST",
            f"/registrations/{registration['registration_id']}/captures",
            {"capture_types": ["portrait"]},
            auth,
        )
        self.assertEqual(status, 202)
        self.assertEqual(retake["captures"][0]["revision"], 2)
        rejected = self.wait_capture_state(registration, "portrait", "rejected")
        self.assertEqual(rejected["quality"]["state"], "rejected")
        self.assertEqual(
            rejected["quality"]["reasons"], ["camera_fixture_not_configured"]
        )

        self.cv75_service.portrait_jpeg = self.portrait_fixture
        status, _ = self.n1_request(
            "POST",
            f"/registrations/{registration['registration_id']}/captures",
            {"capture_types": ["portrait"]},
            auth,
        )
        self.assertEqual(status, 202)
        accepted = self.wait_capture_state(registration, "portrait", "stored")
        self.assertEqual(accepted["revision"], 3)

        status, conversation = self.cv75_request(
            "POST",
            "/device/v1/conversations",
            {
                "registration_id": registration["registration_id"],
                "visitor_id": registration["visitor_id"],
            },
        )
        self.assertEqual(status, 201)
        self.assertEqual(conversation["state"], "active")
        self.assertIn(conversation["conversation_id"], conversation["rtc_channel"])
        self.assertTrue(conversation["agent_id"])
        self.assertEqual(self.cv75_service.health()["active_audio_processes"], 1)

        status, ended = self.cv75_request(
            "DELETE",
            f"/device/v1/conversations/{conversation['conversation_id']}",
        )
        self.assertEqual(status, 200)
        self.assertEqual(ended["state"], "ended")
        self.assertTrue(ended["speaker_reset"])
        self.assertTrue(ended["audio_queues_cleared"])
        self.assertEqual(self.cv75_service.health()["active_audio_processes"], 0)
        self.assertEqual(
            [request["path"] for request in ConvoAiStubHandler.requests],
            ["/start", "/stop"],
        )
        self.assertTrue(
            all(
                request["authorization"]
                == f"Bearer {self.convoai_token}"
                for request in ConvoAiStubHandler.requests
            )
        )

        status, finalization = self.n1_request(
            "POST",
            f"/visitors/{registration['visitor_id']}/leave",
            headers=auth,
        )
        self.assertEqual(status, 202)
        self.assertTrue(finalization["queued"])
        self.assertEqual(finalization["finalize_trigger"], "leave")
        status, vlog = self.n1_request(
            "GET",
            f"/visitors/{registration['visitor_id']}/vlog",
            headers=auth,
        )
        self.assertEqual(status, 200)
        self.assertEqual(vlog["vlog"]["state"], "pending")
        self.assertEqual(vlog["vlog"]["finalize_trigger"], "leave")

        status, _ = self.n1_request("GET", "/rtc-audio")
        self.assertEqual(status, 404)
        status, _ = self.n1_request(
            "POST",
            f"/captures/{accepted['capture_id']}/image",
            JPEG_PORTRAIT,
            {**auth, "Content-Type": "image/jpeg"},
        )
        self.assertEqual(status, 404)

        log = self.cv75_service.log_path.read_text(encoding="utf-8")
        self.assertIn(conversation["conversation_id"], log)
        self.assertIn(conversation["agent_id"], log)
        self.assertNotIn("Demo Visitor", log)
        self.assertNotIn("visitor@example.test", log)
        self.assertNotIn(self.convoai_token, log)


if __name__ == "__main__":
    unittest.main(verbosity=2)
