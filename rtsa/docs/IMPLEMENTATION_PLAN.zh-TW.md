# RTSA-Lite / ConvoAI 分離式實作

## 1. 專案邊界

本目錄是一個可單獨複製、建置及執行的 C++17 專案，不連結 TEN Framework。
它目前在 N1-655 用檔案模擬 CV75 媒體；正式移植時由 CV75 使用相同 transport
能力，N1 只保留 Web、Visitor/Vlog REST 與展位攝影機 Vlog pipeline。

RTSA-Lite v1.10.1 安裝在本專案自己的 `vendor/`。RTSA 與舊 Server Gateway
分別產生兩個 executable，避免兩套 Agora library 的 symbols 進入同一 process。
build、fixture、日誌與 evidence 也全部留在本目錄。

## 2. 已完成的兩條 RTSA 資料流

1. `prepare_fixtures.sh` 產生 H.264 Annex-B + AUD 與 16 kHz mono PCM。
2. C++ file source 將 H.264 切成 access unit，PCM 切成 20 ms frame。
3. 固定 video process 只把 H.264 以 25 fps 發布到 `ces-vlog-live`；Web 只訂閱這條視訊。
4. 每位訪客按「開始對話」時建立新的 conversation ID、private audio RTC channel、
   ConvoAI Agent 與 CV75 audio process；Web 不加入、不播放這個 channel。
5. CV75 mic PCM 由 RTSA/Opus 發布，ConvoAI decoded PCM 直接送 CV75 speaker。
6. 結束對話時立即 gate PCM、清 audio queue、reset speaker、停止 Agent 並 leave/destroy audio RTC。
7. 固定 video process 不受 conversation start/stop 影響。

Gateway fallback 仍保留，但只在明確設定 `SIMULATOR_TRANSPORT=gateway` 時使用，
不作為 RTSA/RTM 驗收結果。

## 3. RTM 邊界

Runtime 保留 RTM 能力供 SDK acceptance test，但正式 CES business flow 不使用 RTM。
若執行獨立驗證，RTM 與 RTC 共用 SDK lifecycle，但各自維護狀態：

1. 使用 RTM UID 與短效 RTM token 登入；
2. 等待 login callback 後訂閱 session 對應的 RTM channel；
3. 發布 `ces-vlog-status` probe，等待 publish result；
4. 接收 peer/channel 訊息並記錄 sender、channel、長度與 custom type；
5. 日誌不保存 RTM payload，避免未來訪客資料進入工程日誌。

雙 peer 驗證使用 SDK 附帶的 `hello_rtm_channel.c`：peer 5002 已收到模擬器
4001 的 probe，模擬器也已收到 peer 5002 的回覆。

RTM 不傳姓名、email、capture、label、conversation control 或 audio state。

## 4. REST 與 token 邊界

檔案模擬用腳本向 N1 token service 取得短效 RTC token；CV75 正式實作的
ConvoAI REST lifecycle 則封裝在 `../cv75/` 的 `ConvoAiSessionClient`：

- N1 token service：固定 video 與 simulator audio process 取得短效 token；
- ConvoAI `/start`：CV75 為目前 visitor 建立 fresh Agent/audio channel；
- ConvoAI `/stop`：CV75 只停止目前 conversation 的 Agent。

token 不寫入設定檔、console 或 JSONL。`on_token_privilege_will_expire`
只通知獨立 renewal worker；worker 取得短效 token後再呼叫 RTSA 1.10.1
`agora_rtc_renew_token()`。SDK callback 中不同步呼叫 REST。

## 5. CV75 實體採集 adapter

檔案 transport 已走通，下一階段只替換 source，不改 RTC/RTM：

- CV75 主路徑：使用 CV75 開機持續 H.264 RTC 推流與標籤；Web 端直接拉流。
- N1 備案：使用檔案 fixture 模擬 CV75；不和 N1 展位攝影機 Vlog source 混用。
- PCM 在 source 邊界正規化為 S16LE / 16 kHz / mono / 20 ms。
- repository `../cv75/` 已定義 `Cv75Platform`、`N1VlogClient`、
  `ConvoAiSessionClient`、capture worker 與 OpenAPI；CV75 團隊只實作 BSP、
  HTTPS 與 production RTSA/ConvoAI thin adapters。
- RTSA `on_target_bitrate_changed` 已透過 `MediaTransportObserver` 導到實體 encoder
  control queue。
- `on_key_frame_gen_req` 已導到 force-IDR queue；CV75 encoder adapter 必須保證下一個
  IDR AU 帶 SPS/PPS。
- Camera H.264 與 mic PCM callback 已複製進 bounded queue，由獨立 sender
  threads 呼叫 RTSA；不阻塞 BSP encoder/audio callback。
- `on_audio_data` 已導到 speaker PCM queue；token expiry 與 RTM receive 也已有 observer。
- Mic/AEC 可持續運行，但只有 active conversation 才允許 RTSA PCM send/receive。
  Web 直接呼叫 CV75 conversation REST；N1 不保存全域 audio state，也不搬運音訊。
- 驗證 capture-to-send latency、timestamp 單調、丟 frame、AEC/AGC 與斷線恢復。

## 6. 與訪客/Vlog 的銜接

訪客網頁只做登記、拍照同意及流程告知，不做身份驗證。本地 REST service 建立
registration id 後，CV75 抓拍與 N1 Vlog artifacts 都使用同一個 visitor 關聯。
離場頁依 visitor id 顯示 final Vlog 並提供全量刪除；RTM 不傳 Visitor business data。

N1 Visitor backend 與 CV75 multipart upload endpoint 已實作。CV75 capture command、
clean JPEG、annotated H.264、per-visitor conversation 與 speaker reset 的移植位置見
repository `../cv75/README.md` 及 `../docs/cv75-porting-guide.html`。
RTM callback 仍刻意不將 payload 落工程日誌。
