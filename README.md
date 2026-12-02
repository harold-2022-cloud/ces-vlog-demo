# CES Vlog Demo

這是一個與 TEN Framework 完全獨立的 CES 展示專案。它把 N1-655 執行內容、
真正 CV75 移植內容與共用 RTSA-Lite runtime 分成獨立頂層模組，方便先在 N1
模擬 CV75，再以相同 REST 契約替換成實機。

## Repository layout

```text
ces-vlog-demo/
├── n1-655/
│   ├── web/             Static UI、Agora Web video subscriber、HTTPS gateway
│   ├── vlog-service/    Visitor/Vlog REST、SQLite、objects、view/delete
│   └── cv75-simulator/  暫時在 N1 執行的 CV75 相容控制服務
├── cv75/                真正 CV75 C++、OpenAPI、BSP/ConvoAI 移植邊界
├── rtsa/                共用 RTSA-Lite file H.264/PCM simulator/runtime
├── docs/architecture.html
├── docs/service-architecture.html
├── docs/integration-guide.html
├── docs/data-model.html
├── docs/cv75-porting-guide.html
└── README.md
```

## Current verified path

```text
RTSA SDK send_video.h264 + send_audio_16k_1ch.pcm
  → N1-655 RTSA-Lite publisher UID 4001
  → Agora channel ces-vlog-live
  → Browser Agora Web SDK subscriber

ConvoAI remote audio
  → RTSA decoded PCM callback
  → evidence/*.pcm + JSONL metadata

Web Start conversation
  → HTTPS gateway → CV75 or N1 CV75 simulator
  → CV75 creates a fresh conv ID + private audio RTC channel
  → CV75 calls ConvoAI /start and uses its own microphone/speaker
Web End conversation
  → CV75 gates PCM, clears queues, resets speaker, calls /stop, leaves RTC
Fixed H.264 video continues independently for the entire demo
```

目前 N1 的既有 runtime 仍位於 `/home/lychee/ces-vlog-rtsa-simulator`，搬移本機
repository 不會中斷它。未來可把這個獨立 repo 的 `rtsa/` 與 `web/` 分別同步到 N1。

## Quick start on N1-655

```bash
cd rtsa
scripts/install_rtsa_sdk.sh
scripts/prepare_fixtures.sh
scripts/build.sh
scripts/validate.sh
scripts/start_live_demo.sh

cd ../n1-655/web
scripts/deploy_web.sh

cd ../vlog-service
python3 -m unittest discover -s tests -v
scripts/start.sh

cd ../../cv75
./test.sh
```

瀏覽器打開：

```text
http://192.168.0.15:8090/cv75-register.html
```

目前 Web 採 receive-only HTTP 相容模式：瀏覽器不採集本地相機/麥克風，直接嘗試
RTC join/subscribe。正式產品仍應使用可信任 HTTPS。

## Documentation

用瀏覽器直接打開：

- [docs/architecture.html](docs/architecture.html)：程式地圖、系統架構、RTC/RTM/ConvoAI
  時序圖、日誌契約和驗證結果；
- [docs/service-architecture.html](docs/service-architecture.html)：完整角色分工、主方案／
  N1 備案、流程圖、時序圖、REST 與媒體鏈路；此檔同步自 `/root/vlog` 的總體文檔。
- [docs/integration-guide.html](docs/integration-guide.html)：HTTPS service request、RTSA
  RTC 實際程式、CV75 音視頻採集、RTC/ConvoAI token、Web REST 嚴格呼叫順序、
  N1 storage、總覽場景圖與完整時序圖。
- [docs/data-model.html](docs/data-model.html)：Visitor SQLite/objects 資料結構、API
  payload、submit/capture/delete 時序、驗證案例與未實作 producer 的移植計畫。
- [docs/cv75-porting-guide.html](docs/cv75-porting-guide.html)：CV75 REST endpoints、
  camera/TPU/H.264/PCM 與 RTSA RTC/RTM 的逐檔移植位置及驗收案例。

所有 HTML 文檔都是單一自包含檔案，離線可讀。整合手冊只保留在 repository，
不由 N1 Web UI 的部署腳本發布。

## Boundaries

- `n1-655/web/` 不連結 RTSA native library；它只透過 Agora Web SDK 訂閱固定 video RTC。
- `rtsa/` 不依賴 TEN Framework source tree；只呼叫 N1 本地 token/agent HTTP API。
- App Certificate、RTC/RTM token、訪客照片與 RTM payload 不寫入 repository 或 JSONL。
- CV75 fixed-video 與 per-visitor audio 使用不同的短效 RTC token；ConvoAI REST
  使用獨立 access token。App Certificate 只留在可信任 token issuer。
- Visitor REST、CV75 模擬登記/品質抓拍、每訪客 conversation、兩張 JPEG、artifact
  ingestion 與真刪除已實作並有整鏈測試；CV75 實體 BSP/HTTPS adapter、ConvoAI
  production client 及 N1 Ambarella booth-camera tracking/render producer 仍待移植。
