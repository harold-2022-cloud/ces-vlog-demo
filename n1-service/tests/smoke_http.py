#!/usr/bin/env python3
"""Run a disposable Visitor lifecycle against an already-running gateway."""

import argparse
import json
import time
import urllib.error
import urllib.request


NOTICE_SHA256 = "fb1abe159e45a3cb96a621bca97fd52b8e2da2d1f985ec6ec941348ce7033e9e"


def request(base_url, method, path, body=None, headers=None, expected=(200,)):
    headers = dict(headers or {})
    if isinstance(body, dict):
        body = json.dumps(body, separators=(",", ":")).encode("utf-8")
        headers.setdefault("Content-Type", "application/json")
    call = urllib.request.Request(base_url.rstrip("/") + path, body, headers, method=method)
    try:
        with urllib.request.urlopen(call, timeout=10) as response:
            status = response.status
            payload = response.read()
            content_type = response.headers.get_content_type()
    except urllib.error.HTTPError as error:
        status = error.code
        payload = error.read()
        content_type = error.headers.get_content_type()
    if status not in expected:
        raise RuntimeError(f"{method} {path}: HTTP {status}: {payload[:300]!r}")
    return json.loads(payload) if content_type == "application/json" else payload


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("base_url", nargs="?", default="http://127.0.0.1:8082")
    args = parser.parse_args()
    registration = request(
        args.base_url,
        "POST",
        "/api/registrations",
        {
            "display_name": "Smoke Test Visitor",
            "email": "",
            "consent": {
                "photo_allowed": True,
                "vlog_allowed": True,
                "notice_version": "ces-demo-2026-12-01",
                "notice_sha256": NOTICE_SHA256,
            },
        },
        {"Idempotency-Key": f"smoke-http-{time.time_ns()}"},
        (201,),
    )
    token = registration["deletion_token"]
    auth = {"X-Deletion-Token": token}
    captures = request(
        args.base_url,
        "POST",
        f"/api/registrations/{registration['registration_id']}/captures",
        {"capture_types": ["full_body", "portrait"]},
        auth,
        (202,),
    )
    visitor_id = None
    for index, capture in enumerate(captures["captures"]):
        result = request(
            args.base_url,
            "POST",
            capture["upload_url"],
            b"\xff\xd8" + f"smoke-{index}".encode() + b"\xff\xd9",
            {**auth, "Content-Type": "image/jpeg"},
            (201,),
        )
        visitor_id = result["visitor_id"]
    status = request(
        args.base_url,
        "GET",
        f"/api/registrations/{registration['registration_id']}",
        headers=auth,
        expected=(200,),
    )
    if status["state"] != "ready" or not visitor_id:
        raise RuntimeError(f"unexpected registration result: {status['state']}")
    deletion = request(
        args.base_url,
        "DELETE",
        f"/api/visitors/{visitor_id}",
        headers=auth,
        expected=(202,),
    )
    if deletion["state"] != "completed":
        raise RuntimeError(f"unexpected deletion result: {deletion['state']}")
    print(
        json.dumps(
            {
                "result": "ok",
                "gateway": args.base_url,
                "registration_id": registration["registration_id"],
                "visitor_id": visitor_id,
                "deletion_job_id": deletion["deletion_job_id"],
                "deleted_object_count": deletion["deleted_object_count"],
            },
            separators=(",", ":"),
        )
    )


if __name__ == "__main__":
    main()
