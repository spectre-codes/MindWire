/**
 * MINDWIRE Track C — Perception View spatial overlays (host/web/pvfx.js)
 *
 * Every anchor comes from telemetry: ego/target/twin poses, mw.phase, mw.cue, mw.rear_decel_req,
 * ego.status (ecall_sent), twin.status (crashed), speeds. Only the animation is scripted.
 * Labels are anchored in 3D on the asphalt, never on a vehicle.
 */

import * as THREE from 'three';
import { PV } from './perception.js';

const CYAN = new THREE.Color(PV.cyan);
const AMBER = new THREE.Color(PV.amber);

function clamp(v, lo, hi) {
  return Math.max(lo, Math.min(hi, v));
}
function lerp(a, b, t) {
  return a + (b - a) * t;
}
function smooth(u) {
  return u * u * (3 - 2 * u);
}

export function makeLabelSprite(text, { color = '#7fe3f5', border = 'rgba(24,196,232,0.7)', bg = 'rgba(4,10,18,0.86)', fontSize = 30, depthTest = true } = {}) {
  const c = document.createElement('canvas');
  const ctx = c.getContext('2d');
  const font = `700 ${fontSize}px "Inter", "Segoe UI", system-ui, sans-serif`;
  ctx.font = font;
  const padX = fontSize * 0.75;
  const w = Math.ceil(ctx.measureText(text).width + padX * 2);
  const h = Math.ceil(fontSize * 2.0);
  c.width = w;
  c.height = h;
  ctx.font = font;
  const r = h * 0.22;
  ctx.beginPath();
  ctx.moveTo(r, 1);
  ctx.arcTo(w - 1, 1, w - 1, h - 1, r);
  ctx.arcTo(w - 1, h - 1, 1, h - 1, r);
  ctx.arcTo(1, h - 1, 1, 1, r);
  ctx.arcTo(1, 1, w - 1, 1, r);
  ctx.closePath();
  ctx.fillStyle = bg;
  ctx.fill();
  ctx.lineWidth = 2;
  ctx.strokeStyle = border;
  ctx.stroke();
  ctx.fillStyle = color;
  ctx.textBaseline = 'middle';
  ctx.fillText(text, padX, h * 0.53);
  const tex = new THREE.CanvasTexture(c);
  tex.colorSpace = THREE.SRGBColorSpace;
  const mat = new THREE.SpriteMaterial({ map: tex, transparent: true, depthWrite: false, depthTest, toneMapped: false });
  const sp = new THREE.Sprite(mat);
  sp.userData.aspect = w / h;
  sp.renderOrder = 12;
  return sp;
}

function gradientTexture(stops, w = 4, h = 128, vertical = true) {
  const c = document.createElement('canvas');
  c.width = vertical ? w : h;
  c.height = vertical ? h : w;
  const ctx = c.getContext('2d');
  const g = vertical ? ctx.createLinearGradient(0, 0, 0, h) : ctx.createLinearGradient(0, 0, h, 0);
  for (const [o, col] of stops) g.addColorStop(o, col);
  ctx.fillStyle = g;
  ctx.fillRect(0, 0, c.width, c.height);
  const t = new THREE.CanvasTexture(c);
  t.colorSpace = THREE.SRGBColorSpace;
  return t;
}

function createPadTexture() {
  const W = 256;
  const H = 768;
  const c = document.createElement('canvas');
  c.width = W;
  c.height = H;
  const ctx = c.getContext('2d');
  const g = ctx.createRadialGradient(W / 2, H / 2, 10, W / 2, H / 2, H * 0.55);
  g.addColorStop(0, 'rgba(24,196,232,0.30)');
  g.addColorStop(1, 'rgba(24,196,232,0.06)');
  ctx.fillStyle = g;
  ctx.fillRect(0, 0, W, H);
  ctx.strokeStyle = 'rgba(120,230,250,0.95)';
  ctx.lineWidth = 10;
  ctx.strokeRect(10, 10, W - 20, H - 20);
  ctx.lineWidth = 3;
  ctx.strokeRect(30, 30, W - 60, H - 60);
  const t = new THREE.CanvasTexture(c);
  t.colorSpace = THREE.SRGBColorSpace;
  return t;
}

/** Write 8 corner brackets (arms `arm` m long) of an axis-aligned box into a 48-vertex position array. */
function writeBrackets(arr, min, max, arm = 0.6) {
  let i = 0;
  for (const x of [0, 1]) {
    for (const y of [0, 1]) {
      for (const z of [0, 1]) {
        const cx = x ? max.x : min.x;
        const cy = y ? max.y : min.y;
        const cz = z ? max.z : min.z;
        const sx = x ? -1 : 1;
        const sy = y ? -1 : 1;
        const sz = z ? -1 : 1;
        const ax = Math.min(arm, (max.x - min.x) * 0.45);
        const ay = Math.min(arm, (max.y - min.y) * 0.45);
        const az = Math.min(arm, (max.z - min.z) * 0.45);
        arr.set([cx, cy, cz, cx + sx * ax, cy, cz, cx, cy, cz, cx, cy + sy * ay, cz, cx, cy, cz, cx, cy, cz + sz * az], i);
        i += 18;
      }
    }
  }
}

function bracketGeometry(sx, sy, sz, arm = 0.9) {
  const hx = sx / 2;
  const hy = sy / 2;
  const hz = sz / 2;
  const ax = Math.min(arm, sx * 0.3);
  const ay = Math.min(arm, sy * 0.3);
  const az = Math.min(arm * 1.6, sz * 0.25);
  const v = [];
  for (const x of [-1, 1]) {
    for (const y of [-1, 1]) {
      for (const z of [-1, 1]) {
        const cx = x * hx;
        const cy = y * hy;
        const cz = z * hz;
        v.push(cx, cy, cz, cx - x * ax, cy, cz);
        v.push(cx, cy, cz, cx, cy - y * ay, cz);
        v.push(cx, cy, cz, cx, cy, cz - z * az);
      }
    }
  }
  const g = new THREE.BufferGeometry();
  g.setAttribute('position', new THREE.Float32BufferAttribute(v, 3));
  return g;
}

function chevronGeometry() {
  // Flat chevron pointing +X, lying on the road
  const s = new THREE.Shape();
  const L = 1.1;
  const W = 1.5;
  const T = 0.42;
  s.moveTo(-L * 0.5, W * 0.5);
  s.lineTo(L * 0.5, 0);
  s.lineTo(-L * 0.5, -W * 0.5);
  s.lineTo(-L * 0.5 + T, -W * 0.5);
  s.lineTo(L * 0.5 - T * 0.9, 0);
  s.lineTo(-L * 0.5 + T, W * 0.5);
  s.closePath();
  const g = new THREE.ShapeGeometry(s);
  g.rotateX(-Math.PI / 2);
  return g;
}

/**
 * Screen-space labels projected from 3D anchors: no depth occlusion, clamped inside the view with a
 * 24 px margin, never overlapping the ego's screen box or each other.
 */
class ScreenLabels {
  constructor() {
    this.root = document.createElement('div');
    this.root.className = 'mw-labels';
    document.body.appendChild(this.root);
    this.items = [];
    this._v = new THREE.Vector3();
  }

  add(text, cls, priority) {
    const el = document.createElement('div');
    el.className = `mw-label ${cls}`;
    el.textContent = text;
    el.hidden = true;
    this.root.appendChild(el);
    const item = { el, text, anchor: new THREE.Vector3(), active: false, priority, w: 0, h: 0 };
    this.items.push(item);
    this.items.sort((a, b) => a.priority - b.priority);
    return item;
  }

  static overlaps(a, b) {
    return a.x0 < b.x1 && a.x1 > b.x0 && a.y0 < b.y1 && a.y1 > b.y0;
  }

  layout(camera, region, egoRect) {
    const M = 24;
    const placed = egoRect ? [egoRect] : [];
    camera.updateMatrixWorld();
    for (const it of this.items) {
      if (!it.active) {
        if (!it.el.hidden) it.el.hidden = true;
        continue;
      }
      if (it.el.hidden) it.el.hidden = false;
      if (!it.w) {
        it.w = it.el.offsetWidth || 160;
        it.h = it.el.offsetHeight || 26;
      }
      const v = this._v.copy(it.anchor).project(camera);
      if (v.z > 1) {
        // behind the camera: mirror and pin to the bottom edge of the view
        v.x = -v.x;
        v.y = -1;
      }
      const cx = region.x0 + (v.x * 0.5 + 0.5) * region.w;
      const cy = (-v.y * 0.5 + 0.5) * region.h;
      const clampRect = (x, y) => {
        const x0 = clamp(x - it.w * 0.5, region.x0 + M, region.x0 + region.w - M - it.w);
        const y0 = clamp(y - it.h * 0.5, M, region.h - M - it.h);
        return { x0, y0, x1: x0 + it.w, y1: y0 + it.h };
      };
      let best = null;
      const step = it.h + 8;
      outer: for (const dy of [0, -1, 1, -2, 2, -3, 3, -4, -5]) {
        for (const dx of [0, -0.6, 0.6, -1.2, 1.2]) {
          const r = clampRect(cx + dx * it.w, cy + dy * step);
          if (!placed.some((p) => ScreenLabels.overlaps(r, p))) {
            best = r;
            break outer;
          }
        }
      }
      if (!best) best = clampRect(cx, cy);
      placed.push({ x0: best.x0 - 4, y0: best.y0 - 4, x1: best.x1 + 4, y1: best.y1 + 4 });
      it.el.style.transform = `translate3d(${Math.round(best.x0)}px, ${Math.round(best.y0)}px, 0)`;
    }
  }
}

export class PerceptionFx {
  constructor(sceneApp, { createDynamicRibbonGeometry, updateDynamicRibbonGeometry }) {
    this.app = sceneApp;
    this.updateRibbon = updateDynamicRibbonGeometry;
    this.t = 0;
    this.events = { ecallPings: 0, twinImpacts: 0 };
    const og = sceneApp.overlayGroup;
    const segs = 48;
    this.segs = segs;

    // --- Path carpet + side rails (cyan, flowing chevrons from the existing path texture)
    this.carpetTex = sceneApp.plannedPathTex.clone();
    this.carpetTex.needsUpdate = true;
    this.carpetTex.repeat.set(1, 7.0);
    this.carpetMat = new THREE.MeshBasicMaterial({
      map: this.carpetTex,
      color: new THREE.Color(0.32, 0.86, 1.0),
      vertexColors: true,
      transparent: true,
      opacity: 0.78,
      depthWrite: false,
      side: THREE.DoubleSide,
    });
    this.carpet = new THREE.Mesh(createDynamicRibbonGeometry(segs), this.carpetMat);
    this.railMat = new THREE.MeshBasicMaterial({
      color: new THREE.Color(0.35, 1.05, 1.25),
      vertexColors: true,
      transparent: true,
      opacity: 0.9,
      depthWrite: false,
      side: THREE.DoubleSide,
    });
    this.rails = [0, 1].map(() => new THREE.Mesh(createDynamicRibbonGeometry(segs), this.railMat));
    for (const m of [this.carpet, ...this.rails]) {
      m.frustumCulled = false;
      m.renderOrder = 5;
      m.visible = false;
      og.add(m);
    }

    // --- SAFE STOP ZONE pad
    this.padMat = new THREE.MeshBasicMaterial({
      map: createPadTexture(),
      transparent: true,
      opacity: 0.9,
      depthWrite: false,
      toneMapped: false,
    });
    const padGeom = new THREE.PlaneGeometry(2.5, 7.5);
    padGeom.rotateX(-Math.PI / 2);
    this.pad = new THREE.Mesh(padGeom, this.padMat);
    this.pad.renderOrder = 6;
    this.pad.visible = false;
    og.add(this.pad);

    // --- Blocked: bracket box on the blocking vehicle + label on the asphalt
    this.bracketMat = new THREE.LineBasicMaterial({ color: AMBER.clone().multiplyScalar(1.1), transparent: true, opacity: 0.95, toneMapped: false });
    // World-space brackets rebuilt each frame from the blocking vehicle's actual Box3
    const bg = new THREE.BufferGeometry();
    bg.setAttribute('position', new THREE.BufferAttribute(new Float32Array(48 * 3), 3));
    this.bracket = new THREE.LineSegments(bg, this.bracketMat);
    this.bracket.frustumCulled = false;
    this.bracket.visible = false;
    this._box = new THREE.Box3();
    this._meshBox = new THREE.Box3();
    this.bracket.renderOrder = 7;
    this._bracketKey = '';
    og.add(this.bracket);
    this.blockedLabel = makeLabelSprite('LANE CHANGE BLOCKED · rear > 3.7 m/s²', {
      color: '#ffc46b',
      border: 'rgba(255,163,26,0.85)',
      bg: 'rgba(16,10,4,0.88)',
      fontSize: 28,
    });
    this.blockedLabel.visible = false;
    og.add(this.blockedLabel);

    // --- ASK cue: three chevrons on the road + soft side pulse along the car
    const chevGeom = chevronGeometry();
    this.chevrons = [0, 1, 2].map(() => {
      const m = new THREE.Mesh(
        chevGeom,
        new THREE.MeshBasicMaterial({ color: CYAN.clone().multiplyScalar(1.25), transparent: true, opacity: 0.0, depthWrite: false, toneMapped: false })
      );
      m.renderOrder = 6;
      m.visible = false;
      og.add(m);
      return m;
    });
    const sideTex = gradientTexture([[0, 'rgba(24,196,232,0.0)'], [0.5, 'rgba(24,196,232,0.85)'], [1, 'rgba(24,196,232,0.0)']], 4, 128, false);
    this.sidePulseMat = new THREE.MeshBasicMaterial({ map: sideTex, transparent: true, opacity: 0, blending: THREE.AdditiveBlending, depthWrite: false });
    const sideGeom = new THREE.PlaneGeometry(0.9, 5.2);
    sideGeom.rotateX(-Math.PI / 2);
    this.sidePulse = new THREE.Mesh(sideGeom, this.sidePulseMat);
    this.sidePulse.renderOrder = 4;
    this.sidePulse.visible = false;
    og.add(this.sidePulse);
    this._cue = 'NONE';

    // --- eCALL: expanding cyan ring from the roof + label
    const ringGeom = new THREE.RingGeometry(0.94, 1.0, 96);
    ringGeom.rotateX(-Math.PI / 2);
    this.ringMat = new THREE.MeshBasicMaterial({ color: CYAN.clone().multiplyScalar(1.2), transparent: true, opacity: 0, depthWrite: false, toneMapped: false, side: THREE.DoubleSide });
    this.ring = new THREE.Mesh(ringGeom, this.ringMat);
    this.ring.renderOrder = 6;
    this.ring.visible = false;
    og.add(this.ring);
    this.ecallLabel = makeLabelSprite('eCALL SENT', { fontSize: 30 });
    this.ecallLabel.visible = false;
    og.add(this.ecallLabel);
    this._ecallActive = false;
    this._ringClock = 0;

    // Hide the v3 overlays that this module replaces
    sceneApp.plannedPathMesh.visible = false;
    sceneApp.blockedSprite.visible = false;

    this._initTwinFx();

    this.labels = new ScreenLabels();
    this.lblBlocked = this.labels.add('LANE CHANGE BLOCKED · rear > 3.7 m/s²', 'mw-label-amber', 0);
    this.lblEcall = this.labels.add('eCALL SENT', 'mw-label-cyan', 1);
    this.lblPad = this.labels.add('SAFE STOP ZONE', 'mw-label-cyan', 2);
    this.lblLcWait = this.labels.add('LC WAITING', 'mw-label-cyan mw-label-small', 3);
    this._egoRectV = new THREE.Vector3();
  }

  /** Project label anchors after the frame is rendered (camera is final). */
  layoutLabels() {
    const app = this.app;
    const w = app._viewW || window.innerWidth;
    const h = app._viewH || window.innerHeight;
    const halfW = Math.floor(w * 0.5);
    const region = app.splitMode ? { x0: halfW, w: w - halfW, h } : { x0: 0, w, h };
    // ego screen box in the same region
    let egoRect = null;
    if (app.models.egoLoaded) {
      const cam = app.camera;
      cam.updateMatrixWorld();
      const sz = app.models.sedanSize;
      const e = app.egoGroup.position;
      let x0 = Infinity;
      let x1 = -Infinity;
      let y0 = Infinity;
      let y1 = -Infinity;
      for (const dx of [-sz.x * 0.5, sz.x * 0.5]) {
        for (const dy of [0, sz.y]) {
          for (const dz of [-sz.z * 0.5, sz.z * 0.5]) {
            const v = this._egoRectV.set(e.x + dx, dy, e.z + dz).project(cam);
            if (v.z < -1 || v.z > 1) continue;
            const px = region.x0 + (v.x * 0.5 + 0.5) * region.w;
            const py = (-v.y * 0.5 + 0.5) * region.h;
            x0 = Math.min(x0, px);
            x1 = Math.max(x1, px);
            y0 = Math.min(y0, py);
            y1 = Math.max(y1, py);
          }
        }
      }
      if (Number.isFinite(x0)) egoRect = { x0: x0 - 6, y0: y0 - 6, x1: x1 + 6, y1: y1 + 6 };
    }
    this.labels.layout(app.camera, region, egoRect);
  }

  /* ------------------------------------------------------------------------------------------ */
  /*  Twin impact (P5): flash, sparks, asphalt shockwave, wireframe glitch, IMPACT stamp          */
  /*  Fires on the rising edge of twin.status 'crashed'. The twin's pose is never touched.        */
  /* ------------------------------------------------------------------------------------------ */

  _initTwinFx() {
    const g = new THREE.Group();
    g.name = 'twin_impact_fx';
    this.app.scene.add(g); // not in overlayGroup: must render in the left (twin) half too
    this.twinFx = g;
    const flashTex = gradientTexture([[0, 'rgba(255,255,255,1)'], [1, 'rgba(255,255,255,0)']], 4, 64, true);
    const c = document.createElement('canvas');
    c.width = c.height = 128;
    const ctx = c.getContext('2d');
    const rg = ctx.createRadialGradient(64, 64, 0, 64, 64, 64);
    rg.addColorStop(0, 'rgba(255,235,235,1)');
    rg.addColorStop(0.25, 'rgba(255,60,80,0.85)');
    rg.addColorStop(1, 'rgba(120,0,20,0)');
    ctx.fillStyle = rg;
    ctx.fillRect(0, 0, 128, 128);
    flashTex.dispose();
    const ft = new THREE.CanvasTexture(c);
    ft.colorSpace = THREE.SRGBColorSpace;
    this.flash = new THREE.Sprite(new THREE.SpriteMaterial({ map: ft, color: new THREE.Color(2.2, 0.5, 0.6), transparent: true, opacity: 0, blending: THREE.AdditiveBlending, depthWrite: false, toneMapped: false }));
    this.flash.visible = false;
    g.add(this.flash);

    const N = 140;
    this.sparkN = N;
    this.sparkPos = new Float32Array(N * 3);
    this.sparkVel = new Float32Array(N * 3);
    const sg = new THREE.BufferGeometry();
    sg.setAttribute('position', new THREE.BufferAttribute(this.sparkPos, 3));
    this.sparks = new THREE.Points(sg, new THREE.PointsMaterial({ color: new THREE.Color(2.0, 0.55, 0.45), size: 0.09, transparent: true, opacity: 1, blending: THREE.AdditiveBlending, depthWrite: false, toneMapped: false }));
    this.sparks.frustumCulled = false;
    this.sparks.visible = false;
    g.add(this.sparks);

    const ringGeom = new THREE.RingGeometry(0.9, 1.0, 72);
    ringGeom.rotateX(-Math.PI / 2);
    this.shock = new THREE.Mesh(ringGeom, new THREE.MeshBasicMaterial({ color: new THREE.Color(1.6, 0.18, 0.26), transparent: true, opacity: 0, depthWrite: false, toneMapped: false, side: THREE.DoubleSide }));
    this.shock.visible = false;
    g.add(this.shock);

    this.stamp = document.createElement('div');
    this.stamp.className = 'mw-impact-stamp';
    this.stamp.hidden = true;
    document.body.appendChild(this.stamp);

    this._twinCrashed = null; // unknown until the first state
    this._impactT = -1;
  }

  _contactPoint(state, kappa) {
    const app = this.app;
    const tw = state.twin;
    const tp = app.worldFromTelemetry(tw.s_mm, tw.d_mm, state.ego.s_mm, kappa);
    let best = null;
    let bestD = Infinity;
    for (const t of state.targets || []) {
      const p = app.worldFromTelemetry(t.s_mm, t.d_mm, state.ego.s_mm, kappa);
      const d = Math.hypot(p.x - tp.x, p.z - tp.z);
      if (d < bestD) {
        bestD = d;
        best = { t, p };
      }
    }
    const twinHalfL = 2.36;
    if (!best || bestD > 14) {
      // no nearby target in telemetry: the twin's front
      const yaw = (tw.heading_urad || 0) * 1e-6;
      return new THREE.Vector3(tp.x - Math.sin(-yaw) * twinHalfL, 0.7, tp.z - Math.cos(yaw) * twinHalfL);
    }
    const { t, p } = best;
    const halfL = (t.length_mm || 4600) * 0.0005;
    const halfW = (t.width_mm || 1850) * 0.0005;
    // longitudinal overlap midpoint, lateral midpoint between facing sides
    const z0 = Math.max(tp.z - twinHalfL, p.z - halfL);
    const z1 = Math.min(tp.z + twinHalfL, p.z + halfL);
    const z = z0 <= z1 ? (z0 + z1) * 0.5 : (tp.z + p.z) * 0.5;
    const sx = Math.sign(p.x - tp.x) || 1;
    const x = ((tp.x + sx * 0.99) + (p.x - sx * halfW)) * 0.5;
    return new THREE.Vector3(x, 0.75, z);
  }

  _updateTwinFx(state, kappa) {
    if (!state.twin) return;
    const st = Array.isArray(state.twin.status) ? state.twin.status : [];
    const crashed = st.includes('crashed');
    if (this._twinCrashed === false && crashed) this._triggerImpact(state, kappa);
    this._twinCrashed = crashed;
  }

  _triggerImpact(state, kappa) {
    this.events.twinImpacts++;
    this.freezeRequested = true; // split view: freeze the left half on this frame
    this.twinFx.position.set(0, 0, 0);
    const cp = this._contactPoint(state, kappa);
    this._impactPos = cp;
    this._impactT = 0;
    this.flash.position.copy(cp);
    this.flash.visible = true;
    this.shock.position.set(cp.x, 0.04, cp.z);
    this.shock.visible = true;
    for (let i = 0; i < this.sparkN; i++) {
      this.sparkPos[i * 3] = cp.x;
      this.sparkPos[i * 3 + 1] = cp.y;
      this.sparkPos[i * 3 + 2] = cp.z;
      const a = Math.random() * Math.PI * 2;
      const sp = 2 + Math.random() * 7;
      this.sparkVel[i * 3] = Math.cos(a) * sp;
      this.sparkVel[i * 3 + 1] = 1.5 + Math.random() * 4.5;
      this.sparkVel[i * 3 + 2] = Math.sin(a) * sp + 4; // carried along the road
    }
    this.sparks.geometry.attributes.position.needsUpdate = true;
    this.sparks.visible = true;
    // Speed straight from the twin's telemetry at the crash edge
    const kmh = Math.round(Math.max(0, state.twin.speed_mm_s || 0) * 0.0036);
    if (this.app.splitMode) {
      // ?split=1: stamp anchored to the contact point, inside the left (twin) half only
      this.stamp.textContent = `IMPACT · ${kmh} km/h`;
      this.stamp.hidden = false;
      this.stamp.classList.remove('mw-stamp-in');
      void this.stamp.offsetWidth;
      this.stamp.classList.add('mw-stamp-in');
      this._placeStamp();
    } else {
      // Normal view: small red HUD toast at the top-left for 3 s (never a floating sign)
      this.stamp.hidden = true;
      this._showToast(`Today's car crashed · ${kmh} km/h`);
    }
    // brief wireframe glitch on the twin's materials (pose untouched)
    this._glitchMats = [];
    const twin = this.app.models.twinMesh;
    if (twin) {
      twin.traverse((o) => {
        const mats = o.material ? (Array.isArray(o.material) ? o.material : [o.material]) : [];
        for (const m of mats) if ('wireframe' in m && !this._glitchMats.includes(m)) this._glitchMats.push(m);
      });
    }
  }

  _showToast(text) {
    if (!this.toast) {
      this.toast = document.createElement('div');
      this.toast.className = 'mw-crash-toast';
      const host = document.querySelector('.hud-top-left');
      if (host) host.prepend(this.toast);
      else document.body.appendChild(this.toast);
    }
    this.toast.textContent = text;
    this.toast.hidden = false;
    clearTimeout(this._toastTimer);
    this._toastTimer = setTimeout(() => {
      this.toast.hidden = true;
    }, 3000);
  }

  _placeStamp() {
    if (this.stamp.hidden || !this._impactPos) return;
    const app = this.app;
    const cam = app._frozenTwinCam || app.twinCamera;
    const w = app._viewW || window.innerWidth;
    const h = app._viewH || window.innerHeight;
    const halfW = Math.floor(w * 0.5);
    cam.updateMatrixWorld();
    const v = this._tmpV || (this._tmpV = new THREE.Vector3());
    v.copy(this._impactPos).project(cam);
    let x = halfW * 0.5;
    let y = h * 0.36;
    if (v.z > -1 && v.z < 1) {
      x = (v.x * 0.5 + 0.5) * halfW;
      y = (-v.y * 0.5 + 0.5) * h - 70;
    }
    const sw = this.stamp.offsetWidth || 240;
    const sh = this.stamp.offsetHeight || 48;
    x = clamp(x, 24 + sw * 0.5, halfW - 24 - sw * 0.5);
    y = clamp(y, 90 + sh * 0.5, h - 120 - sh * 0.5);
    this.stamp.style.left = `${Math.round(x)}px`;
    this.stamp.style.top = `${Math.round(y)}px`;
  }

  _animateTwinFx(dt) {
    if (this._impactT < 0) return;
    this._impactT += dt;
    const t = this._impactT;
    // 0.45 s crimson flash
    const f = t < 0.45 ? 1 - t / 0.45 : 0;
    this.flash.material.opacity = f;
    this.flash.scale.setScalar(2.5 + 5 * (1 - f));
    this.flash.visible = f > 0;
    // sparks
    if (this.sparks.visible) {
      for (let i = 0; i < this.sparkN; i++) {
        this.sparkVel[i * 3 + 1] -= 9.8 * dt;
        this.sparkPos[i * 3] += this.sparkVel[i * 3] * dt;
        this.sparkPos[i * 3 + 1] = Math.max(0.02, this.sparkPos[i * 3 + 1] + this.sparkVel[i * 3 + 1] * dt);
        this.sparkPos[i * 3 + 2] += this.sparkVel[i * 3 + 2] * dt;
      }
      this.sparks.geometry.attributes.position.needsUpdate = true;
      this.sparks.material.opacity = clamp(1 - t / 0.8, 0, 1);
      if (t > 0.8) this.sparks.visible = false;
    }
    // asphalt shockwave ring
    const sp = clamp(t / 0.75, 0, 1);
    this.shock.scale.set(0.5 + sp * 10, 1, 0.5 + sp * 10);
    this.shock.material.opacity = (1 - sp) * 0.9;
    this.shock.visible = sp < 1;
    // wireframe glitch: three short pulses within 0.42 s
    const on = t < 0.42 && Math.floor(t / 0.07) % 2 === 0;
    for (const m of this._glitchMats || []) {
      if (m.wireframe !== on) {
        m.wireframe = on;
      }
    }
    if (t > 3.6) this.stamp.hidden = true;
    else this._placeStamp();
    if (t > 3.7) {
      this._impactT = -1;
      for (const m of this._glitchMats || []) m.wireframe = false;
    }
  }

  _scale(sprite, perM, minH, maxH) {
    const cam = this.app.camera;
    const h = clamp(cam.position.distanceTo(sprite.position) * perM, minH, maxH);
    sprite.scale.set(h * sprite.userData.aspect, h, 1);
  }

  /** Called at the end of MindwireScene._updateOverlays with lane geometry already derived from telemetry. */
  update(state, dtSec, ctx) {
    const app = this.app;
    this._updateTwinFx(state, ctx.kappa);
    const { egoX, egoZ, kappa, laneW, shoulderW, phase, currLaneCenterX, nextRightX, nextTargetWidth, hasRightTarget } = ctx;
    const mw = state.mw;
    const ego = state.ego;
    const curveDx = (ds) => (kappa !== 0 ? -0.5 * kappa * ds * ds : 0);
    const rightTravelEdge = 0.5 * laneW;
    const shoulderCenterX = rightTravelEdge + 0.5 * shoulderW;

    // v3 meshes this module replaces stay hidden
    app.plannedPathMesh.visible = false;
    app.blockedSprite.visible = false;

    // ---------------- Path carpet + SAFE STOP ZONE pad
    const showPath = phase === 'RMF_HOLD' || phase === 'RMF_LANE_CHANGE' || phase === 'RMF_STOPPING';
    const showPad = phase === 'RMF_LANE_CHANGE' || phase === 'RMF_STOPPING';
    let padDs = 32;
    if (showPad) {
      // Stopping distance from telemetry speed & decel when braking; else the shoulder ahead of the ego
      const v = Math.max(0, (ego.speed_mm_s || 0) * 0.001);
      const a = (ego.accel_mm_s2 || 0) * 0.001;
      if (a < -0.3) padDs = clamp((v * v) / (2 * -a), 7, 45);
      const padX = shoulderCenterX + curveDx(padDs);
      this.pad.position.set(padX, 0.03, egoZ - padDs);
      this.pad.rotation.y = kappa * padDs;
    }
    this.pad.visible = showPad;
    this.lblPad.active = showPad;
    if (showPad) this.lblPad.anchor.copy(this.pad.position);

    for (const m of [this.carpet, ...this.rails]) m.visible = showPath;
    if (showPath) {
      const targetX = app._lcTargetX !== null && app._lcTargetX !== undefined ? app._lcTargetX : egoX;
      const startDs = 2.6;
      const endDs = showPad ? Math.max(padDs, 10) : 46;
      const curveEnd = Math.min(30, endDs - 2);
      const blend = app._pathCurveBlend;
      const center = (t) => {
        const ds = lerp(startDs, endDs, t);
        let x = egoX;
        if (blend > 0.005) x = lerp(egoX, targetX, smooth(clamp((ds - startDs) / Math.max(1, curveEnd - startDs), 0, 1)) * blend);
        return { x: x + curveDx(ds), z: egoZ - ds };
      };
      this.updateRibbon(this.carpet.geometry, this.segs, 0.82, 0.024, center, true);
      this.updateRibbon(this.rails[0].geometry, this.segs, 0.05, 0.03, (t) => { const p = center(t); p.x -= 0.86; return p; }, true);
      this.updateRibbon(this.rails[1].geometry, this.segs, 0.05, 0.03, (t) => { const p = center(t); p.x += 0.86; return p; }, true);
    }

    // ---------------- LC WAITING: small tag at the fork of the dashed branch
    this.lblLcWait.active = app.lcWaitSprite.visible;
    if (app.lcWaitSprite.visible) {
      const ds = 6.4; // fork of the dashed branch (branch starts 6 m ahead in the ego lane)
      this.lblLcWait.anchor.set(lerp(currLaneCenterX, nextRightX, 0.1) + curveDx(ds), 0.05, egoZ - ds);
      app.lcWaitSprite.visible = false;
    }

    // ---------------- Blocked: bracket on the blocking vehicle + hatched corridor label
    const blocked = Boolean(app._blockedActive);
    let blocker = null;
    if (blocked && Array.isArray(state.targets)) {
      let best = Infinity;
      for (const t of state.targets) {
        const p = app.worldFromTelemetry(t.s_mm, t.d_mm, ego.s_mm, kappa);
        const ds = (t.s_mm - ego.s_mm) * 0.001;
        if (Math.abs(p.x - nextRightX) > nextTargetWidth * 0.6 || ds < -60 || ds > 35) continue;
        if (Math.abs(ds) < best) {
          best = Math.abs(ds);
          blocker = { t, p };
        }
      }
    }
    // Box3 of the blocking vehicle's rendered body (opaque meshes only: no decals/pools/streaks)
    let haveBox = false;
    const entry = blocker && app.targetEntries ? app.targetEntries.get(blocker.t.id) : null;
    if (entry && entry.group && entry.group.visible) {
      entry.group.updateMatrixWorld(true);
      const box = this._box.makeEmpty();
      entry.group.traverse((o) => {
        if (!o.isMesh || !o.visible || !o.geometry) return;
        const m = Array.isArray(o.material) ? o.material[0] : o.material;
        if (m && (m.transparent || m.blending === THREE.AdditiveBlending)) return;
        if (!o.geometry.boundingBox) o.geometry.computeBoundingBox();
        box.union(this._meshBox.copy(o.geometry.boundingBox).applyMatrix4(o.matrixWorld));
      });
      if (!box.isEmpty()) {
        box.expandByScalar(0.15);
        writeBrackets(this.bracket.geometry.attributes.position.array, box.min, box.max, 0.6);
        this.bracket.geometry.attributes.position.needsUpdate = true;
        haveBox = true;
      }
    }
    this.bracket.visible = haveBox;
    this.blockedLabel.visible = false;
    this.lblBlocked.active = blocked;
    if (blocked) {
      // corridor near end, on the asphalt (shoulder side of the target lane): never on a vehicle
      const ds = 4.0;
      const lx = (hasRightTarget ? nextRightX + nextTargetWidth * 0.5 + 1.25 : shoulderCenterX) + curveDx(ds);
      this.lblBlocked.anchor.set(lx, 0.05, egoZ - ds);
    }

    // ---------------- ASK1/ASK2 chevrons toward mw.cue + side pulse
    const asking = (phase === 'ASK1' || phase === 'ASK2') && (mw.cue === 'LEFT' || mw.cue === 'RIGHT');
    this._cue = asking ? mw.cue : 'NONE';
    const side = mw.cue === 'LEFT' ? -1 : 1;
    for (let i = 0; i < 3; i++) {
      const ch = this.chevrons[i];
      ch.visible = asking;
      if (!asking) continue;
      const ds = 15 + i * 5;
      ch.position.set(egoX + side * (0.25 + i * 0.45) + curveDx(ds), 0.035, egoZ - ds);
      ch.rotation.y = side < 0 ? Math.PI : 0;
    }
    this.sidePulse.visible = asking;
    if (asking) this.sidePulse.position.set(egoX + side * 1.45, 0.03, egoZ);

    // ---------------- STOPPED: eCall ring while ego.status reports ecall_sent
    const egoStatus = Array.isArray(ego.status) ? ego.status : [];
    const ecall = egoStatus.includes('ecall_sent');
    if (ecall && !this._ecallActive) this._ringClock = 0;
    this._ecallActive = ecall;
    this.ecallLabel.visible = false;
    this.lblEcall.active = ecall;
    if (ecall) this.lblEcall.anchor.set(egoX, 2.3, egoZ);
  }

  /** Per-frame animation (render clock). */
  animate(dt) {
    this.t += dt;
    this._animateTwinFx(dt);
    const t = this.t;
    if (this.carpet.visible) this.carpetTex.offset.y = (((this.carpetTex.offset.y - dt * 1.4) % 1) + 1) % 1;
    if (this.bracket.visible) this.bracketMat.opacity = 0.72 + 0.26 * (0.5 + 0.5 * Math.sin(t * Math.PI * 2.4));
    const bz = this.app.blockedZoneTex;
    if (this.app._blockedActive && bz) {
      bz.wrapS = THREE.RepeatWrapping;
      bz.wrapT = THREE.RepeatWrapping;
      bz.offset.y = (((bz.offset.y - dt * 0.9) % 1) + 1) % 1;
    }
    if (this.pad.visible) this.padMat.opacity = 0.72 + 0.22 * (0.5 + 0.5 * Math.sin(t * 3.2));
    if (this._cue !== 'NONE') {
      for (let i = 0; i < 3; i++) {
        const w = 0.5 + 0.5 * Math.sin(t * 6.0 - i * 1.1);
        this.chevrons[i].material.opacity = 0.25 + 0.7 * w * w;
      }
      this.sidePulseMat.opacity = 0.18 + 0.32 * (0.5 + 0.5 * Math.sin(t * Math.PI * 2 * 1.1));
    }

    // eCall ring every 1.5 s (point cloud ring shares the phase)
    const pcm = this.app.pointCloudMat;
    if (this._ecallActive) {
      const prev = this._ringClock;
      this._ringClock += dt;
      if (Math.floor(prev / 1.5) !== Math.floor(this._ringClock / 1.5) || prev === 0) this.events.ecallPings++;
      const ph = (this._ringClock % 1.5) / 1.5;
      const ego = this.app.egoGroup.position;
      const r = 0.6 + ph * 110;
      this.ring.visible = true;
      this.ring.position.set(ego.x, lerp(1.5, 0.04, clamp(ph * 6, 0, 1)), ego.z);
      this.ring.scale.set(r, 1, r);
      this.ringMat.opacity = (1 - ph) * 0.85;
      if (pcm) {
        pcm.uniforms.uRingPhase.value = ph;
        pcm.uniforms.uRingAmp.value = 1;
      }
    } else {
      this.ring.visible = false;
      if (pcm) pcm.uniforms.uRingAmp.value = 0;
    }
  }
}
