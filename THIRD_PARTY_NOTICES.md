# Third-party notices

MINDWIRE's own code is MIT (`LICENSE`). The components below keep their own licences.

| Component | Where | Version | Licence | Source |
|---|---|---|---|---|
| three.js | `host/web/vendor/three/` | r187 (`REVISION = '187'` in `build/three.core.js`) | MIT, Copyright 2010-2025 three.js authors | https://github.com/mrdoob/three.js |
| MediaPipe Tasks Vision (`vision_bundle.mjs`, `wasm/`) | `host/web/vendor/mediapipe/` | vendored copy; the bundle does not state its version | Apache License 2.0, Copyright Google LLC | https://github.com/google-ai-edge/mediapipe (npm `@mediapipe/tasks-vision`) |
| MediaPipe Face Landmarker model (`face_landmarker.task`) | `host/web/vendor/mediapipe/` | vendored copy | Apache License 2.0, Copyright Google LLC (model card: https://ai.google.dev/edge/mediapipe/solutions/vision/face_landmarker) | https://storage.googleapis.com/mediapipe-models/face_landmarker/face_landmarker/float16/latest/face_landmarker.task |
| Monocypher | `third_party/monocypher/` | 4.0.3 | dual: BSD-2-Clause or CC0-1.0 (`third_party/monocypher/LICENCE.md`), Copyright Loup Vaillant and contributors | https://monocypher.org |
| ws (bridge WebSocket server) | `host/bridge/package.json` (installed by `npm ci`, not committed) | 8.23.2 (`package-lock.json`) | MIT, Copyright Einar Otto Stangvik and contributors | https://github.com/websockets/ws |
| Fonts | none bundled | - | - | the cockpit uses system font stacks (`ui-monospace`, `-apple-system`, `Segoe UI`, `Roboto`, ...) |

## 3D models (`host/web/assets/CREDITS.txt`)

| File | Title | Author | Licence | URL |
|---|---|---|---|---|
| `host/web/assets/ego_sedan.glb` | Sports Car | Quaternius | CC0 1.0 | https://poly.pizza/m/1mkmFkAz5v |
| `host/web/assets/truck_cab.glb` | Cargo Truck | J-Toastie | **CC-BY 3.0** (attribution required; credited in `README.md`) | https://poly.pizza/m/Fy3WI3uXNQ |

Both were modified by `host/web/tools/prep_glb.py` (details in `CREDITS.txt`). "Cargo Truck" by J-Toastie is
licensed under CC BY 3.0 (https://creativecommons.org/licenses/by/3.0/); changes: trailer and grille emblem removed,
smoothing, mesh separation, re-orientation. The earlier `semi_truck.glb` is not used by the cockpit and its source
was not recorded, so it is not distributed.

## Not redistributed

- QNX SDP 8.0 / QNX OS 8.0.0 (BlackBerry QNX licence): needed to build `make qnx` and the QEMU image; not in this
  repository.
- UAH-DriveSet and other raw datasets (`data/`, ignored): their licences forbid redistribution; only scripts and
  derived metrics are committed.
