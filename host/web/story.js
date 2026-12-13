/**
 * MINDWIRE Track C — M4 Plain-English Story Captions & Split-Screen Overlay (host/web/story.js)
 *
 * Strictly obeys:
 *   - DATA HONESTY: captions and split-screen status badges are driven solely by live
 *     telemetry `state` phases, vehicle statuses, `twin_checks`, and `event` messages.
 *   - COLOUR LAW: RED = twin ("TODAY'S CAR"), AMBER = warnings/blocked/hazards, CYAN = ego ("MINDWIRE").
 *   - On by default (?story=0 hides captions). ?split=1 enables split-screen labels & divider.
 */

import { SteeringPulse } from './pulse.js';
import { LOOK_V3 } from './perception.js';

const REAR_BLOCKED_SENTINEL = 2147483647;
const REAR_DECEL_LIMIT_MM_S2 = 3700;
const LOW_SCORE_THRESHOLD_PM = 550;

export class MindwireStory {
  constructor(rootEl, { enabled = true, split = false } = {}) {
    this.root = rootEl;
    this.enabled = Boolean(enabled);
    this.split = Boolean(split);

    this._currentKey = '';
    this._currentText = '';
    this._twinCrashTriggered = false;
    this._twinCrashUntilMs = 0;
    this._handbackUntilMs = 0;
    this._rmfStartSeen = false;
    this._lastSimMs = -1;
    this._nowMs = 0;
    this._swapTimer = null;
    this._lifted = false;
    this._lastBottomPx = null;

    this._buildDom();
  }

  _buildDom() {
    this.layer = document.createElement('div');
    this.layer.className = 'story-layer';

    // Split-screen chrome (?split=1): left TODAY'S CAR (red), right MINDWIRE (cyan), center hairline
    this.splitEl = document.createElement('div');
    this.splitEl.className = 'split-chrome';
    this.splitEl.hidden = !this.split;
    this.splitEl.innerHTML = `
      <div class="split-divider" aria-hidden="true"></div>
      <div class="split-pill" id="split-pill">SAME ROAD · T+0.0 s</div>
      <div class="split-tag split-tag-left">
        <span class="split-tag-dot split-dot-red" aria-hidden="true"></span>
        <span class="split-tag-title" id="split-twin-title">TODAY'S CAR</span>
        <span class="split-tag-sub" id="split-twin-sub">EYES ✓ HANDS ✓ ACTIVE ✓</span>
      </div>
      <div class="split-tag split-tag-right">
        <span class="split-tag-dot split-dot-cyan" aria-hidden="true"></span>
        <span class="split-tag-title" id="split-ego-title">MINDWIRE</span>
        <span class="split-tag-sub" id="split-ego-sub">MONITORING STEERING</span>
      </div>
    `;
    this.layer.appendChild(this.splitEl);

    // Bottom-centre plain-English story caption
    this.captionWrap = document.createElement('div');
    this.captionWrap.className = 'story-caption-wrap';
    this.captionWrap.hidden = !this.enabled;
    this.captionWrap.innerHTML = `
      <div class="story-caption" id="story-caption" data-tone="cyan" data-visible="0">
        <span class="story-caption-bar" aria-hidden="true"></span>
        <span class="story-caption-text" id="story-caption-text"></span>
      </div>
    `;
    this.layer.appendChild(this.captionWrap);

    // Split view: the DRIVER STEERING pulse, shown once, under the divider
    this.splitPulse = null;
    if (this.split) {
      const pw = document.createElement('div');
      pw.className = 'mw-split-pulse';
      this.layer.appendChild(pw);
      this.splitPulse = new SteeringPulse(pw, { compact: true });
    }

    this.root.appendChild(this.layer);

    this.els = {
      twinSub: this.splitEl.querySelector('#split-twin-sub'),
      twinTitle: this.splitEl.querySelector('#split-twin-title'),
      egoTitle: this.splitEl.querySelector('#split-ego-title'),
      pill: this.splitEl.querySelector('#split-pill'),
      egoSub: this.splitEl.querySelector('#split-ego-sub'),
      captionBox: this.captionWrap.querySelector('#story-caption'),
      captionText: this.captionWrap.querySelector('#story-caption-text'),
    };
  }

  reset() {
    if (this.splitPulse) this.splitPulse.reset();
    this._currentKey = '';
    this._currentText = '';
    this._twinCrashTriggered = false;
    this._twinCrashUntilMs = 0;
    this._handbackUntilMs = 0;
    this._rmfStartSeen = false;
    this._lastSimMs = -1;
    if (this._swapTimer) {
      clearTimeout(this._swapTimer);
      this._swapTimer = null;
    }
  }

  handleEvent(evt) {
    if (!evt || typeof evt.code !== 'string') return;
    const now = performance.now();
    if (evt.code === 'HANDBACK') {
      this._handbackUntilMs = now + 4800;
    } else if (evt.code === 'RMF_START') {
      this._rmfStartSeen = true;
    }
  }

  _setCaption(key, text, tone = 'cyan') {
    if (!this.enabled) return;
    if (key === this._currentKey && text === this._currentText) return;
    this._currentKey = key;
    this._currentText = text;

    const box = this.els.captionBox;
    const textEl = this.els.captionText;
    if (!box || !textEl) return;

    if (this._swapTimer) {
      clearTimeout(this._swapTimer);
      this._swapTimer = null;
    }

    // Immediate display on first caption; smooth fade out -> swap -> fade in on transitions
    if (!textEl.textContent) {
      textEl.textContent = text;
      box.dataset.tone = tone;
      this._measureCaptionDirty = true;
      requestAnimationFrame(() => {
        box.dataset.visible = '1';
      });
      return;
    }

    box.dataset.visible = '0';
    this._swapTimer = setTimeout(() => {
      textEl.textContent = text;
      box.dataset.tone = tone;
      this._measureCaptionDirty = true;
      box.dataset.visible = '1';
      this._swapTimer = null;
    }, 250);
  }

  _updateSplitBadges(state, isBlocked, twinCrashed) {
    if (!this.split) return;
    // Perception View headers (all from telemetry): twin_checks, twin.status, mw.phase, sim_ms
    {
      const checks = state.twin_checks || {};
      const left = twinCrashed
        ? (typeof this._twinCrashSimMs === 'number'
          ? `CRASHED · T+${(this._twinCrashSimMs / 1000).toFixed(1)} s`
          : "TODAY'S CAR · CRASHED")
        : `TODAY'S CAR · EYES ${checks.eyes ? '✓' : '✕'} HANDS ${checks.hands ? '✓' : '✕'}`;
      const ph = (state.mw && state.mw.phase) || '';
      const plain =
        ph === 'NORMAL' ? 'WATCHING'
          : ph === 'ASK1' || ph === 'ASK2' ? 'ASKING'
            : ph === 'RMF_HOLD' || ph === 'RMF_LANE_CHANGE' || ph === 'RMF_STOPPING' ? 'TAKING OVER'
              : ph === 'RMF_STOPPED' ? 'SAFE STOP'
                : ph.replace(/_/g, ' ');
      const right = `MINDWIRE · ${plain}`;
      const pill = typeof state.sim_ms === 'number' ? `SAME ROAD · T+${(state.sim_ms / 1000).toFixed(1)} s` : 'SAME ROAD';
      if (this.els.twinTitle && this.els.twinTitle.textContent !== left) this.els.twinTitle.textContent = left;
      if (this.els.egoTitle && this.els.egoTitle.textContent !== right) this.els.egoTitle.textContent = right;
      if (this.els.pill && this.els.pill.textContent !== pill) this.els.pill.textContent = pill;
      this.splitEl.dataset.twinCrashed = twinCrashed ? '1' : '0';
    }
    const checks = state.twin_checks || {};
    const eMark = checks.eyes ? '✓' : '✕';
    const hMark = checks.hands ? '✓' : '✕';
    const aMark = checks.active ? '✓' : '✕';
    const twinText = twinCrashed
      ? `CRASHED · EYES ${eMark} HANDS ${hMark} ACTIVE ${aMark}`
      : `EYES ${eMark} · HANDS ${hMark} · ACTIVE ${aMark}`;
    if (this.els.twinSub && this.els.twinSub.textContent !== twinText) {
      this.els.twinSub.textContent = twinText;
    }

    const mw = state.mw || {};
    let egoText = 'MONITORING STEERING';
    if (mw.phase === 'ASK1') egoText = `QUESTION 1 · EASE ${mw.cue === 'LEFT' ? 'LEFT' : 'RIGHT'}`;
    else if (mw.phase === 'ASK2') egoText = 'QUESTION 2 · VOICE CHECK-IN';
    else if (mw.phase === 'RMF_HOLD' && isBlocked) egoText = 'BLIND SPOT BLOCKED · HOLDING LANE';
    else if (mw.phase === 'RMF_HOLD') egoText = 'UN R79 TAKEOVER · GENTLE BRAKING';
    else if (mw.phase === 'RMF_LANE_CHANGE') egoText = 'SAFE GAP · MOVING TO SHOULDER';
    else if (mw.phase === 'RMF_STOPPING') egoText = 'BRAKING ON SHOULDER';
    else if (mw.phase === 'RMF_STOPPED') egoText = 'SAFE STOP · ECALL SENT';
    if (this.els.egoSub && this.els.egoSub.textContent !== egoText) {
      this.els.egoSub.textContent = egoText;
    }
  }

  /**
   * Section E: Keep bottom-centre caption above the bottom strip and NEVER overlapping the ego car.
   * If the ego car's projected 2D screen box intersects the default bottom caption slot, move caption up cleanly.
   */
  updateEgoAvoidance(egoBox) {
    if (!this.enabled || !this.captionWrap || !this.els.captionBox) return;
    // Perception View: one cinematic lower-third, fixed at bottom 56 px (CSS)
    if (!LOOK_V3) return;
    if (this.split || !egoBox) {
      if (this._lastBottomPx !== null) {
        this.captionWrap.style.bottom = '';
        this._lastBottomPx = null;
      }
      return;
    }

    const vh = egoBox.vh || window.innerHeight || 810;
    const vw = egoBox.vw || window.innerWidth || 1440;
    const isClean = document.body.classList.contains('clean-mode');
    const baseBottom = isClean ? 50 : 102;
    if (this._measureCaptionDirty || !this._cachedCapH || this._cachedVw !== vw) {
      const boxRect = this.els.captionBox.getBoundingClientRect();
      this._cachedCapH = Math.max(44, boxRect.height || 54);
      this._cachedCapW = Math.min(vw * 0.56, Math.max(280, boxRect.width || 520));
      this._cachedVw = vw;
      this._measureCaptionDirty = false;
    }
    const capH = this._cachedCapH;
    const capW = this._cachedCapW;

    const capLeft = (vw - capW) * 0.5;
    const capRight = (vw + capW) * 0.5;
    const capBottom = vh - baseBottom;
    const capTop = capBottom - capH;

    const padX = 4;
    const padY = 4;
    const horizOverlap = egoBox.maxX + padX > capLeft && egoBox.minX - padX < capRight;
    const vertOverlap = egoBox.maxY + padY > capTop && egoBox.minY - padY < capBottom;

    let targetBottom = baseBottom;
    if (horizOverlap && vertOverlap) {
      // Shift caption cleanly ABOVE the ego car's top edge (clamped cleanly below top HUD banners)
      const liftedBottom = Math.round(vh - (egoBox.minY - 12));
      const maxSafeBottom = Math.max(baseBottom, vh - 122 - capH);
      targetBottom = Math.max(baseBottom, Math.min(liftedBottom, maxSafeBottom));
    }

    if (this._lastBottomPx === null || Math.abs(targetBottom - this._lastBottomPx) >= 4) {
      this._lastBottomPx = targetBottom;
      this.captionWrap.style.bottom = `${targetBottom}px`;
    }
  }

  updateState(state) {
    if (!state || !state.mw || !state.ego || !state.twin) return;

    // Detect fixture rewind/loop cleanly
    if (typeof state.sim_ms === 'number' && this._lastSimMs >= 0 && state.sim_ms + 1000 < this._lastSimMs) {
      this.reset();
    }
    this._lastSimMs = typeof state.sim_ms === 'number' ? state.sim_ms : this._lastSimMs;
    if (this.splitPulse) this.splitPulse.update(state);

    const now = performance.now();
    const mw = state.mw;
    const ego = state.ego;
    const twin = state.twin;
    const road = state.road || {};
    const phase = mw.phase;
    const hmi = Array.isArray(mw.hmi) ? mw.hmi : [];
    const twinStatus = Array.isArray(twin.status) ? twin.status : [];
    const egoStatus = Array.isArray(ego.status) ? ego.status : [];

    const laneW = (road.lane_width_mm || 3500) * 0.001;
    const nLanes = road.n_lanes || 2;
    const leftEdgeM = (nLanes - 0.5) * laneW;
    const rightEdgeM = -0.5 * laneW;
    const twinD_m = twin.d_mm * 0.001;
    const twinOffRoad = twinD_m > leftEdgeM + 0.45 || twinD_m < rightEdgeM - 0.85;
    const twinCrashed = twinStatus.includes('crashed') || twinOffRoad;

    // Detect rising edge of twin crash / off-road
    // Crash time straight from telemetry: the sim_ms of the first crashed frame after a non-crashed one
    if (twinCrashed && this._prevTwinCrashed === false && typeof state.sim_ms === 'number') {
      this._twinCrashSimMs = state.sim_ms;
    }
    if (!twinCrashed) this._twinCrashSimMs = null;
    this._prevTwinCrashed = twinCrashed;
    if (twinCrashed && !this._twinCrashTriggered) {
      this._twinCrashTriggered = true;
      this._twinCrashUntilMs = now + 4200;
    }
    if (hmi.includes('handback_banner')) {
      this._handbackUntilMs = Math.max(this._handbackUntilMs, now + 3500);
    }

    const isBlocked =
      (phase === 'RMF_HOLD' || phase === 'RMF_LANE_CHANGE') &&
      (mw.rear_decel_req_mm_s2 === REAR_BLOCKED_SENTINEL || mw.rear_decel_req_mm_s2 > REAR_DECEL_LIMIT_MM_S2);

    this._updateSplitBadges(state, isBlocked, twinCrashed);

    if (!this.enabled) return;

    // Select plain-English story caption strictly from live phase & events
    if (now < this._handbackUntilMs || hmi.includes('handback_banner')) {
      this._setCaption('HANDBACK', 'Real steering detected. Control returned.', 'cyan');
      return;
    }

    if (phase === 'RMF_STOPPED' || egoStatus.includes('ecall_sent')) {
      // Each clause is backed by ego.status
      const parts = ['Safe stop.'];
      if (egoStatus.includes('hazards')) parts.push('Hazards on.');
      if (egoStatus.includes('ecall_sent')) parts.push('Help is called.');
      this._setCaption(`STOPPED_${parts.length}`, parts.join(' '), 'cyan');
      return;
    }

    if (phase === 'RMF_LANE_CHANGE' || phase === 'RMF_STOPPING') {
      this._setCaption('RMF_LANE_CHANGE', 'Gap is safe. Heading for the shoulder.', 'cyan');
      return;
    }

    if (phase === 'RMF_HOLD' && isBlocked) {
      // "Truck" only when telemetry reports a truck alongside (within 40 m)
      const egoS = ego.s_mm;
      const truckNear = (state.targets || []).some((t) => t.kind === 'truck' && Math.abs(t.s_mm - egoS) < 40000);
      this._setCaption(
        truckNear ? 'RMF_BLOCKED_T' : 'RMF_BLOCKED_V',
        `${truckNear ? 'Truck' : 'Vehicle'} in the blind spot. Lane change refused.`,
        'amber'
      );
      return;
    }

    if (phase === 'RMF_HOLD') {
      this._setCaption('RMF_START', 'Driver unavailable. MINDWIRE takes over.', 'cyan');
      return;
    }

    if (phase === 'ASK2') {
      this._setCaption('ASK2', 'Still nothing. Second question, spoken check-in.', 'amber');
      return;
    }

    if (phase === 'ASK1') {
      const dir = mw.cue === 'LEFT' || mw.cue === 'RIGHT' ? mw.cue : null;
      this._setCaption(
        `ASK1_${dir || 'NONE'}`,
        dir ? `No steering. MINDWIRE asks: ease ${dir}.` : 'No steering. MINDWIRE asks a question.',
        'amber'
      );
      return;
    }

    // Twin crash / off-road highlight (fires cleanly right when twin crashes while still in NORMAL,
    // or during its 4.2s highlight window)
    if (twinCrashed && (phase === 'NORMAL' || now < this._twinCrashUntilMs)) {
      this._setCaption(
        'TWIN_CRASH',
        "Eyes open, hands on. Today's car crashed.",
        'red'
      );
      return;
    }

    // Low score pre-ASK1 warning while still in NORMAL (v3 only: no question is being asked yet)
    if (LOOK_V3 && phase === 'NORMAL' && typeof mw.score_pm === 'number' && mw.score_pm < LOW_SCORE_THRESHOLD_PM) {
      const dir = mw.cue === 'LEFT' ? 'LEFT' : 'RIGHT';
      this._setCaption(
        `LOW_SCORE_${dir}`,
        `Something's off. MINDWIRE asks a question you answer with the wheel: ease ${dir}.`,
        'amber'
      );
      return;
    }

    this._setCaption('NORMAL', 'MINDWIRE reads how you steer.', 'cyan');
  }
}
