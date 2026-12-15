/**
 * MINDWIRE Track C — "DRIVER STEERING" pulse (host/web/pulse.js)
 *
 * The driver's hand-wheel rate from telemetry: derivative of state.ego.hand_wheel_mrad, sampled at
 * 20 Hz on the telemetry clock (sim_ms), last 6 s. Never the AI's steering, never mind_score.
 * Display only, not the detector: input is present while the wheel value moved by >= 2 mrad within
 * the last 1.0 s (calm motorway steering). Quiet 4 s -> amber, 8 s -> red. The shaded band is
 * core/mw_core.c MW_CORE_RATE_DEADBAND_MRAD_S (120 mrad/s, handback threshold), drawn for reference.
 */

const SAMPLE_MS = 50;           // 20 Hz
const WINDOW_MS = 6000;         // last 6 s
const N = WINDOW_MS / SAMPLE_MS;
const DEADBAND_MRAD_S = 120;    // reference band only
const PRESENCE_WINDOW_MS = 1000;
const PRESENCE_MIN_MRAD = 2;
const AMBER_AFTER_MS = 4000;
const RED_AFTER_MS = 8000;
const FULL_SCALE_MRAD_S = 900;

const COLORS = {
  cyan: [24, 196, 232],
  amber: [255, 163, 26],
  red: [255, 52, 72],
};

export class SteeringPulse {
  constructor(container, { compact = false } = {}) {
    this.root = document.createElement('div');
    this.root.className = `mw-pulse${compact ? ' mw-pulse-compact' : ''}`;
    this.root.innerHTML = `
      <div class="mw-pulse-head">
        <span class="mw-pulse-title">DRIVER STEERING</span>
        <span class="mw-pulse-badge" hidden></span>
      </div>
      <canvas class="mw-pulse-canvas" width="260" height="40"></canvas>
    `;
    container.appendChild(this.root);
    this.canvas = this.root.querySelector('canvas');
    this.badge = this.root.querySelector('.mw-pulse-badge');
    this.reset();
  }

  reset() {
    this.samples = new Float32Array(N);
    this.head = 0;
    this.count = 0;
    this.lastSampleMs = null;
    this.lastWheel = null;
    this.lastInputMs = null;
    this.lastSimMs = null;
    this.recent = [];             // [sim_ms, wheel] over the last PRESENCE_WINDOW_MS
    this.level = 'cyan';
    this._badgeText = '';
    this.root.dataset.level = 'cyan';
    this.badge.hidden = true;
    this._draw();
  }

  update(state) {
    if (!state || !state.ego || typeof state.sim_ms !== 'number') return;
    const t = state.sim_ms;
    const wheel = Number(state.ego.hand_wheel_mrad);
    if (!Number.isFinite(wheel)) return;
    if (this.lastSimMs !== null && t < this.lastSimMs - 200) this.reset(); // replay restarted
    this.lastSimMs = t;

    this.recent.push([t, wheel]);
    while (this.recent.length > 1 && this.recent[0][0] < t - PRESENCE_WINDOW_MS) this.recent.shift();
    let lo = wheel;
    let hi = wheel;
    for (const [, w] of this.recent) {
      if (w < lo) lo = w;
      if (w > hi) hi = w;
    }
    const present = hi - lo >= PRESENCE_MIN_MRAD;

    if (this.lastSampleMs === null) {
      this.lastSampleMs = t;
      this.lastWheel = wheel;
      this.lastInputMs = t;
      return;
    }
    let pushed = false;
    while (t - this.lastSampleMs >= SAMPLE_MS) {
      const dtS = (t - this.lastSampleMs) / 1000;
      const steps = Math.floor((t - this.lastSampleMs) / SAMPLE_MS);
      // Rate over the elapsed interval; spread evenly if frames arrived late
      const rate = (wheel - this.lastWheel) / dtS;
      for (let i = 0; i < Math.min(steps, N); i++) {
        this.samples[this.head] = rate;
        this.head = (this.head + 1) % N;
        this.count = Math.min(N, this.count + 1);
      }
      this.lastSampleMs += steps * SAMPLE_MS;
      this.lastWheel = wheel;
      pushed = true;
    }
    if (present) this.lastInputMs = t;

    const quietMs = Math.max(0, t - this.lastInputMs);
    const level = quietMs >= RED_AFTER_MS ? 'red' : quietMs >= AMBER_AFTER_MS ? 'amber' : 'cyan';
    if (level !== this.level) {
      this.level = level;
      this.root.dataset.level = level;
    }
    const badgeText =
      level === 'red'
        ? `NO STEERING INPUT · ${(quietMs / 1000).toFixed(1)} s`
        : level === 'amber'
          ? 'LOW STEERING ACTIVITY'
          : '';
    if (badgeText !== this._badgeText) {
      this._badgeText = badgeText;
      this.badge.textContent = badgeText;
      this.badge.hidden = !badgeText;
    }
    if (pushed) this._draw();
  }

  _draw() {
    const c = this.canvas;
    const cssW = c.clientWidth || 260;
    const cssH = c.clientHeight || 40;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const tw = Math.round(cssW * dpr);
    const th = Math.round(cssH * dpr);
    if (c.width !== tw || c.height !== th) {
      c.width = tw;
      c.height = th;
    }
    const ctx = c.getContext('2d');
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cssW, cssH);
    const mid = cssH * 0.5;
    const amp = cssH * 0.44;
    const [r, g, b] = COLORS[this.level] || COLORS.cyan;

    // deadband band + centre line
    const db = (DEADBAND_MRAD_S / FULL_SCALE_MRAD_S) * amp;
    ctx.fillStyle = 'rgba(148, 186, 224, 0.06)';
    ctx.fillRect(0, mid - db, cssW, db * 2);
    ctx.strokeStyle = 'rgba(148, 186, 224, 0.16)';
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(0, Math.round(mid) + 0.5);
    ctx.lineTo(cssW, Math.round(mid) + 0.5);
    ctx.stroke();
    if (this.count < 2) return;

    // trace (newest at right), soft-clipped so spikes stay readable
    ctx.beginPath();
    const start = (this.head - this.count + N) % N;
    for (let i = 0; i < this.count; i++) {
      const v = this.samples[(start + i) % N];
      const y = mid - Math.tanh(v / FULL_SCALE_MRAD_S) * amp;
      const x = cssW - ((this.count - 1 - i) / (N - 1)) * cssW;
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.save();
    ctx.shadowColor = `rgba(${r}, ${g}, ${b}, 0.85)`;
    ctx.shadowBlur = 7;
    ctx.strokeStyle = `rgba(${r}, ${g}, ${b}, 0.55)`;
    ctx.lineWidth = 2.6;
    ctx.stroke();
    ctx.restore();
    ctx.strokeStyle = `rgb(${Math.min(255, r + 60)}, ${Math.min(255, g + 40)}, ${Math.min(255, b + 20)})`;
    ctx.lineWidth = 1.2;
    ctx.stroke();
  }
}
