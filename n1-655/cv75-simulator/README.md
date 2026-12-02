# CV75 simulator on N1-655

This is the temporary replacement for the physical CV75. It keeps CV75
responsibilities separate from the N1 Vlog service and implements the same
REST paths documented in `../../cv75/openapi.yaml`.

It simulates:

- visitor registration and on-video label state;
- portrait/full-body capture from configured JPEG files;
- CV75-side quality acceptance/rejection and asynchronous callback to N1;
- one isolated ConvoAI RTC audio session per visitor;
- conversation IDs, Agent ID, bot UID, channel, start/stop and speaker-reset
  logs.
- short-lived RTC tokens obtained by the RTSA video/audio runners from the N1
  token service, plus a server-side ConvoAI access token added to `/start` and
  `/stop` requests. Tokens are never returned by the simulator REST API or
  written to logs.

The annotated H.264 and PCM file loop remain in `../../rtsa/`; this service is
only the CV75 control plane.

Example:

```bash
python3 server.py \
  --host 127.0.0.1 --port 8083 \
  --bearer-token demo-control-token \
  --device-key "$(cat /home/lychee/ces-vlog-data/config/device_key)" \
  --portrait-jpeg /path/to/portrait.jpg \
  --full-body-jpeg /path/to/full-body.jpg
```

Do not use the example token in production.

When `CONVOAI_BASE_URL` is configured, also set `CONVOAI_ACCESS_TOKEN`.
Production CV75 must obtain a separate RTC token for the fixed video channel
and for every per-visitor audio channel; never put the Agora App Certificate on
the device.
