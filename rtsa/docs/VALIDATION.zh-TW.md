# RTSA-Lite 驗證案例與日誌

## 1. 驗證矩陣

| ID | 案例 | 通過條件 | N1-655 結果 |
|---|---|---|---|
| V-001 | SDK 完整性 | 官方 archive SHA-256 符合 pinned value | 通過 |
| V-002 | ARM64 建置 | RTSA 與 Gateway 為兩個 AArch64 ELF | 通過 |
| V-003 | Library 隔離 | RTSA binary 只載入 `libagora-rtc-sdk.so` | 通過 |
| V-004 | H.264 fixture | Annex-B、有 AUD/IDR、FFmpeg 可解碼 | 通過；300 AU、12 IDR、299,998 bytes |
| V-005 | PCM fixture | S16LE、16 kHz、mono、20 ms framing | 通過；854,494 bytes |
| V-006 | RTSA RTC join | 收到 `rtsa_joined` callback | 通過；約 2.1–3.1 秒 |
| V-007 | 影音發送 | H.264/PCM send failure 維持 0 | 通過 |
| V-008 | ConvoAI | bot 加入且回覆為 decoded PCM | 通過 |
| V-009 | RTM login/subscribe | login 與 subscribe error 都是 0 | 通過 |
| V-010 | RTM publish | publish result state 為 `RECEIVED` | 通過 |
| V-011 | RTM 雙向 peer | 4001→5002 與 5002→4001 都收到 | 通過 |
| V-012 | 清理 | 測試 worker 不留存 | 通過 |
| V-013 | 現有服務隔離 | 8081、8090 測後仍監聽 | 通過 |

## 2. 基準結果

單一 25 秒 RTSA run：

- video frames：625（SDK fixture 為 25 fps）；
- audio frames：1,250；
- send failures：0；
- ConvoAI PCM：769,280 bytes；
- RTM login、subscribe、publish result：成功。

先前 18 秒雙 peer 驗收（當時使用 30 fps 測試檔）：

- video/audio：540 / 900 frames；
- send failures：0；
- ConvoAI PCM：547,200 bytes；
- peer 5002 收到 simulator 4001 的 `ces-vlog-status` probe；
- simulator 收到 peer 5002 的 20-byte `ces-vlog-peer` 訊息；
- simulator 與 peer process exit status 都是 0。

目前固定採用 SDK 內附的 25 fps fixture；同樣執行 18 秒時，預期 video frame
基準為 450。雙 peer 驗收重點仍是雙向 receive event、publish result、
`send_failures=0` 與 process exit status 0，而非舊測試檔的 frame 數字。

## 3. 主要事件順序

```text
simulator_start
transport_selected (agora_rtsa_lite_1.10.1)
rtsa_initialized
rtsa_joined
rtsa_tracks_ready
rtsa_rtm_event (login)
rtsa_rtm_subscribe_result
rtsa_rtm_publish_result
rtm_probe
rtsa_remote_user_joined
convoai_audio_first_frame
rtsa_rtm_data                 # two-peer case
stream_metrics ...
rtsa_transport_stopped
simulator_complete
```

## 4. 日誌與隱私

- `logs/<run>/events.jsonl`：狀態、UID、channel、counters、錯誤碼及 RTM metadata。
- `logs/<run>/rtsa_sdk*`：SDK 診斷。
- `evidence/<run>/convoai_reply_16k_mono.pcm`：ConvoAI PCM。
- `evidence/<run>/rtm_peer.log`：測試 peer 的收發證據。
- `fixtures/manifest.json`：輸入格式、大小及 SHA-256。

JSONL 禁止保存 token、certificate、訪客照片、訪客個資及 RTM payload。RTM
只記錄 sender、channel、byte count、message/custom type 與 result state。

## 5. 重現方式

```bash
scripts/install_rtsa_sdk.sh
scripts/prepare_fixtures.sh
scripts/build.sh
scripts/validate.sh
RUN_SECONDS=25 scripts/run_with_agent.sh
scripts/validate_rtm_two_peer.sh
```

線上案例最後一筆 `simulator_complete` 必須為 `send_failures=0` 且
`received_audio_bytes>0`。雙 peer 案例另要求雙方 receive event 與 publish result；
任一條件不存在，驗證腳本即回傳非零。
