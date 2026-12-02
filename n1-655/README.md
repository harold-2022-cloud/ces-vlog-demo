# N1-655 runtime

This directory contains only software that runs on N1-655:

- `web/`: static visitor and Vlog UI plus the HTTPS reverse proxy.
- `vlog-service/`: registration storage, CV75 capture relay, booth-camera
  tracking metadata, Vlog finalization, viewing, and deletion.
- `cv75-simulator/`: a temporary CV75-compatible service used only while the
  physical CV75 implementation is unavailable.

The simulator must keep the same REST contract as `../cv75/openapi.yaml` so it
can be replaced by a real CV75 address without changing the Web or Vlog code.
