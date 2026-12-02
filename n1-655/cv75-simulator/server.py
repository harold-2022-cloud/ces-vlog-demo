#!/usr/bin/env python3
"""CV75-compatible simulator that runs on N1-655.

This process intentionally owns the same responsibilities as the future CV75
port: temporary visitor state, capture/quality decisions, and one isolated
ConvoAI RTC audio session per visitor.  It does not implement N1 Vlog storage.
"""

from __future__ import annotations

import argparse
import hmac
import json
import os
import re
import secrets
import subprocess
import threading
import time
import urllib.error
import urllib.request
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Dict, Optional
from urllib.parse import unquote, urlsplit


MAX_JSON_BYTES = 256 * 1024
ID_PATTERN = r"[0-9A-Za-z_-]{12,80}"
JPEG_LIMIT = 12 * 1024 * 1024


class ApiError(Exception):
    def __init__(self, status: int, code: str, message: str) -> None:
        super().__init__(message)
        self.status = status
        self.code = code
        self.message = message


def now_ms() -> int:
    return int(time.time() * 1000)


def new_id(prefix: str) -> str:
    return f"{prefix}_{now_ms():013x}{secrets.token_hex(8)}"


def json_bytes(value: Any) -> bytes:
    return json.dumps(
        value, ensure_ascii=False, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")


def validate_id(value: Any, prefix: str) -> str:
    text = str(value or "")
    if not re.fullmatch(rf"{prefix}_{ID_PATTERN}", text):
        raise ApiError(
            HTTPStatus.BAD_REQUEST, "invalid_id", f"invalid {prefix} identifier"
        )
    return text


class Cv75Simulator:
    def __init__(
        self,
        bearer_token: str,
        device_key: str,
        log_path: Path,
        portrait_jpeg: Optional[Path] = None,
        full_body_jpeg: Optional[Path] = None,
        convoai_base_url: str = "",
        convoai_graph_name: str = "",
        convoai_access_token: str = "",
        audio_runner: Optional[Path] = None,
    ) -> None:
        self.bearer_token = bearer_token
        self.device_key = device_key
        self.log_path = log_path
        self.portrait_jpeg = portrait_jpeg
        self.full_body_jpeg = full_body_jpeg
        self.convoai_base_url = convoai_base_url.rstrip("/")
        self.convoai_graph_name = convoai_graph_name
        self.convoai_access_token = convoai_access_token
        self.audio_runner = audio_runner
        self._lock = threading.RLock()
        self._log_lock = threading.Lock()
        self._visitors: Dict[str, Dict[str, Any]] = {}
        self._conversations: Dict[str, Dict[str, Any]] = {}
        self._active_conversation_id: Optional[str] = None
        self._audio_processes: Dict[str, Any] = {}
        self.log_path.parent.mkdir(parents=True, exist_ok=True)

    def log(self, event: str, **fields: Any) -> None:
        record = {"ts_ms": now_ms(), "event": event, **fields}
        with self._log_lock:
            with self.log_path.open("a", encoding="utf-8") as output:
                output.write(json.dumps(record, separators=(",", ":")) + "\n")

    def authorize(self, supplied: str) -> None:
        expected = f"Bearer {self.bearer_token}"
        if not self.bearer_token or not hmac.compare_digest(supplied, expected):
            raise ApiError(HTTPStatus.UNAUTHORIZED, "unauthorized", "invalid bearer token")

    def health(self) -> Dict[str, Any]:
        with self._lock:
            return {
                "status": "ok",
                "role": "cv75-simulator",
                "registered_visitors": len(self._visitors),
                "active_conversation_id": self._active_conversation_id,
                "active_audio_processes": len(self._audio_processes),
                "rtc": {
                    "video_channel": "ces-vlog-live",
                    "annotated_h264": True,
                    "publisher": "external-rtsa-process",
                },
                "credentials": {
                    "rtc_token_source": "n1-token-service-via-rtsa-runner",
                    "convoai_access_token_configured": bool(
                        self.convoai_access_token
                    ),
                },
            }

    def register_visitor(self, payload: Dict[str, Any]) -> Dict[str, Any]:
        registration_id = validate_id(payload.get("registration_id"), "reg")
        visitor_id = validate_id(payload.get("visitor_id"), "vis")
        display_name = str(payload.get("display_name", "")).strip()
        if not display_name or len(display_name) > 80:
            raise ApiError(
                HTTPStatus.BAD_REQUEST,
                "invalid_display_name",
                "display_name is required and limited to 80 characters",
            )
        with self._lock:
            existing = self._visitors.get(visitor_id)
            if existing and existing["registration_id"] != registration_id:
                raise ApiError(
                    HTTPStatus.CONFLICT,
                    "visitor_conflict",
                    "visitor_id already belongs to another registration",
                )
            self._visitors[visitor_id] = {
                "registration_id": registration_id,
                "visitor_id": visitor_id,
                "display_name": display_name,
                "label_state": "active",
                "registered_at_ms": now_ms(),
            }
        self.log(
            "visitor.registered",
            registration_id=registration_id,
            visitor_id=visitor_id,
        )
        return {
            "registration_id": registration_id,
            "visitor_id": visitor_id,
            "label_state": "active",
        }

    def request_capture(
        self, visitor_id: str, payload: Dict[str, Any]
    ) -> Dict[str, Any]:
        visitor_id = validate_id(visitor_id, "vis")
        registration_id = validate_id(payload.get("registration_id"), "reg")
        capture_id = validate_id(payload.get("capture_id"), "cap")
        capture_kind = str(payload.get("capture_kind", ""))
        if capture_kind not in ("portrait", "full_body"):
            raise ApiError(
                HTTPStatus.BAD_REQUEST,
                "invalid_capture_kind",
                "capture_kind must be portrait or full_body",
            )
        result_url = str(payload.get("result_url", "")).strip()
        if not result_url.startswith(("http://", "https://")):
            raise ApiError(
                HTTPStatus.BAD_REQUEST,
                "invalid_result_url",
                "result_url must be an absolute HTTP(S) URL",
            )
        revision = int(payload.get("revision", 1))
        with self._lock:
            visitor = self._visitors.get(visitor_id)
            if not visitor or visitor["registration_id"] != registration_id:
                raise ApiError(
                    HTTPStatus.NOT_FOUND,
                    "visitor_not_registered",
                    "register the visitor on CV75 before capture",
                )
        command = {
            "registration_id": registration_id,
            "visitor_id": visitor_id,
            "capture_id": capture_id,
            "capture_kind": capture_kind,
            "revision": revision,
            "result_url": result_url,
            "simulate_reject": payload.get("simulate_reject"),
        }
        threading.Thread(
            target=self._complete_capture,
            args=(command,),
            name=f"capture-{capture_id}",
            daemon=True,
        ).start()
        self.log(
            "capture.queued",
            registration_id=registration_id,
            visitor_id=visitor_id,
            capture_id=capture_id,
            capture_kind=capture_kind,
            revision=revision,
        )
        return {"capture_id": capture_id, "state": "queued"}

    def _complete_capture(self, command: Dict[str, Any]) -> None:
        fixture = (
            self.portrait_jpeg
            if command["capture_kind"] == "portrait"
            else self.full_body_jpeg
        )
        reasons = []
        image = b""
        if command.get("simulate_reject"):
            reasons = [str(command["simulate_reject"])]
        elif fixture is None:
            reasons = ["camera_fixture_not_configured"]
        else:
            try:
                image = fixture.read_bytes()
                if (
                    len(image) < 4
                    or len(image) > JPEG_LIMIT
                    or not image.startswith(b"\xff\xd8")
                    or not image.endswith(b"\xff\xd9")
                ):
                    reasons = ["invalid_camera_jpeg"]
            except OSError:
                reasons = ["camera_fixture_unreadable"]

        metadata = {
            "registration_id": command["registration_id"],
            "visitor_id": command["visitor_id"],
            "capture_id": command["capture_id"],
            "capture_kind": command["capture_kind"],
            "revision": command["revision"],
            "captured_at_ms": now_ms(),
            "quality": {
                "state": "rejected" if reasons else "accepted",
                "reasons": reasons,
            },
        }
        try:
            if reasons:
                self._post_json(command["result_url"], metadata, device_key=True)
            else:
                boundary = f"ces-vlog-{secrets.token_hex(12)}"
                body = self._multipart(boundary, metadata, image)
                headers = {
                    "Content-Type": f"multipart/form-data; boundary={boundary}",
                    "X-Device-Key": self.device_key,
                }
                self._request(command["result_url"], body, headers)
            self.log(
                "capture.result_delivered",
                capture_id=command["capture_id"],
                quality_state=metadata["quality"]["state"],
            )
        except Exception as error:  # callback errors are recorded, never leaked
            self.log(
                "capture.result_delivery_failed",
                capture_id=command["capture_id"],
                error_type=type(error).__name__,
            )

    @staticmethod
    def _multipart(boundary: str, metadata: Dict[str, Any], image: bytes) -> bytes:
        result = []
        for name, filename, content_type, data in (
            ("metadata", None, "application/json", json_bytes(metadata)),
            ("image", "capture.jpg", "image/jpeg", image),
        ):
            disposition = f'form-data; name="{name}"'
            if filename:
                disposition += f'; filename="{filename}"'
            result.extend(
                [
                    f"--{boundary}\r\n".encode(),
                    f"Content-Disposition: {disposition}\r\n".encode(),
                    f"Content-Type: {content_type}\r\n\r\n".encode(),
                    data,
                    b"\r\n",
                ]
            )
        result.append(f"--{boundary}--\r\n".encode())
        return b"".join(result)

    def start_conversation(self, payload: Dict[str, Any]) -> Dict[str, Any]:
        registration_id = validate_id(payload.get("registration_id"), "reg")
        visitor_id = validate_id(payload.get("visitor_id"), "vis")
        with self._lock:
            visitor = self._visitors.get(visitor_id)
            if not visitor or visitor["registration_id"] != registration_id:
                raise ApiError(
                    HTTPStatus.NOT_FOUND,
                    "visitor_not_registered",
                    "visitor is not registered on CV75",
                )
            if self._active_conversation_id:
                active = self._conversations[self._active_conversation_id]
                if active["visitor_id"] == visitor_id:
                    return dict(active)
                raise ApiError(
                    HTTPStatus.CONFLICT,
                    "conversation_active",
                    "stop the active visitor conversation first",
                )

        conversation_id = new_id("conv")
        channel_name = f"ces-vlog-conv-{conversation_id}"
        bot_uid = secrets.randbelow(2_000_000_000) + 1
        user_uid = secrets.randbelow(2_000_000_000) + 1
        started_at = now_ms()
        agent_id = f"sim-agent-{conversation_id[-12:]}"
        if self.convoai_base_url:
            try:
                response = self._post_json(
                    f"{self.convoai_base_url}/start",
                    {
                        "request_id": new_id("req"),
                        "channel_name": channel_name,
                        "user_uid": user_uid,
                        "bot_uid": bot_uid,
                        "graph_name": self.convoai_graph_name,
                        "timeout": 3600,
                    },
                    convoai=True,
                )
            except RuntimeError as error:
                raise ApiError(
                    HTTPStatus.SERVICE_UNAVAILABLE,
                    "convoai_start_failed",
                    "ConvoAI /start is unavailable",
                ) from error
            response_data = response.get("data")
            if not isinstance(response_data, dict):
                response_data = {}
            agent_id = str(
                response.get("agent_id")
                or response.get("request_id")
                or response_data.get("agent_id")
                or agent_id
            )
        audio_process = None
        if self.audio_runner:
            audio_log_dir = self.log_path.parent / "conversation-audio"
            audio_log_dir.mkdir(parents=True, exist_ok=True)
            audio_log = (audio_log_dir / f"{conversation_id}.log").open("ab")
            try:
                audio_process = subprocess.Popen(
                    [str(self.audio_runner), channel_name, str(user_uid)],
                    stdin=subprocess.DEVNULL,
                    stdout=audio_log,
                    stderr=subprocess.STDOUT,
                    start_new_session=True,
                )
                time.sleep(0.05)
                if audio_process.poll() is not None:
                    raise OSError("audio runner exited during startup")
            except OSError as error:
                audio_log.close()
                if self.convoai_base_url:
                    try:
                        self._post_json(
                            f"{self.convoai_base_url}/stop",
                            {"channel_name": channel_name},
                            convoai=True,
                        )
                    except Exception:
                        pass
                raise ApiError(
                    HTTPStatus.SERVICE_UNAVAILABLE,
                    "audio_runner_failed",
                    "CV75 audio RTC process could not start",
                ) from error
        record = {
            "conversation_id": conversation_id,
            "registration_id": registration_id,
            "visitor_id": visitor_id,
            "state": "active",
            "rtc_channel": channel_name,
            "cv75_uid": user_uid,
            "bot_uid": bot_uid,
            "agent_id": agent_id,
            "started_at_ms": started_at,
        }
        with self._lock:
            self._conversations[conversation_id] = record
            self._active_conversation_id = conversation_id
            if audio_process:
                self._audio_processes[conversation_id] = (audio_process, audio_log)
        self.log(
            "conversation.started",
            conversation_id=conversation_id,
            registration_id=registration_id,
            visitor_id=visitor_id,
            rtc_channel=channel_name,
            agent_id=agent_id,
            bot_uid=bot_uid,
            audio_pid=audio_process.pid if audio_process else None,
        )
        return dict(record)

    def stop_conversation(self, conversation_id: str) -> Dict[str, Any]:
        conversation_id = validate_id(conversation_id, "conv")
        with self._lock:
            record = self._conversations.get(conversation_id)
            if not record:
                raise ApiError(
                    HTTPStatus.NOT_FOUND,
                    "conversation_not_found",
                    "conversation was not found",
                )
            if record["state"] == "ended":
                return dict(record)
            audio_process = self._audio_processes.pop(conversation_id, None)
        if audio_process:
            process, audio_log = audio_process
            process.terminate()
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=2)
            audio_log.close()
        if self.convoai_base_url:
            try:
                self._post_json(
                    f"{self.convoai_base_url}/stop",
                    {"channel_name": record["rtc_channel"]},
                    convoai=True,
                )
            except Exception as error:
                self.log(
                    "conversation.stop_upstream_failed",
                    conversation_id=conversation_id,
                    error_type=type(error).__name__,
                )
        with self._lock:
            record["state"] = "ended"
            record["ended_at_ms"] = now_ms()
            record["speaker_reset"] = True
            record["audio_queues_cleared"] = True
            if self._active_conversation_id == conversation_id:
                self._active_conversation_id = None
            result = dict(record)
        self.log(
            "conversation.ended",
            conversation_id=conversation_id,
            registration_id=record["registration_id"],
            visitor_id=record["visitor_id"],
            rtc_channel=record["rtc_channel"],
            agent_id=record["agent_id"],
        )
        return result

    def get_conversation(self, conversation_id: str) -> Dict[str, Any]:
        conversation_id = validate_id(conversation_id, "conv")
        with self._lock:
            record = self._conversations.get(conversation_id)
            if not record:
                raise ApiError(
                    HTTPStatus.NOT_FOUND,
                    "conversation_not_found",
                    "conversation was not found",
                )
            return dict(record)

    def _post_json(
        self,
        url: str,
        payload: Dict[str, Any],
        device_key: bool = False,
        convoai: bool = False,
    ) -> Dict[str, Any]:
        headers = {"Content-Type": "application/json"}
        if device_key:
            headers["X-Device-Key"] = self.device_key
        if convoai:
            if not self.convoai_access_token:
                raise RuntimeError("ConvoAI access token is not configured")
            headers["Authorization"] = f"Bearer {self.convoai_access_token}"
        raw = self._request(url, json_bytes(payload), headers)
        return json.loads(raw.decode("utf-8")) if raw else {}

    @staticmethod
    def _request(url: str, body: bytes, headers: Dict[str, str]) -> bytes:
        request = urllib.request.Request(url, data=body, headers=headers, method="POST")
        try:
            with urllib.request.urlopen(request, timeout=5) as response:
                return response.read(MAX_JSON_BYTES)
        except urllib.error.HTTPError as error:
            raise RuntimeError(f"upstream HTTP {error.code}") from error
        except urllib.error.URLError as error:
            raise RuntimeError("upstream unavailable") from error


class RequestHandler(BaseHTTPRequestHandler):
    server_version = "CESVlogCv75Simulator/1.0"
    service: Cv75Simulator

    def log_message(self, *_: Any) -> None:
        return

    def do_GET(self) -> None:
        self._dispatch()

    def do_POST(self) -> None:
        self._dispatch()

    def do_DELETE(self) -> None:
        self._dispatch()

    def _dispatch(self) -> None:
        try:
            path = unquote(urlsplit(self.path).path)
            if path == "/health" and self.command == "GET":
                self._send(HTTPStatus.OK, self.service.health())
                return
            self.service.authorize(self.headers.get("Authorization", ""))
            if path == "/device/v1/visitors" and self.command == "POST":
                self._send(
                    HTTPStatus.CREATED,
                    self.service.register_visitor(self._read_json()),
                )
                return
            match = re.fullmatch(
                rf"/device/v1/visitors/(vis_{ID_PATTERN})/captures", path
            )
            if match and self.command == "POST":
                self._send(
                    HTTPStatus.ACCEPTED,
                    self.service.request_capture(match.group(1), self._read_json()),
                )
                return
            if path == "/device/v1/conversations" and self.command == "POST":
                self._send(
                    HTTPStatus.CREATED,
                    self.service.start_conversation(self._read_json()),
                )
                return
            match = re.fullmatch(
                rf"/device/v1/conversations/(conv_{ID_PATTERN})", path
            )
            if match and self.command == "GET":
                self._send(
                    HTTPStatus.OK, self.service.get_conversation(match.group(1))
                )
                return
            if match and self.command == "DELETE":
                self._send(
                    HTTPStatus.OK, self.service.stop_conversation(match.group(1))
                )
                return
            raise ApiError(HTTPStatus.NOT_FOUND, "route_not_found", "route not found")
        except ApiError as error:
            self._send(
                error.status,
                {"error": {"code": error.code, "message": error.message}},
            )
        except Exception as error:
            self.service.log("http.internal_error", error_type=type(error).__name__)
            self._send(
                HTTPStatus.INTERNAL_SERVER_ERROR,
                {"error": {"code": "internal_error", "message": "internal error"}},
            )

    def _read_json(self) -> Dict[str, Any]:
        if self.headers.get_content_type() != "application/json":
            raise ApiError(
                HTTPStatus.UNSUPPORTED_MEDIA_TYPE,
                "json_required",
                "Content-Type must be application/json",
            )
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError as error:
            raise ApiError(
                HTTPStatus.BAD_REQUEST, "invalid_length", "invalid Content-Length"
            ) from error
        if length < 0 or length > MAX_JSON_BYTES:
            raise ApiError(
                HTTPStatus.REQUEST_ENTITY_TOO_LARGE,
                "body_too_large",
                "JSON body is too large",
            )
        try:
            payload = json.loads(self.rfile.read(length).decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as error:
            raise ApiError(
                HTTPStatus.BAD_REQUEST, "invalid_json", "invalid JSON body"
            ) from error
        if not isinstance(payload, dict):
            raise ApiError(
                HTTPStatus.BAD_REQUEST,
                "json_object_required",
                "JSON body must be an object",
            )
        return payload

    def _send(self, status: int, payload: Dict[str, Any]) -> None:
        body = json_bytes(payload)
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)


def build_handler(service: Cv75Simulator) -> type:
    class BoundHandler(RequestHandler):
        pass

    BoundHandler.service = service
    return BoundHandler


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Run the N1 CV75 simulator")
    parser.add_argument("--host", default=os.getenv("CV75_SIM_HOST", "127.0.0.1"))
    parser.add_argument(
        "--port", type=int, default=int(os.getenv("CV75_SIM_PORT", "8083"))
    )
    parser.add_argument(
        "--bearer-token", default=os.getenv("CV75_CONTROL_TOKEN", "demo-control-token")
    )
    parser.add_argument(
        "--device-key", default=os.getenv("N1_DEVICE_KEY", "demo-device-key")
    )
    parser.add_argument(
        "--portrait-jpeg", default=os.getenv("CV75_SIM_PORTRAIT_JPEG", "")
    )
    parser.add_argument(
        "--full-body-jpeg", default=os.getenv("CV75_SIM_FULL_BODY_JPEG", "")
    )
    parser.add_argument(
        "--convoai-base-url", default=os.getenv("CONVOAI_BASE_URL", "")
    )
    parser.add_argument(
        "--convoai-graph-name", default=os.getenv("CONVOAI_GRAPH_NAME", "")
    )
    parser.add_argument(
        "--convoai-access-token",
        default=os.getenv("CONVOAI_ACCESS_TOKEN", ""),
    )
    parser.add_argument(
        "--audio-runner", default=os.getenv("CV75_SIM_AUDIO_RUNNER", "")
    )
    parser.add_argument(
        "--log-path",
        default=os.getenv(
            "CV75_SIM_LOG", "/home/lychee/ces-vlog-data/logs/cv75-simulator.jsonl"
        ),
    )
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    service = Cv75Simulator(
        bearer_token=args.bearer_token,
        device_key=args.device_key,
        log_path=Path(args.log_path),
        portrait_jpeg=Path(args.portrait_jpeg) if args.portrait_jpeg else None,
        full_body_jpeg=Path(args.full_body_jpeg) if args.full_body_jpeg else None,
        convoai_base_url=args.convoai_base_url,
        convoai_graph_name=args.convoai_graph_name,
        convoai_access_token=args.convoai_access_token,
        audio_runner=Path(args.audio_runner) if args.audio_runner else None,
    )
    server = ThreadingHTTPServer((args.host, args.port), build_handler(service))
    service.log("service.started", host=args.host, port=args.port)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        service.log("service.stopped")


if __name__ == "__main__":
    main()
