# RTSA runtime

獨立的 N1-655 C++17 runtime，負責：

- RTSA-Lite RTC join 與 H.264/PCM 發送；
- SDK PCM→Opus 編碼與 ConvoAI decoded PCM 接收；
- RTM login、subscribe、publish、receive；
- JSONL 狀態/統計日誌與 PCM evidence；
- Agora Server Gateway fallback（獨立 binary，不與 RTSA-Lite 混載）。

CV75 移植入口位於 `platform/cv75/`：

- `openapi.yaml`：N1 → CV75 capture／health／label／RTSA audio gate REST contract；
- `include/ces_vlog/cv75_integration.h`：CV75 BSP 與 N1 client interface；
- `src/cv75_integration.cpp`：camera/audio → RTC、default-off PCM gate、ConvoAI → speaker、
  speaker reset/expiry watchdog、capture queue、RTM state；
- `test.sh`：不依賴 BSP 或 RTSA library 的 integration contract test。

## Build and validate

```bash
scripts/install_rtsa_sdk.sh
scripts/prepare_fixtures.sh
scripts/build.sh
scripts/validate.sh
scripts/validate_rtm_two_peer.sh
platform/cv75/test.sh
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

預設 channel 是 `ces-vlog-live`，publisher UID 是 `4001`。`run_with_agent.sh`
從 N1 `127.0.0.1:8081` 取得短效 token、啟動 `voice_assistant` graph，程序離開時只
清理自己啟動的 worker。

## Build products

- `build/ces_vlog_rtsa_simulator`：只連結 `libagora-rtc-sdk.so`；
- `build/ces_vlog_gateway_simulator`：只連結舊 Server Gateway libraries；
- `build/hello_rtm_channel`：SDK 官方 RTM peer acceptance tool。

## Logs

- `logs/<run>/events.jsonl`：RTC/RTM callbacks、UID、counters、錯誤；
- `evidence/<run>/convoai_reply_16k_mono.pcm`：ConvoAI PCM；
- `evidence/<run>/rtm_peer.log`：雙 peer 驗證證據；
- `run/live-demo.out.log`：長時間 demo console output。

JSONL 不保存 token、App Certificate、訪客資料或 RTM payload。

更多細節：`docs/IMPLEMENTATION_PLAN.zh-TW.md`、`docs/VALIDATION.zh-TW.md`。
CV75 詳細移植界面：`platform/cv75/README.md` 與 repository
`docs/cv75-porting-guide.html`。
