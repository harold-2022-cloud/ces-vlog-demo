# CV75 Porting Boundary

這個目錄把 CV75 團隊需要移植的部分明確隔離。RTSA-Lite 的 RTC/RTM 實作仍使用
`rtsa/src/rtsa_lite_transport.cpp`，不應在 CV75 BSP 內重新寫一套 Agora transport。

## 1. 可直接複用與必須移植

| 部分 | 檔案 | CV75 動作 |
| --- | --- | --- |
| RTSA init / RTC join / H.264 / PCM | `rtsa_lite_transport.cpp` | 直接以 ARM64 SDK 建置 |
| RTM login / subscribe / publish / receive | `rtsa_lite_transport.cpp` | 直接複用 |
| ConvoAI decoded PCM callback | `MediaTransportObserver::on_convoai_pcm` | 接 speaker queue |
| BWE bitrate callback | `on_target_bitrate` | 接 encoder control queue |
| key-frame callback | `on_key_frame_requested` | 接 force-IDR；下一 AU 含 SPS/PPS |
| camera / TPU / overlay / encoder | `Cv75Platform` | **CV75 BSP 必須實作** |
| mic / speaker / AEC | `Cv75Platform` | **CV75 BSP 必須實作** |
| HTTPS device server | `openapi.yaml` | **CV75 HTTP framework 必須實作** |
| N1 multipart upload client | `N1VisitorClient` | **CV75 HTTP client 必須實作** |
| queue / capture orchestration / RTM state | `cv75_integration.cpp` | 可直接複用 |

## 2. 正確視頻分支

```text
CV75 camera clean YUV
  ├─→ snapshot selector ─→ JPEG encoder ─→ N1 /api/v1/visitors
  └─→ TPU detect/recognize ─→ label lookup ─→ overlay
        ─→ H.264 encoder ─→ complete Annex-B AU callback
        ─→ bounded owned-copy queue ─→ video sender thread
        ─→ MediaTransport::send_h264()
        ─→ RTSA RTC ─→ Agora Web RTC ─→ Browser
```

因此 Browser 拉到的 remote video track 必須已經包含 CV75 畫出的人臉框與名稱。
Browser 不再另外畫「已註冊」label。保存到 N1 的全身照／頭像則來自 clean branch，
避免 overlay 影響 embedding。

H.264 callback contract：

- 一次 callback 是一個完整 access unit，不是一個任意 byte chunk；
- Annex-B start code；
- `key_frame=true` 時包含 SPS、PPS、IDR；
- timestamp 使用 monotonic clock；
- callback buffer 在 platform callback 返回前有效；共用層會立即 copy；
- queue overflow 丟最舊 delta AU，保留最新 IDR/SPS/PPS 並要求新 IDR。

## 3. N1 → CV75 REST API

完整機器可讀 contract 在 [openapi.yaml](openapi.yaml)。CV75 至少實作：

```text
GET    /device/v1/health
POST   /device/v1/registrations/capture
GET    /device/v1/captures/{request_id}
PUT    /device/v1/labels/{registration_id}
DELETE /device/v1/labels/{registration_id}
GET    /device/v1/audio/uplink
PUT    /device/v1/audio/uplink
```

Capture request example：

```http
POST /device/v1/registrations/capture
Authorization: Bearer <provisioned-device-control-secret>
Idempotency-Key: req_01...
Content-Type: application/json

{
  "schema_version": 1,
  "request_id": "req_01...",
  "registration_id": "reg_01...",
  "label": {"display_name": "Alex"},
  "captures": [
    {"capture_id": "cap_01...", "capture_kind": "full_body"},
    {"capture_id": "cap_02...", "capture_kind": "portrait"}
  ],
  "upload": {"url": "https://n1.local/api/v1/visitors"}
}
```

HTTP handler 只做 authentication、schema validation 與 enqueue：

```cpp
CaptureCommand command = decode_and_validate(request.json());
std::string error_code;
if (!integration.request_capture(std::move(command), &error_code)) {
  return map_error(error_code);  // 400 / 409 / 429 / 503
}
return json_response(202, {{"request_id", request_id}, {"state", "queued"}});
```

JPEG、multipart upload、TPU 或 disk I/O 不得在 HTTP thread 執行。

## 4. CV75 → N1 upload

CV75 從 provisioned config 讀取 N1 `X-Device-Key`，不要從 Browser 或 RTM 取得。
Capture worker 以 multipart 呼叫：

```http
POST https://n1.local/api/v1/visitors
X-Device-Key: <provisioned-n1-upload-key>
Content-Type: multipart/form-data; boundary=...

metadata  application/json
full_body image/jpeg
portrait  image/jpeg
```

`metadata`：

```json
{
  "schema_version": 1,
  "request_id": "req_01...",
  "registration_id": "reg_01...",
  "captures": {
    "full_body": "cap_01...",
    "portrait": "cap_02..."
  },
  "captured_at_ms": 1796112000000
}
```

N1 已實作並測試這個 endpoint。HTTP 201 代表兩張 JPEG 已完成 validate、SHA-256、
fsync、atomic rename 與 SQLite commit。

## 5. RTC integration code

Composition root 必須把同一個 `Cv75Integration` 同時接上 RTSA 與 platform：

```cpp
auto transport = simulator::create_media_transport(transport_config, logger);
Cv75BspPlatform platform;       // implements Cv75Platform
N1HttpVisitorClient n1_client;  // implements N1VisitorClient

ces_vlog::cv75::Cv75Integration app(platform, n1_client, *transport);
if (!app.start()) return 1;

// HTTP server maps routes to request_capture(), capture_status(),
// apply_label(), set_audio_uplink(), health(), and clear_label().
http_server.run();

app.stop();
```

實際媒體對應：

```text
annotated H.264 AU → owned bounded queue → transport.send_h264()
mic PCM16 16k mono 20ms → audio gate → owned bounded queue
                            → transport.send_pcm16()
RTSA on_audio_data → observer → platform.enqueue_speaker_pcm()
RTSA target bitrate → observer → encoder control thread
RTSA key-frame request → observer → encoder force-IDR
RTSA token expiry → renewal worker → N1 token API
                  → transport.renew_token() → agora_rtc_renew_token()
```

`on_audio_data`、bitrate、keyframe、token expiry 都是 SDK callback；observer 實作只
enqueue，不得同步呼叫 speaker、encoder、HTTP 或 filesystem。

### Conversation audio gate

CV75 的 microphone capture 與 AEC/AGC/NS 一直運行；這個 gate 只決定 PCM
是否進入 RTSA sender queue：

```http
PUT /device/v1/audio/uplink
Authorization: Bearer <device-control-secret>
Content-Type: application/json

{"schema_version":1,"conversation_id":"conv_...","enabled":true,
 "expires_at_ms":1796112600000}
```

- 開機、RTC reconnect 和 runtime restart 後預設都是 `enabled=false`。
- `enabled=false` 會丟棄 audio sender queue，呼叫
  `Cv75Platform::reset_speaker()` 清空 playback queue／停 DMA／重置播放狀態。
- conversation inactive 時，ConvoAI remote PCM 也不會交給 speaker。
- `expires_at_ms` 是 safety watchdog；Web 離開或 N1 斷線時，CV75 仍會自動關 gate
  並 reset speaker。
- `audio_frames_gated` 計數可從 health API 驗證非 conversation 期間沒有
  PCM 送往 ConvoAI。

Token renewal worker 呼叫 N1 HTTPS gateway：

```http
POST /api/token/generate
Content-Type: application/json

{"request_id":"cv75-renew-...","channel_name":"ces-vlog-live","uid":4001}
```

實作只取 response 的 `data.token`，透過
`MediaTransport::renew_token()` 呼叫 RTSA 1.10.1
`agora_rtc_renew_token(connection_id, token)`。不保存、不記錄 token。

## 6. RTM contract

RTM 只傳低頻狀態，不傳姓名、email、JPEG、embedding、transcript、RTC token：

```json
{"schema_version":1,"type":"device.ready","device_type":"cv75","rtc_state":"joined"}
{"schema_version":1,"type":"capture.state","request_id":"req_...","registration_id":"reg_...","state":"capturing"}
{"schema_version":1,"type":"capture.state","request_id":"req_...","registration_id":"reg_...","visitor_id":"vis_...","state":"stored"}
```

接收到的 RTM payload 會交給 `MediaTransportObserver::on_rtm_message()`，但工程
JSONL 只記 sender、channel、bytes、custom type，不記 payload。

## 7. N1 configuration

啟用真 CV75 capture 時，N1 `n1-service` 設定：

```bash
export CV75_CAPTURE_URL=https://cv75.local/device/v1/registrations/capture
export CV75_AUDIO_UPLINK_URL=https://cv75.local/device/v1/audio/uplink
export CV75_BEARER_TOKEN=<device-control-secret>
export N1_PUBLIC_BASE_URL=https://n1.local
```

三個值缺一時 N1 回 `cv75.state=misconfigured`，不會把 request 偽裝成已送達。

## 8. CV75 acceptance

1. 開機自動 RTC join，UID 4001，Web 收到 annotated H.264。
2. `POST capture` 在 100 ms 內回 202，不影響 RTC frame cadence。
3. full-body/portrait clean JPEG checksum 與 N1 DB 相同。
4. label 更新後，不重連 RTC 即可在 Web remote video 中看到名稱。
5. target bitrate callback 真正改 encoder；keyframe request 後送 SPS/PPS/IDR。
6. ConvoAI PCM 連續播放；speaker queue overrun/underrun 有 counter。
7. RTM 可見 queued/capturing/uploading/stored；payload 不落工程 log。
8. N1 暫時離線時使用 bounded retry queue，RTC 不 leave。
9. 開機未按「開始對話」時 `audio_frames_gated` 增加、RTC audio send 為 0。
10. 按「結束對話」後 speaker queue 立即清空且不再播放 remote PCM。
