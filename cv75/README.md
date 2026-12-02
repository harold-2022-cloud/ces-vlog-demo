# CV75 runtime

This directory is the CV75 porting boundary. Code here owns visitor capture,
capture quality decisions and retakes, the annotated H.264 RTC publisher, and
one isolated ConvoAI conversation per visitor.

N1-655 may run `../n1-655/cv75-simulator/` during the demo, but production CV75
integration must implement the REST contract in `openapi.yaml` and the BSP
interfaces declared under `include/`.
