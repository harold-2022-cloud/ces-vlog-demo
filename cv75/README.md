# CV75 runtime

This directory is the CV75 porting boundary. Code here owns visitor capture,
capture quality decisions and retakes, the annotated H.264 RTC publisher, and
one isolated ConvoAI conversation per visitor.

CV75 needs two credential classes: a short-lived RTC token scoped to the fixed
video channel, a fresh short-lived RTC token for every visitor audio channel,
and a separate ConvoAI access token for authorized `/start` and `/stop` calls.
The Agora App Certificate stays on the trusted token issuer. No token may be
returned to Web, stored in the N1 Vlog database, or written to logs.

N1-655 may run `../n1-655/cv75-simulator/` during the demo, but production CV75
integration must implement the REST contract in `openapi.yaml` and the BSP
interfaces declared under `include/`.
