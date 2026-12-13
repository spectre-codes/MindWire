/**
 * MINDWIRE Track C — M4 Camera Director, Speed Streaks & WebAudio (host/web/director.js)
 *
 * - ?director=1 picks cinematic cameras from the live phase with eased 1.2 s transitions:
 *     NORMAL          -> low chase
 *     ASK1 / ASK2     -> front-left close-up (highlighting cue light)
 *     blocked         -> high right-rear blind-spot shot
 *     RMF_LANE_CHANGE -> rising crane
 *     RMF_STOPPED     -> slow orbit
 *     AEB event       -> 0.3 s camera shake
 * - Key 'C' cycles manual camera views (NEVER binds any steering key).
 * - Peripheral speed streaks at screen edges scaled by live ego speed.
 * - WebAudio (unlocked after first click/gesture):
 *     * 1.5 Hz hazard relay tick/tock
 *     * two-tone chime on rising edge of hmi.chime
 *     * speed-scaled road/tire hum
 */

import * as THREE from 'three';
import { LOOK_V3 } from './perception.js';

const TRANSITION_DUR_S = 1.2;
const AEB_SHAKE_DUR_S = 0.3;
const REAR_BLOCKED_SENTINEL = 2147483647;
const REAR_DECEL_LIMIT_MM_S2 = 3700;

const MANUAL_MODES = ['auto', 'low_chase', 'front_left', 'blind_spot', 'crane', 'orbit'];
const MODE_LABELS = {
  auto: 'CAMERA · AUTO',
  low_chase: 'CAMERA · LOW CHASE',
  front_left: 'CAMERA · FRONT-LEFT',
  blind_spot: 'CAMERA · BLIND SPOT',
  crane: 'CAMERA · RISING CRANE',
  orbit: 'CAMERA · ORBIT',
};

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function lerp(a, b, t) {
  return a + (b - a) * t;
}

function easeInOutCubic(t) {
  const x = clamp(t, 0, 1);
  return x < 0.5 ? 4 * x * x * x : 1 - Math.pow(-2 * x + 2, 3) / 2;
}

/* -------------------------------------------------------------------------- */
/*  Speed Streaks Peripheral Canvas Overlay                                   */
/* -------------------------------------------------------------------------- */

class SpeedStreaksOverlay {
  constructor(parentEl) {
    this.canvas = document.createElement('canvas');
    this.canvas.className = 'speed-streaks-canvas';
    parentEl.appendChild(this.canvas);
    this.ctx = this.canvas.getContext('2d');
    this.streaks = [];
    this.w = 1;
    this.h = 1;

    // Pre-allocate 36 subtle peripheral speed streaks along outer screen edges
    let seed = 60211;
    const rand = () => {
      seed = (seed * 1664525 + 1013904223) >>> 0;
      return seed / 4294967296;
    };
    for (let i = 0; i < 36; i++) {
      const side = i % 2 === 0 ? -1 : 1;
      this.streaks.push({
        side,
        angle: side < 0 ? Math.PI + (rand() - 0.5) * 0.92 : (rand() - 0.5) * 0.92,
        phase: rand(),
        speed: 0.75 + rand() * 0.85,
        width: 1.0 + rand() * 1.4,
        alpha: 0.35 + rand() * 0.55,
      });
    }
    this.resize();
  }

  resize() {
    const w = window.innerWidth || 1280;
    const h = window.innerHeight || 720;
    // Half-resolution offscreen buffer for soft peripheral motion lines (~6x less compositor upload!)
    const scale = 0.5;
    this.w = w;
    this.h = h;
    this.canvas.width = Math.max(1, Math.round(w * scale));
    this.canvas.height = Math.max(1, Math.round(h * scale));
    this.ctx.setTransform(scale, 0, 0, scale, 0, 0);
  }

  render(speedMps, dtSec) {
    const ctx = this.ctx;
    // Only draw subtle peripheral streaks above ~12 m/s (~43 km/h)
    const intensity = clamp((speedMps - 11.0) / 22.0, 0, 1);
    if (intensity <= 0.01) {
      if (!this._isClear) {
        ctx.clearRect(0, 0, this.w, this.h);
        this._isClear = true;
      }
      return;
    }
    this._isClear = false;
    ctx.clearRect(0, 0, this.w, this.h);

    const cx = this.w * 0.5;
    const cy = this.h * 0.48;
    const maxR = Math.hypot(cx, cy);
    const dt = clamp(dtSec || 0, 0, 0.08);

    ctx.lineCap = 'round';
    for (let i = 0; i < this.streaks.length; i++) {
      const s = this.streaks[i];
      s.phase = (s.phase + dt * s.speed * (0.9 + intensity * 1.8)) % 1;

      const r0 = maxR * (0.64 + s.phase * 0.36);
      const len = maxR * (0.06 + intensity * 0.14) * (0.5 + s.phase * 0.7);
      const r1 = r0 + len;
      const cosA = Math.cos(s.angle);
      const sinA = Math.sin(s.angle);

      const x0 = cx + cosA * r0;
      const y0 = cy + sinA * r0;
      const x1 = cx + cosA * r1;
      const y1 = cy + sinA * r1;

      const env = Math.sin(s.phase * Math.PI);
      const a = intensity * s.alpha * env * 0.18;
      if (a <= 0.005) continue;

      ctx.strokeStyle = `rgba(156, 228, 250, ${a.toFixed(3)})`;
      ctx.lineWidth = s.width;
      ctx.beginPath();
      ctx.moveTo(x0, y0);
      ctx.lineTo(x1, y1);
      ctx.stroke();
    }
  }
}

/* -------------------------------------------------------------------------- */
/*  WebAudio Engine (hazard relay tick, rising-edge chime, speed road hum)    */
/* -------------------------------------------------------------------------- */

class MindwireAudio {
  constructor() {
    this.ctx = null;
    this.muted = false;
    this.unlocked = false;
    this._humGain = null;
    this._humFilter = null;
    this._droneOsc = null;
    this._droneGain = null;
    this._prevHazardOn = false;
    this._prevChime = false;

    this._onGesture = () => this.unlock();
    window.addEventListener('pointerdown', this._onGesture, { passive: true });
    window.addEventListener('keydown', this._onGesture, { passive: true });
  }

  setMuted(muted) {
    this.muted = Boolean(muted);
    if (this.muted && this._humGain && this.ctx) {
      this._humGain.gain.setTargetAtTime(0.0001, this.ctx.currentTime, 0.05);
    }
    if (this.muted && this._droneGain && this.ctx) {
      this._droneGain.gain.setTargetAtTime(0.0001, this.ctx.currentTime, 0.05);
    }
  }

  unlock() {
    if (!this.ctx) {
      const AC = window.AudioContext || window.webkitAudioContext;
      if (!AC) return;
      try {
        this.ctx = new AC();
      } catch {
        return;
      }
    }
    if (this.ctx.state === 'suspended') {
      this.ctx.resume().catch(() => {});
    }
    if (!this.unlocked && this.ctx) {
      this.unlocked = true;
      this._initRoadHum();
    }
  }

  _initRoadHum() {
    if (!this.ctx || this._humGain) return;
    const ctx = this.ctx;
    // 2-second looping brown-ish road noise buffer
    const len = Math.floor(ctx.sampleRate * 2.0);
    const buf = ctx.createBuffer(1, len, ctx.sampleRate);
    const data = buf.getChannelData(0);
    let last = 0;
    for (let i = 0; i < len; i++) {
      const white = Math.random() * 2 - 1;
      last = (last + 0.03 * white) / 1.03;
      data[i] = clamp(last * 3.2, -1, 1);
    }

    const noise = ctx.createBufferSource();
    noise.buffer = buf;
    noise.loop = true;

    const filter = ctx.createBiquadFilter();
    filter.type = 'lowpass';
    filter.frequency.value = 180;
    filter.Q.value = 0.7;

    const gain = ctx.createGain();
    gain.gain.value = 0.0001;

    noise.connect(filter);
    filter.connect(gain);
    gain.connect(ctx.destination);
    noise.start();

    // Subtle low EV/tire harmonic hum
    const osc = ctx.createOscillator();
    osc.type = 'sine';
    osc.frequency.value = 54;
    const dGain = ctx.createGain();
    dGain.gain.value = 0.0001;
    osc.connect(dGain);
    dGain.connect(ctx.destination);
    osc.start();

    this._humFilter = filter;
    this._humGain = gain;
    this._droneOsc = osc;
    this._droneGain = dGain;
  }

  _playHazardTick(isOnEdge) {
    if (this.muted || !this.ctx || this.ctx.state !== 'running') return;
    const ctx = this.ctx;
    const now = ctx.currentTime + 0.002;
    const osc = ctx.createOscillator();
    const gain = ctx.createGain();
    osc.type = 'triangle';
    osc.frequency.setValueAtTime(isOnEdge ? 920 : 640, now);
    osc.frequency.exponentialRampToValueAtTime(isOnEdge ? 260 : 190, now + 0.022);
    gain.gain.setValueAtTime(0.0001, now);
    gain.gain.linearRampToValueAtTime(isOnEdge ? 0.075 : 0.045, now + 0.003);
    gain.gain.exponentialRampToValueAtTime(0.0001, now + 0.028);
    osc.connect(gain);
    gain.connect(ctx.destination);
    osc.start(now);
    osc.stop(now + 0.032);
  }

  // Perception View: dull thud on the twin impact, soft ping with each eCall ring
  _playThud() {
    if (this.muted || !this.ctx || this.ctx.state !== 'running') return;
    const ctx = this.ctx;
    const now = ctx.currentTime + 0.005;
    const osc = ctx.createOscillator();
    const gain = ctx.createGain();
    osc.type = 'sine';
    osc.frequency.setValueAtTime(92, now);
    osc.frequency.exponentialRampToValueAtTime(38, now + 0.35);
    gain.gain.setValueAtTime(0.0001, now);
    gain.gain.linearRampToValueAtTime(0.42, now + 0.008);
    gain.gain.exponentialRampToValueAtTime(0.0001, now + 0.45);
    osc.connect(gain);
    gain.connect(ctx.destination);
    osc.start(now);
    osc.stop(now + 0.5);
  }

  _playPing() {
    if (this.muted || !this.ctx || this.ctx.state !== 'running') return;
    const ctx = this.ctx;
    const now = ctx.currentTime + 0.005;
    const osc = ctx.createOscillator();
    const gain = ctx.createGain();
    osc.type = 'sine';
    osc.frequency.setValueAtTime(1568, now);
    gain.gain.setValueAtTime(0.0001, now);
    gain.gain.linearRampToValueAtTime(0.05, now + 0.01);
    gain.gain.exponentialRampToValueAtTime(0.0001, now + 0.6);
    osc.connect(gain);
    gain.connect(ctx.destination);
    osc.start(now);
    osc.stop(now + 0.65);
  }

  _playChime() {
    if (this.muted || !this.ctx || this.ctx.state !== 'running') return;
    const ctx = this.ctx;
    const now = ctx.currentTime + 0.005;
    const notes = [
      { freq: 880.0, start: 0.0, dur: 0.20, amp: 0.13 },
      { freq: 1174.66, start: 0.12, dur: 0.28, amp: 0.14 },
    ];
    for (const n of notes) {
      const t0 = now + n.start;
      const t1 = t0 + n.dur;
      const osc = ctx.createOscillator();
      const env = ctx.createGain();
      osc.type = 'sine';
      osc.frequency.setValueAtTime(n.freq, t0);
      env.gain.setValueAtTime(0.0001, t0);
      env.gain.linearRampToValueAtTime(n.amp, t0 + 0.01);
      env.gain.exponentialRampToValueAtTime(0.0001, t1);
      osc.connect(env);
      env.connect(ctx.destination);
      osc.start(t0);
      osc.stop(t1 + 0.02);
    }
  }

  update(state, hazardsActive, hazardFlashOn) {
    if (!state || !state.ego || !state.mw) return;

    // 1. Rising-edge chime on hmi.chime
    const hmi = Array.isArray(state.mw.hmi) ? state.mw.hmi : [];
    const chimeNow = hmi.includes('chime');
    if (chimeNow && !this._prevChime) {
      this._playChime();
    }
    this._prevChime = chimeNow;

    // 2. Hazard relay tick/tock synced strictly to live 1.5 Hz hazard flasher
    const flash = Boolean(hazardsActive && hazardFlashOn);
    if (hazardsActive && flash !== this._prevHazardOn) {
      this._playHazardTick(flash);
    }
    this._prevHazardOn = flash;

    // 3. Speed-scaled road hum & tire drone
    if (this.ctx && this.ctx.state === 'running' && this._humGain && this._humFilter) {
      const speedMps = Math.max(0, (state.ego.speed_mm_s || 0) * 0.001);
      const speedNorm = clamp(speedMps / 34.0, 0, 1);
      const now = this.ctx.currentTime;
      if (this.muted || speedMps < 0.4) {
        this._humGain.gain.setTargetAtTime(0.0001, now, 0.08);
        this._droneGain.gain.setTargetAtTime(0.0001, now, 0.08);
      } else {
        this._humGain.gain.setTargetAtTime(0.012 + speedNorm * 0.055, now, 0.12);
        this._humFilter.frequency.setTargetAtTime(140 + speedNorm * 340, now, 0.12);
        this._droneOsc.frequency.setTargetAtTime(42 + speedNorm * 46, now, 0.12);
        this._droneGain.gain.setTargetAtTime(0.004 + speedNorm * 0.018, now, 0.12);
      }
    }
  }
}

/* -------------------------------------------------------------------------- */
/*  MindwireDirector — Phase-driven cameras (1.2 s ease) + Key 'C'            */
/* -------------------------------------------------------------------------- */

export class MindwireDirector {
  constructor(sceneApp, hudRoot, { enabled = false, audioEnabled = true } = {}) {
    this.sceneApp = sceneApp;
    this.directorEnabled = Boolean(enabled);
    this.manualModeIndex = 0; // 0 = 'auto' (chase when director=0, phase-driven when director=1)

    this._activeShot = 'low_chase';
    this._shotTime = 0;
    this._transElapsed = TRANSITION_DUR_S;
    this._fromPos = new THREE.Vector3(-4.5, 3.15, 8.2);
    this._fromLook = new THREE.Vector3(-2.0, 0.95, -22.0);
    this._fromFov = 52;
    this._fromExposure = 0.85;
    this._curPos = this._fromPos.clone();
    this._curLook = this._fromLook.clone();
    this._curFov = 52;
    this._curExposure = 0.85;
    this._outPos = new THREE.Vector3();
    this._outLook = new THREE.Vector3();
    this._initialized = false;
    this._lastEgoZ = 0;

    this._aebShakeLeft = 0;
    this._orbitAngle = 0.55;
    this._toastTimer = null;

    this.streaks = new SpeedStreaksOverlay(hudRoot);
    this.audio = audioEnabled ? new MindwireAudio() : null;
    if (this.audio && new URLSearchParams(window.location.search).get('audio') === '0') this.audio.setMuted(true);
    this._fxSeen = { ecallPings: 0, twinImpacts: 0 };

    // Subtle ephemeral camera toast when user presses 'C'
    this.toastEl = document.createElement('div');
    this.toastEl.className = 'director-cam-toast';
    this.toastEl.hidden = true;
    hudRoot.appendChild(this.toastEl);

    this._onKeyDown = (ev) => {
      if (ev.repeat || ev.ctrlKey || ev.metaKey || ev.altKey) return;
      const tag = ev.target && ev.target.tagName;
      if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT') return;
      // Strictly key 'C' only (NEVER bind any keyboard steering!)
      if (ev.key === 'c' || ev.key === 'C') {
        this.cycleCamera();
      }
    };
    window.addEventListener('keydown', this._onKeyDown);

    this._onResize = () => this.streaks.resize();
    window.addEventListener('resize', this._onResize);
  }

  setMuted(muted) {
    if (this.audio) this.audio.setMuted(muted);
  }

  handleEvent(evt) {
    if (!evt || typeof evt.code !== 'string') return;
    if (evt.code === 'AEB') {
      this._aebShakeLeft = AEB_SHAKE_DUR_S;
    }
  }

  cycleCamera() {
    this.manualModeIndex = (this.manualModeIndex + 1) % MANUAL_MODES.length;
    const mode = MANUAL_MODES[this.manualModeIndex];
    this._showToast(MODE_LABELS[mode] || mode);
  }

  _showToast(label) {
    if (!this.toastEl) return;
    this.toastEl.textContent = label;
    this.toastEl.hidden = false;
    this.toastEl.dataset.visible = '1';
    if (this._toastTimer) clearTimeout(this._toastTimer);
    this._toastTimer = setTimeout(() => {
      this.toastEl.dataset.visible = '0';
      setTimeout(() => {
        if (this.toastEl.dataset.visible === '0') this.toastEl.hidden = true;
      }, 220);
    }, 1500);
  }

  _pickShotForState(state) {
    const manual = MANUAL_MODES[this.manualModeIndex];
    if (manual !== 'auto') return manual;
    if (!this.directorEnabled) return null; // Default scene chase camera

    const mw = state.mw;
    const phase = mw.phase;
    const isBlocked =
      (phase === 'RMF_HOLD' || phase === 'RMF_LANE_CHANGE') &&
      (mw.rear_decel_req_mm_s2 === REAR_BLOCKED_SENTINEL || mw.rear_decel_req_mm_s2 > REAR_DECEL_LIMIT_MM_S2);

    if (phase === 'RMF_STOPPED') return 'orbit';
    if (phase === 'RMF_LANE_CHANGE' || phase === 'RMF_STOPPING') return 'crane';
    if (isBlocked) return 'blind_spot';
    if (phase === 'ASK1' || phase === 'ASK2') return LOOK_V3 ? 'front_left' : 'ask_rear34';
    return 'low_chase';
  }

  shiftOriginZ(deltaZ) {
    if (!Number.isFinite(deltaZ) || deltaZ === 0) return;
    this._fromPos.z += deltaZ;
    this._fromLook.z += deltaZ;
    this._curPos.z += deltaZ;
    this._curLook.z += deltaZ;
    this._outPos.z += deltaZ;
    this._outLook.z += deltaZ;
    this._lastEgoZ += deltaZ;
  }

  _computeShotPose(shot, state) {
    const egoX = -state.ego.d_mm * 0.001;
    const egoZ = typeof this.sceneApp.getEgoWorldZ === 'function' ? this.sceneApp.getEgoWorldZ() : 0;
    const kappa = ((state.road && state.road.curv_upm && state.road.curv_upm[0]) || 0) * 1e-6;
    const curveDx = (ds) => (kappa !== 0 ? -0.5 * kappa * ds * ds : 0);

    switch (shot) {
      case 'front_left':
        // Front-left close-up highlighting hero fastback + cue light; lowered exposure (.76) prevents headlight washout
        return {
          pos: new THREE.Vector3(Math.max(egoX - 2.55, -5.65), 1.54, egoZ - 5.65),
          look: new THREE.Vector3(egoX + 0.15, 0.86, egoZ + 0.4),
          fov: 50,
          exposure: 0.76,
        };
      case 'ask_rear34':
        // Perception View: elevated rear 3/4 on the cue side, framing the road chevrons (never facing headlights)
        {
          const side = state.mw && state.mw.cue === 'RIGHT' ? 1 : -1;
          return {
            pos: new THREE.Vector3(clamp(egoX + side * 3.4, -5.6, 4.8), 4.4, egoZ + 8.6),
            look: new THREE.Vector3(egoX + side * 0.6 + curveDx(18), 0.5, egoZ - 18.0),
            fov: 52,
            exposure: 1.0,
          };
        }
      case 'blind_spot':
        // High right-rear blind-spot crane framing ego + semi-truck + amber blocked zone (FOV 52°)
        return {
          pos: new THREE.Vector3(Math.min(egoX + 3.45, 4.75), 5.15, egoZ + 10.9),
          look: new THREE.Vector3(egoX + 1.5 + curveDx(10), 1.15, egoZ - 10.5),
          fov: 52,
          exposure: 0.86,
        };
      case 'crane': {
        // Rising crane sweeping gently upward during lane change toward shoulder (FOV 53°)
        const rise = clamp(this._shotTime / 4.5, 0, 1);
        const y = lerp(5.9, 8.2, rise);
        const z = lerp(10.8, 12.8, rise);
        return {
          pos: new THREE.Vector3(Math.max(egoX - 1.65, -5.4), y, egoZ + z),
          look: new THREE.Vector3(egoX + 1.25 + curveDx(14), 0.75, egoZ - 14.0),
          fov: 53,
          exposure: 0.88,
        };
      }
      case 'orbit': {
        // Slow hero orbit kept cleanly on the highway-facing side of the shoulder (FOV 50°)
        const r = 5.6;
        const swing = -Math.PI * 0.5 + Math.sin(this._orbitAngle) * 0.82;
        const ox = clamp(egoX + Math.sin(swing) * r, -5.1, 4.7);
        const oz = egoZ + Math.cos(swing) * r;
        return {
          pos: new THREE.Vector3(ox, 2.05, oz),
          look: new THREE.Vector3(egoX, 0.82, egoZ),
          fov: 50,
          exposure: 0.92,
        };
      }
      case 'low_chase':
      default:
        // Sleek low heroic chase camera (FOV 52° — wide authentic road, never pinched)
        return {
          pos: new THREE.Vector3(Math.max(egoX - 1.05, -5.25), 2.2, egoZ + 7.2),
          look: new THREE.Vector3(egoX + 1.05 + curveDx(22), 0.95, egoZ - 22.0),
          fov: 52,
          exposure: 0.85,
        };
    }
  }

  update(state, dtSec) {
    if (!state || !state.ego || !state.mw) return;
    const dt = clamp(dtSec || 1 / 60, 0.001, 0.1);

    // 1. Speed streaks around viewport edges
    const speedMps = Math.max(0, (state.ego.speed_mm_s || 0) * 0.001);
    this.streaks.render(speedMps, dt);

    // 2. WebAudio (hazard relay tick, rising-edge chime, speed road hum)
    if (this.audio) {
      this.audio.update(state, this.sceneApp.getHazardsActive(), this.sceneApp.getHazardFlashOn());
      const fx = this.sceneApp.pvfx && this.sceneApp.pvfx.events;
      if (fx) {
        if (fx.twinImpacts !== this._fxSeen.twinImpacts) this.audio._playThud();
        if (fx.ecallPings !== this._fxSeen.ecallPings) this.audio._playPing();
        this._fxSeen.twinImpacts = fx.twinImpacts;
        this._fxSeen.ecallPings = fx.ecallPings;
      }
    }

    // 3. Camera Director / Key 'C' override
    const targetShot = this._pickShotForState(state);
    if (!targetShot) {
      this.sceneApp.setCameraOverride(null);
      this._initialized = false;
      return;
    }

    const egoZ = typeof this.sceneApp.getEgoWorldZ === 'function' ? this.sceneApp.getEgoWorldZ() : 0;

    if (!this._initialized) {
      this._activeShot = targetShot;
      this._shotTime = 0;
      this._transElapsed = TRANSITION_DUR_S;
      const pose = this._computeShotPose(targetShot, state);
      this._curPos.copy(pose.pos);
      this._curLook.copy(pose.look);
      this._curFov = pose.fov;
      this._curExposure = pose.exposure ?? 0.85;
      this._lastEgoZ = egoZ;
      this._initialized = true;
    } else {
      // Carry camera smoothly along with ego's true world-Z translation (zero elastic rubber-banding!)
      const dEgoZ = egoZ - this._lastEgoZ;
      if (Math.abs(dEgoZ) > 80.0) {
        // Large seek/loop jump: snap cleanly onto the new ego world Z
        const pose = this._computeShotPose(targetShot, state);
        this._curPos.copy(pose.pos);
        this._curLook.copy(pose.look);
        this._fromPos.copy(pose.pos);
        this._fromLook.copy(pose.look);
        this._activeShot = targetShot;
        this._transElapsed = TRANSITION_DUR_S;
      } else {
        this._curPos.z += dEgoZ;
        this._curLook.z += dEgoZ;
        this._fromPos.z += dEgoZ;
        this._fromLook.z += dEgoZ;
      }
      this._lastEgoZ = egoZ;

      if (targetShot !== this._activeShot) {
        this._fromPos.copy(this._curPos);
        this._fromLook.copy(this._curLook);
        this._fromFov = this._curFov;
        this._fromExposure = this._curExposure;
        this._activeShot = targetShot;
        this._shotTime = 0;
        this._transElapsed = 0;
      }
    }

    this._shotTime += dt;
    if (this._activeShot === 'orbit') {
      this._orbitAngle += dt * 0.22;
    }

    const goal = this._computeShotPose(this._activeShot, state);
    const goalExp = goal.exposure ?? 0.85;

    if (this._transElapsed < TRANSITION_DUR_S) {
      this._transElapsed = Math.min(TRANSITION_DUR_S, this._transElapsed + dt);
      const u = easeInOutCubic(this._transElapsed / TRANSITION_DUR_S);
      this._curPos.lerpVectors(this._fromPos, goal.pos, u);
      this._curLook.lerpVectors(this._fromLook, goal.look, u);
      this._curFov = lerp(this._fromFov, goal.fov, u);
      this._curExposure = lerp(this._fromExposure, goalExp, u);
    } else {
      const damp = 1 - Math.exp(-6.5 * dt);
      this._curPos.lerp(goal.pos, damp);
      this._curLook.lerp(goal.look, damp);
      this._curFov = lerp(this._curFov, goal.fov, damp);
      this._curExposure = lerp(this._curExposure, goalExp, damp);
    }

    this._outPos.copy(this._curPos);
    this._outLook.copy(this._curLook);

    // 0.3 s AEB impact/braking shake
    if (this._aebShakeLeft > 0) {
      this._aebShakeLeft = Math.max(0, this._aebShakeLeft - dt);
      const decay = this._aebShakeLeft / AEB_SHAKE_DUR_S;
      const t = performance.now() * 0.065;
      const amp = 0.22 * decay * decay;
      this._outPos.x += Math.sin(t * 1.9) * amp;
      this._outPos.y += Math.cos(t * 2.7) * amp * 0.7;
      this._outLook.x += Math.cos(t * 2.3) * amp * 0.6;
      this._outLook.y += Math.sin(t * 3.1) * amp * 0.5;
    }

    this.sceneApp.setCameraOverride({
      shot: this._activeShot,
      pos: this._outPos,
      look: this._outLook,
      fov: this._curFov,
      exposure: this._curExposure,
    });
  }
}
