#!/usr/bin/env python3
"""CES Vlog N1 visitor REST service.

The service deliberately uses only the Python standard library so it can run on
the N1-655 without installing packages.  SQLite owns metadata; large objects
are written below CES_VLOG_DATA_ROOT with temp-file + fsync + atomic rename.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import hmac
import json
import mimetypes
import os
import re
import secrets
import shutil
import sqlite3
import sys
import threading
import time
import urllib.error
import urllib.request
from email.parser import BytesParser
from email.policy import default as email_policy
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple
from urllib.parse import parse_qs, unquote, urlsplit


DEFAULT_DATA_ROOT = "/home/lychee/ces-vlog-data"
MAX_JSON_BYTES = 256 * 1024
MAX_JPEG_BYTES = 12 * 1024 * 1024
MAX_ARTIFACT_BYTES = 2 * 1024 * 1024 * 1024
ID_RE = re.compile(r"^[a-z]+_[0-9A-Za-z_-]{12,80}$")
CAPTURE_KINDS = ("full_body", "portrait")
ARTIFACT_KINDS = {
    "embedding": ("application/octet-stream", "embeddings", ".bin"),
    "tracking_export": ("application/x-ndjson", "tracking", ".jsonl"),
    "clip": ("video/mp4", "clips", ".mp4"),
    "vlog_timeline": ("application/json", "vlog", ".json"),
    "vlog_final": ("video/mp4", "vlog", ".mp4"),
}


class ApiError(Exception):
    def __init__(self, status: int, code: str, message: str) -> None:
        super().__init__(message)
        self.status = status
        self.code = code
        self.message = message


class ControlPlaneError(Exception):
    def __init__(self, code: str) -> None:
        super().__init__(code)
        self.code = code


def now_ms() -> int:
    return int(time.time() * 1000)


def new_id(prefix: str) -> str:
    # Millisecond time first keeps IDs sortable without adding a ULID package.
    return f"{prefix}_{now_ms():013x}{secrets.token_hex(8)}"


def sha256_bytes(value: bytes) -> str:
    return hashlib.sha256(value).hexdigest()


def canonical_json(value: Any) -> bytes:
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode("utf-8")


def validate_identifier(value: str, expected_prefix: str) -> str:
    if not value.startswith(f"{expected_prefix}_") or not ID_RE.fullmatch(value):
        raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_id", f"Invalid {expected_prefix} identifier")
    return value


def validate_jpeg(data: bytes) -> None:
    if len(data) < 4 or len(data) > MAX_JPEG_BYTES:
        raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_jpeg_size", "JPEG must be between 4 bytes and 12 MiB")
    if not data.startswith(b"\xff\xd8") or not data.endswith(b"\xff\xd9"):
        raise ApiError(HTTPStatus.UNSUPPORTED_MEDIA_TYPE, "invalid_jpeg", "Body is not a complete JPEG image")


def safe_int(value: Any, field: str, minimum: Optional[int] = None) -> int:
    try:
        result = int(value)
    except (TypeError, ValueError):
        raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_field", f"{field} must be an integer")
    if minimum is not None and result < minimum:
        raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_field", f"{field} must be >= {minimum}")
    return result


class VisitorService:
    def __init__(
        self,
        data_root: Path,
        schema_path: Path,
        cv75_capture_url: str = "",
        cv75_bearer_token: str = "",
        n1_public_base_url: str = "",
        cv75_audio_uplink_url: str = "",
        convoai_api_url: str = "http://127.0.0.1:8081",
        rtc_channel: str = "ces-vlog-live",
        cv75_rtc_uid: str = "4001",
        convoai_graph_name: str = "voice_assistant",
        conversation_timeout_seconds: int = 600,
    ) -> None:
        self.data_root = data_root.resolve()
        self.schema_path = schema_path.resolve()
        self.cv75_capture_url = cv75_capture_url.strip()
        self.cv75_bearer_token = cv75_bearer_token
        self.n1_public_base_url = n1_public_base_url.rstrip("/")
        self.cv75_audio_uplink_url = cv75_audio_uplink_url.strip()
        self.convoai_api_url = convoai_api_url.rstrip("/")
        self.rtc_channel = rtc_channel
        self.cv75_rtc_uid = cv75_rtc_uid
        self.convoai_graph_name = convoai_graph_name
        self.conversation_timeout_seconds = max(30, min(conversation_timeout_seconds, 3600))
        self.db_path = self.data_root / "db" / "ces_vlog.sqlite3"
        self._log_lock = threading.Lock()
        self._conversation_lock = threading.Lock()
        self._create_layout()
        self.master_secret = self._load_or_create_secret("service_secret", 32)
        self.device_key = self._load_or_create_secret("device_key", 32).hex()
        self._initialize_database()

    def _create_layout(self) -> None:
        old_umask = os.umask(0o077)
        try:
            for relative in ("db", "objects", "tmp/uploads", "trash", "logs", "config"):
                (self.data_root / relative).mkdir(parents=True, exist_ok=True, mode=0o700)
        finally:
            os.umask(old_umask)

    def _load_or_create_secret(self, filename: str, size: int) -> bytes:
        path = self.data_root / "config" / filename
        try:
            return path.read_bytes()
        except FileNotFoundError:
            value = secrets.token_bytes(size)
            flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL
            try:
                fd = os.open(str(path), flags, 0o600)
            except FileExistsError:
                return path.read_bytes()
            with os.fdopen(fd, "wb") as output:
                output.write(value)
                output.flush()
                os.fsync(output.fileno())
            return value

    def connect(self) -> sqlite3.Connection:
        connection = sqlite3.connect(str(self.db_path), timeout=15, isolation_level=None)
        connection.row_factory = sqlite3.Row
        connection.execute("PRAGMA foreign_keys = ON")
        connection.execute("PRAGMA busy_timeout = 15000")
        return connection

    def _initialize_database(self) -> None:
        schema = self.schema_path.read_text(encoding="utf-8")
        connection = self.connect()
        try:
            connection.executescript(schema)
            registration_columns = {
                row["name"] for row in connection.execute("PRAGMA table_info(registrations)")
            }
            if "deletion_secret_nonce" not in registration_columns:
                connection.execute(
                    "ALTER TABLE registrations ADD COLUMN deletion_secret_nonce TEXT NOT NULL DEFAULT ''"
                )
            embedding_columns = {
                row["name"] for row in connection.execute("PRAGMA table_info(embeddings)")
            }
            if "is_active" not in embedding_columns:
                connection.execute(
                    "ALTER TABLE embeddings ADD COLUMN is_active INTEGER NOT NULL DEFAULT 1"
                )
            connection.execute(
                "CREATE UNIQUE INDEX IF NOT EXISTS embedding_one_active "
                "ON embeddings(visitor_id) WHERE is_active = 1"
            )
            current = now_ms()
            for device_id, device_type, display_name in (
                ("dev_n1_655", "n1_fallback", "N1-655 capture fallback"),
                ("dev_cv75_primary", "cv75", "CV75 primary camera"),
            ):
                connection.execute(
                    "INSERT OR IGNORE INTO devices "
                    "(device_id, device_type, display_name, state, created_at_ms, updated_at_ms) "
                    "VALUES (?, ?, ?, 'active', ?, ?)",
                    (device_id, device_type, display_name, current, current),
                )
        finally:
            connection.close()
        try:
            os.chmod(self.db_path, 0o600)
        except OSError:
            pass

    def log_event(self, event: str, **fields: Any) -> None:
        record = {"ts_ms": now_ms(), "event": event, **fields}
        # Callers pass opaque IDs/status only. Names, email, tokens and paths are forbidden.
        line = json.dumps(record, separators=(",", ":"), sort_keys=True)
        log_path = self.data_root / "logs" / "visitor-service.jsonl"
        with self._log_lock:
            with log_path.open("a", encoding="utf-8") as output:
                output.write(line + "\n")

    def _deletion_token(self, registration_id: str, nonce: str) -> str:
        digest = hmac.new(
            self.master_secret,
            f"delete:{registration_id}:{nonce}".encode("utf-8"),
            hashlib.sha256,
        ).digest()
        return base64.urlsafe_b64encode(digest).rstrip(b"=").decode("ascii")

    def _verify_deletion_token(self, row: sqlite3.Row, supplied: str) -> None:
        if not supplied:
            raise ApiError(HTTPStatus.UNAUTHORIZED, "deletion_token_required", "X-Deletion-Token is required")
        expected_hash = row["deletion_secret_hash"]
        if not hmac.compare_digest(sha256_bytes(supplied.encode("utf-8")), expected_hash):
            raise ApiError(HTTPStatus.FORBIDDEN, "invalid_deletion_token", "Deletion capability is invalid")

    def create_registration(self, payload: Dict[str, Any], idempotency_key: str) -> Dict[str, Any]:
        display_name = str(payload.get("display_name", "")).strip()
        email = str(payload.get("email", "")).strip() or None
        consent = payload.get("consent")
        if not display_name or len(display_name) > 80:
            raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_display_name", "display_name is required and limited to 80 characters")
        if email and (len(email) > 254 or "@" not in email):
            raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_email", "email is optional but must be valid when supplied")
        if not isinstance(consent, dict):
            raise ApiError(HTTPStatus.BAD_REQUEST, "consent_required", "consent object is required")
        photo_allowed = consent.get("photo_allowed") is True
        vlog_allowed = consent.get("vlog_allowed") is True
        notice_version = str(consent.get("notice_version", "")).strip()
        notice_sha256 = str(consent.get("notice_sha256", "")).lower()
        if not photo_allowed or not vlog_allowed:
            raise ApiError(HTTPStatus.BAD_REQUEST, "consent_required", "Photo and Vlog consent must both be accepted")
        if not notice_version or not re.fullmatch(r"[0-9a-f]{64}", notice_sha256):
            raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_notice", "notice_version and 64-character notice_sha256 are required")

        request_hash = sha256_bytes(canonical_json(payload))
        scope = "registration:create"
        connection = self.connect()
        try:
            connection.execute("BEGIN IMMEDIATE")
            if idempotency_key:
                existing = connection.execute(
                    "SELECT * FROM idempotency_keys WHERE scope = ? AND idempotency_key = ?",
                    (scope, idempotency_key),
                ).fetchone()
                if existing:
                    if existing["request_sha256"] != request_hash:
                        raise ApiError(HTTPStatus.CONFLICT, "idempotency_conflict", "Idempotency-Key was used with a different request")
                    registration = connection.execute(
                        "SELECT * FROM registrations WHERE registration_id = ?",
                        (existing["resource_id"],),
                    ).fetchone()
                    if not registration:
                        raise ApiError(HTTPStatus.CONFLICT, "idempotency_orphan", "Stored idempotency result is unavailable")
                    response = json.loads(existing["response_json"])
                    response["deletion_token"] = self._deletion_token(
                        registration["registration_id"], registration["deletion_secret_nonce"]
                    )
                    connection.commit()
                    return response

            current = now_ms()
            registration_id = new_id("reg")
            consent_id = new_id("con")
            nonce = secrets.token_urlsafe(18)
            deletion_token = self._deletion_token(registration_id, nonce)
            connection.execute(
                "INSERT INTO registrations "
                "(registration_id, state, display_name, email, deletion_secret_nonce, "
                "deletion_secret_hash, created_at_ms, updated_at_ms) "
                "VALUES (?, 'submitted', ?, ?, ?, ?, ?, ?)",
                (
                    registration_id,
                    display_name,
                    email,
                    nonce,
                    sha256_bytes(deletion_token.encode("utf-8")),
                    current,
                    current,
                ),
            )
            connection.execute(
                "INSERT INTO consent_records "
                "(consent_id, registration_id, notice_version, notice_sha256, photo_allowed, "
                "vlog_allowed, accepted_at_ms, created_at_ms) VALUES (?, ?, ?, ?, 1, 1, ?, ?)",
                (consent_id, registration_id, notice_version, notice_sha256, current, current),
            )
            response = {
                "registration_id": registration_id,
                "state": "submitted",
                "visitor_id": None,
                "capture_required": list(CAPTURE_KINDS),
                "deletion_token": deletion_token,
                "created_at_ms": current,
            }
            if idempotency_key:
                cached = dict(response)
                cached.pop("deletion_token", None)
                connection.execute(
                    "INSERT INTO idempotency_keys "
                    "(scope, idempotency_key, request_sha256, response_status, response_json, "
                    "resource_type, resource_id, created_at_ms, expires_at_ms) "
                    "VALUES (?, ?, ?, 201, ?, 'registration', ?, ?, ?)",
                    (
                        scope,
                        idempotency_key,
                        request_hash,
                        json.dumps(cached, separators=(",", ":")),
                        registration_id,
                        current,
                        current + 24 * 60 * 60 * 1000,
                    ),
                )
            self._insert_audit(connection, "registration.created", registration_id, "browser")
            connection.commit()
        except Exception:
            connection.rollback()
            raise
        finally:
            connection.close()
        self.log_event("registration.created", registration_id=registration_id)
        return response

    def get_registration(self, registration_id: str, deletion_token: str) -> Dict[str, Any]:
        validate_identifier(registration_id, "reg")
        connection = self.connect()
        try:
            registration = connection.execute(
                "SELECT * FROM registrations WHERE registration_id = ?",
                (registration_id,),
            ).fetchone()
            if not registration:
                raise ApiError(HTTPStatus.NOT_FOUND, "registration_not_found", "Registration was not found")
            self._verify_deletion_token(registration, deletion_token)
            visitor = connection.execute(
                "SELECT visitor_id, state, created_at_ms, updated_at_ms FROM visitors WHERE registration_id = ?",
                (registration_id,),
            ).fetchone()
            captures = connection.execute(
                "SELECT c.capture_id, c.capture_kind, c.revision, c.state, c.captured_at_ms, "
                "c.failure_code, m.object_id, m.byte_size, m.sha256 "
                "FROM capture_requests c LEFT JOIN media_objects m ON m.object_id = c.media_object_id "
                "WHERE c.registration_id = ? AND c.is_active = 1 ORDER BY c.capture_kind",
                (registration_id,),
            ).fetchall()
            return {
                "registration_id": registration["registration_id"],
                "state": registration["state"],
                "display_name": registration["display_name"],
                "email": registration["email"],
                "failure_code": registration["failure_code"],
                "failure_detail": registration["failure_detail"],
                "created_at_ms": registration["created_at_ms"],
                "updated_at_ms": registration["updated_at_ms"],
                "visitor": dict(visitor) if visitor else None,
                "captures": [self._capture_dict(row) for row in captures],
            }
        finally:
            connection.close()

    def request_captures(
        self, registration_id: str, payload: Dict[str, Any], deletion_token: str
    ) -> Dict[str, Any]:
        validate_identifier(registration_id, "reg")
        raw_types = payload.get("capture_types")
        if not isinstance(raw_types, list) or not raw_types:
            raise ApiError(HTTPStatus.BAD_REQUEST, "capture_types_required", "capture_types must be a non-empty array")
        capture_types: List[str] = []
        for value in raw_types:
            normalized = str(value).strip()
            if normalized not in CAPTURE_KINDS:
                raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_capture_type", "Only full_body and portrait are supported")
            if normalized not in capture_types:
                capture_types.append(normalized)

        connection = self.connect()
        created: List[Dict[str, Any]] = []
        try:
            connection.execute("BEGIN IMMEDIATE")
            registration = connection.execute(
                "SELECT * FROM registrations WHERE registration_id = ?", (registration_id,)
            ).fetchone()
            if not registration:
                raise ApiError(HTTPStatus.NOT_FOUND, "registration_not_found", "Registration was not found")
            self._verify_deletion_token(registration, deletion_token)
            if registration["state"] in ("deleting", "deleted"):
                raise ApiError(HTTPStatus.CONFLICT, "registration_deleting", "Registration is being deleted")
            current = now_ms()
            device_id = "dev_cv75_primary" if self.cv75_capture_url else "dev_n1_655"
            for capture_kind in capture_types:
                active = connection.execute(
                    "SELECT * FROM capture_requests WHERE registration_id = ? "
                    "AND capture_kind = ? AND is_active = 1",
                    (registration_id, capture_kind),
                ).fetchone()
                revision = 1
                if active:
                    revision = active["revision"] + 1
                    connection.execute(
                        "UPDATE capture_requests SET is_active = 0, state = 'superseded', updated_at_ms = ? "
                        "WHERE capture_id = ?",
                        (current, active["capture_id"]),
                    )
                    if active["media_object_id"]:
                        connection.execute(
                            "UPDATE media_objects SET state = 'superseded', updated_at_ms = ? WHERE object_id = ?",
                            (current, active["media_object_id"]),
                        )
                capture_id = new_id("cap")
                connection.execute(
                    "INSERT INTO capture_requests "
                    "(capture_id, registration_id, device_id, capture_kind, revision, is_active, "
                    "state, created_at_ms, updated_at_ms) "
                    "VALUES (?, ?, ?, ?, ?, 1, 'requested', ?, ?)",
                    (capture_id, registration_id, device_id, capture_kind, revision, current, current),
                )
                created.append(
                    {
                        "capture_id": capture_id,
                        "capture_kind": capture_kind,
                        "revision": revision,
                        "state": "requested",
                        "upload_url": f"/api/captures/{capture_id}/image",
                    }
                )
            connection.execute(
                "UPDATE registrations SET state = 'capture_pending', row_version = row_version + 1, "
                "updated_at_ms = ? WHERE registration_id = ?",
                (current, registration_id),
            )
            self._insert_audit(connection, "capture.requested", registration_id, "browser")
            connection.commit()
        except Exception:
            connection.rollback()
            raise
        finally:
            connection.close()

        cv75 = self._notify_cv75(
            registration_id, registration["display_name"], created
        )
        self.log_event("capture.requested", registration_id=registration_id, count=len(created), cv75=cv75["state"])
        return {"registration_id": registration_id, "state": "capture_pending", "captures": created, "cv75": cv75}

    def _notify_cv75(
        self,
        registration_id: str,
        display_name: str,
        captures: Sequence[Dict[str, Any]],
    ) -> Dict[str, Any]:
        if not self.cv75_capture_url:
            return {"state": "browser_simulation", "detail": "Browser uploads the current RTC frame"}
        if not self.cv75_bearer_token or not self.n1_public_base_url:
            return {
                "state": "misconfigured",
                "detail": "CV75_BEARER_TOKEN and N1_PUBLIC_BASE_URL are required",
            }
        request_id = new_id("req")
        body = canonical_json(
            {
                "schema_version": 1,
                "request_id": request_id,
                "registration_id": registration_id,
                "label": {"display_name": display_name},
                "captures": [
                    {"capture_id": item["capture_id"], "capture_kind": item["capture_kind"]}
                    for item in captures
                ],
                "upload": {"url": f"{self.n1_public_base_url}/api/v1/visitors"},
            }
        )
        headers = {
            "Content-Type": "application/json",
            "Idempotency-Key": request_id,
            "Authorization": f"Bearer {self.cv75_bearer_token}",
        }
        request = urllib.request.Request(self.cv75_capture_url, data=body, headers=headers, method="POST")
        try:
            with urllib.request.urlopen(request, timeout=3) as response:
                if response.status != HTTPStatus.ACCEPTED:
                    self.log_event(
                        "cv75.capture_notify_failed",
                        registration_id=registration_id,
                        error_type="UnexpectedHttpStatus",
                        http_status=response.status,
                    )
                    return {
                        "state": "unavailable",
                        "detail": f"CV75 returned HTTP {response.status}; expected 202",
                    }
                return {
                    "state": "accepted",
                    "request_id": request_id,
                    "http_status": response.status,
                }
        except (urllib.error.URLError, TimeoutError) as error:
            self.log_event("cv75.capture_notify_failed", registration_id=registration_id, error_type=type(error).__name__)
            return {"state": "unavailable", "detail": "CV75 capture command was not accepted"}

    def _request_control_json(
        self,
        method: str,
        url: str,
        payload: Dict[str, Any],
        headers: Optional[Dict[str, str]] = None,
        expected_statuses: Sequence[int] = (HTTPStatus.OK,),
        timeout: int = 15,
    ) -> Dict[str, Any]:
        request_headers = {"Content-Type": "application/json", **(headers or {})}
        request = urllib.request.Request(
            url,
            data=canonical_json(payload),
            headers=request_headers,
            method=method,
        )
        try:
            with urllib.request.urlopen(request, timeout=timeout) as response:
                raw = response.read(MAX_JSON_BYTES)
                if response.status not in expected_statuses:
                    raise ControlPlaneError(f"unexpected_http_{response.status}")
        except urllib.error.HTTPError as error:
            raise ControlPlaneError(f"http_{error.code}") from error
        except (urllib.error.URLError, TimeoutError) as error:
            raise ControlPlaneError(type(error).__name__) from error
        if not raw:
            return {}
        try:
            value = json.loads(raw)
        except (UnicodeDecodeError, json.JSONDecodeError) as error:
            raise ControlPlaneError("invalid_json_response") from error
        if not isinstance(value, dict):
            raise ControlPlaneError("invalid_json_response")
        if "code" in value and str(value["code"]) != "0":
            raise ControlPlaneError("upstream_rejected")
        return value

    @staticmethod
    def _agent_id(response: Dict[str, Any]) -> Optional[str]:
        nested = response.get("data") if isinstance(response.get("data"), dict) else {}
        for container in (nested, response):
            for key in ("agent_id", "agentId", "agent_id_string", "worker_id"):
                value = container.get(key)
                if isinstance(value, (str, int)) and str(value):
                    return str(value)[:160]
        return None

    @staticmethod
    def _conversation_dict(row: sqlite3.Row) -> Dict[str, Any]:
        return {
            "conversation_id": row["conversation_id"],
            "registration_id": row["registration_id"],
            "state": row["state"],
            "rtc_channel": row["rtc_channel"],
            "cv75_rtc_uid": row["cv75_rtc_uid"],
            "agent_request_id": row["agent_request_id"],
            "agent_id": row["agent_id"],
            "audio_uplink_enabled": bool(row["audio_uplink_enabled"]),
            "started_at_ms": row["started_at_ms"],
            "expires_at_ms": row["expires_at_ms"],
            "stopped_at_ms": row["stopped_at_ms"],
            "failure_code": row["failure_code"],
        }

    def _set_cv75_audio_uplink(
        self, conversation_id: str, enabled: bool, expires_at_ms: int
    ) -> None:
        if not self.cv75_audio_uplink_url or not self.cv75_bearer_token:
            raise ControlPlaneError("cv75_audio_control_not_configured")
        self._request_control_json(
            "PUT",
            self.cv75_audio_uplink_url,
            {
                "schema_version": 1,
                "conversation_id": conversation_id,
                "enabled": enabled,
                "expires_at_ms": expires_at_ms if enabled else 0,
            },
            {"Authorization": f"Bearer {self.cv75_bearer_token}"},
            (HTTPStatus.OK, HTTPStatus.NO_CONTENT),
            timeout=3,
        )

    def _stop_convoai_agent(self, agent_request_id: str) -> None:
        if not self.convoai_api_url:
            raise ControlPlaneError("convoai_not_configured")
        self._request_control_json(
            "POST",
            f"{self.convoai_api_url}/stop",
            {
                "request_id": f"{agent_request_id}-stop",
                "channel_name": self.rtc_channel,
            },
            expected_statuses=(HTTPStatus.OK,),
        )

    def get_conversation(self, registration_id: str, deletion_token: str) -> Dict[str, Any]:
        connection = self.connect()
        try:
            registration = connection.execute(
                "SELECT * FROM registrations WHERE registration_id = ?", (registration_id,)
            ).fetchone()
            if not registration:
                raise ApiError(HTTPStatus.NOT_FOUND, "registration_not_found", "Registration was not found")
            self._verify_deletion_token(registration, deletion_token)
            row = connection.execute(
                "SELECT * FROM conversation_sessions WHERE registration_id = ? "
                "ORDER BY started_at_ms DESC LIMIT 1",
                (registration_id,),
            ).fetchone()
            if not row:
                return {
                    "registration_id": registration_id,
                    "state": "idle",
                    "audio_uplink_enabled": False,
                }
            return self._conversation_dict(row)
        finally:
            connection.close()

    def start_conversation(self, registration_id: str, deletion_token: str) -> Dict[str, Any]:
        with self._conversation_lock:
            connection = self.connect()
            try:
                registration = connection.execute(
                    "SELECT * FROM registrations WHERE registration_id = ?", (registration_id,)
                ).fetchone()
                if not registration:
                    raise ApiError(HTTPStatus.NOT_FOUND, "registration_not_found", "Registration was not found")
                self._verify_deletion_token(registration, deletion_token)
                if registration["state"] in ("deleting", "deleted"):
                    raise ApiError(HTTPStatus.CONFLICT, "registration_unavailable", "Registration is being deleted")
                existing = connection.execute(
                    "SELECT * FROM conversation_sessions WHERE registration_id = ? "
                    "AND state IN ('starting', 'active', 'stopping') ORDER BY started_at_ms DESC LIMIT 1",
                    (registration_id,),
                ).fetchone()
                if existing:
                    return self._conversation_dict(existing)

                current = now_ms()
                conversation_id = new_id("conv")
                agent_request_id = new_id("req")
                expires_at_ms = current + self.conversation_timeout_seconds * 1000
                connection.execute(
                    "INSERT INTO conversation_sessions "
                    "(conversation_id, registration_id, rtc_channel, cv75_rtc_uid, graph_name, "
                    "agent_request_id, state, audio_uplink_enabled, started_at_ms, expires_at_ms, "
                    "created_at_ms, updated_at_ms) VALUES (?, ?, ?, ?, ?, ?, 'starting', 0, ?, ?, ?, ?)",
                    (
                        conversation_id,
                        registration_id,
                        self.rtc_channel,
                        self.cv75_rtc_uid,
                        self.convoai_graph_name,
                        agent_request_id,
                        current,
                        expires_at_ms,
                        current,
                        current,
                    ),
                )
            finally:
                connection.close()

            agent_started = False
            agent_id: Optional[str] = None
            try:
                if not self.convoai_api_url:
                    raise ControlPlaneError("convoai_not_configured")
                try:
                    cv75_rtc_uid = safe_int(self.cv75_rtc_uid, "cv75_rtc_uid", 1)
                except ApiError as error:
                    raise ControlPlaneError("invalid_cv75_rtc_uid") from error
                response = self._request_control_json(
                    "POST",
                    f"{self.convoai_api_url}/start",
                    {
                        "request_id": agent_request_id,
                        "channel_name": self.rtc_channel,
                        "user_uid": cv75_rtc_uid,
                        "graph_name": self.convoai_graph_name,
                        "timeout": self.conversation_timeout_seconds + 60,
                    },
                    expected_statuses=(HTTPStatus.OK,),
                )
                agent_started = True
                agent_id = self._agent_id(response)
                self._set_cv75_audio_uplink(conversation_id, True, expires_at_ms)
            except ControlPlaneError as error:
                if agent_started:
                    try:
                        self._stop_convoai_agent(agent_request_id)
                    except ControlPlaneError:
                        pass
                try:
                    self._set_cv75_audio_uplink(conversation_id, False, 0)
                except ControlPlaneError:
                    pass
                connection = self.connect()
                try:
                    connection.execute(
                        "UPDATE conversation_sessions SET state = 'failed', audio_uplink_enabled = 0, "
                        "failure_code = ?, failure_detail = ?, updated_at_ms = ? WHERE conversation_id = ?",
                        ("conversation_start_failed", error.code, now_ms(), conversation_id),
                    )
                finally:
                    connection.close()
                self.log_event(
                    "conversation.start_failed",
                    conversation_id=conversation_id,
                    registration_id=registration_id,
                    error_code=error.code,
                )
                raise ApiError(HTTPStatus.BAD_GATEWAY, "conversation_start_failed", "Unable to start conversation")

            connection = self.connect()
            try:
                current = now_ms()
                connection.execute(
                    "UPDATE conversation_sessions SET state = 'active', audio_uplink_enabled = 1, "
                    "agent_id = ?, updated_at_ms = ? WHERE conversation_id = ?",
                    (agent_id, current, conversation_id),
                )
                row = connection.execute(
                    "SELECT * FROM conversation_sessions WHERE conversation_id = ?", (conversation_id,)
                ).fetchone()
            finally:
                connection.close()
            self.log_event(
                "conversation.started",
                conversation_id=conversation_id,
                registration_id=registration_id,
                agent_request_id=agent_request_id,
                agent_id=agent_id or "unreported",
            )
            return self._conversation_dict(row)

    def stop_conversation(self, registration_id: str, deletion_token: str) -> Dict[str, Any]:
        with self._conversation_lock:
            connection = self.connect()
            try:
                registration = connection.execute(
                    "SELECT * FROM registrations WHERE registration_id = ?", (registration_id,)
                ).fetchone()
                if not registration:
                    raise ApiError(HTTPStatus.NOT_FOUND, "registration_not_found", "Registration was not found")
                self._verify_deletion_token(registration, deletion_token)
                row = connection.execute(
                    "SELECT * FROM conversation_sessions WHERE registration_id = ? "
                    "ORDER BY started_at_ms DESC LIMIT 1",
                    (registration_id,),
                ).fetchone()
                if not row:
                    return {
                        "registration_id": registration_id,
                        "state": "idle",
                        "audio_uplink_enabled": False,
                    }
                if row["state"] == "stopped":
                    return self._conversation_dict(row)
                # A failed start has already attempted both rollback actions.
                # A failed stop remains retryable so a temporary CV75 control
                # outage cannot leave buffered speaker PCM playing forever.
                if row["state"] == "failed" and row["failure_code"] != "conversation_stop_failed":
                    return self._conversation_dict(row)
                connection.execute(
                    "UPDATE conversation_sessions SET state = 'stopping', updated_at_ms = ? "
                    "WHERE conversation_id = ?",
                    (now_ms(), row["conversation_id"]),
                )
            finally:
                connection.close()

            errors: List[str] = []
            cv75_gate_closed = False
            try:
                self._set_cv75_audio_uplink(row["conversation_id"], False, 0)
                cv75_gate_closed = True
            except ControlPlaneError as error:
                errors.append(f"cv75:{error.code}")
            try:
                self._stop_convoai_agent(row["agent_request_id"])
            except ControlPlaneError as error:
                errors.append(f"convoai:{error.code}")

            connection = self.connect()
            try:
                current = now_ms()
                final_state = "failed" if errors else "stopped"
                connection.execute(
                    "UPDATE conversation_sessions SET state = ?, audio_uplink_enabled = ?, "
                    "stopped_at_ms = ?, failure_code = ?, failure_detail = ?, updated_at_ms = ? "
                    "WHERE conversation_id = ?",
                    (
                        final_state,
                        0 if cv75_gate_closed else row["audio_uplink_enabled"],
                        current,
                        "conversation_stop_failed" if errors else None,
                        ",".join(errors) if errors else None,
                        current,
                        row["conversation_id"],
                    ),
                )
                result = connection.execute(
                    "SELECT * FROM conversation_sessions WHERE conversation_id = ?",
                    (row["conversation_id"],),
                ).fetchone()
            finally:
                connection.close()
            self.log_event(
                "conversation.stopped" if not errors else "conversation.stop_failed",
                conversation_id=row["conversation_id"],
                registration_id=registration_id,
                error_code="none" if not errors else "conversation_stop_failed",
            )
            if errors:
                raise ApiError(HTTPStatus.BAD_GATEWAY, "conversation_stop_failed", "Conversation stopped with control errors")
            return self._conversation_dict(result)

    def store_capture_images(
        self,
        items: Sequence[Tuple[str, bytes, Optional[int]]],
        deletion_token: str = "",
        device_key: str = "",
        actor: str = "browser",
    ) -> Dict[str, Any]:
        if not items:
            raise ApiError(HTTPStatus.BAD_REQUEST, "images_required", "At least one capture image is required")
        if actor == "cv75" and not hmac.compare_digest(device_key, self.device_key):
            raise ApiError(HTTPStatus.FORBIDDEN, "invalid_device_key", "X-Device-Key is invalid")

        prepared: List[Dict[str, Any]] = []
        for capture_id, data, captured_at in items:
            validate_identifier(capture_id, "cap")
            validate_jpeg(data)
            prepared.append(
                {
                    "capture_id": capture_id,
                    "data": data,
                    "sha256": sha256_bytes(data),
                    "captured_at_ms": captured_at or now_ms(),
                }
            )

        connection = self.connect()
        moved_paths: List[Path] = []
        staged_paths: List[Path] = []
        try:
            connection.execute("BEGIN IMMEDIATE")
            captures: List[sqlite3.Row] = []
            registration: Optional[sqlite3.Row] = None
            for prepared_item in prepared:
                row = connection.execute(
                    "SELECT c.*, r.deletion_secret_hash, r.deletion_secret_nonce, r.state AS registration_state "
                    "FROM capture_requests c JOIN registrations r ON r.registration_id = c.registration_id "
                    "WHERE c.capture_id = ?",
                    (prepared_item["capture_id"],),
                ).fetchone()
                if not row or not row["is_active"]:
                    raise ApiError(HTTPStatus.NOT_FOUND, "capture_not_found", "Active capture request was not found")
                if registration is None:
                    registration = row
                elif row["registration_id"] != registration["registration_id"]:
                    raise ApiError(HTTPStatus.BAD_REQUEST, "mixed_registration", "All captures must belong to one registration")
                if actor == "browser":
                    self._verify_deletion_token(row, deletion_token)
                if row["state"] == "stored":
                    media = connection.execute(
                        "SELECT * FROM media_objects WHERE object_id = ?", (row["media_object_id"],)
                    ).fetchone()
                    if media and media["sha256"] == prepared_item["sha256"]:
                        captures.append(row)
                        continue
                    raise ApiError(HTTPStatus.CONFLICT, "capture_already_stored", "Capture already contains a different image")
                captures.append(row)
            assert registration is not None
            if registration["registration_state"] in ("deleting", "deleted"):
                raise ApiError(HTTPStatus.CONFLICT, "registration_deleting", "Registration is being deleted")

            current = now_ms()
            visitor = connection.execute(
                "SELECT * FROM visitors WHERE registration_id = ?", (registration["registration_id"],)
            ).fetchone()
            if visitor:
                visitor_id = visitor["visitor_id"]
            else:
                visitor_id = new_id("vis")
                connection.execute(
                    "INSERT INTO visitors "
                    "(visitor_id, registration_id, state, source_device_id, created_at_ms, updated_at_ms) "
                    "VALUES (?, ?, 'pending_index', ?, ?, ?)",
                    (
                        visitor_id,
                        registration["registration_id"],
                        captures[0]["device_id"],
                        current,
                        current,
                    ),
                )

            results: List[Dict[str, Any]] = []
            for prepared_item, capture in zip(prepared, captures):
                if capture["state"] == "stored":
                    media = connection.execute(
                        "SELECT * FROM media_objects WHERE object_id = ?", (capture["media_object_id"],)
                    ).fetchone()
                    results.append(self._stored_capture_result(capture, media, visitor_id))
                    continue
                object_id = new_id("obj")
                relative_path = (
                    f"objects/{visitor_id}/captures/{capture['capture_kind']}/{capture['capture_id']}.jpg"
                )
                final_path = self._resolve_data_path(relative_path)
                final_path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
                staged = self.data_root / "tmp" / "uploads" / f"{new_id('upload')}.part"
                self._write_staged(staged, prepared_item["data"])
                staged_paths.append(staged)
                os.replace(staged, final_path)
                moved_paths.append(final_path)
                connection.execute(
                    "INSERT INTO media_objects "
                    "(object_id, visitor_id, object_kind, relative_path, mime_type, byte_size, "
                    "sha256, state, created_at_ms, updated_at_ms) "
                    "VALUES (?, ?, ?, ?, 'image/jpeg', ?, ?, 'active', ?, ?)",
                    (
                        object_id,
                        visitor_id,
                        f"{capture['capture_kind']}_jpeg",
                        relative_path,
                        len(prepared_item["data"]),
                        prepared_item["sha256"],
                        current,
                        current,
                    ),
                )
                connection.execute(
                    "UPDATE capture_requests SET visitor_id = ?, state = 'stored', media_object_id = ?, "
                    "captured_at_ms = ?, received_at_ms = ?, updated_at_ms = ? WHERE capture_id = ?",
                    (
                        visitor_id,
                        object_id,
                        prepared_item["captured_at_ms"],
                        current,
                        current,
                        capture["capture_id"],
                    ),
                )
                result_capture = dict(capture)
                result_capture["state"] = "stored"
                result_capture["media_object_id"] = object_id
                media = {
                    "object_id": object_id,
                    "byte_size": len(prepared_item["data"]),
                    "sha256": prepared_item["sha256"],
                }
                results.append(self._stored_capture_result(result_capture, media, visitor_id))

            stored_kinds = connection.execute(
                "SELECT COUNT(DISTINCT capture_kind) AS count FROM capture_requests "
                "WHERE registration_id = ? AND is_active = 1 AND state = 'stored'",
                (registration["registration_id"],),
            ).fetchone()["count"]
            ready = stored_kinds == len(CAPTURE_KINDS)
            registration_state = "ready" if ready else "capture_pending"
            visitor_state = "ready" if ready else "pending_index"
            connection.execute(
                "UPDATE registrations SET state = ?, row_version = row_version + 1, updated_at_ms = ? "
                "WHERE registration_id = ?",
                (registration_state, current, registration["registration_id"]),
            )
            connection.execute(
                "UPDATE visitors SET state = ?, row_version = row_version + 1, updated_at_ms = ? "
                "WHERE visitor_id = ?",
                (visitor_state, current, visitor_id),
            )
            self._insert_audit(connection, "capture.stored", registration["registration_id"], actor)
            connection.commit()
        except Exception:
            connection.rollback()
            for path in moved_paths:
                try:
                    path.unlink()
                except FileNotFoundError:
                    pass
            raise
        finally:
            connection.close()
            for path in staged_paths:
                try:
                    path.unlink()
                except FileNotFoundError:
                    pass

        self.log_event(
            "capture.stored",
            registration_id=registration["registration_id"],
            visitor_id=visitor_id,
            count=len(results),
            actor=actor,
        )
        return {
            "registration_id": registration["registration_id"],
            "visitor_id": visitor_id,
            "state": registration_state,
            "captures": results,
        }

    def parse_cv75_multipart(self, content_type: str, body: bytes, device_key: str) -> Dict[str, Any]:
        if not hmac.compare_digest(device_key, self.device_key):
            raise ApiError(HTTPStatus.FORBIDDEN, "invalid_device_key", "X-Device-Key is invalid")
        message = BytesParser(policy=email_policy).parsebytes(
            b"Content-Type: " + content_type.encode("ascii", "strict") + b"\r\nMIME-Version: 1.0\r\n\r\n" + body
        )
        if not message.is_multipart():
            raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_multipart", "multipart/form-data is required")
        fields: Dict[str, bytes] = {}
        for part in message.iter_parts():
            name = part.get_param("name", header="content-disposition")
            if name:
                fields[name] = part.get_payload(decode=True) or b""
        try:
            metadata = json.loads(fields["metadata"].decode("utf-8"))
        except (KeyError, UnicodeDecodeError, json.JSONDecodeError):
            raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_metadata", "metadata JSON part is required")
        items: List[Tuple[str, bytes, Optional[int]]] = []
        for kind in CAPTURE_KINDS:
            image = fields.get(kind) or fields.get(f"{kind}.jpg")
            capture_id = metadata.get("captures", {}).get(kind)
            if image is not None and capture_id:
                items.append((str(capture_id), image, metadata.get("captured_at_ms")))
        if not items:
            raise ApiError(HTTPStatus.BAD_REQUEST, "images_required", "No capture images matched metadata.captures")
        return self.store_capture_images(items, device_key=device_key, actor="cv75")

    def store_artifact(
        self,
        visitor_id: str,
        kind: str,
        data: bytes,
        metadata: Dict[str, Any],
        device_key: str,
    ) -> Dict[str, Any]:
        validate_identifier(visitor_id, "vis")
        if not hmac.compare_digest(device_key, self.device_key):
            raise ApiError(HTTPStatus.FORBIDDEN, "invalid_device_key", "X-Device-Key is invalid")
        if kind not in ARTIFACT_KINDS:
            raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_artifact_kind", "Unsupported artifact kind")
        if not data or len(data) > MAX_ARTIFACT_BYTES:
            raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_artifact_size", "Artifact is empty or too large")
        default_mime, folder, extension = ARTIFACT_KINDS[kind]
        object_id = new_id("obj")
        artifact_id = new_id({"embedding": "emb", "clip": "clip", "vlog_timeline": "vlog", "vlog_final": "vlog"}.get(kind, "trk"))
        filename = f"{artifact_id}{extension}"
        relative_path = f"objects/{visitor_id}/{folder}/{filename}"
        final_path = self._resolve_data_path(relative_path)
        staged = self.data_root / "tmp" / "uploads" / f"{new_id('upload')}.part"
        self._write_staged(staged, data)
        final_path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)

        connection = self.connect()
        moved = False
        try:
            connection.execute("BEGIN IMMEDIATE")
            visitor = connection.execute("SELECT * FROM visitors WHERE visitor_id = ?", (visitor_id,)).fetchone()
            if not visitor:
                raise ApiError(HTTPStatus.NOT_FOUND, "visitor_not_found", "Visitor was not found")
            current = now_ms()
            if kind in ("vlog_timeline", "vlog_final"):
                previous = connection.execute(
                    "SELECT object_id, relative_path FROM media_objects WHERE visitor_id = ? "
                    "AND object_kind = ? AND state = 'active'",
                    (visitor_id, kind),
                ).fetchall()
                for row in previous:
                    connection.execute(
                        "UPDATE media_objects SET state = 'superseded', updated_at_ms = ? WHERE object_id = ?",
                        (current, row["object_id"]),
                    )
            os.replace(staged, final_path)
            moved = True
            connection.execute(
                "INSERT INTO media_objects "
                "(object_id, visitor_id, object_kind, relative_path, mime_type, byte_size, sha256, "
                "state, created_at_ms, updated_at_ms) VALUES (?, ?, ?, ?, ?, ?, ?, 'active', ?, ?)",
                (
                    object_id,
                    visitor_id,
                    kind,
                    relative_path,
                    str(metadata.get("mime_type") or default_mime),
                    len(data),
                    sha256_bytes(data),
                    current,
                    current,
                ),
            )
            if kind == "embedding":
                source_capture_id = str(metadata.get("source_capture_id", ""))
                validate_identifier(source_capture_id, "cap")
                dimension = safe_int(metadata.get("vector_dimension"), "vector_dimension", 1)
                connection.execute(
                    "UPDATE embeddings SET is_active = 0, state = 'superseded', updated_at_ms = ? "
                    "WHERE visitor_id = ? AND is_active = 1",
                    (current, visitor_id),
                )
                connection.execute(
                    "INSERT INTO embeddings "
                    "(embedding_id, visitor_id, source_capture_id, media_object_id, model_name, "
                    "model_version, vector_dimension, is_active, state, quality_score, created_at_ms, updated_at_ms) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, 1, 'ready', ?, ?, ?)",
                    (
                        artifact_id,
                        visitor_id,
                        source_capture_id,
                        object_id,
                        str(metadata.get("model_name", "unknown")),
                        str(metadata.get("model_version", "unknown")),
                        dimension,
                        metadata.get("quality_score"),
                        current,
                        current,
                    ),
                )
            elif kind == "clip":
                started = safe_int(metadata.get("started_at_ms"), "started_at_ms", 0)
                ended = safe_int(metadata.get("ended_at_ms"), "ended_at_ms", started)
                connection.execute(
                    "INSERT INTO clips "
                    "(clip_id, visitor_id, media_object_id, source_recording_ref, started_at_ms, "
                    "ended_at_ms, duration_ms, score, state, created_at_ms, updated_at_ms) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, 'candidate', ?, ?)",
                    (
                        artifact_id,
                        visitor_id,
                        object_id,
                        metadata.get("source_recording_ref"),
                        started,
                        ended,
                        ended - started,
                        metadata.get("score"),
                        current,
                        current,
                    ),
                )
            elif kind in ("vlog_timeline", "vlog_final"):
                vlog = connection.execute(
                    "SELECT * FROM vlogs WHERE visitor_id = ? AND state != 'superseded' "
                    "ORDER BY created_at_ms DESC LIMIT 1",
                    (visitor_id,),
                ).fetchone()
                if not vlog:
                    vlog_id = artifact_id
                    connection.execute(
                        "INSERT INTO vlogs "
                        "(vlog_id, visitor_id, state, target_duration_ms, created_at_ms, updated_at_ms) "
                        "VALUES (?, ?, 'rendering', ?, ?, ?)",
                        (vlog_id, visitor_id, safe_int(metadata.get("target_duration_ms", 30000), "target_duration_ms", 1), current, current),
                    )
                else:
                    vlog_id = vlog["vlog_id"]
                column = "timeline_object_id" if kind == "vlog_timeline" else "final_object_id"
                state = "ready" if kind == "vlog_final" else "rendering"
                connection.execute(
                    f"UPDATE vlogs SET {column} = ?, state = ?, actual_duration_ms = COALESCE(?, actual_duration_ms), "
                    "updated_at_ms = ? WHERE vlog_id = ?",
                    (object_id, state, metadata.get("actual_duration_ms"), current, vlog_id),
                )
                if kind == "vlog_final":
                    connection.execute(
                        "UPDATE visitors SET state = 'complete', updated_at_ms = ? WHERE visitor_id = ?",
                        (current, visitor_id),
                    )
            self._insert_audit(connection, "artifact.stored", visitor_id, "n1_service")
            connection.commit()
        except Exception:
            connection.rollback()
            if moved:
                try:
                    final_path.unlink()
                except FileNotFoundError:
                    pass
            raise
        finally:
            connection.close()
            try:
                staged.unlink()
            except FileNotFoundError:
                pass
        self.log_event("artifact.stored", visitor_id=visitor_id, kind=kind, object_id=object_id)
        return {
            "visitor_id": visitor_id,
            "object_id": object_id,
            "artifact_id": artifact_id,
            "kind": kind,
            "byte_size": len(data),
            "sha256": sha256_bytes(data),
        }

    def add_tracking_events(self, visitor_id: str, payload: Dict[str, Any], device_key: str) -> Dict[str, Any]:
        validate_identifier(visitor_id, "vis")
        if not hmac.compare_digest(device_key, self.device_key):
            raise ApiError(HTTPStatus.FORBIDDEN, "invalid_device_key", "X-Device-Key is invalid")
        events = payload.get("events")
        if not isinstance(events, list) or not events or len(events) > 1000:
            raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_events", "events must contain 1 to 1000 items")
        connection = self.connect()
        event_ids: List[str] = []
        try:
            connection.execute("BEGIN IMMEDIATE")
            if not connection.execute("SELECT 1 FROM visitors WHERE visitor_id = ?", (visitor_id,)).fetchone():
                raise ApiError(HTTPStatus.NOT_FOUND, "visitor_not_found", "Visitor was not found")
            current = now_ms()
            for event in events:
                if not isinstance(event, dict):
                    raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_event", "Each tracking event must be an object")
                started = safe_int(event.get("started_at_ms"), "started_at_ms", 0)
                ended = safe_int(event.get("ended_at_ms"), "ended_at_ms", started)
                confidence = float(event.get("confidence", 0))
                event_id = new_id("trk")
                connection.execute(
                    "INSERT INTO tracking_events "
                    "(tracking_event_id, visitor_id, camera_device_id, source_recording_ref, "
                    "started_at_ms, ended_at_ms, confidence, bbox_json, semantic_tags_json, created_at_ms) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                    (
                        event_id,
                        visitor_id,
                        str(event.get("camera_device_id", "dev_cv75_primary")),
                        event.get("source_recording_ref"),
                        started,
                        ended,
                        confidence,
                        json.dumps(event.get("bbox"), separators=(",", ":")) if event.get("bbox") is not None else None,
                        json.dumps(event.get("semantic_tags"), separators=(",", ":")) if event.get("semantic_tags") is not None else None,
                        current,
                    ),
                )
                event_ids.append(event_id)
            connection.execute(
                "UPDATE visitors SET state = 'tracking', updated_at_ms = ? WHERE visitor_id = ?",
                (current, visitor_id),
            )
            self._insert_audit(connection, "tracking.stored", visitor_id, "n1_service")
            connection.commit()
        except Exception:
            connection.rollback()
            raise
        finally:
            connection.close()
        return {"visitor_id": visitor_id, "stored": len(event_ids), "tracking_event_ids": event_ids}

    def get_vlog(self, visitor_id: str, deletion_token: str) -> Dict[str, Any]:
        validate_identifier(visitor_id, "vis")
        connection = self.connect()
        try:
            row = connection.execute(
                "SELECT v.*, r.registration_id, r.display_name, r.deletion_secret_hash, "
                "r.deletion_secret_nonce FROM visitors v JOIN registrations r "
                "ON r.registration_id = v.registration_id WHERE v.visitor_id = ?",
                (visitor_id,),
            ).fetchone()
            if not row:
                raise ApiError(HTTPStatus.NOT_FOUND, "visitor_not_found", "Visitor was not found")
            self._verify_deletion_token(row, deletion_token)
            vlog = connection.execute(
                "SELECT * FROM vlogs WHERE visitor_id = ? AND state != 'superseded' "
                "ORDER BY created_at_ms DESC LIMIT 1",
                (visitor_id,),
            ).fetchone()
            objects = connection.execute(
                "SELECT object_id, object_kind, mime_type, byte_size, sha256, state, created_at_ms "
                "FROM media_objects WHERE visitor_id = ? AND state = 'active' ORDER BY created_at_ms",
                (visitor_id,),
            ).fetchall()
            clips = connection.execute(
                "SELECT clip_id, started_at_ms, ended_at_ms, duration_ms, score, state, media_object_id "
                "FROM clips WHERE visitor_id = ? ORDER BY started_at_ms",
                (visitor_id,),
            ).fetchall()
            result_objects = []
            for item in objects:
                value = dict(item)
                value["url"] = f"/api/objects/{item['object_id']}"
                result_objects.append(value)
            return {
                "visitor_id": visitor_id,
                "registration_id": row["registration_id"],
                "display_name": row["display_name"],
                "state": row["state"],
                "vlog": dict(vlog) if vlog else {"state": "pending"},
                "clips": [dict(item) for item in clips],
                "objects": result_objects,
            }
        finally:
            connection.close()

    def open_object(self, object_id: str, deletion_token: str) -> Tuple[sqlite3.Row, Path]:
        validate_identifier(object_id, "obj")
        connection = self.connect()
        try:
            row = connection.execute(
                "SELECT m.*, r.deletion_secret_hash, r.deletion_secret_nonce "
                "FROM media_objects m JOIN visitors v ON v.visitor_id = m.visitor_id "
                "JOIN registrations r ON r.registration_id = v.registration_id "
                "WHERE m.object_id = ? AND m.state = 'active'",
                (object_id,),
            ).fetchone()
            if not row:
                raise ApiError(HTTPStatus.NOT_FOUND, "object_not_found", "Media object was not found")
            self._verify_deletion_token(row, deletion_token)
            path = self._resolve_data_path(row["relative_path"])
            if not path.is_file():
                raise ApiError(HTTPStatus.NOT_FOUND, "object_missing", "Media object file is missing")
            return row, path
        finally:
            connection.close()

    def delete_visitor(self, visitor_id: str, deletion_token: str) -> Dict[str, Any]:
        validate_identifier(visitor_id, "vis")
        # Safety boundary: stop an active conversation before deleting its
        # registration. This closes CV75 RTSA uplink and resets the speaker
        # before the conversation row is removed by the registration cascade.
        preflight = self.connect()
        try:
            subject = preflight.execute(
                "SELECT v.registration_id, r.deletion_secret_hash, r.deletion_secret_nonce "
                "FROM visitors v JOIN registrations r ON r.registration_id = v.registration_id "
                "WHERE v.visitor_id = ?",
                (visitor_id,),
            ).fetchone()
            if not subject:
                raise ApiError(HTTPStatus.NOT_FOUND, "visitor_not_found", "Visitor was not found")
            self._verify_deletion_token(subject, deletion_token)
            registration_id = subject["registration_id"]
        finally:
            preflight.close()
        self.stop_conversation(registration_id, deletion_token)

        connection = self.connect()
        deletion_job_id = new_id("del")
        trash_dir = self.data_root / "trash" / deletion_job_id
        visitor_dir = self.data_root / "objects" / visitor_id
        moved_dir = trash_dir / visitor_id
        try:
            connection.execute("BEGIN IMMEDIATE")
            visitor = connection.execute(
                "SELECT v.*, r.deletion_secret_hash, r.deletion_secret_nonce "
                "FROM visitors v JOIN registrations r ON r.registration_id = v.registration_id "
                "WHERE v.visitor_id = ?",
                (visitor_id,),
            ).fetchone()
            if not visitor:
                raise ApiError(HTTPStatus.NOT_FOUND, "visitor_not_found", "Visitor was not found")
            self._verify_deletion_token(visitor, deletion_token)
            media = connection.execute(
                "SELECT object_kind, relative_path, byte_size, sha256 FROM media_objects "
                "WHERE visitor_id = ? ORDER BY relative_path",
                (visitor_id,),
            ).fetchall()
            current = now_ms()
            connection.execute(
                "INSERT INTO deletion_jobs "
                "(deletion_job_id, visitor_id, registration_id, subject_ref_sha256, state, "
                "requested_at_ms, started_at_ms, created_at_ms, updated_at_ms) "
                "VALUES (?, ?, ?, ?, 'moving', ?, ?, ?, ?)",
                (
                    deletion_job_id,
                    visitor_id,
                    visitor["registration_id"],
                    sha256_bytes(visitor_id.encode("utf-8")),
                    current,
                    current,
                    current,
                    current,
                ),
            )
            for index, item in enumerate(media, start=1):
                connection.execute(
                    "INSERT INTO deletion_items "
                    "(deletion_job_id, item_no, object_kind, original_relative_path, byte_size, "
                    "sha256, state) VALUES (?, ?, ?, ?, ?, ?, 'pending')",
                    (
                        deletion_job_id,
                        index,
                        item["object_kind"],
                        item["relative_path"],
                        item["byte_size"],
                        item["sha256"],
                    ),
                )
            connection.execute(
                "UPDATE registrations SET state = 'deleting', updated_at_ms = ? WHERE registration_id = ?",
                (current, visitor["registration_id"]),
            )
            connection.execute(
                "UPDATE visitors SET state = 'deleting', updated_at_ms = ? WHERE visitor_id = ?",
                (current, visitor_id),
            )
            connection.commit()

            if visitor_dir.exists():
                trash_dir.mkdir(parents=True, exist_ok=False, mode=0o700)
                os.replace(visitor_dir, moved_dir)

            connection.execute("BEGIN IMMEDIATE")
            current = now_ms()
            connection.execute(
                "UPDATE deletion_items SET trash_relative_path = ?, state = 'moved' "
                "WHERE deletion_job_id = ?",
                (f"trash/{deletion_job_id}/{visitor_id}", deletion_job_id),
            )
            registration_id = visitor["registration_id"]
            connection.execute("DELETE FROM visitors WHERE visitor_id = ?", (visitor_id,))
            connection.execute("DELETE FROM registrations WHERE registration_id = ?", (registration_id,))
            connection.execute(
                "UPDATE deletion_jobs SET visitor_id = NULL, registration_id = NULL, state = 'purging', "
                "deleted_object_count = ?, deleted_byte_count = ?, updated_at_ms = ? "
                "WHERE deletion_job_id = ?",
                (len(media), sum(item["byte_size"] for item in media), current, deletion_job_id),
            )
            self._insert_audit(connection, "visitor.deleted", visitor_id, "browser")
            connection.commit()

            if trash_dir.exists():
                shutil.rmtree(trash_dir)
            current = now_ms()
            connection.execute("BEGIN IMMEDIATE")
            connection.execute(
                "UPDATE deletion_items SET state = 'purged' WHERE deletion_job_id = ?",
                (deletion_job_id,),
            )
            connection.execute(
                "UPDATE deletion_jobs SET state = 'completed', completed_at_ms = ?, updated_at_ms = ? "
                "WHERE deletion_job_id = ?",
                (current, current, deletion_job_id),
            )
            connection.commit()
        except Exception as error:
            connection.rollback()
            try:
                connection.execute(
                    "UPDATE deletion_jobs SET state = 'failed', failure_code = ?, failure_detail = ?, "
                    "updated_at_ms = ? WHERE deletion_job_id = ?",
                    (type(error).__name__, str(error)[:400], now_ms(), deletion_job_id),
                )
            except sqlite3.Error:
                pass
            raise
        finally:
            connection.close()
        self.log_event("visitor.deleted", deletion_job_id=deletion_job_id, object_count=len(media))
        return self.get_deletion_job(deletion_job_id)

    def get_deletion_job(self, deletion_job_id: str) -> Dict[str, Any]:
        validate_identifier(deletion_job_id, "del")
        connection = self.connect()
        try:
            row = connection.execute(
                "SELECT deletion_job_id, state, requested_at_ms, started_at_ms, completed_at_ms, "
                "deleted_object_count, deleted_byte_count, failure_code, failure_detail "
                "FROM deletion_jobs WHERE deletion_job_id = ?",
                (deletion_job_id,),
            ).fetchone()
            if not row:
                raise ApiError(HTTPStatus.NOT_FOUND, "deletion_not_found", "Deletion job was not found")
            return dict(row)
        finally:
            connection.close()

    def health(self) -> Dict[str, Any]:
        connection = self.connect()
        try:
            version = connection.execute("SELECT MAX(version) AS version FROM schema_migrations").fetchone()["version"]
            integrity = connection.execute("PRAGMA quick_check").fetchone()[0]
        finally:
            connection.close()
        return {
            "status": "ok" if integrity == "ok" else "degraded",
            "schema_version": version,
            "database": integrity,
            "storage_root": str(self.data_root),
        }

    def _insert_audit(self, connection: sqlite3.Connection, event: str, resource: str, actor: str) -> None:
        actor_value = actor if actor in ("browser", "n1_service", "cv75", "operator", "system") else "system"
        connection.execute(
            "INSERT INTO audit_events "
            "(audit_event_id, event_type, resource_type, resource_ref_sha256, actor_type, result, created_at_ms) "
            "VALUES (?, ?, 'visitor_flow', ?, ?, 'success', ?)",
            (new_id("aud"), event, sha256_bytes(resource.encode("utf-8")), actor_value, now_ms()),
        )

    def _write_staged(self, path: Path, data: bytes) -> None:
        with path.open("xb") as output:
            output.write(data)
            output.flush()
            os.fsync(output.fileno())

    def _resolve_data_path(self, relative_path: str) -> Path:
        if relative_path.startswith("/") or ".." in Path(relative_path).parts:
            raise ApiError(HTTPStatus.INTERNAL_SERVER_ERROR, "unsafe_storage_path", "Stored path is unsafe")
        resolved = (self.data_root / relative_path).resolve()
        if self.data_root not in resolved.parents:
            raise ApiError(HTTPStatus.INTERNAL_SERVER_ERROR, "unsafe_storage_path", "Stored path leaves data root")
        return resolved

    @staticmethod
    def _capture_dict(row: sqlite3.Row) -> Dict[str, Any]:
        value = {
            "capture_id": row["capture_id"],
            "capture_kind": row["capture_kind"],
            "revision": row["revision"],
            "state": row["state"],
            "captured_at_ms": row["captured_at_ms"],
            "failure_code": row["failure_code"],
            "object_id": row["object_id"],
            "byte_size": row["byte_size"],
            "sha256": row["sha256"],
        }
        if row["object_id"]:
            value["url"] = f"/api/objects/{row['object_id']}"
        return value

    @staticmethod
    def _stored_capture_result(capture: Any, media: Any, visitor_id: str) -> Dict[str, Any]:
        return {
            "capture_id": capture["capture_id"],
            "capture_kind": capture["capture_kind"],
            "revision": capture["revision"],
            "state": "stored",
            "visitor_id": visitor_id,
            "object_id": media["object_id"],
            "byte_size": media["byte_size"],
            "sha256": media["sha256"],
            "url": f"/api/objects/{media['object_id']}",
        }


class VisitorRequestHandler(BaseHTTPRequestHandler):
    server_version = "CESVlogVisitor/1.0"
    service: VisitorService

    def log_message(self, format_string: str, *args: Any) -> None:
        self.service.log_event(
            "http.access",
            method=self.command,
            status=args[1] if len(args) > 1 else "unknown",
            route=urlsplit(self.path).path,
        )

    def do_OPTIONS(self) -> None:
        self.send_response(HTTPStatus.NO_CONTENT)
        self.send_header("Allow", "GET, POST, DELETE, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type, Idempotency-Key, X-Deletion-Token, X-Device-Key")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS")
        self.end_headers()

    def do_GET(self) -> None:
        self._dispatch()

    def do_POST(self) -> None:
        self._dispatch()

    def do_DELETE(self) -> None:
        self._dispatch()

    def _dispatch(self) -> None:
        try:
            split = urlsplit(self.path)
            path = unquote(split.path)
            if path == "/api" or path.startswith("/api/"):
                path = path[4:] or "/"
            query = parse_qs(split.query)

            if self.command == "GET" and path == "/health":
                self._send_json(HTTPStatus.OK, self.service.health())
                return
            if self.command == "POST" and path == "/registrations":
                payload = self._read_json()
                result = self.service.create_registration(payload, self.headers.get("Idempotency-Key", "").strip())
                self._send_json(HTTPStatus.CREATED, result)
                return
            match = re.fullmatch(r"/registrations/(reg_[0-9A-Za-z_-]+)", path)
            if self.command == "GET" and match:
                self._send_json(
                    HTTPStatus.OK,
                    self.service.get_registration(match.group(1), self._access_token(query)),
                )
                return
            match = re.fullmatch(r"/registrations/(reg_[0-9A-Za-z_-]+)/captures", path)
            if self.command == "POST" and match:
                result = self.service.request_captures(
                    match.group(1), self._read_json(), self.headers.get("X-Deletion-Token", "")
                )
                self._send_json(HTTPStatus.ACCEPTED, result)
                return
            match = re.fullmatch(r"/registrations/(reg_[0-9A-Za-z_-]+)/conversation", path)
            if self.command == "GET" and match:
                self._send_json(
                    HTTPStatus.OK,
                    self.service.get_conversation(
                        match.group(1), self._access_token(query)
                    ),
                )
                return
            if self.command == "POST" and match:
                self._send_json(
                    HTTPStatus.CREATED,
                    self.service.start_conversation(
                        match.group(1), self.headers.get("X-Deletion-Token", "")
                    ),
                )
                return
            if self.command == "DELETE" and match:
                self._send_json(
                    HTTPStatus.OK,
                    self.service.stop_conversation(
                        match.group(1), self.headers.get("X-Deletion-Token", "")
                    ),
                )
                return
            match = re.fullmatch(r"/captures/(cap_[0-9A-Za-z_-]+)/image", path)
            if self.command == "POST" and match:
                if self.headers.get_content_type() != "image/jpeg":
                    raise ApiError(HTTPStatus.UNSUPPORTED_MEDIA_TYPE, "jpeg_required", "Content-Type must be image/jpeg")
                captured_at = self.headers.get("X-Captured-At-Ms")
                result = self.service.store_capture_images(
                    [(match.group(1), self._read_body(MAX_JPEG_BYTES), int(captured_at) if captured_at else None)],
                    deletion_token=self.headers.get("X-Deletion-Token", ""),
                    actor="browser",
                )
                self._send_json(HTTPStatus.CREATED, result)
                return
            if self.command == "POST" and path == "/v1/visitors":
                body = self._read_body(2 * MAX_JPEG_BYTES + MAX_JSON_BYTES)
                result = self.service.parse_cv75_multipart(
                    self.headers.get("Content-Type", ""), body, self.headers.get("X-Device-Key", "")
                )
                self._send_json(HTTPStatus.CREATED, result)
                return
            match = re.fullmatch(r"/v1/visitors/(vis_[0-9A-Za-z_-]+)/artifacts/([a-z_]+)", path)
            if self.command == "POST" and match:
                metadata_header = self.headers.get("X-Artifact-Metadata", "{}")
                try:
                    metadata = json.loads(metadata_header)
                except json.JSONDecodeError:
                    raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_metadata", "X-Artifact-Metadata must be JSON")
                metadata["mime_type"] = self.headers.get_content_type()
                result = self.service.store_artifact(
                    match.group(1), match.group(2), self._read_body(MAX_ARTIFACT_BYTES), metadata,
                    self.headers.get("X-Device-Key", ""),
                )
                self._send_json(HTTPStatus.CREATED, result)
                return
            match = re.fullmatch(r"/v1/visitors/(vis_[0-9A-Za-z_-]+)/tracking-events", path)
            if self.command == "POST" and match:
                result = self.service.add_tracking_events(
                    match.group(1), self._read_json(), self.headers.get("X-Device-Key", "")
                )
                self._send_json(HTTPStatus.CREATED, result)
                return
            match = re.fullmatch(r"/visitors/(vis_[0-9A-Za-z_-]+)/vlog", path)
            if self.command == "GET" and match:
                self._send_json(
                    HTTPStatus.OK,
                    self.service.get_vlog(match.group(1), self._access_token(query)),
                )
                return
            match = re.fullmatch(r"/visitors/(vis_[0-9A-Za-z_-]+)", path)
            if self.command == "DELETE" and match:
                result = self.service.delete_visitor(match.group(1), self.headers.get("X-Deletion-Token", ""))
                self._send_json(HTTPStatus.ACCEPTED, result)
                return
            match = re.fullmatch(r"/deletions/(del_[0-9A-Za-z_-]+)", path)
            if self.command == "GET" and match:
                self._send_json(HTTPStatus.OK, self.service.get_deletion_job(match.group(1)))
                return
            match = re.fullmatch(r"/objects/(obj_[0-9A-Za-z_-]+)", path)
            if self.command == "GET" and match:
                row, object_path = self.service.open_object(match.group(1), self._access_token(query))
                self._send_file(row, object_path)
                return
            raise ApiError(HTTPStatus.NOT_FOUND, "route_not_found", "REST route was not found")
        except ApiError as error:
            self._send_json(error.status, {"error": {"code": error.code, "message": error.message}})
        except (BrokenPipeError, ConnectionResetError):
            return
        except Exception as error:
            request_id = new_id("req")
            self.service.log_event("http.internal_error", request_id=request_id, error_type=type(error).__name__)
            self._send_json(
                HTTPStatus.INTERNAL_SERVER_ERROR,
                {"error": {"code": "internal_error", "message": "Internal service error", "request_id": request_id}},
            )

    def _access_token(self, query: Dict[str, List[str]]) -> str:
        return self.headers.get("X-Deletion-Token", "") or (query.get("access_token") or [""])[0]

    def _read_body(self, limit: int) -> bytes:
        raw_length = self.headers.get("Content-Length")
        if raw_length is None:
            raise ApiError(HTTPStatus.LENGTH_REQUIRED, "content_length_required", "Content-Length is required")
        length = safe_int(raw_length, "Content-Length", 0)
        if length > limit:
            raise ApiError(HTTPStatus.REQUEST_ENTITY_TOO_LARGE, "body_too_large", "Request body is too large")
        body = self.rfile.read(length)
        if len(body) != length:
            raise ApiError(HTTPStatus.BAD_REQUEST, "incomplete_body", "Request body was incomplete")
        return body

    def _read_json(self) -> Dict[str, Any]:
        if self.headers.get_content_type() != "application/json":
            raise ApiError(HTTPStatus.UNSUPPORTED_MEDIA_TYPE, "json_required", "Content-Type must be application/json")
        try:
            payload = json.loads(self._read_body(MAX_JSON_BYTES).decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            raise ApiError(HTTPStatus.BAD_REQUEST, "invalid_json", "Request body is not valid UTF-8 JSON")
        if not isinstance(payload, dict):
            raise ApiError(HTTPStatus.BAD_REQUEST, "json_object_required", "JSON body must be an object")
        return payload

    def _send_json(self, status: int, payload: Dict[str, Any]) -> None:
        body = canonical_json(payload)
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(body)

    def _send_file(self, row: sqlite3.Row, path: Path) -> None:
        size = path.stat().st_size
        start = 0
        end = size - 1
        status = HTTPStatus.OK
        range_header = self.headers.get("Range", "")
        if range_header:
            match = re.fullmatch(r"bytes=(\d*)-(\d*)", range_header.strip())
            if not match:
                self.send_response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                self.send_header("Content-Range", f"bytes */{size}")
                self.end_headers()
                return
            if match.group(1):
                start = int(match.group(1))
                end = min(int(match.group(2)), size - 1) if match.group(2) else size - 1
            elif match.group(2):
                suffix = min(int(match.group(2)), size)
                start = size - suffix
            if start < 0 or start > end or start >= size:
                self.send_response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                self.send_header("Content-Range", f"bytes */{size}")
                self.end_headers()
                return
            status = HTTPStatus.PARTIAL_CONTENT
        content_length = end - start + 1
        self.send_response(status)
        self.send_header("Content-Type", row["mime_type"] or mimetypes.guess_type(path.name)[0] or "application/octet-stream")
        self.send_header("Content-Length", str(content_length))
        self.send_header("Accept-Ranges", "bytes")
        if status == HTTPStatus.PARTIAL_CONTENT:
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.send_header("Cache-Control", "private, no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        with path.open("rb") as source:
            source.seek(start)
            remaining = content_length
            while remaining:
                chunk = source.read(min(1024 * 1024, remaining))
                if not chunk:
                    break
                self.wfile.write(chunk)
                remaining -= len(chunk)


def build_handler(service: VisitorService) -> type:
    class BoundHandler(VisitorRequestHandler):
        pass

    BoundHandler.service = service
    return BoundHandler


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="CES Vlog N1 visitor REST service")
    parser.add_argument("--host", default=os.environ.get("CES_VLOG_HOST", "127.0.0.1"))
    parser.add_argument("--port", type=int, default=int(os.environ.get("CES_VLOG_PORT", "8082")))
    parser.add_argument("--data-root", default=os.environ.get("CES_VLOG_DATA_ROOT", DEFAULT_DATA_ROOT))
    parser.add_argument("--schema", default=str(Path(__file__).with_name("schema.sql")))
    parser.add_argument("--cv75-capture-url", default=os.environ.get("CV75_CAPTURE_URL", ""))
    parser.add_argument("--cv75-bearer-token", default=os.environ.get("CV75_BEARER_TOKEN", ""))
    parser.add_argument(
        "--n1-public-base-url", default=os.environ.get("N1_PUBLIC_BASE_URL", "")
    )
    parser.add_argument(
        "--cv75-audio-uplink-url", default=os.environ.get("CV75_AUDIO_UPLINK_URL", "")
    )
    parser.add_argument(
        "--convoai-api-url", default=os.environ.get("CONVOAI_API_URL", "http://127.0.0.1:8081")
    )
    parser.add_argument("--rtc-channel", default=os.environ.get("AGORA_CHANNEL", "ces-vlog-live"))
    parser.add_argument("--cv75-rtc-uid", default=os.environ.get("AGORA_UID", "4001"))
    parser.add_argument(
        "--convoai-graph-name", default=os.environ.get("CONVOAI_GRAPH_NAME", "voice_assistant")
    )
    parser.add_argument(
        "--conversation-timeout-seconds",
        type=int,
        default=int(os.environ.get("CONVERSATION_TIMEOUT_SECONDS", "600")),
    )
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = parse_args(argv)
    service = VisitorService(
        Path(args.data_root),
        Path(args.schema),
        cv75_capture_url=args.cv75_capture_url,
        cv75_bearer_token=args.cv75_bearer_token,
        n1_public_base_url=args.n1_public_base_url,
        cv75_audio_uplink_url=args.cv75_audio_uplink_url,
        convoai_api_url=args.convoai_api_url,
        rtc_channel=args.rtc_channel,
        cv75_rtc_uid=args.cv75_rtc_uid,
        convoai_graph_name=args.convoai_graph_name,
        conversation_timeout_seconds=args.conversation_timeout_seconds,
    )
    server = ThreadingHTTPServer((args.host, args.port), build_handler(service))
    server.daemon_threads = True
    print(f"CES Vlog visitor service listening on http://{args.host}:{args.port}", flush=True)
    print(f"data_root={service.data_root}", flush=True)
    try:
        server.serve_forever(poll_interval=0.25)
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
