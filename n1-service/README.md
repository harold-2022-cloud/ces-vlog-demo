# N1 Visitor / Vlog Service

這是可直接在 N1-655 執行、只使用 Python standard library 的 Visitor REST backend。
它負責 visitor submit、consent、全身／頭像 JPEG、重拍 revision、artifact ingestion、
查詢與真實刪除。RTC token service 仍在 `:8081`；本服務預設只監聽
`127.0.0.1:8082`，由 `web/https_server.js` 以 same-origin `/api/*` 轉送。

## Files

- `server.py`：REST server、SQLite transaction、atomic object write 與 deletion workflow。
- `schema.sql`：SQLite v1 schema。
- `scripts/start.sh`、`stop.sh`、`status.sh`：N1 runtime scripts。
- `tests/test_api.py`：完整 visitor lifecycle integration test。
- `../docs/data-model.html`：資料模型、API、時序、storage tree 與剩餘移植計畫。

## Storage root

Demo 預設為 `/home/lychee/ces-vlog-data`，可用 `CES_VLOG_DATA_ROOT` 覆寫。
SQLite 是 metadata source of truth；JPEG、embedding、tracking export、clips 與 Vlog
是 filesystem objects。所有資料目錄為 `0700`、SQLite/secret 為 `0600`；檔名不含
姓名或 email。

```text
/home/lychee/ces-vlog-data/
├── db/ces_vlog.sqlite3{,-wal,-shm}
├── objects/vis_.../
│   ├── captures/full_body/cap_....jpg
│   ├── captures/portrait/cap_....jpg
│   ├── embeddings/emb_....bin
│   ├── tracking/trk_....jsonl
│   ├── clips/clip_....mp4
│   └── vlog/vlog_....{json,mp4}
├── tmp/uploads/
├── trash/
├── config/{service_secret,device_key}
└── logs/visitor-service.jsonl
```

## Run and verify

```bash
cd n1-service
python3 -m unittest discover -s tests -v
scripts/start.sh
scripts/status.sh
```

啟用 CV75 device capture 時另外設定：

```bash
export CV75_CAPTURE_URL=https://cv75.local/device/v1/registrations/capture
export CV75_BEARER_TOKEN=<device-control-secret>
export N1_PUBLIC_BASE_URL=https://n1.local
```

CV75 REST/RTC/RTM contract 見 `../docs/cv75-porting-guide.html` 與
`../rtsa/platform/cv75/openapi.yaml`。

`config/device_key` 只供 CV75/N1 producer 讀取，不得送到 Browser 或寫入日誌。
Browser 取得的 `deletion_token` 只存在 tab 的 `sessionStorage`；SQLite 只存 hash，
token 可由 service secret 與 registration nonce 重建以支援 idempotent retry。

## Implemented REST routes

| Route | Caller | Purpose |
| --- | --- | --- |
| `POST /registrations` | Browser | 登記、consent、一次性 delete capability |
| `POST /registrations/{id}/captures` | Browser | 建立 full-body／portrait capture revision |
| `POST /captures/{id}/image` | Browser simulator | 上傳目前 RTC frame 的 JPEG |
| `POST /v1/visitors` | CV75 | multipart 批次上傳兩張 JPEG |
| `GET /registrations/{id}` | Browser | 查 active captures 與 visitor state |
| `POST /v1/visitors/{id}/artifacts/{kind}` | CV75/N1 pipeline | embedding、tracking export、clip、timeline、final Vlog |
| `POST /v1/visitors/{id}/tracking-events` | tracker | 寫入結構化 tracking events |
| `GET /visitors/{id}/vlog` | Browser | 查 clips、Vlog 與 object URLs |
| `GET /objects/{id}` | Browser | 讀取受 capability 保護的 media object |
| `DELETE /visitors/{id}` | Browser | purge DB、JPEG、embedding、tracking、clips、Vlog |
| `GET /deletions/{id}` | Browser | 查 deletion job result |
| `GET /health` | gateway/operator | SQLite quick check 與 schema version |

## Durability rules

Upload 順序固定為 `tmp write → validate → SHA-256 → fsync → atomic rename → SQLite
commit → HTTP 201`。重拍會建立新 capture revision，舊 object 標為 `superseded`；
刪除時 active 與 superseded objects 都會一起清除。Deletion 先把 visitor tree 移至
`trash/del_*`，刪除 SQLite 中的 PII/relations，再 purge trash；最後只留下不含 PII
的 deletion counts、hash 與 audit event。

## Still external to this service

本服務已完成 storage/API 與 Web simulator；它不會虛構 CV75 hardware 能力。以下 producer
有明確契約但仍需在相應平台移植：CV75 camera snapshot adapter、face embedding model、
booth tracker、clip selector 與 Vlog renderer。它們完成後沿用現有 `/v1/visitors*`
device-key endpoints，不需更改 Browser API 或 SQLite ownership。
