/**
 * MINDWIRE Track C — Pass 3: Smoked-Glass Edge HUD & Controls/Evidence Drawer.
 * Strictly binds to telemetry_v1.schema.json message fields — zero fake numbers.
 */

import { SteeringPulse } from './pulse.js';

const HOST_SIM_SUFFIX = '(MINDWIRE host sim, not QNX)';
const REAR_BLOCKED_SENTINEL = 2147483647;
const INPUT_STALE_MS = 200;
const STEER_BAR_MAX_MRAD = 150; // matches input.js MAX_MRAD
const WHEEL_CUE_MAX_MRAD = 150; // matches input.js MAX_MRAD
const WHEEL_CUE_HALF_PX = 140;
const REC_ACT_AT_MS = 20000; // display only: onset is 20.0 s after the first wheel line
const REC_ACT_SHOW_MS = 2000;
const STOPPED_ZERO_SPEED_MS = 2000; // speed 0 for longer than this => "stopped" overlay
const TIMING_HISTORY_MAX = 60;
const EVIDENCE_LIST_MAX = 80;
const PROC_NAMES = ['plantd', 'arbiterd', 'rescue_aid', 'driver_detd'];

// Exact ctl enums from docs/telemetry_v1.schema.json
const CTL_SCENARIOS = ['straight', 'curve', 'highway_truck', 'volunteer_protocol'];
const CTL_DRIVERS = ['live', 'freeze', 'automatism', 'clonic', 'slow_drift', 'stuck_throttle'];
const CTL_CHAOS = [
  'rescue_kill',
  'rescue_stop',
  'rescue_cont',
  'rescue_nan',
  'rescue_hallucinate_gap',
  'cpu_hog_on',
  'cpu_hog_off',
  'breakout_probe',
  'driver_kill',
  'link_drop',
];

const REPLAY_NAME_RE = /^[A-Za-z0-9_.-]+$/;
const RECORD_NAME_RE = /^[A-Za-z0-9_-]{1,32}$/;
const ZERO_HEX_RE = /^0+$/;

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function normalizeZero(n) {
  return n === 0 ? 0 : n;
}

function setText(el, next) {
  if (el && el.textContent !== next) {
    el.textContent = next;
  }
}

function setHidden(el, hidden) {
  if (el && el.hidden !== hidden) {
    el.hidden = hidden;
  }
}

function formatHexShort(hex) {
  if (typeof hex !== 'string' || hex.length < 16) return '--';
  return `${hex.slice(0, 10)}…${hex.slice(-6)}`;
}

function formatSafeInt(v) {
  return v === REAR_BLOCKED_SENTINEL ? 'BLOCKED' : String(v);
}

function parseHelloTarget(uname) {
  if (typeof uname !== 'string' || !uname.trim()) {
    return { isHostSim: false, headerLabel: 'MINDWIRE · WAITING', timingLabel: null };
  }
  if (uname.endsWith(HOST_SIM_SUFFIX)) {
    return {
      isHostSim: true,
      headerLabel: 'MINDWIRE · HOST SIM',
      timingLabel: 'host sim',
    };
  }
  const qnxMatch = uname.match(/\bQNX\b.*?\b(\d+\.\d+(?:\.\d+)?)\b/i);
  const headerLabel = qnxMatch
    ? `MINDWIRE · QNX ${qnxMatch[1]}`
    : /\bQNX\b/i.test(uname)
      ? 'MINDWIRE · QNX'
      : `MINDWIRE · ${uname.slice(0, 22)}`;
  return {
    isHostSim: false,
    headerLabel,
    timingLabel: 'QNX (QEMU)',
  };
}

function buildSteeringTicksSvg() {
  const parts = [];
  for (let i = 0; i < 36; i++) {
    const deg = i * 10;
    const rad = ((deg - 90) * Math.PI) / 180;
    const isTop = i === 0;
    const isQuarter = i % 9 === 0;
    const isMajor = i % 3 === 0;
    const rOuter = 54;
    const rInner = isTop ? 43 : isQuarter ? 45 : isMajor ? 47.5 : 50;
    const x1 = (60 + Math.cos(rad) * rInner).toFixed(2);
    const y1 = (60 + Math.sin(rad) * rInner).toFixed(2);
    const x2 = (60 + Math.cos(rad) * rOuter).toFixed(2);
    const y2 = (60 + Math.sin(rad) * rOuter).toFixed(2);
    const cls = isTop ? 'dial-tick-top' : isMajor ? 'dial-tick-major' : 'dial-tick';
    parts.push(`<line class="${cls}" x1="${x1}" y1="${y1}" x2="${x2}" y2="${y2}" />`);
  }
  return parts.join('');
}

export class MindwireHud {
  constructor(rootEl, options = {}) {
    this.root = rootEl;
    this.mode = options.mode === 'live' ? 'live' : 'fixture';
    this.onSendCtl = typeof options.onSendCtl === 'function' ? options.onSendCtl : null;
    this.onStartDrive = typeof options.onStartDrive === 'function' ? options.onStartDrive : null;
    this.onNewTest = typeof options.onNewTest === 'function' ? options.onNewTest : null;
    this.currentScenario = null;
    this.onTogglePause = typeof options.onTogglePause === 'function' ? options.onTogglePause : null;
    this.onRestart = typeof options.onRestart === 'function' ? options.onRestart : null;
    this.externalAudio = Boolean(options.externalAudio);
    this.onAudioMuteChange = typeof options.onAudioMuteChange === 'function' ? options.onAudioMuteChange : null;

    this.hello = null;
    this.helloInfo = { isHostSim: false, headerLabel: 'MINDWIRE · WAITING', timingLabel: null };
    this.lastState = null;
    this.lastTiming = null;
    this.timingHistory = [];
    this.procMap = new Map();
    this.evidences = [];
    this.evidenceByIndex = new Map();
    this.events = [];
    this.hasUnsignedEvidence = false;
    this.hasSignedEvidence = false;

    this.bridgeState = {
      wsConnected: false,
      wheelConnected: false,
      telemetryConnected: false,
      ctlAllowed: true,
    };
    this.cameraActive = false;
    this.localWheelOverride = null;
    this.steeringPaused = false;
    this.drawerOpen = false;
    this.activeTab = 'ctl';
    this._lastWheelDeg = null;
    this._lastTimingCanvasWidth = 0;

    // Pass 4: rising-edge chime state & WebAudio context
    this._prevChimeActive = false;
    this.chimeCount = 0;
    this.audioMuted = false;
    this._audioCtx = null;

    this._buildDom();
    // DRIVER STEERING pulse takes the ClockCycles slot; ClockCycles moves below it, smaller
    {
      const tl = this.root.querySelector('.hud-top-left');
      const timing = this.root.querySelector('.hud-timing-block');
      if (tl && timing) {
        const host = document.createElement('div');
        host.className = 'hud-pulse-host';
        tl.insertBefore(host, timing);
        timing.classList.add('hud-timing-compact');
        this.pulse = new SteeringPulse(host);
      }
    }
    this._bindEvents();
    this._drawTimingCanvas();
    this._syncDrawerState();
    this._updateLinkDisplay();

    this._onResize = () => this._drawTimingCanvas();
    window.addEventListener('resize', this._onResize);

    this._onUserGesture = () => this._unlockAudio();
    window.addEventListener('pointerdown', this._onUserGesture, { passive: true });
    window.addEventListener('keydown', this._onUserGesture, { passive: true });
  }

  _buildDom() {
    this.root.innerHTML = `
      <section class="hud-panel hud-top-left" aria-label="Vehicle and QNX telemetry">
        <div class="hud-title" id="hud-header-title">MINDWIRE · WAITING</div>
        <div class="hud-speed-block">
          <div class="hud-speed-row">
            <span class="hud-speed-val" id="hud-speed">--</span>
            <span class="hud-speed-unit">km/h</span>
          </div>
          <div class="hud-decel" id="hud-decel">decel -- m/s²</div>
        </div>

        <div class="hud-divider"></div>

        <div class="hud-metric">
          <div class="hud-metric-head">
            <span class="hud-metric-label">MIND SCORE <span class="hud-metric-raw" id="hud-score-val">--</span></span>
            <span class="hud-metric-pct" id="hud-score-pct">--%</span>
          </div>
          <div class="hud-bar-track">
            <div class="hud-bar-fill hud-bar-amber" id="hud-score-fill" style="width: 0%"></div>
          </div>
        </div>

        <div class="hud-metric">
          <div class="hud-metric-head">
            <span class="hud-metric-label">AI TRUST <span class="hud-metric-raw" id="hud-trust-val">--</span></span>
            <span class="hud-metric-pct" id="hud-trust-pct">--%</span>
          </div>
          <div class="hud-bar-track">
            <div class="hud-bar-fill hud-bar-cyan" id="hud-trust-fill" style="width: 0%"></div>
          </div>
        </div>

        <div class="hud-timing-block">
          <div class="hud-timing-label">1 kHz ClockCycles</div>
          <div class="hud-timing-well">
            <canvas id="hud-timing-canvas" class="hud-timing-canvas"></canvas>
          </div>
          <div class="hud-timing-meta" id="hud-timing-meta">p99 -- ms · -- late</div>
        </div>
      </section>

      <div class="hud-top-center-wrap">
        <section class="hud-panel hud-top-center" aria-label="Authority and manoeuvre phase">
          <span class="hud-tc-item">
            <span class="hud-tc-key">AUTHORITY:</span>
            <strong class="hud-tc-val" id="hud-authority">--</strong>
          </span>
          <span class="hud-pipe" aria-hidden="true">|</span>
          <span class="hud-tc-item hud-tc-phase" id="hud-phase">--</span>
          <span class="hud-pipe" id="hud-lc-sep" aria-hidden="true" hidden>|</span>
          <span class="hud-tc-item hud-tc-countdown" id="hud-lc-countdown" hidden>LANE CHANGE IN 0.0 s</span>
          <span class="hud-pipe" id="hud-blocked-sep" aria-hidden="true" hidden>|</span>
          <span class="hud-tc-item hud-badge-blocked" id="hud-blocked" hidden>BLOCKED</span>
        </section>

        <div class="hud-synthetic-badge" id="hud-synthetic-badge" data-synthetic="false" hidden>
          <span class="hud-synth-dot" aria-hidden="true"></span>
          <span>SYNTHETIC</span>
        </div>

        <div class="hud-cue-light" id="hud-cue-light" data-cue="NONE" hidden>
          <span class="hud-cue-arrow" id="hud-cue-arrow-l" aria-hidden="true">◀</span>
          <span class="hud-cue-text" id="hud-cue-text">EASE LEFT</span>
          <span class="hud-cue-arrow" id="hud-cue-arrow-r" aria-hidden="true">▶</span>
        </div>

        <div class="hud-hmi-stack" id="hud-hmi-stack">
          <div class="hud-hmi-banner hud-hmi-checkin" id="hud-banner-checkin" data-hmi="voice_checkin" hidden>
            <span class="hud-hmi-dot" aria-hidden="true"></span>
            <span>VOICE CHECK-IN · DRIVER RESPONSE REQUESTED</span>
          </div>
          <div class="hud-hmi-banner hud-hmi-takeover" id="hud-banner-takeover" data-hmi="takeover_banner" hidden>
            <span class="hud-hmi-dot" aria-hidden="true"></span>
            <span id="hud-banner-takeover-text">MINDWIRE TAKEOVER · GUIDING TO SAFE STOP</span>
          </div>
          <div class="hud-hmi-banner hud-hmi-handback" id="hud-banner-handback" data-hmi="handback_banner" hidden>
            <span class="hud-hmi-dot" aria-hidden="true"></span>
            <span>HANDBACK · DRIVER AUTHORITY RESTORED</span>
          </div>
        </div>
      </div>

      <section class="hud-panel hud-top-right" aria-label="Today's checks">
        <div class="hud-card-head">
          <div class="hud-title">TODAY'S CHECKS</div>
          <button type="button" class="hud-mini-btn hud-cam-toggle" id="hud-btn-cam" aria-pressed="false" title="Toggle local offline MediaPipe webcam check">CAM OFF</button>
        </div>
        <div class="hud-checks-grid">
          <div class="hud-check-col">
            <div class="hud-cam-frame" id="hud-camera-slot">
              <video id="hud-camera-video" playsinline muted hidden></video>
              <canvas id="hud-camera-canvas" class="hud-cam-canvas" width="224" height="224"></canvas>
              <div class="hud-cam-placeholder" id="hud-camera-placeholder">
                <svg viewBox="0 0 48 48" class="hud-cam-reticle" aria-hidden="true">
                  <path d="M10 17V12a2 2 0 0 1 2-2h5M31 10h5a2 2 0 0 1 2 2v5M38 31v5a2 2 0 0 1-2 2h-5M17 38h-5a2 2 0 0 1-2-2v-5" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"/>
                  <circle cx="24" cy="21" r="5" fill="none" stroke="currentColor" stroke-width="1.5"/>
                  <path d="M15.5 34c1.6-4.4 5-6.5 8.5-6.5s6.9 2.1 8.5 6.5" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round"/>
                </svg>
                <span>CAM PIP</span>
              </div>
            </div>
            <div class="hud-check-caption hud-muted" id="hud-camera-status">CAMERA OFF</div>
          </div>

          <div class="hud-check-col">
            <div class="hud-wheel-frame">
              <svg class="hud-wheel-svg" viewBox="0 0 120 120" aria-label="Steering wheel angle">
                <circle class="dial-outer-ring" cx="60" cy="60" r="54" />
                ${buildSteeringTicksSvg()}
                <g id="hud-wheel-rotor" transform="rotate(0 60 60)">
                  <circle class="wheel-rim" cx="60" cy="60" r="36" />
                  <line class="wheel-top-spoke" x1="60" y1="24" x2="60" y2="51" />
                  <line class="wheel-side-spoke" x1="25" y1="62" x2="51" y2="62" />
                  <line class="wheel-side-spoke" x1="69" y1="62" x2="95" y2="62" />
                  <line class="wheel-side-spoke" x1="60" y1="69" x2="60" y2="95" />
                  <circle class="wheel-top-dot" cx="60" cy="24" r="2.7" />
                  <circle class="wheel-hub" cx="60" cy="60" r="9.5" />
                </g>
              </svg>
            </div>
            <div class="hud-wheel-title">WHEEL</div>
            <div class="hud-wheel-readout" id="hud-wheel-readout">-- mrad · NO INPUT</div>
          </div>
        </div>
        <button type="button" class="hud-steer-btn" id="hud-btn-steer" aria-pressed="false">Click to Steer (Mouse)</button>
      </section>

      <aside class="hud-panel hud-drawer" id="hud-drawer" aria-label="Controls and evidence drawer" hidden>
        <div class="hud-drawer-head">
          <div class="hud-drawer-tabs" role="tablist">
            <button type="button" class="hud-tab active" data-tab="ctl" role="tab" aria-selected="true">Controls (ctl)</button>
            <button type="button" class="hud-tab" data-tab="evidence" role="tab" aria-selected="false">
              Evidence <span class="hud-pill-count" id="hud-drawer-ev-count">0</span>
            </button>
          </div>
          <button type="button" class="hud-icon-btn" id="hud-drawer-close" title="Close drawer">×</button>
        </div>

        <div class="hud-drawer-body">
          <div class="hud-tab-pane" id="hud-pane-ctl">
            <div class="hud-ctl-group">
              <div class="hud-ctl-label">record</div>
              <div class="hud-ctl-inline">
                <input type="text" id="hud-ctl-rec-name" value="cockpit_rec" maxlength="32" placeholder="session_name" aria-label="Recording name" />
                <button type="button" class="hud-ctl-btn" id="hud-ctl-rec-start">start</button>
                <button type="button" class="hud-ctl-btn" id="hud-ctl-rec-stop">stop</button>
              </div>
            </div>

            <div class="hud-ctl-banner" id="hud-ctl-banner"></div>

            <div class="hud-ctl-group">
              <div class="hud-ctl-label">scenario</div>
              <div class="hud-btn-grid" id="hud-ctl-scenario"></div>
            </div>

            <div class="hud-ctl-group">
              <div class="hud-ctl-label">driver</div>
              <div class="hud-btn-grid" id="hud-ctl-driver"></div>
              <div class="hud-ctl-inline">
                <input type="text" id="hud-ctl-replay-name" value="freeze.jsonl" maxlength="57" placeholder="file.jsonl" aria-label="Replay file name" />
                <button type="button" class="hud-ctl-btn" id="hud-ctl-replay-btn">replay:</button>
              </div>
            </div>

            <div class="hud-ctl-group">
              <div class="hud-ctl-label">chaos</div>
              <div class="hud-btn-grid" id="hud-ctl-chaos"></div>
            </div>

            <div class="hud-ctl-feedback" id="hud-ctl-feedback">Ready</div>
          </div>

          <div class="hud-tab-pane" id="hud-pane-evidence" hidden>
            <div class="hud-ev-summary">
              <span id="hud-ev-chain-summary">0 records · awaiting evidence</span>
              <span class="hud-muted" id="hud-ev-links-summary">links: --</span>
            </div>
            <div class="hud-ev-list" id="hud-ev-list">
              <div class="hud-ev-empty">No evidence records received yet.</div>
            </div>
          </div>
        </div>
      </aside>

      <div class="hud-rec-overlay" id="hud-rec-overlay" aria-live="polite" hidden>
        <div class="hud-rec-clock" id="hud-rec-clock">REC --:--</div>
        <div class="hud-rec-act" id="hud-rec-act" hidden>ACT NOW</div>
      </div>
      <div class="hud-stopped-overlay" id="hud-stopped-overlay" role="status" hidden>Car stopped by MINDWIRE · click NEW TEST</div>
      <div class="hud-centre-line" aria-hidden="true"></div>
      <div class="hud-wheel-cue" id="hud-wheel-cue" aria-label="Wheel angle"><span class="hud-wheel-cue-dot"></span><span class="hud-wheel-cue-val" id="hud-wheel-cue-val">0</span></div>

      <div class="hud-steer-dock" aria-label="Drive start and steering indicator">
        <div class="hud-steer-paused" id="hud-steer-paused" hidden>STEERING PAUSED · window not focused</div>
        <button type="button" class="hud-drive-btn hud-new-test" id="hud-btn-drive" title="Restart the current scenario: new world, wheel filter to 0">NEW TEST</button>
        <div class="hud-steer-bar" id="hud-steer-bar" aria-label="Steering angle">
          <div class="hud-steer-bar-track">
            <div class="hud-steer-bar-center" aria-hidden="true"></div>
            <div class="hud-steer-bar-marker" id="hud-steer-marker"></div>
          </div>
        </div>
      </div>

      <footer class="hud-bottom-bar" aria-label="Safety bounds and system status">
        <div class="hud-panel hud-mini-pill hud-link-pill" id="hud-link-pill">
          <span class="hud-link-dot" id="hud-link-dot"></span>
          <span class="hud-link-label" id="hud-link-label">FIXTURE</span>
          <span class="hud-mini-sep" aria-hidden="true">·</span>
          <span class="hud-muted" id="hud-sim-time">0.0s</span>
          <span class="hud-mini-sep" aria-hidden="true">·</span>
          <span class="hud-muted" id="hud-fps">-- FPS</span>
          <button type="button" class="hud-mini-btn" id="hud-btn-pause" title="Pause or resume fixture">❚❚</button>
          <button type="button" class="hud-mini-btn" id="hud-btn-restart" title="Restart fixture">↺</button>
          <button type="button" class="hud-mini-btn" id="hud-btn-audio" title="Toggle WebAudio chime (click to unlock/mute)" aria-pressed="false">🔊</button>
        </div>

        <div class="hud-panel hud-bottom-strip">
          <span class="hud-limit" id="hud-lim-decel">≤ 4.0 m/s² DECEL</span>
          <span class="hud-limit" id="hud-lim-lat">≤ 1.0 m/s² LAT</span>
          <span class="hud-limit" id="hud-lim-rear">REAR ≤ 3.7 m/s²</span>
          <span class="hud-dot-sep" aria-hidden="true">·</span>
          <span class="hud-procs" id="hud-procs">
            ${PROC_NAMES.map(
              (name) =>
                `<span class="hud-proc" data-proc="${name}" title="${name}: awaiting proc telemetry"><span class="hud-proc-dot" data-state="unknown"></span><span>${name}</span></span>`
            ).join('')}
          </span>
          <span class="hud-dot-sep" aria-hidden="true">·</span>
          <button type="button" class="hud-chain-btn hud-muted" id="hud-chain-status" title="Open evidence chain drawer">Ed25519 chain</button>
        </div>

        <button type="button" class="hud-panel hud-mini-pill hud-drawer-toggle" id="hud-drawer-btn" aria-expanded="false">
          <span>CTL · EVIDENCE</span>
          <span class="hud-pill-count" id="hud-ev-count">0</span>
          <span class="hud-chevron" id="hud-drawer-chevron">▴</span>
        </button>
      </footer>
    `;

    this.els = {
      headerTitle: this.root.querySelector('#hud-header-title'),
      speed: this.root.querySelector('#hud-speed'),
      decel: this.root.querySelector('#hud-decel'),
      scoreVal: this.root.querySelector('#hud-score-val'),
      scorePct: this.root.querySelector('#hud-score-pct'),
      scoreFill: this.root.querySelector('#hud-score-fill'),
      trustVal: this.root.querySelector('#hud-trust-val'),
      trustPct: this.root.querySelector('#hud-trust-pct'),
      trustFill: this.root.querySelector('#hud-trust-fill'),
      timingCanvas: this.root.querySelector('#hud-timing-canvas'),
      timingMeta: this.root.querySelector('#hud-timing-meta'),

      authority: this.root.querySelector('#hud-authority'),
      phase: this.root.querySelector('#hud-phase'),
      lcSep: this.root.querySelector('#hud-lc-sep'),
      lcCountdown: this.root.querySelector('#hud-lc-countdown'),
      blockedSep: this.root.querySelector('#hud-blocked-sep'),
      blocked: this.root.querySelector('#hud-blocked'),
      syntheticBadge: this.root.querySelector('#hud-synthetic-badge'),
      cueLight: this.root.querySelector('#hud-cue-light'),
      cueArrowL: this.root.querySelector('#hud-cue-arrow-l'),
      cueArrowR: this.root.querySelector('#hud-cue-arrow-r'),
      cueText: this.root.querySelector('#hud-cue-text'),
      bannerCheckin: this.root.querySelector('#hud-banner-checkin'),
      bannerTakeover: this.root.querySelector('#hud-banner-takeover'),
      bannerTakeoverText: this.root.querySelector('#hud-banner-takeover-text'),
      bannerHandback: this.root.querySelector('#hud-banner-handback'),

      cameraSlot: this.root.querySelector('#hud-camera-slot'),
      cameraVideo: this.root.querySelector('#hud-camera-video'),
      cameraCanvas: this.root.querySelector('#hud-camera-canvas'),
      cameraPlaceholder: this.root.querySelector('#hud-camera-placeholder'),
      cameraStatus: this.root.querySelector('#hud-camera-status'),
      btnCam: this.root.querySelector('#hud-btn-cam'),
      btnSteer: this.root.querySelector('#hud-btn-steer'),
      wheelRotor: this.root.querySelector('#hud-wheel-rotor'),
      wheelReadout: this.root.querySelector('#hud-wheel-readout'),
      steerPaused: this.root.querySelector('#hud-steer-paused'),
      btnDrive: this.root.querySelector('#hud-btn-drive'),
      steerMarker: this.root.querySelector('#hud-steer-marker'),
      wheelCue: this.root.querySelector('#hud-wheel-cue'),
      recOverlay: this.root.querySelector('#hud-rec-overlay'),
      recClock: this.root.querySelector('#hud-rec-clock'),
      recAct: this.root.querySelector('#hud-rec-act'),
      stoppedOverlay: this.root.querySelector('#hud-stopped-overlay'),
      wheelCueVal: this.root.querySelector('#hud-wheel-cue-val'),

      limDecel: this.root.querySelector('#hud-lim-decel'),
      limLat: this.root.querySelector('#hud-lim-lat'),
      limRear: this.root.querySelector('#hud-lim-rear'),
      chainStatus: this.root.querySelector('#hud-chain-status'),

      linkDot: this.root.querySelector('#hud-link-dot'),
      linkLabel: this.root.querySelector('#hud-link-label'),
      simTime: this.root.querySelector('#hud-sim-time'),
      fps: this.root.querySelector('#hud-fps'),
      btnPause: this.root.querySelector('#hud-btn-pause'),
      btnRestart: this.root.querySelector('#hud-btn-restart'),
      btnAudio: this.root.querySelector('#hud-btn-audio'),

      drawer: this.root.querySelector('#hud-drawer'),
      drawerBtn: this.root.querySelector('#hud-drawer-btn'),
      drawerClose: this.root.querySelector('#hud-drawer-close'),
      drawerChevron: this.root.querySelector('#hud-drawer-chevron'),
      evCount: this.root.querySelector('#hud-ev-count'),
      drawerEvCount: this.root.querySelector('#hud-drawer-ev-count'),
      paneCtl: this.root.querySelector('#hud-pane-ctl'),
      paneEvidence: this.root.querySelector('#hud-pane-evidence'),
      ctlBanner: this.root.querySelector('#hud-ctl-banner'),
      ctlFeedback: this.root.querySelector('#hud-ctl-feedback'),
      ctlReplayName: this.root.querySelector('#hud-ctl-replay-name'),
      ctlReplayBtn: this.root.querySelector('#hud-ctl-replay-btn'),
      ctlRecName: this.root.querySelector('#hud-ctl-rec-name'),
      ctlRecStart: this.root.querySelector('#hud-ctl-rec-start'),
      ctlRecStop: this.root.querySelector('#hud-ctl-rec-stop'),
      evChainSummary: this.root.querySelector('#hud-ev-chain-summary'),
      evLinksSummary: this.root.querySelector('#hud-ev-links-summary'),
      evList: this.root.querySelector('#hud-ev-list'),
    };

    this.procEls = new Map();
    for (const name of PROC_NAMES) {
      const container = this.root.querySelector(`.hud-proc[data-proc="${name}"]`);
      const dot = container ? container.querySelector('.hud-proc-dot') : null;
      this.procEls.set(name, { container, dot });
    }

    this._populateCtlButtons('#hud-ctl-scenario', 'scenario', CTL_SCENARIOS, false);
    this._populateCtlButtons('#hud-ctl-driver', 'driver', CTL_DRIVERS, false);
    this._populateCtlButtons('#hud-ctl-chaos', 'chaos', CTL_CHAOS, true);

    if (this.mode !== 'fixture') {
      setHidden(this.els.btnPause, true);
      setHidden(this.els.btnRestart, true);
    }
  }

  _populateCtlButtons(selector, cmd, args, isDanger) {
    const container = this.root.querySelector(selector);
    if (!container) return;
    for (const arg of args) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = isDanger ? 'hud-ctl-btn hud-ctl-danger' : 'hud-ctl-btn';
      btn.textContent = arg;
      btn.addEventListener('click', () => this._emitCtl(cmd, arg));
      container.appendChild(btn);
    }
  }

  _bindEvents() {
    this.els.drawerBtn.addEventListener('click', () => {
      this.drawerOpen = !this.drawerOpen;
      this._syncDrawerState();
    });

    this.els.drawerClose.addEventListener('click', () => {
      this.drawerOpen = false;
      this._syncDrawerState();
    });

    this.els.chainStatus.addEventListener('click', () => {
      this.activeTab = 'evidence';
      this.drawerOpen = true;
      this._syncDrawerState();
    });

    for (const tabBtn of this.root.querySelectorAll('.hud-tab')) {
      tabBtn.addEventListener('click', () => {
        this.activeTab = tabBtn.dataset.tab || 'ctl';
        this._syncDrawerState();
      });
    }

    this.els.ctlReplayBtn.addEventListener('click', () => {
      const name = this.els.ctlReplayName.value.trim();
      if (!REPLAY_NAME_RE.test(name)) {
        this._setCtlFeedback('Invalid replay filename (A-Z, a-z, 0-9, _, ., -)', true);
        return;
      }
      this._emitCtl('driver', `replay:${name}`);
    });

    this.els.ctlRecStart.addEventListener('click', () => {
      const name = this.els.ctlRecName.value.trim();
      if (!RECORD_NAME_RE.test(name)) {
        this._setCtlFeedback('Invalid record name (1-32 chars: A-Z, a-z, 0-9, _, -)', true);
        return;
      }
      if (this._emitCtl('record', `start:${name}`)) {
        this._recArm();
      }
    });

    this.els.ctlRecStop.addEventListener('click', () => {
      this._emitCtl('record', 'stop');
      this._recReset();
    });

    this.els.btnPause.addEventListener('click', () => {
      if (!this.onTogglePause) return;
      const isPaused = Boolean(this.onTogglePause());
      setText(this.els.btnPause, isPaused ? '▶' : '❚❚');
    });

    this.els.btnRestart.addEventListener('click', () => {
      if (!this.onRestart) return;
      this.onRestart();
      setText(this.els.btnPause, '❚❚');
    });

    this.els.btnAudio.addEventListener('click', () => {
      this._unlockAudio();
      this.audioMuted = !this.audioMuted;
      setText(this.els.btnAudio, this.audioMuted ? '🔇' : '🔊');
      this.els.btnAudio.setAttribute('aria-pressed', String(this.audioMuted));
      if (this.onAudioMuteChange) this.onAudioMuteChange(this.audioMuted);
    });

    this.els.btnDrive.addEventListener('click', (ev) => {
      // Restart the scenario that is running (any phase); the scenario ctl also resets the input filter.
      const cur = (this.lastState && this.lastState.scenario) || this.currentScenario;
      this._emitCtl('scenario', CTL_SCENARIOS.includes(cur) ? cur : 'highway_truck');
      if (this.onNewTest) this.onNewTest();
      this._speedZeroSinceMs = null;
      setHidden(this.els.stoppedOverlay, true);
      if (this.onStartDrive) {
        this.onStartDrive(ev);
      }
      this.els.btnDrive.blur();
    });
  }

  _ensureAudioContext() {
    if (this._audioCtx) return this._audioCtx;
    const AudioCtx = window.AudioContext || window.webkitAudioContext;
    if (!AudioCtx) return null;
    try {
      this._audioCtx = new AudioCtx();
    } catch {
      return null;
    }
    return this._audioCtx;
  }

  _unlockAudio() {
    const ctx = this._ensureAudioContext();
    if (ctx && ctx.state === 'suspended') {
      ctx.resume().catch(() => {});
    }
  }

  _scheduleChimeTones(ctx) {
    const now = ctx.currentTime + 0.005;
    const tones = [
      { freq: 880.0, start: 0.0, dur: 0.19, gain: 0.15 },
      { freq: 1174.66, start: 0.115, dur: 0.27, gain: 0.16 },
    ];
    for (const tone of tones) {
      const t0 = now + tone.start;
      const t1 = t0 + tone.dur;

      const oscMain = ctx.createOscillator();
      const oscHarm = ctx.createOscillator();
      const env = ctx.createGain();
      const harmGain = ctx.createGain();

      oscMain.type = 'sine';
      oscMain.frequency.setValueAtTime(tone.freq, t0);

      oscHarm.type = 'triangle';
      oscHarm.frequency.setValueAtTime(tone.freq * 2.0, t0);
      harmGain.gain.setValueAtTime(0.18, t0);

      env.gain.setValueAtTime(0.0001, t0);
      env.gain.linearRampToValueAtTime(tone.gain, t0 + 0.009);
      env.gain.exponentialRampToValueAtTime(0.0001, t1);

      oscMain.connect(env);
      oscHarm.connect(harmGain);
      harmGain.connect(env);
      env.connect(ctx.destination);

      oscMain.start(t0);
      oscHarm.start(t0);
      oscMain.stop(t1 + 0.02);
      oscHarm.stop(t1 + 0.02);
    }
  }

  _playChime() {
    this.chimeCount++;
    if (this.externalAudio || this.audioMuted) return;
    const ctx = this._ensureAudioContext();
    if (!ctx) return;

    if (ctx.state === 'running') {
      this._scheduleChimeTones(ctx);
    } else if (ctx.state === 'suspended') {
      const triggeredAt = performance.now();
      ctx
        .resume()
        .then(() => {
          // Only play if unlocked immediately — never fire stale delayed chimes later
          if (!this.audioMuted && ctx.state === 'running' && performance.now() - triggeredAt < 120) {
            this._scheduleChimeTones(ctx);
          }
        })
        .catch(() => {});
    }
  }

  _syncDrawerState() {
    setHidden(this.els.drawer, !this.drawerOpen);
    this.els.drawerBtn.setAttribute('aria-expanded', String(this.drawerOpen));
    setText(this.els.drawerChevron, this.drawerOpen ? '▾' : '▴');

    const isCtl = this.activeTab === 'ctl';
    setHidden(this.els.paneCtl, !isCtl);
    setHidden(this.els.paneEvidence, isCtl);

    for (const tabBtn of this.root.querySelectorAll('.hud-tab')) {
      const active = tabBtn.dataset.tab === this.activeTab;
      tabBtn.classList.toggle('active', active);
      tabBtn.setAttribute('aria-selected', String(active));
    }
  }

  _emitCtl(cmd, arg) {
    if (!this.onSendCtl) {
      this._setCtlFeedback('Live WS inactive (fixture mode) — open / to send live ctl', true);
      return false;
    }
    const ok = this.onSendCtl(cmd, arg);
    if (ok === false) {
      this._setCtlFeedback(`Not sent (${cmd}:${arg}) — bridge disconnected or ctl denied`, true);
      return false;
    }
    this._setCtlFeedback(`Sent ctl ${cmd} → ${arg}`, false);
    return true;
  }

  // Record helper (display only). Clock starts at the first wheel line sent after `record start:NAME`.
  _recArm() {
    this._recReset();
    this._recArmed = true;
    const AC = window.AudioContext || window.webkitAudioContext;
    if (!this._recAudio && AC) {
      try {
        this._recAudio = new AC(); // created inside the click so the beep is allowed to play
      } catch {
        this._recAudio = null;
      }
    }
    if (this._recAudio && this._recAudio.state === 'suspended') {
      this._recAudio.resume().catch(() => {});
    }
    setText(this.els.recClock, 'REC --:--');
    if (this.els.recOverlay) this.els.recOverlay.hidden = false;
  }

  noteWheelSent() {
    if (!this._recArmed || this._recT0 != null) return;
    this._recT0 = performance.now();
    this._recTickId = setInterval(() => this._recRender(), 100);
    this._recActId = setTimeout(() => this._recActNow(), REC_ACT_AT_MS);
    this._recRender();
  }

  _recRender() {
    if (this._recT0 == null) return;
    const s = Math.floor((performance.now() - this._recT0) / 1000);
    const mm = String(Math.floor(s / 60)).padStart(2, '0');
    const ss = String(s % 60).padStart(2, '0');
    setText(this.els.recClock, `REC ${mm}:${ss}`);
  }

  _recActNow() {
    this._recActId = null;
    if (this.els.recAct) this.els.recAct.hidden = false;
    this._recActHideId = setTimeout(() => {
      this._recActHideId = null;
      if (this.els.recAct) this.els.recAct.hidden = true;
    }, REC_ACT_SHOW_MS);
    const ctx = this._recAudio;
    if (!ctx) return;
    try {
      const osc = ctx.createOscillator();
      const gain = ctx.createGain();
      osc.frequency.value = 880;
      gain.gain.value = 0.2;
      osc.connect(gain);
      gain.connect(ctx.destination);
      const t = ctx.currentTime;
      osc.start(t);
      osc.stop(t + 0.18);
    } catch {
      /* beep is best-effort */
    }
  }

  _recReset() {
    clearInterval(this._recTickId);
    clearTimeout(this._recActId);
    clearTimeout(this._recActHideId);
    this._recTickId = null;
    this._recActId = null;
    this._recActHideId = null;
    this._recArmed = false;
    this._recT0 = null;
    if (this.els.recOverlay) this.els.recOverlay.hidden = true;
    if (this.els.recAct) this.els.recAct.hidden = true;
  }

  _setCtlFeedback(msg, isError) {
    setText(this.els.ctlFeedback, msg);
    this.els.ctlFeedback.classList.toggle('hud-err', Boolean(isError));
  }

  _updateLinkDisplay() {
    if (this.mode === 'fixture') {
      this.els.linkDot.dataset.state = 'fixture';
      setText(this.els.linkLabel, 'FIXTURE');
      setText(
        this.els.ctlBanner,
        'Fixture replay active (?fixture=1). Open / (live mode) to send ctl over /ws.'
      );
      this.els.ctlBanner.classList.remove('hud-err');
      return;
    }

    const { wsConnected, wheelConnected, telemetryConnected, ctlAllowed } = this.bridgeState;
    if (!wsConnected) {
      this.els.linkDot.dataset.state = 'down';
      setText(this.els.linkLabel, 'DISCONNECTED');
      setText(this.els.ctlBanner, 'WebSocket disconnected — reconnecting to /ws...');
      this.els.ctlBanner.classList.add('hud-err');
    } else if (!telemetryConnected) {
      this.els.linkDot.dataset.state = 'warn';
      setText(this.els.linkLabel, 'DISCONNECTED (7002)');
      setText(
        this.els.ctlBanner,
        `Bridge connected · 7001 ${wheelConnected ? 'UP' : 'DOWN'} · 7002 DOWN`
      );
      this.els.ctlBanner.classList.add('hud-err');
    } else {
      this.els.linkDot.dataset.state = 'ok';
      setText(this.els.linkLabel, 'LIVE');
      if (!ctlAllowed) {
        setText(this.els.ctlBanner, 'Live telemetry · ctl DENIED (non-loopback client)');
        this.els.ctlBanner.classList.add('hud-err');
      } else {
        setText(
          this.els.ctlBanner,
          `Live /ws · 7001 ${wheelConnected ? 'UP' : 'DOWN'} · 7002 UP · ctl ready`
        );
        this.els.ctlBanner.classList.remove('hud-err');
      }
    }
  }

  /**
   * Public hooks for Pass 5 (MediaPipe PiP and live local steering).
   */
  getCameraSlot() {
    return {
      container: this.els.cameraSlot,
      video: this.els.cameraVideo,
      canvas: this.els.cameraCanvas,
      statusEl: this.els.cameraStatus,
      toggleBtn: this.els.btnCam,
    };
  }

  getSteerButton() {
    return this.els.btnSteer;
  }

  setCameraState({ active = false, eyesOpen = null, face = null, label = null } = {}) {
    this.cameraActive = Boolean(active);
    setHidden(this.els.cameraPlaceholder, this.cameraActive);
    document.body.classList.toggle('mw-cam-off', !this.cameraActive);
    this.els.cameraStatus.classList.remove('hud-ok', 'hud-warn', 'hud-muted');

    if (!this.cameraActive) {
      setText(this.els.cameraStatus, label || 'CAMERA OFF');
      this.els.cameraStatus.classList.add('hud-muted');
      return;
    }

    if (label) {
      setText(this.els.cameraStatus, label);
    } else if (face === false) {
      setText(this.els.cameraStatus, 'NO FACE');
      this.els.cameraStatus.classList.add('hud-warn');
      return;
    } else if (eyesOpen === true) {
      setText(this.els.cameraStatus, 'EYES OPEN ✓');
      this.els.cameraStatus.classList.add('hud-ok');
      return;
    } else if (eyesOpen === false) {
      setText(this.els.cameraStatus, 'EYES CLOSED');
      this.els.cameraStatus.classList.add('hud-warn');
      return;
    } else {
      setText(this.els.cameraStatus, 'CAMERA LIVE');
    }
    this.els.cameraStatus.classList.add(eyesOpen === false || face === false ? 'hud-warn' : 'hud-ok');
  }

  // Live only: RMF_STOPPED, or speed 0 km/h for more than STOPPED_ZERO_SPEED_MS (wall clock)
  _syncStoppedOverlay(phase, speedKmh) {
    if (!this.els.stoppedOverlay) return;
    const now = performance.now();
    if (speedKmh !== 0) {
      this._speedZeroSinceMs = null;
    } else if (this._speedZeroSinceMs == null) {
      this._speedZeroSinceMs = now;
    }
    const zeroLong = this._speedZeroSinceMs != null && now - this._speedZeroSinceMs > STOPPED_ZERO_SPEED_MS;
    setHidden(this.els.stoppedOverlay, !(this.mode === 'live' && (phase === 'RMF_STOPPED' || zeroLong)));
  }

  setSteeringPaused(paused) {
    this.steeringPaused = Boolean(paused);
    setHidden(this.els.steerPaused, !this.steeringPaused);
    this._syncDriveBtnDim();
  }

  _syncDriveBtnDim() {
    if (!this.els.btnDrive) return;
    const st = this.lastState;
    const mw = st && st.mw;
    const isDriverNormal = Boolean(mw && mw.authority === 'DRIVER' && mw.phase === 'NORMAL');
    if (!isDriverNormal || this.steeringPaused) {
      this.els.btnDrive.classList.remove('hud-drive-dim');
      return;
    }
    const input = (st && st.input) || { src: 'none', age_ms: INPUT_STALE_MS + 1, synthetic: false };
    const isSynthetic = input.synthetic === true;
    const inputAbsent = !isSynthetic && (input.src === 'none' || input.age_ms > INPUT_STALE_MS);
    const steeringActive =
      this.localWheelOverride !== null || (!inputAbsent && (this.mode === 'fixture' || !isSynthetic));
    this.els.btnDrive.classList.toggle('hud-drive-dim', steeringActive);
  }

  _renderSteeringBar(wheelMrad) {
    this._renderWheelCue(wheelMrad);
    if (!this.els.steerMarker) return;
    const norm = clamp(-wheelMrad / STEER_BAR_MAX_MRAD, -1, 1);
    const pct = 50 + norm * 50;
    this.els.steerMarker.style.left = `${pct.toFixed(2)}%`;
  }

  _renderWheelCue(wheelMrad) {
    if (!this.els.wheelCue) return;
    const w = Number.isFinite(wheelMrad) ? wheelMrad : 0;
    const norm = clamp(-w / WHEEL_CUE_MAX_MRAD, -1, 1);
    this.els.wheelCue.style.left = `calc(50% + ${(norm * WHEEL_CUE_HALF_PX).toFixed(1)}px)`;
    setText(this.els.wheelCueVal, String(normalizeZero(Math.round(w))));
  }

  setLocalWheel(wheelMrad, src = null) {
    if (wheelMrad === null || wheelMrad === undefined) {
      this.localWheelOverride = null;
      const fallback = this.lastState?.ego?.hand_wheel_mrad ?? 0;
      this._renderSteeringBar(fallback);
      this._syncDriveBtnDim();
      return;
    }
    const rounded = normalizeZero(Math.round(wheelMrad));
    this.localWheelOverride = { wheelMrad: rounded, src };
    this._renderSteeringBar(rounded);
    this._syncDriveBtnDim();
  }

  setFps(fps) {
    if (Number.isFinite(fps)) {
      setText(this.els.fps, `${Math.round(fps)} FPS`);
    }
  }

  setPauseButtonState(paused) {
    setText(this.els.btnPause, paused ? '▶' : '❚❚');
  }

  setBridgeStatus(status) {
    this.bridgeState = {
      ...this.bridgeState,
      ...status,
    };
    this._updateLinkDisplay();
  }

  resetTelemetry() {
    if (this.pulse) this.pulse.reset();
    this.lastState = null;
    this.lastTiming = null;
    this.timingHistory = [];
    this.procMap.clear();
    this.evidences = [];
    this.evidenceByIndex.clear();
    this.events = [];
    this.hasUnsignedEvidence = false;
    this.hasSignedEvidence = false;
    this._prevChimeActive = false;

    setHidden(this.els.cueLight, true);
    this.els.cueLight.dataset.cue = 'NONE';
    setHidden(this.els.bannerCheckin, true);
    setHidden(this.els.bannerTakeover, true);
    setHidden(this.els.bannerHandback, true);

    for (const [name, entry] of this.procEls.entries()) {
      if (entry.dot) entry.dot.dataset.state = 'unknown';
      if (entry.container) entry.container.title = `${name}: awaiting proc telemetry`;
    }

    setText(this.els.timingMeta, 'p99 -- ms · -- late');
    this._drawTimingCanvas();
    this._updateEvidenceDisplay();
    this._syncDriveBtnDim();
  }

  /**
   * Dispatch any telemetry_v1.schema.json message or bridge_status/bridge_error.
   */
  handleMessage(msg) {
    if (!msg || typeof msg !== 'object') return;
    switch (msg.t) {
      case 'hello':
        this.updateHello(msg);
        break;
      case 'state':
        this.updateState(msg);
        break;
      case 'timing':
        this.updateTiming(msg);
        break;
      case 'proc':
        this.updateProc(msg);
        break;
      case 'evidence':
        this.addEvidence(msg);
        break;
      case 'event':
        this.addEvent(msg);
        break;
      case 'bridge_status':
        this.setBridgeStatus({
          wsConnected: true,
          wheelConnected: Boolean(msg.wheel_connected),
          telemetryConnected: Boolean(msg.telemetry_connected),
          ctlAllowed: msg.ctl_allowed !== false,
        });
        break;
      case 'bridge_error':
        this._setCtlFeedback(`Bridge error: ${msg.error || msg.message || 'rejected'}`, true);
        break;
      default:
        break;
    }
  }

  updateHello(hello) {
    this.hello = hello;
    this.helloInfo = parseHelloTarget(hello.uname);
    setText(this.els.headerTitle, this.helloInfo.headerLabel);
    this.els.headerTitle.title = `${hello.uname || ''} (${hello.build || ''})`;
    if (this.lastTiming) {
      this._renderTimingMeta(this.lastTiming);
    }
  }

  /** A new `hello` (new sim/target): clear everything tied to the old world. */
  resetForNewWorld() {
    this.resetTelemetry();
    this._recReset();
    this._speedZeroSinceMs = null;
    setHidden(this.els.stoppedOverlay, true);
  }

  updateState(state) {
    if (!state || !state.ego || !state.mw) return;
    this.lastState = state;
    if (state.scenario) this.currentScenario = state.scenario;
    if (this.pulse) this.pulse.update(state);

    const ego = state.ego;
    const mw = state.mw;
    const input = state.input || { src: 'none', age_ms: INPUT_STALE_MS + 1, synthetic: false };

    // Sim clock in mini pill
    if (typeof state.sim_ms === 'number') {
      setText(this.els.simTime, `${(state.sim_ms / 1000).toFixed(1)}s`);
    }

    // Speed km/h (speed_mm_s * 3.6 / 1000)
    const speedKmh = Math.max(0, Math.round(ego.speed_mm_s * 0.0036));
    setText(this.els.speed, String(speedKmh));
    this._syncStoppedOverlay(mw.phase, speedKmh);

    // Accel / Decel m/s^2
    const accelMs2 = ego.accel_mm_s2 / 1000;
    if (ego.accel_mm_s2 < -50) {
      setText(this.els.decel, `braking ${Math.abs(accelMs2).toFixed(1)} m/s²`);
      this.els.decel.classList.add('hud-decel-active');
    } else if (ego.accel_mm_s2 > 50) {
      setText(this.els.decel, `accel +${accelMs2.toFixed(1)} m/s²`);
      this.els.decel.classList.remove('hud-decel-active');
    } else {
      setText(this.els.decel, 'decel 0.0 m/s²');
      this.els.decel.classList.remove('hud-decel-active');
    }

    // MIND SCORE (0..1000 pm): cyan > 600, amber 300-600, red < 300
    const scorePm = clamp(Math.round(mw.score_pm), 0, 1000);
    const scorePct = Math.round(scorePm / 10);
    setText(this.els.scoreVal, String(scorePm));
    setText(this.els.scorePct, `${scorePct}%`);
    this.els.scoreFill.style.width = `${(scorePm / 10).toFixed(1)}%`;
    const scoreCyan = scorePm > 600;
    const scoreAmber = scorePm >= 300 && scorePm <= 600;
    const scoreRed = scorePm < 300;
    this.els.scoreFill.classList.toggle('hud-bar-cyan', scoreCyan);
    this.els.scoreFill.classList.toggle('hud-bar-amber', scoreAmber);
    this.els.scoreFill.classList.toggle('hud-bar-red', scoreRed);
    this.els.scorePct.classList.toggle('hud-text-cyan', scoreCyan);
    this.els.scorePct.classList.toggle('hud-text-amber', scoreAmber);
    this.els.scorePct.classList.toggle('hud-text-red', scoreRed);

    // AI TRUST (0..1000 pm)
    const trustPm = clamp(Math.round(mw.ai_trust_pm), 0, 1000);
    const trustPct = Math.round(trustPm / 10);
    setText(this.els.trustVal, String(trustPm));
    setText(this.els.trustPct, `${trustPct}%`);
    this.els.trustFill.style.width = `${(trustPm / 10).toFixed(1)}%`;
    this.els.trustFill.classList.toggle('hud-bar-cyan', trustPm >= 400);
    this.els.trustFill.classList.toggle('hud-bar-amber', trustPm > 0 && trustPm < 400);
    this.els.trustPct.classList.toggle('hud-text-cyan', trustPm >= 400);
    this.els.trustPct.classList.toggle('hud-text-amber', trustPm > 0 && trustPm < 400);

    // Top-center: AUTHORITY | phase | LANE CHANGE IN X.X s | BLOCKED
    setText(this.els.authority, mw.authority);
    this.els.authority.dataset.authority = mw.authority;

    setText(this.els.phase, mw.phase);
    this.els.phase.dataset.phase = mw.phase;

    const showCountdown = mw.lc_countdown_ms > 0;
    setHidden(this.els.lcSep, !showCountdown);
    setHidden(this.els.lcCountdown, !showCountdown);
    if (showCountdown) {
      setText(this.els.lcCountdown, `LANE CHANGE IN ${(mw.lc_countdown_ms / 1000).toFixed(1)} s`);
    }

    const isBlocked = mw.rear_decel_req_mm_s2 === REAR_BLOCKED_SENTINEL;
    setHidden(this.els.blockedSep, !isBlocked);
    setHidden(this.els.blocked, !isBlocked);

    // Permanent SYNTHETIC badge while state.input.synthetic == true
    const isSynthetic = input.synthetic === true;
    setHidden(this.els.syntheticBadge, !isSynthetic);
    this.els.syntheticBadge.dataset.synthetic = String(isSynthetic);

    // Pass 4: EASE LEFT / EASE RIGHT cue light from mw.cue
    const cue = mw.cue === 'LEFT' || mw.cue === 'RIGHT' ? mw.cue : 'NONE';
    setHidden(this.els.cueLight, cue === 'NONE');
    this.els.cueLight.dataset.cue = cue;
    if (cue === 'LEFT') {
      setText(this.els.cueText, 'EASE LEFT');
      setHidden(this.els.cueArrowL, false);
      setHidden(this.els.cueArrowR, true);
    } else if (cue === 'RIGHT') {
      setText(this.els.cueText, 'EASE RIGHT');
      setHidden(this.els.cueArrowL, true);
      setHidden(this.els.cueArrowR, false);
    }

    // Pass 4 + Visual Pass 2 Section E: HMI banners with phase-mapped takeover text (display mapping only)
    const hmi = Array.isArray(mw.hmi) ? mw.hmi : [];
    setHidden(this.els.bannerCheckin, !hmi.includes('voice_checkin'));
    const showTakeover = hmi.includes('takeover_banner');
    setHidden(this.els.bannerTakeover, !showTakeover);
    if (showTakeover && this.els.bannerTakeoverText) {
      const bannerText =
        mw.phase === 'RMF_STOPPED'
          ? 'SAFE STOP · HAZARDS ON · eCALL SENT'
          : 'MINDWIRE TAKEOVER · GUIDING TO SAFE STOP';
      setText(this.els.bannerTakeoverText, bannerText);
    }
    setHidden(this.els.bannerHandback, !hmi.includes('handback_banner'));

    const chimeActive = hmi.includes('chime');
    if (chimeActive && !this._prevChimeActive) {
      this._playChime();
    }
    this._prevChimeActive = chimeActive;

    // Top-right steering dial (ISO 8855: wheel_mrad > 0 = LEFT = counter-clockwise -> negative SVG deg)
    const inputAbsent = !isSynthetic && (input.src === 'none' || input.age_ms > INPUT_STALE_MS);
    const rawWheelMrad =
      this.localWheelOverride !== null ? this.localWheelOverride.wheelMrad : ego.hand_wheel_mrad;
    const wheelMrad = normalizeZero(Math.round(rawWheelMrad));
    this._renderSteeringBar(wheelMrad);
    const wheelDeg = -(wheelMrad * 180) / (1000 * Math.PI);
    const roundedDeg = Math.round(wheelDeg * 20) / 20;
    if (roundedDeg !== this._lastWheelDeg) {
      this._lastWheelDeg = roundedDeg;
      this.els.wheelRotor.setAttribute('transform', `rotate(${roundedDeg.toFixed(2)} 60 60)`);
    }

    let wheelTag;
    if (isSynthetic) {
      wheelTag = 'SYNTHETIC';
    } else if (inputAbsent) {
      wheelTag = 'NO INPUT';
    } else {
      const srcLabel = (this.localWheelOverride?.src || input.src || '').toUpperCase();
      // Fixture replay: the wheel is a recording, not a device
      // ?clean=1 hides the device name
      const clean = document.body.classList.contains('clean-mode');
      wheelTag = this.mode === 'fixture' && !this.localWheelOverride ? 'REPLAY' : clean ? 'LIVE' : srcLabel || 'LIVE';
    }
    const signedMrad = wheelMrad > 0 ? `+${wheelMrad}` : String(wheelMrad);
    setText(this.els.wheelReadout, `${signedMrad} mrad · ${wheelTag}`);
    this.els.wheelReadout.classList.toggle('hud-warn', isSynthetic);
    this.els.wheelReadout.classList.toggle('hud-muted', inputAbsent);

    // Subtle live tooltips + rear-limit alert on bottom safety strip
    const decelAbs = Math.max(0, -ego.accel_mm_s2 / 1000);
    const latAbs = Math.abs(ego.lat_accel_mm_s2) / 1000;
    this.els.limDecel.title = `Live decel: ${decelAbs.toFixed(2)} m/s² (limit ≤ 4.0 m/s²)`;
    this.els.limLat.title = `Live lateral accel: ${latAbs.toFixed(2)} m/s² (limit ≤ 1.0 m/s²)`;
    if (isBlocked) {
      this.els.limRear.title = 'Rear gap: BLOCKED (vehicle alongside)';
    } else {
      const rearMs2 = mw.rear_decel_req_mm_s2 / 1000;
      this.els.limRear.title = `Rear decel required: ${rearMs2.toFixed(2)} m/s² (limit ≤ 3.7 m/s²)`;
    }
    const rearOver = isBlocked || mw.rear_decel_req_mm_s2 > 3700;
    this.els.limRear.classList.toggle('hud-limit-alert', rearOver);
    this.els.limDecel.classList.toggle('hud-limit-alert', decelAbs > 4.0);
    this.els.limLat.classList.toggle('hud-limit-alert', latAbs > 1.0);
    this._syncDriveBtnDim();
  }

  updateTiming(timing) {
    this.lastTiming = timing;
    this.timingHistory.push({
      p99Ms: timing.gap_p99_ns / 1e6,
      worstMs: timing.gap_worst_ns / 1e6,
      late: timing.ticks_late,
      total: timing.ticks_total,
    });
    if (this.timingHistory.length > TIMING_HISTORY_MAX) {
      this.timingHistory.shift();
    }
    this._renderTimingMeta(timing);
    this._drawTimingCanvas();
  }

  _renderTimingMeta(timing) {
    const p99Ms = (timing.gap_p99_ns / 1e6).toFixed(2);
    const worstMs = (timing.gap_worst_ns / 1e6).toFixed(2);
    const srcLabel = this.helloInfo.timingLabel;
    const text = srcLabel
      ? `p99 ${p99Ms} ms · ${timing.ticks_late} late · ${srcLabel}`
      : `p99 ${p99Ms} ms · ${timing.ticks_late} late`;
    setText(this.els.timingMeta, text);
    this.els.timingMeta.title = `ticks=${timing.ticks_total}, late=${timing.ticks_late}, p99=${p99Ms} ms, worst=${worstMs} ms`;
    this.els.timingMeta.classList.toggle('hud-warn', timing.ticks_late > 0);
  }

  _drawTimingCanvas() {
    const canvas = this.els.timingCanvas;
    if (!canvas) return;
    if (!this._timingCssW) {
      this._timingCssW = canvas.clientWidth || 236;
      this._timingCssH = canvas.clientHeight || 42;
    }
    const cssW = this._timingCssW;
    const cssH = this._timingCssH;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const targetW = Math.round(cssW * dpr);
    const targetH = Math.round(cssH * dpr);
    if (canvas.width !== targetW || canvas.height !== targetH) {
      canvas.width = targetW;
      canvas.height = targetH;
    }

    const ctx = canvas.getContext('2d');
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cssW, cssH);

    const padX = 4;
    const padY = 5;
    const plotW = Math.max(1, cssW - padX * 2);
    const plotH = Math.max(1, cssH - padY * 2);

    // Faint dark oscilloscope graticule grid
    ctx.strokeStyle = 'rgba(148, 186, 224, 0.075)';
    ctx.lineWidth = 1;
    ctx.beginPath();
    const vDivs = 6;
    for (let i = 1; i < vDivs; i++) {
      const gx = Math.round(padX + (plotW * i) / vDivs) + 0.5;
      ctx.moveTo(gx, 1);
      ctx.lineTo(gx, cssH - 1);
    }
    const hDivs = 4;
    for (let j = 1; j < hDivs; j++) {
      const gy = Math.round((cssH * j) / hDivs) + 0.5;
      ctx.moveTo(1, gy);
      ctx.lineTo(cssW - 1, gy);
    }
    ctx.stroke();

    const hist = this.timingHistory;
    if (hist.length === 0) {
      // Subtle baseline only — zero fake waveforms
      const midY = Math.round(cssH * 0.55) + 0.5;
      ctx.strokeStyle = 'rgba(142, 165, 190, 0.18)';
      ctx.lineWidth = 1;
      ctx.setLineDash([3, 3]);
      ctx.beginPath();
      ctx.moveTo(padX, midY);
      ctx.lineTo(cssW - padX, midY);
      ctx.stroke();
      ctx.setLineDash([]);
      return;
    }

    let maxP99 = 1.25;
    for (const s of hist) {
      if (s.p99Ms > maxP99) maxP99 = s.p99Ms;
    }
    const yMin = 0.85;
    const yMax = Math.max(1.3, maxP99 * 1.15);
    const toY = (ms) => {
      const norm = clamp((ms - yMin) / (yMax - yMin), 0, 1);
      return padY + (1 - norm) * plotH;
    };

    // Nominal 1.00 ms target line
    const nomY = Math.round(toY(1.0)) + 0.5;
    ctx.strokeStyle = 'rgba(164, 198, 232, 0.16)';
    ctx.lineWidth = 1;
    ctx.setLineDash([2, 3]);
    ctx.beginPath();
    ctx.moveTo(padX, nomY);
    ctx.lineTo(cssW - padX, nomY);
    ctx.stroke();
    ctx.setLineDash([]);

    const stepX = plotW / Math.max(1, TIMING_HISTORY_MAX - 1);
    const startIdx = TIMING_HISTORY_MAX - hist.length;
    const hasLate = hist[hist.length - 1].late > 0;
    const strokeRgb = hasLate ? '245, 166, 35' : '61, 220, 132';
    const coreColor = hasLate ? 'rgba(255, 236, 192, 0.72)' : 'rgba(218, 255, 234, 0.68)';

    const pts = hist.map((s, i) => ({
      x: padX + (startIdx + i) * stepX,
      y: toY(s.p99Ms),
    }));

    if (pts.length === 1) {
      ctx.save();
      ctx.shadowColor = `rgba(${strokeRgb}, 0.85)`;
      ctx.shadowBlur = 7;
      ctx.fillStyle = `rgb(${strokeRgb})`;
      ctx.beginPath();
      ctx.arc(pts[0].x, pts[0].y, 2.4, 0, Math.PI * 2);
      ctx.fill();
      ctx.restore();
      return;
    }

    // Soft area fill beneath live p99 trace
    const grad = ctx.createLinearGradient(0, padY, 0, cssH - padY);
    grad.addColorStop(0, `rgba(${strokeRgb}, 0.24)`);
    grad.addColorStop(1, `rgba(${strokeRgb}, 0.0)`);
    ctx.beginPath();
    ctx.moveTo(pts[0].x, cssH - padY);
    for (const p of pts) ctx.lineTo(p.x, p.y);
    ctx.lineTo(pts[pts.length - 1].x, cssH - padY);
    ctx.closePath();
    ctx.fillStyle = grad;
    ctx.fill();

    // Phosphor-glow p99 waveform trace
    ctx.save();
    ctx.beginPath();
    ctx.moveTo(pts[0].x, pts[0].y);
    for (let i = 1; i < pts.length; i++) {
      ctx.lineTo(pts[i].x, pts[i].y);
    }
    ctx.shadowColor = `rgba(${strokeRgb}, 0.80)`;
    ctx.shadowBlur = 7;
    ctx.strokeStyle = `rgb(${strokeRgb})`;
    ctx.lineWidth = 1.75;
    ctx.lineJoin = 'round';
    ctx.lineCap = 'round';
    ctx.stroke();

    // Subtle crisp bright phosphor core highlight
    ctx.shadowBlur = 0;
    ctx.strokeStyle = coreColor;
    ctx.lineWidth = 0.75;
    ctx.stroke();

    // Glowing active endpoint phosphor dot
    const lastPt = pts[pts.length - 1];
    ctx.shadowColor = `rgba(${strokeRgb}, 0.92)`;
    ctx.shadowBlur = 8;
    ctx.fillStyle = `rgb(${strokeRgb})`;
    ctx.beginPath();
    ctx.arc(lastPt.x, lastPt.y, 2.3, 0, Math.PI * 2);
    ctx.fill();
    ctx.restore();
  }

  updateProc(procMsg) {
    if (!procMsg || !Array.isArray(procMsg.procs)) return;
    for (const p of procMsg.procs) {
      this.procMap.set(p.name, p);
      const entry = this.procEls.get(p.name);
      if (!entry) continue;
      if (entry.dot) entry.dot.dataset.state = p.state || 'unknown';
      if (entry.container) {
        entry.container.title = `${p.name}: ${p.state} (pid ${p.pid}, restarts ${p.restarts})`;
      }
    }
  }

  addEvidence(ev) {
    if (!ev || typeof ev.index !== 'number') return;
    if (this.evidenceByIndex.has(ev.index)) return;

    const sigStr = typeof ev.sig === 'string' ? ev.sig : '';
    const isUnsigned = sigStr.length !== 128 || ZERO_HEX_RE.test(sigStr);
    if (isUnsigned) {
      this.hasUnsignedEvidence = true;
    } else {
      this.hasSignedEvidence = true;
    }

    const record = { ...ev, isUnsigned };
    this.evidenceByIndex.set(ev.index, record);
    this.evidences.push(record);
    if (this.evidences.length > EVIDENCE_LIST_MAX) {
      this.evidences.shift();
    }
    this._updateEvidenceDisplay();
  }

  addEvent(evt) {
    if (!evt || typeof evt.code !== 'string') return;
    this.events.push(evt);
    if (this.events.length > EVIDENCE_LIST_MAX) {
      this.events.shift();
    }
  }

  _updateEvidenceDisplay() {
    const count = this.evidences.length;
    setText(this.els.evCount, String(count));
    setText(this.els.drawerEvCount, String(count));

    // Bottom strip right-end chain label:
    // "Ed25519 signed chain" when signed, "unsigned" if any sig is all zeros.
    const chainEl = this.els.chainStatus;
    chainEl.classList.remove('hud-muted', 'hud-warn', 'hud-chain-signed');
    let chainLabel;
    if (count === 0) {
      chainLabel = 'Ed25519 chain';
      chainEl.classList.add('hud-muted');
    } else if (this.hasUnsignedEvidence) {
      chainLabel = 'unsigned';
      chainEl.classList.add('hud-warn');
    } else if (this.hasSignedEvidence) {
      chainLabel = 'Ed25519 signed chain';
      chainEl.classList.add('hud-chain-signed');
    } else {
      chainLabel = 'unsigned';
      chainEl.classList.add('hud-warn');
    }
    setText(chainEl, chainLabel);

    // Count contiguous hash-chain links locally (structural linkage only, never crypto confirmation)
    let linked = 0;
    for (let i = 0; i < this.evidences.length; i++) {
      const cur = this.evidences[i];
      if (i === 0) {
        if (cur.index === 0 && ZERO_HEX_RE.test(cur.prev_hash || '')) linked++;
        else if (cur.index > 0) linked++;
      } else {
        const prev = this.evidences[i - 1];
        if (cur.index === prev.index + 1 && cur.prev_hash === prev.hash) linked++;
      }
    }

    setText(
      this.els.evChainSummary,
      count === 0 ? '0 records · awaiting evidence' : `${count} records · ${chainLabel}`
    );
    setText(
      this.els.evLinksSummary,
      count === 0 ? 'links: --' : `chain links: ${linked}/${count}`
    );

    const listEl = this.els.evList;
    listEl.textContent = '';
    if (count === 0) {
      const empty = document.createElement('div');
      empty.className = 'hud-ev-empty';
      empty.textContent = 'No evidence records received yet.';
      listEl.appendChild(empty);
      return;
    }

    // Show newest records first for quick inspection
    for (let i = this.evidences.length - 1; i >= 0; i--) {
      const rec = this.evidences[i];
      const row = document.createElement('div');
      row.className = 'hud-ev-item';

      const top = document.createElement('div');
      top.className = 'hud-ev-row-top';

      const idSpan = document.createElement('span');
      idSpan.className = 'hud-ev-code';
      idSpan.textContent = `#${rec.index} ${rec.code}`;

      const tickSpan = document.createElement('span');
      tickSpan.className = 'hud-muted';
      tickSpan.textContent = `t=${(rec.tick / 1000).toFixed(2)}s`;

      const sigSpan = document.createElement('span');
      sigSpan.className = rec.isUnsigned ? 'hud-ev-sig hud-warn' : 'hud-ev-sig hud-chain-signed';
      sigSpan.textContent = rec.isUnsigned ? 'unsigned' : 'Ed25519';

      top.append(idSpan, tickSpan, sigSpan);

      const hashes = document.createElement('div');
      hashes.className = 'hud-ev-meta';
      hashes.textContent = `hash ${formatHexShort(rec.hash)} · prev ${formatHexShort(rec.prev_hash)}`;

      const vals = document.createElement('div');
      vals.className = 'hud-ev-vals';
      const safeVals = Array.isArray(rec.values) ? rec.values.map(formatSafeInt).join(', ') : '';
      vals.textContent = `values: [${safeVals}]`;

      row.append(top, hashes, vals);
      listEl.appendChild(row);
    }
  }
}

/**
 * Chronological side-channel replayer for non-state NDJSON lines (hello, timing, event, evidence, proc)
 * synchronized to FixtureReplayer.playMs without modifying scene.js.
 */
export class FixtureAuxReplayer {
  constructor(url) {
    this.url = url;
    this.items = [];
    this.cursor = 0;
    this.ready = false;
  }

  async load() {
    const res = await fetch(this.url, { cache: 'no-store' });
    if (!res.ok) {
      throw new Error(`HTTP ${res.status} fetching ${this.url}`);
    }
    const text = await res.text();
    const lines = text.split('\n');
    let lastSimMs = 0;
    const items = [];

    for (let i = 0; i < lines.length; i++) {
      const line = lines[i].trim();
      if (!line) continue;
      let obj;
      try {
        obj = JSON.parse(line);
      } catch {
        continue;
      }
      if (obj.t === 'state') {
        if (typeof obj.sim_ms === 'number') lastSimMs = obj.sim_ms;
      } else if (
        obj.t === 'hello' ||
        obj.t === 'timing' ||
        obj.t === 'event' ||
        obj.t === 'evidence' ||
        obj.t === 'proc'
      ) {
        const simMs = obj.t === 'hello' ? -1 : lastSimMs;
        items.push({ simMs, msg: obj });
      }
    }

    this.items = items;
    this.cursor = 0;
    this.ready = true;
    return items.length;
  }

  reset() {
    this.cursor = 0;
  }

  drainUpTo(simMs, onMessage) {
    if (!this.ready) return;
    while (this.cursor < this.items.length && this.items[this.cursor].simMs <= simMs) {
      onMessage(this.items[this.cursor].msg);
      this.cursor++;
    }
  }
}
