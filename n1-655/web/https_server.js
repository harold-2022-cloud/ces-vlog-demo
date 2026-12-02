"use strict";

const fs = require("node:fs");
const http = require("node:http");
const https = require("node:https");
const path = require("node:path");

const host = process.env.HTTPS_HOST || "0.0.0.0";
const port = Number(process.env.HTTPS_PORT || 8443);
const tokenApiPort = Number(process.env.TOKEN_API_PORT || 8081);
const visitorApiPort = Number(process.env.VISITOR_API_PORT || 8082);
const cv75BaseUrl = new URL(process.env.CV75_BASE_URL || "http://127.0.0.1:8083");
const cv75ControlToken = process.env.CV75_CONTROL_TOKEN || "";
const webRoot = fs.realpathSync(process.env.WEB_ROOT || path.resolve(__dirname));
const certPath = process.env.TLS_CERT;
const keyPath = process.env.TLS_KEY;

if (!certPath || !keyPath) {
  throw new Error("TLS_CERT and TLS_KEY are required");
}

const contentTypes = new Map([
  [".css", "text/css; charset=utf-8"],
  [".crt", "application/x-x509-ca-cert"],
  [".html", "text/html; charset=utf-8"],
  [".js", "text/javascript; charset=utf-8"],
  [".json", "application/json; charset=utf-8"],
  [".mp4", "video/mp4"],
  [".png", "image/png"],
  [".svg", "image/svg+xml"],
]);

const sendText = (response, statusCode, message) => {
  response.writeHead(statusCode, {
    "Content-Type": "text/plain; charset=utf-8",
    "Cache-Control": "no-store",
    "X-Content-Type-Options": "nosniff",
  });
  response.end(message);
};

const visitorRoute = /^\/api\/(?:health|capture-results(?:\/|$)|registrations(?:\/|$)|visitors(?:\/|$)|v1\/visitors(?:\/|$)|objects(?:\/|$)|deletions(?:\/|$))/;

const proxyApi = (request, response, requestUrl) => {
  const upstreamPath = `${requestUrl.pathname.slice(4) || "/"}${requestUrl.search}`;
  const upstreamPort = visitorRoute.test(requestUrl.pathname) ? visitorApiPort : tokenApiPort;
  const headers = { ...request.headers, host: `127.0.0.1:${upstreamPort}` };
  delete headers.origin;

  const upstream = http.request(
    {
      hostname: "127.0.0.1",
      port: upstreamPort,
      method: request.method,
      path: upstreamPath,
      headers,
    },
    (upstreamResponse) => {
      response.writeHead(upstreamResponse.statusCode || 502, {
        ...upstreamResponse.headers,
        "Cache-Control": "no-store",
        "X-Content-Type-Options": "nosniff",
      });
      upstreamResponse.pipe(response);
    },
  );
  upstream.on("error", (error) => sendText(response, 502, `N1 API :${upstreamPort} unavailable: ${error.message}`));
  request.pipe(upstream);
};

const proxyCv75 = (request, response, requestUrl) => {
  if (!cv75ControlToken) {
    sendText(response, 503, "CV75_CONTROL_TOKEN is not configured");
    return;
  }
  const upstreamPath = `${requestUrl.pathname.slice("/cv75-api".length) || "/"}${requestUrl.search}`;
  const secure = cv75BaseUrl.protocol === "https:";
  const client = secure ? https : http;
  const headers = {
    ...request.headers,
    host: cv75BaseUrl.host,
    authorization: `Bearer ${cv75ControlToken}`,
  };
  delete headers.origin;
  const upstream = client.request(
    {
      hostname: cv75BaseUrl.hostname,
      port: cv75BaseUrl.port || (secure ? 443 : 80),
      method: request.method,
      path: upstreamPath,
      headers,
    },
    (upstreamResponse) => {
      response.writeHead(upstreamResponse.statusCode || 502, {
        ...upstreamResponse.headers,
        "Cache-Control": "no-store",
        "X-Content-Type-Options": "nosniff",
      });
      upstreamResponse.pipe(response);
    },
  );
  upstream.on("error", (error) => sendText(response, 502, `CV75 unavailable: ${error.message}`));
  request.pipe(upstream);
};

const serveStatic = (request, response, requestUrl) => {
  if (request.method !== "GET" && request.method !== "HEAD") {
    sendText(response, 405, "Method not allowed");
    return;
  }

  let pathname;
  try {
    pathname = decodeURIComponent(requestUrl.pathname);
  } catch {
    sendText(response, 400, "Invalid URL encoding");
    return;
  }
  if (pathname.endsWith("/")) pathname += "index.html";

  const requestedPath = path.resolve(webRoot, pathname.replace(/^\/+/, ""));
  if (requestedPath !== webRoot && !requestedPath.startsWith(`${webRoot}${path.sep}`)) {
    sendText(response, 403, "Forbidden");
    return;
  }

  fs.realpath(requestedPath, (realPathError, realPath) => {
    if (realPathError || (realPath !== webRoot && !realPath.startsWith(`${webRoot}${path.sep}`))) {
      sendText(response, 404, "Not found");
      return;
    }
    fs.stat(realPath, (statError, stat) => {
      if (statError || !stat.isFile()) {
        sendText(response, 404, "Not found");
        return;
      }
      const extension = path.extname(realPath).toLowerCase();
      response.writeHead(200, {
        "Content-Type": contentTypes.get(extension) || "application/octet-stream",
        "Content-Length": stat.size,
        "Cache-Control": extension === ".html" ? "no-store" : "public, max-age=300",
        "X-Content-Type-Options": "nosniff",
      });
      if (request.method === "HEAD") response.end();
      else fs.createReadStream(realPath).pipe(response);
    });
  });
};

const server = https.createServer(
  {
    cert: fs.readFileSync(certPath),
    key: fs.readFileSync(keyPath),
    minVersion: "TLSv1.2",
  },
  (request, response) => {
    const requestUrl = new URL(request.url, `https://${request.headers.host || "localhost"}`);
    if (requestUrl.pathname.startsWith("/cv75-api/")) proxyCv75(request, response, requestUrl);
    else if (requestUrl.pathname.startsWith("/api/")) proxyApi(request, response, requestUrl);
    else serveStatic(request, response, requestUrl);
  },
);

server.listen(port, host, () => {
  console.log(`CES Vlog HTTPS server listening on ${host}:${port}`);
  console.log(`web_root=${webRoot}`);
  console.log(`token_api=http://127.0.0.1:${tokenApiPort}`);
  console.log(`visitor_api=http://127.0.0.1:${visitorApiPort}`);
  console.log(`cv75_api=${cv75BaseUrl.origin}`);
});

server.on("error", (error) => {
  console.error(`HTTPS server error: ${error.message}`);
  process.exitCode = 1;
});
