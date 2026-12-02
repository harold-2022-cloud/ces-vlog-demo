# RTSA runtime

獨立的 C++17 RTSA-Lite runtime。Demo 中它有兩種用途：N1 上以檔案模擬
CV75，或作為 CV75 共用媒體 transport 的參考實作。它負責：

- RTSA-Lite RTC join 與 H.264/PCM 發送；
- SDK PCM→Opus 編碼與 ConvoAI decoded PCM 接收；
- 可選的 RTM login、subscribe、publish、receive（只作 SDK 能力驗證）；
- JSONL 狀態/統計日誌與 PCM evidence；
- Agora Server Gateway fallback（獨立 binary，不與 RTSA-Lite 混載）。

正式 CV75 移植入口位於 repository `../cv75/`：

- `openapi.yaml`：訪客標籤、portrait/full-body 抓拍及每訪客 conversation REST contract；
- `include/ces_vlog/cv75_integration.h`：CV75 BSP 與 N1 client interface；
- `src/cv75_integration.cpp`：固定 H.264 RTC、每訪客 ConvoAI audio RTC、
  speaker reset、抓拍品質判定及 callback queue；
- `test.sh`：不依賴 BSP 或 RTSA library 的 integration contract test。

## Build and validate

```bash
scripts/install_rtsa_sdk.sh
scripts/prepare_fixtures.sh
scripts/build.sh
scripts/validate.sh
scripts/validate_rtm_two_peer.sh
../cv75/test.sh
```

預設 fixture 直接來自 RTSA-Lite SDK：

- `example/test_data/send_video.h264`：352×288、25 fps；
- `example/test_data/send_audio_16k_1ch.pcm`：PCM S16LE、16 kHz、mono；
- preparation 只插入 H.264 AUD，不重新編碼。

## Long-running demo

```bash
scripts/start_live_demo.sh
scripts/status_live_demo.sh
scripts/stop_live_demo.sh
```

預設 video channel 是 `ces-vlog-live`，publisher UID 是 `4001`。
`start_live_demo.sh` 只啟動 H.264，不發送或接收音訊，也不啟動 RTM。
CV75 simulator 在每位訪客按「開始對話」時，才使用
`run_conversation_audio.sh` 建立獨立 audio RTC process/channel；結束時停止 PCM、
清 queue、reset speaker、停止該 ConvoAI Agent 並離開 audio channel。
兩個 runner 都向 N1 token service 取得短效 RTC token，但 channel/UID scope 不同；
ConvoAI `/start`、`/stop` 另外使用 CV75 server-side access token。Agora App
Certificate 不部署到 CV75 或 Browser。

## Build products

- `build/ces_vlog_rtsa_simulator`：只連結 `libagora-rtc-sdk.so`；
- `build/ces_vlog_gateway_simulator`：只連結舊 Server Gateway libraries；
- `build/hello_rtm_channel`：SDK 官方 RTM peer acceptance tool。

## Logs

- `logs/<run>/events.jsonl`：RTC/RTM callbacks、UID、counters、錯誤；
- `evidence/<run>/convoai_reply_16k_mono.pcm`：ConvoAI PCM；
- `evidence/<run>/rtm_peer.log`：雙 peer 驗證證據；
- `run/live-demo.out.log`：長時間 demo console output。

JSONL 可記錄 opaque conversation ID、RTC channel、Agent ID 與 bot UID，
但不保存 token、App Certificate、姓名/email 或 RTM payload。RTM 不承載
Visitor、capture、conversation control 或音訊資料。

更多細節：`docs/IMPLEMENTATION_PLAN.zh-TW.md`、`docs/VALIDATION.zh-TW.md`。
CV75 詳細移植界面：repository `../cv75/README.md` 與
`../docs/cv75-porting-guide.html`。`platform/cv75/` 是舊版 prototype，不是
本次移植的 canonical 路徑。
