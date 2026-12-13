# MINDWIRE Track C Execution Plan (Locked)

Workspace: `~/qnx-hackathon/work/mindwire`
Reference mood board (attach ONLY in Pass 2 & Pass 3): `docs/visual/reference_cockpit.png`

---

## COMMON HEADER (Paste at the top of EVERY Pass chat — Passes 1 to 5)

PROJECT: MINDWIRE Track C. Create/edit files ONLY inside `host/bridge/` and `host/web/`.
NEVER read, list, search, or edit files under `host/web/vendor/` or `host/web/assets/`.
NEVER modify anything in `include/`, `core/`, `lib/`, `qnx/`, `host/sim/`, `scripts/`, `tests/`, `Makefile`, `docs/`, `evidence/`, or `recordings/`.
Rules: `docs/HANDOFF.md` Section A is law. Exact field names come ONLY from `docs/telemetry_v1.schema.json`: read it ONCE, never guess keys.
Offline vendor files, `host/bridge/node_modules/ws`, and `.glb` assets already exist — NEVER download anything, NEVER use a CDN, use plain ES modules + `<script type="importmap">`, no build tool.
Exact pre-installed vendor paths (do NOT scan `vendor/`):
- Import map:
  `"three": "./vendor/three/build/three.module.js"`
  `"three/addons/": "./vendor/three/jsm/"`
  (standard addons: `three/addons/loaders/GLTFLoader.js`, `three/addons/environments/RoomEnvironment.js`, `three/addons/postprocessing/EffectComposer.js`, `three/addons/postprocessing/RenderPass.js`, `three/addons/postprocessing/UnrealBloomPass.js`, `three/addons/postprocessing/OutputPass.js`)
- MediaPipe: `./vendor/mediapipe/vision_bundle.mjs`, WASM dir `./vendor/mediapipe/wasm`, model `./vendor/mediapipe/face_landmarker.task`
- Assets: `./assets/ego_sedan.glb`, `./assets/semi_truck.glb`
Token rules: work single-agent (no subagents), do not re-read files you just wrote, edit with small diffs instead of full rewrites, no long explanations — at the end print ONLY: files changed, how to run, what to check.
Do ONLY this pass, then stop.

---

## PASS 1 (New Chat 1 — No Image): Bridge + Debug Page

PASS 1: Build `host/bridge/server.js` (Node 24 + `ws`, ESM or CJS) and `host/web/debug.html`.
- Serve `host/web/` over HTTP and WebSocket hub `/ws` on `MW_HTTP_HOST` (default `127.0.0.1`) port `8080`.
- Security rule: If `MW_HTTP_HOST` is not `127.0.0.1`, accept `ctl` lines ONLY from `127.0.0.1` / `::1` clients.
- TCP `127.0.0.1:7001` out (`wheel` NDJSON only) and TCP `127.0.0.1:7002` in (forward every incoming line unchanged to all WS clients) + out (`ctl` NDJSON).
- Reconnect each TCP port every 1 s when closed; keep serving HTTP/WS and notify browsers of bridge connection state.
- Validate outgoing `wheel` and `ctl` strictly against `docs/telemetry_v1.schema.json`: integers only (`Math.round`), exact schema keys, clamp `wheel_mrad` to `-9000..9000`, `seq` +1 per line, max 60 Hz; omit `eyes_open`/`face` whenever camera is inactive (never default `false`).
- Support `--capture <path>` CLI flag (e.g. `node host/bridge/server.js --capture host/bridge_capture.ndjson`) writing both outgoing and incoming NDJSON lines.
- `host/web/debug.html`: raw NDJSON viewer + 1-click buttons for every `ctl` enum in the schema.
Done when: `mw_hostsim` shows `client on 7001`, `client on 7002`, and ZERO `dropped a line`.

---

## PASS 2 (New Chat 2 — Attach `docs/visual/reference_cockpit.png`): 3D Scene From Fixture

PASS 2: Build `host/web/index.html`, `host/web/scene.js`, and base `host/web/styles.css` (do NOT touch `host/bridge/`).
Attached image is look + camera mood board ONLY (ignore the opposite carriageway on the left of the image).
- Coordinate convention (right-handed Three.js `+Y` up, travel direction `-Z`):
  * Forward = `-Z`, LEFT = `-X`, RIGHT = `+X`.
  * Map telemetry lateral offset as `world_x = -d_mm / 1000` so `d_mm > 0` is LEFT (`-X`), lane 0 centre is `x = 0`, lane 1 (left lane) is `x < 0`, and the 3 m right shoulder is `x > +lane_width/2`.
  * Camera: 3/4 left-rear chase at ego + `(-3.0, 3.5, +9.0)` m looking at ego + `(0, 1.0, -20.0)` m (~60 deg FOV, gentle damped follow).
- Road: EXACTLY 2 travel lanes + 3 m right paved shoulder (solid white edge line + metal guardrail + dark grass) + left concrete median barrier with ONLY dark trees/void beyond it (NO opposite road, NO oncoming traffic). Dashed white lane divider, scrolling damp asphalt (roughness ~0.3), sparse sodium-white streetlights with ground light-pool decals, deep navy `FogExp2`, `ACESFilmicToneMapping`, `PMREMGenerator` + `RoomEnvironment`, subtle emissive-only bloom, DPR capped at `1.5`, soft contact-shadow planes (no heavy shadow maps).
- Models: load `./assets/ego_sedan.glb` (metallic cyan clear-coat) + cloned translucent RED additive/wireframe ghost twin, and `./assets/semi_truck.glb` (dark unbranded semi).
- Orientation & normalization rule (MANDATORY): After loading each `.glb`, detect its long axis from `Box3` and rotate in code so the front faces `-Z`; normalize ground to `y = 0` and scale (`4.7 m` sedan, `16.5 m` truck); `console.log` the exact rotation and scale applied for each model.
- Replay `./fixtures/freeze.ndjson` in real time when `?fixture=1` (default to fixture mode in this pass). Drive ego, twin, targets, and road strictly from `state` fields — nothing hardcoded.
Done when: 60 FPS on `?fixture=1`, ego moves left when `d_mm` grows, truck appears at its exact telemetry position.

---

## PASS 3 (New Chat 3 — Attach `docs/visual/reference_cockpit.png`): Smoked-Glass HUD

PASS 3: Build `host/web/hud.js` and update `host/web/styles.css` + `host/web/index.html` (do NOT touch `host/bridge/`).
Match the smoked-glass edge HUD layout of the attached reference (center 65% viewport unobstructed, monospace `tabular-nums`, thin bright borders). Bind every value strictly from telemetry lines — zero fake numbers:
- Top-left: `MINDWIRE · QNX 8.0.0` (or host sim per `hello.uname`), large speed `km/h`, decel `m/s²`, `MIND SCORE` bar, `AI TRUST` bar, live Canvas 2D `1 kHz ClockCycles` waveform + `p99` / late count labelled `"host sim"` if `hello.uname` ends with `(MINDWIRE host sim, not QNX)`, else `"QNX (QEMU)"`.
- Top-center: `AUTHORITY` (`DRIVER`/`RESCUE`/`FALLBACK`), `phase`, `LANE CHANGE IN X.X s` (`lc_countdown_ms`), and `BLOCKED` badge when `rear_decel_req_mm_s2 == 2147483647` (NEVER print `2147483647` as a number).
- Top-right (`TODAY'S CHECKS`): slot for live camera PiP (wired in Pass 5) + live steering dial (`wheel_mrad`, `NO INPUT` when absent).
- Bottom strip: `≤ 4.0 m/s² DECEL` · `≤ 1.0 m/s² LAT` · `REAR ≤ 3.7 m/s²`, live `proc` dots (`plantd`, `arbiterd`, `rescue_aid`, `driver_detd`), and right end `"Ed25519 signed chain"` (show `"unsigned"` if `evidence.sig` is all zeros; NEVER use the word `VERIFIED`).
- Permanent `SYNTHETIC` badge while `state.input.synthetic == true`, plus compact collapsible `ctl` controls & evidence drawer.

---

## PASS 4 (New Chat 4 — No Image): 3D ADAS Overlays + Rising-Edge Audio

PASS 4: Add live 3D overlays and audio in `host/web/scene.js` + `host/web/hud.js` (small targeted diffs only; do NOT rewrite `scene.js`).
STRICT COLOUR LAW: RED = red twin ONLY; AMBER = hazards + blocked zone; CYAN = ego + planned path.
- Cyan planned-path ribbon straight ahead in ego's lane during `RMF_HOLD`, curving cleanly toward the target lane/shoulder only when lane change is approved.
- Thin dim dashed cyan branch labelled `"LC WAITING"` while waiting for lane change, plus AMBER diagonal-hatched blocked zone in the target lane (`LANE CHANGE BLOCKED · REAR > 3.7 m/s²`) while blocked.
- Blinking AMBER four-corner hazards on ego when hazards are active; subtle brake glow on decel.
- Floating callout anchored to the Red Twin showing `TODAY'S DMS: EYES ✓ HANDS ✓ ACTIVE ✓` driven strictly by `twin_checks`.
- `EASE LEFT` / `EASE RIGHT` cue light from `mw.cue`, `hmi` banners (`voice_checkin`, `takeover_banner`, `handback_banner`), and WebAudio chime triggered strictly on the rising edge of `hmi.chime`.

---

## PASS 5 (New Chat 5 — No Image): Mouse, `/phone`, MediaPipe & Live `/ws`

PASS 5: Build `host/web/input.js`, `host/web/phone.html`, and `host/web/mediapipe.js`, and switch default `index.html` to live `/ws` (keeping `?fixture=1` functional).
- `input.js`: Pointer-lock Mouse-X steering (moving right = negative `wheel_mrad`, moving left = positive `wheel_mrad`; Space re-centres; NEVER bind any other keyboard key to steering). Send 60 Hz over `/ws`.
- `phone.html` (served at `/phone`): clean landscape steering wheel UI using `DeviceOrientation` / `DeviceMotion` (tilting top of phone left = positive `wheel_mrad`), tap to re-centre, 60 Hz, connecting dynamically to `ws://${location.host}/ws`.
- `mediapipe.js`: load offline `./vendor/mediapipe/vision_bundle.mjs`, `./vendor/mediapipe/wasm`, and `./vendor/mediapipe/face_landmarker.task`; run at 10–12 Hz; draw infrared-styled PiP into `TODAY'S CHECKS` with green eye box + `EYES OPEN ✓`. Emit `eyes_open` and `face` ONLY while camera is running — omit both keys completely when off, never send `false` by default.
