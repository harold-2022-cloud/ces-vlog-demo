# N1-655 RTSA-Lite / ConvoAI 獨立實作

## 1. 專案邊界

本目錄是一個可單獨複製、建置及執行的 C++17 專案，不連結 TEN Framework、
不修改既有 Vlog UI，也不在現有程式中增加 extension。

RTSA-Lite v1.10.1 安裝在本專案自己的 `vendor/`。RTSA 與舊 Server Gateway
分別產生兩個 executable，避免兩套 Agora library 的 symbols 進入同一 process。
build、fixture、日誌與 evidence 也全部留在本目錄。

## 2. 已完成的 RTSA 資料流

1. `prepare_fixtures.sh` 產生 H.264 Annex-B + AUD 與 16 kHz mono PCM。
2. C++ file source 將 H.264 切成 access unit，PCM 切成 20 ms frame。
3. pacer 依 fixture metadata 以 25 fps 與 20 ms 節奏餵入 `RtsaLiteTransport`。
4. RTSA 使用公開 `agora_rtc_api.h` 執行 init、create、join，等待 join callback。
5. PCM 由 RTSA 內建 Opus encoder 發布；H.264 依 IDR/P-frame 類型發布。
6. RTSA 訂閱並解碼 ConvoAI 音訊，寫入 16 kHz mono PCM evidence。
7. 結束時依序 RTM unsubscribe/logout、RTC leave/destroy、SDK fini。

Gateway fallback 仍保留，但只在明確設定 `SIMULATOR_TRANSPORT=gateway` 時使用，
不作為 RTSA/RTM 驗收結果。

## 3. 已完成的 RTM 資料流

RTM 與 RTC 共用同一個 RTSA SDK lifecycle，但各自維護狀態：

1. 使用 RTM UID 與短效 RTM token 登入；
2. 等待 login callback 後訂閱 session 對應的 RTM channel；
3. 發布 `ces-vlog-status` probe，等待 publish result；
4. 接收 peer/channel 訊息並記錄 sender、channel、長度與 custom type；
5. 日誌不保存 RTM payload，避免未來訪客資料進入工程日誌。

雙 peer 驗證使用 SDK 附帶的 `hello_rtm_channel.c`：peer 5002 已收到模擬器
4001 的 probe，模擬器也已收到 peer 5002 的回覆。

## 4. REST 與 token 邊界

`run_with_agent.sh` 只呼叫 N1 現有 REST API：

- `/token/generate`：取得 app ID 與 RTC+RTM 短效 token；
- `/start`：建立本次專用 ConvoAI worker；
- `/stop`：只清理由本次腳本成功建立的 worker。

token 不寫入設定檔、console 或 JSONL。`on_token_privilege_will_expire`
已只通知獨立 renewal worker；worker 透過 `N1VisitorClient` 取得短效 token，
再呼叫 RTSA 1.10.1 `agora_rtc_renew_token()`。SDK callback 中不同步呼叫 REST。

## 5. CV75 實體採集 adapter

檔案 transport 已走通，下一階段只替換 source，不改 RTC/RTM：

- CV75 主路徑：使用 CV75 開機持續 H.264 RTC 推流與標籤；Web 端直接拉流。
- N1 備案：V4L2 取得 H.264 access unit，ALSA 取得 PCM。
- PCM 在 source 邊界正規化為 S16LE / 16 kHz / mono / 20 ms。
- `platform/cv75/` 已定義 `Cv75Platform`、`N1VisitorClient`、capture worker 與
  OpenAPI；CV75 團隊只實作 BSP/HTTP thin adapters。
- RTSA `on_target_bitrate_changed` 已透過 `MediaTransportObserver` 導到實體 encoder
  control queue。
- `on_key_frame_gen_req` 已導到 force-IDR queue；CV75 encoder adapter 必須保證下一個
  IDR AU 帶 SPS/PPS。
- Camera H.264 與 mic PCM callback 已複製進 bounded queue，由獨立 sender
  threads 呼叫 RTSA；不阻塞 BSP encoder/audio callback。
- `on_audio_data` 已導到 speaker PCM queue；token expiry 與 RTM receive 也已有 observer。
- Mic/AEC 持續運行，但 RTSA PCM uplink 開機預設關閉；Web 透過 N1
  conversation REST 開啟後才送 `send_pcm16()`。結束時先關 gate 並
  `reset_speaker()`，再停 ConvoAI Agent。
- 驗證 capture-to-send latency、timestamp 單調、丟 frame、AEC/AGC 與斷線恢復。

## 6. 與訪客/Vlog 的銜接

訪客網頁只做登記、拍照同意及流程告知，不做身份驗證。本地 REST service 建立
session id 後，CV75 標籤、RTC channel、RTM 訊息與 Vlog event 都帶同一個
session id。離場頁依 session id 顯示資料並提供刪除。

N1 Visitor backend 與 CV75 multipart upload endpoint 已實作。CV75 capture command、
clean JPEG、annotated H.264、RTM state 的移植位置見 `platform/cv75/README.md`。
RTM callback 仍刻意不將 payload 落工程日誌。
