# Web UI

純靜態 CES demo UI，包含兩個獨立畫面：

- `cv75-register.html`：訪客登記、拍照流程與 RTSA RTC live viewer；
- `n1-vlog.html`：N1-655 Vlog 查詢、播放與真刪除 UI。

`assets/app.js` 使用本地 vendored Agora Web SDK，加入 `ces-vlog-live` 並訂閱
publisher UID `4001` 的 H.264 video。Laptop Web 完全不訂閱或播放 RTC audio；
麥克風與喇叭都在 CV75。

Visitor UI 會呼叫 N1 `:8082` backend：submit 寫入 registration/consent，抓拍命令由
N1 轉交 CV75；CV75 品質 accepted 才把 JPEG callback 到 N1。Browser 不從 RTC
畫面擷取 JPEG。Vlog 頁查詢 artifacts，刪除收到 `completed` 後才改畫面。

Conversation 按鍵經 `/cv75-api/*` HTTPS reverse proxy 呼叫 CV75。Gateway 只保護並
注入 device-control token，不保存 conversation business state。CV75 每次建立新的
Agent/audio channel；結束時 reset speaker。Web 永遠不加入或播放該 audio channel。

## Deploy to N1

```bash
scripts/deploy_web.sh
```

預設部署到 `/home/lychee/ces-vlog-demo`。目前 N1 的靜態服務從 `8090` 提供內容：

```text
http://192.168.0.15:8090/
```

部署腳本也會把頂層 `docs/architecture.html` 安裝為 Web 的 `/docs/index.html`。
CV75 整合手冊是 repository 內的本地技術文件，不隨 Web UI 部署。

## Optional servers

- `https_server.js` + `scripts/start_https_web.sh`：N1 self-signed HTTPS 與同源 API proxy；
- `local_demo_server.js` + `scripts/start_n1_web.sh`：N1 :8090 static + API route gateway；
- `local_demo_server.js` + `scripts/start_laptop_web.sh`：只供診斷的 localhost viewer。

目前 demo 使用 N1 HTTP receive-only 相容模式，不需要 laptop proxy 或 SSH tunnel。
正式環境應使用受信任 HTTPS。

## Media

`n1-vlog.html` 由 Visitor API 取得 final Vlog object URL；大型 media 不進 Git，實際
檔案位於 `/home/lychee/ces-vlog-data/objects/vis_*/vlog/`。
