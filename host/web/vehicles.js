/**
 * MINDWIRE Track C — Visual Pass 2 Vehicle Builder & Animator (host/web/vehicles.js)
 *
 * Updated COLOUR LAW:
 *   - Neon/hologram RED = twin ONLY (Fresnel rim + scanlines + 30° feature edges)
 *   - Physical tail/brake lamps = real red (#ff2a1a, emissive 2.5 running / 6.0 braking) at real lamp size
 *   - AMBER = hazards (#ffa31a emissive 5.0, 1.5 Hz w/ 60 ms ease, front+rear+mirrors), blocked zone, truck markers (emissive 3.0)
 *   - CYAN = ego paint (#0b7fa0 clearcoat 1.0 / 0.04), path, MINDWIRE UI
 */

import * as THREE from 'three';
import { GLTFLoader } from 'three/addons/loaders/GLTFLoader.js';
import { LOOK_V3, applyHeroPaintShader } from './perception.js';

const DEG2RAD = Math.PI / 180;
const MAX_ROLL_RAD = 2.0 * DEG2RAD;
const MAX_PITCH_RAD = 1.0 * DEG2RAD;
const TWIN_HIDE_DIST_M = 3.0;
const TWIN_FULL_DIST_M = 6.5;

const DEFAULT_TRUCK_LENGTH_M = 16.5;
const DEFAULT_TRUCK_WIDTH_M = 2.55;
const TRAILER_LENGTH_M = 12.2;
const TRAILER_HEIGHT_M = 3.88;
const TRAILER_DECK_Y = 1.18;

const _tmpV1 = new THREE.Vector3();
const _tmpV2 = new THREE.Vector3();

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function lerp(a, b, t) {
  return a + (b - a) * t;
}

function smoothstep(edge0, edge1, x) {
  const t = clamp((x - edge0) / (edge1 - edge0), 0, 1);
  return t * t * (3 - 2 * t);
}

/* -------------------------------------------------------------------------- */
/*  Shared Procedural Road Pool, Wet Streak & Trailer Textures                */
/* -------------------------------------------------------------------------- */

function createRadialTexture(inner, mid, outer) {
  const size = 256;
  const canvas = document.createElement('canvas');
  canvas.width = size;
  canvas.height = size;
  const ctx = canvas.getContext('2d');
  const c = size * 0.5;
  const g = ctx.createRadialGradient(c, c, 0, c, c, c);
  g.addColorStop(0.0, inner);
  g.addColorStop(0.38, mid);
  g.addColorStop(1.0, outer);
  ctx.fillStyle = g;
  ctx.fillRect(0, 0, size, size);
  const tex = new THREE.CanvasTexture(canvas);
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

/**
 * Patchy wet-puddle streak texture: light streaks break up naturally on dry vs wet asphalt patches.
 */
export function createWetStreakTexture(inner, mid, outer) {
  const w = 128;
  const h = 256;
  const canvas = document.createElement('canvas');
  canvas.width = w;
  canvas.height = h;
  const ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, w, h);

  ctx.save();
  ctx.translate(w * 0.5, h * 0.5);
  ctx.scale(0.34, 1.0);
  const g = ctx.createRadialGradient(0, 0, 0, 0, 0, h * 0.5);
  g.addColorStop(0.0, inner);
  g.addColorStop(0.38, mid);
  g.addColorStop(1.0, outer);
  ctx.fillStyle = g;
  ctx.fillRect(-h * 0.5, -h * 0.5, h, h);
  ctx.restore();

  // Puddle-masked breakup along longitudinal axis so streaks appear on wet patches only
  ctx.globalCompositeOperation = 'destination-in';
  let seed = 77319;
  const rand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 4294967296;
  };
  for (let y = 0; y < h; y += 2) {
    const v = y / h;
    const patch = 0.5 + 0.5 * Math.sin(v * Math.PI * 5.0 + 0.9) * Math.cos(v * Math.PI * 9.0 - 0.4);
    const ripple = 0.5 + 0.5 * Math.sin(y * 0.45 + rand() * 1.1);
    const a = clamp(patch * 0.85 * ripple + 0.08, 0, 1);
    ctx.fillStyle = `rgba(0,0,0,${a.toFixed(3)})`;
    ctx.fillRect(0, y, w, 2);
  }

  const tex = new THREE.CanvasTexture(canvas);
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

/**
 * Ultra-subtle depth-faded twin low-beam volumetric/ground cone texture (opacity <= 0.035).
 */
function createSubtleBeamTexture() {
  const w = 256;
  const h = 256;
  const canvas = document.createElement('canvas');
  canvas.width = w;
  canvas.height = h;
  const ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, w, h);

  const cones = [
    { cx: w * 0.36, inner: 24, outer: 58, nearW: 7 },
    { cx: w * 0.64, inner: 24, outer: 62, nearW: 7 },
  ];
  for (const c of cones) {
    ctx.save();
    const g = ctx.createLinearGradient(c.cx, h, c.cx, 0);
    g.addColorStop(0.0, 'rgba(220, 236, 255, 0.0)');
    g.addColorStop(0.08, 'rgba(220, 236, 255, 0.95)');
    g.addColorStop(0.45, 'rgba(185, 215, 248, 0.42)');
    g.addColorStop(1.0, 'rgba(140, 180, 230, 0.0)');
    ctx.fillStyle = g;
    ctx.filter = 'blur(8px)';
    ctx.beginPath();
    ctx.moveTo(c.cx - c.nearW, h - 6);
    ctx.lineTo(c.cx + c.nearW, h - 6);
    ctx.lineTo(c.cx + (c.cx < w * 0.5 ? c.inner : c.outer), 8);
    ctx.lineTo(c.cx - (c.cx < w * 0.5 ? c.outer : c.inner), 8);
    ctx.closePath();
    ctx.fill();
    ctx.restore();
  }

  const tex = new THREE.CanvasTexture(canvas);
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

function createContactShadow(width, length, opacity = 0.86) {
  const size = 128;
  const canvas = document.createElement('canvas');
  canvas.width = size;
  canvas.height = size;
  const ctx = canvas.getContext('2d');
  const cx = size * 0.5;
  const g = ctx.createRadialGradient(cx, cx, size * 0.06, cx, cx, cx);
  g.addColorStop(0.0, `rgba(1, 3, 6, ${opacity})`);
  g.addColorStop(0.56, `rgba(1, 3, 6, ${opacity * 0.72})`);
  g.addColorStop(0.84, `rgba(1, 3, 6, ${opacity * 0.22})`);
  g.addColorStop(1.0, 'rgba(1, 3, 6, 0.0)');
  ctx.fillStyle = g;
  ctx.fillRect(0, 0, size, size);

  const tex = new THREE.CanvasTexture(canvas);
  const mat = new THREE.MeshBasicMaterial({
    map: tex,
    transparent: true,
    depthWrite: false,
    polygonOffset: true,
    polygonOffsetFactor: -1,
  });
  const geom = new THREE.PlaneGeometry(width, length);
  geom.rotateX(-Math.PI / 2);
  const mesh = new THREE.Mesh(geom, mat);
  mesh.position.y = 0.008;
  mesh.renderOrder = 2;
  return mesh;
}

let cachedShared = null;
function getSharedAssets() {
  if (cachedShared) return cachedShared;

  // Corrugated dark graphite aluminum trailer panels (catches streetlight SpotLight rim!)
  const pw = 512;
  const ph = 256;
  const panelCanvas = document.createElement('canvas');
  panelCanvas.width = pw;
  panelCanvas.height = ph;
  const pCtx = panelCanvas.getContext('2d');

  const roughCanvas = document.createElement('canvas');
  roughCanvas.width = pw;
  roughCanvas.height = ph;
  const rCtx = roughCanvas.getContext('2d');

  const normalCanvas = document.createElement('canvas');
  normalCanvas.width = pw;
  normalCanvas.height = ph;
  const nCtx = normalCanvas.getContext('2d');

  pCtx.fillStyle = '#242c37';
  pCtx.fillRect(0, 0, pw, ph);
  rCtx.fillStyle = 'rgb(122, 122, 122)';
  rCtx.fillRect(0, 0, pw, ph);
  nCtx.fillStyle = 'rgb(128, 128, 255)';
  nCtx.fillRect(0, 0, pw, ph);

  const ribCount = 32;
  const stepX = pw / ribCount;
  for (let i = 0; i < ribCount; i++) {
    const x = Math.round(i * stepX);
    pCtx.fillStyle = i % 2 === 0 ? 'rgba(255,255,255,0.03)' : 'rgba(0,0,0,0.04)';
    pCtx.fillRect(x, 0, stepX, ph);
    pCtx.fillStyle = 'rgba(8, 11, 16, 0.72)';
    pCtx.fillRect(x, 0, 2, ph);
    pCtx.fillStyle = 'rgba(185, 205, 228, 0.22)';
    pCtx.fillRect(x + 2, 0, 2, ph);

    rCtx.fillStyle = 'rgb(82, 82, 82)';
    rCtx.fillRect(x + 1, 0, 3, ph);

    nCtx.fillStyle = 'rgb(78, 128, 248)';
    nCtx.fillRect(x, 0, 2, ph);
    nCtx.fillStyle = 'rgb(178, 128, 248)';
    nCtx.fillRect(x + 2, 0, 2, ph);
  }

  const spray = pCtx.createLinearGradient(0, ph * 0.68, 0, ph);
  spray.addColorStop(0, 'rgba(6, 9, 14, 0.0)');
  spray.addColorStop(1, 'rgba(6, 9, 14, 0.42)');
  pCtx.fillStyle = spray;
  pCtx.fillRect(0, ph * 0.68, pw, ph * 0.32);

  const panelMap = new THREE.CanvasTexture(panelCanvas);
  panelMap.wrapS = THREE.RepeatWrapping;
  panelMap.wrapT = THREE.ClampToEdgeWrapping;
  panelMap.colorSpace = THREE.SRGBColorSpace;

  const panelRough = new THREE.CanvasTexture(roughCanvas);
  panelRough.wrapS = THREE.RepeatWrapping;
  panelRough.wrapT = THREE.ClampToEdgeWrapping;

  const panelNormal = new THREE.CanvasTexture(normalCanvas);
  panelNormal.wrapS = THREE.RepeatWrapping;
  panelNormal.wrapT = THREE.ClampToEdgeWrapping;

  // AMBER + dark reflective DOT rear bumper conspicuity tape
  const dw = 256;
  const dh = 32;
  const dotCanvas = document.createElement('canvas');
  dotCanvas.width = dw;
  dotCanvas.height = dh;
  const dCtx = dotCanvas.getContext('2d');
  dCtx.fillStyle = '#11151c';
  dCtx.fillRect(0, 0, dw, dh);
  const blocks = 8;
  const bw = dw / blocks;
  for (let i = 0; i < blocks; i++) {
    const bx = i * bw;
    dCtx.fillStyle = i % 2 === 0 ? '#f5a623' : '#181e27';
    dCtx.fillRect(bx + 1, 2, bw - 2, dh - 4);
  }
  const dotAmberMap = new THREE.CanvasTexture(dotCanvas);
  dotAmberMap.colorSpace = THREE.SRGBColorSpace;

  cachedShared = {
    panelMap,
    panelRough,
    panelNormal,
    dotAmberMap,
    beamTex: createSubtleBeamTexture(),
    redPoolTex: createRadialTexture(
      'rgba(255, 48, 30, 0.48)',
      'rgba(210, 32, 18, 0.16)',
      'rgba(140, 14, 8, 0.0)'
    ),
    amberPoolTex: createRadialTexture(
      'rgba(255, 168, 30, 0.45)',
      'rgba(220, 128, 18, 0.14)',
      'rgba(160, 82, 8, 0.0)'
    ),
    whitePoolTex: createRadialTexture(
      'rgba(215, 232, 252, 0.36)',
      'rgba(165, 198, 234, 0.11)',
      'rgba(110, 148, 192, 0.0)'
    ),
    redWetStreakTex: createWetStreakTexture(
      'rgba(255, 42, 32, 0.56)',
      'rgba(215, 26, 22, 0.22)',
      'rgba(140, 12, 12, 0.0)'
    ),
    amberWetStreakTex: createWetStreakTexture(
      'rgba(255, 166, 28, 0.52)',
      'rgba(220, 126, 16, 0.20)',
      'rgba(150, 76, 8, 0.0)'
    ),
    twinRedStreakTex: createWetStreakTexture(
      'rgba(255, 36, 56, 0.62)',
      'rgba(230, 22, 42, 0.24)',
      'rgba(160, 10, 24, 0.0)'
    ),
  };
  return cachedShared;
}

/* -------------------------------------------------------------------------- */
/*  Vehicle Map Mesh Assignment & Wheel Pivots                                */
/* -------------------------------------------------------------------------- */

function buildMeshLookup(root) {
  const byName = new Map();
  root.traverse((obj) => {
    if (obj.name) byName.set(obj.name, obj);
  });
  return byName;
}

function applyMaterialMap(root, mapSection, matByCategory) {
  const byName = buildMeshLookup(root);
  const assigned = new Set();

  if (mapSection && mapSection.meshes) {
    for (const [category, names] of Object.entries(mapSection.meshes)) {
      const mat = matByCategory[category];
      if (!mat || !Array.isArray(names)) continue;
      for (const n of names) {
        const node = byName.get(n);
        if (!node) continue;
        if (node.isMesh) {
          node.material = mat;
          assigned.add(node);
        } else {
          node.traverse((child) => {
            if (child.isMesh) {
              child.material = mat;
              assigned.add(child);
            }
          });
        }
      }
    }
  }

  const fallback = matByCategory.body || matByCategory.trim;
  if (fallback) {
    root.traverse((obj) => {
      if (obj.isMesh && !assigned.has(obj)) {
        obj.material = fallback;
      }
    });
  }
}

function collectWheelPivots(root, mapSection) {
  const byName = buildMeshLookup(root);
  const pivots = [];
  if (mapSection && mapSection.wheel_pivots) {
    for (const [role, pivotName] of Object.entries(mapSection.wheel_pivots)) {
      const node = byName.get(pivotName);
      if (node) {
        node.rotation.order = 'YXZ';
        pivots.push({
          role,
          isFront: role === 'fl' || role === 'fr' || role === 'front',
          node,
        });
      }
    }
  }
  return pivots;
}

/**
 * 1.5 Hz hazard flasher with smooth 60 ms ease-in and 60 ms ease-out.
 */
function evalHazardEnvelope(animTime) {
  const period = 1.0 / 1.5; // 0.6667 s
  const t = ((animTime % period) + period) % period;
  const ease = 0.06; // 60 ms ease
  const onDur = period * 0.48;
  if (t < ease) return smoothstep(0, ease, t);
  if (t < onDur - ease) return 1.0;
  if (t < onDur) return 1.0 - smoothstep(onDur - ease, onDur, t);
  return 0.0;
}

/* -------------------------------------------------------------------------- */
/*  Ego Hero Sedan (#0b7fa0 clearcoat, real lamps, SpotLight, ?debug=normals) */
/* -------------------------------------------------------------------------- */

function buildEgoSedan(sedanProto, sedanMap) {
  const shared = getSharedAssets();
  const root = new THREE.Group();
  root.name = 'ego_sedan_root';

  const model = sedanProto.clone(true);
  model.updateMatrixWorld(true);

  // Exact Visual Pass 2 PBR paint & glass specs
  // Perception View hero paint: electric cyan #18c4e8 (?look=v3 keeps the v3 paint)
  const bodyMat = new THREE.MeshPhysicalMaterial({
    color: new THREE.Color(LOOK_V3 ? 0x0b7fa0 : 0x0fb2d6),
    metalness: LOOK_V3 ? 0.7 : 0.45,
    roughness: LOOK_V3 ? 0.25 : 0.22,
    clearcoat: 1.0,
    clearcoatRoughness: LOOK_V3 ? 0.04 : 0.05,
    sheen: 0.0,
    envMapIntensity: LOOK_V3 ? 0.8 : 0.9,
  });
  // Camera-tracked key + cyan-white rim + two sliding specular strips: the car never reads as black

  const glassMat = new THREE.MeshPhysicalMaterial({
    color: new THREE.Color(LOOK_V3 ? 0x0a0f16 : 0x101a24),
    metalness: 0.16,
    roughness: 0.04,
    clearcoat: 1.0,
    clearcoatRoughness: 0.02,
    envMapIntensity: LOOK_V3 ? 1.1 : 1.6,
  });
  const heroUniforms = LOOK_V3 ? null : applyHeroPaintShader(bodyMat);
  // Glass shows reflections (sliding strips + faint sky), never a flat black void
  const glassUniforms = LOOK_V3
    ? null
    : applyHeroPaintShader(glassMat, { key: 0.0, rim: 0.12, strip: 1.0, sky: 1.0, cacheKey: 'mw_hero_glass_v1' });

  const tireMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x101419),
    metalness: 0.04,
    roughness: 0.88,
    envMapIntensity: 0.35,
  });

  const rimMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x525e6c),
    metalness: 0.86,
    roughness: 0.24,
    envMapIntensity: 0.75,
  });

  const trimMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x11161e),
    metalness: 0.32,
    roughness: 0.52,
    envMapIntensity: 0.45,
  });

  // Real physical lamp materials (> 1.0 emissiveIntensity triggers selective UnrealBloom threshold 1.0)
  // Outer headlamp housing gets smoked chrome + subtle DRL glow (< 1.0, never smears white fog!)
  // while small fitted LED projector lenses carry emissive 6.0 for razor-sharp optics!
  const headHousingMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x14202e),
    emissive: new THREE.Color(0x88b4da),
    emissiveIntensity: 0.72,
    roughness: 0.08,
    metalness: 0.72,
  });

  const headLensMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0xeaf2ff),
    emissive: new THREE.Color(0xf6f9ff),
    emissiveIntensity: 6.0,
    roughness: 0.06,
    metalness: 0.05,
  });

  // Real ruby-red physical tail/brake lamps (deep automotive crimson -> zero orange shift under ACESFilmic!)
  // Perception View: ego rear signature is a cool-white light bar (red is reserved for the twin)
  const tailLightMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(LOOK_V3 ? 0x280203 : 0x1c2228),
    emissive: new THREE.Color(LOOK_V3 ? 0xdc0309 : 0xd8ecff),
    emissiveIntensity: 1.8,
    roughness: 0.12,
    metalness: 0.08,
  });

  const chmslMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(LOOK_V3 ? 0x1e0203 : 0x1c2228),
    emissive: new THREE.Color(LOOK_V3 ? 0xdc0309 : 0xd8ecff),
    emissiveIntensity: 0.0,
    roughness: 0.16,
  });

  // Amber hazards: #ffa31a, emissive 5.0 when blinking (hidden completely when not blinking!)
  const hazardLampMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x1c0d02),
    emissive: new THREE.Color(0xffa31a),
    emissiveIntensity: 0.0,
    roughness: 0.16,
    metalness: 0.1,
  });

  applyMaterialMap(model, sedanMap, {
    body: bodyMat,
    glass: glassMat,
    tire: tireMat,
    rim: rimMat,
    trim: trimMat,
    headlights: headHousingMat,
    taillights: tailLightMat,
  });

  const savedMaterials = new Map();
  model.traverse((obj) => {
    if (obj.isMesh) {
      obj.renderOrder = 2;
      savedMaterials.set(obj, obj.material);
    }
  });

  // Extract wheel pivots so wheels stay planted on y = 0 while chassis rolls/pitches
  const wheelsGroup = new THREE.Group();
  wheelsGroup.name = 'ego_wheels_grounded';
  const wheelPivots = collectWheelPivots(model, sedanMap);
  for (const wp of wheelPivots) {
    wheelsGroup.attach(wp.node);
  }

  const bodyPivot = new THREE.Group();
  bodyPivot.name = 'ego_body_suspension_pivot';
  const pivotY = 0.42;
  bodyPivot.position.set(0, pivotY, 0);
  model.position.set(0, -pivotY, 0);
  bodyPivot.add(model);

  root.add(wheelsGroup);
  root.add(bodyPivot);

  const box = new THREE.Box3().setFromObject(root);
  const sz = box.getSize(new THREE.Vector3());
  const frontZ = box.min.z; // -2.36 m
  const rearZ = box.max.z;  // +2.36 m

  // 1. Sculpted contoured rear LED light-bar following the exact measured rear trunk curve (NOT a flat rectangle!)
  //    Measured body_mesh trunk contour at Y~1.015: (x=0 -> z=2.297), (±0.30 -> 2.286), (±0.45 -> 2.252), (±0.60 -> 2.191)
  const rearBarCurve = new THREE.CatmullRomCurve3([
    new THREE.Vector3(-0.62, 1.018 - pivotY, 2.192),
    new THREE.Vector3(-0.45, 1.022 - pivotY, 2.255),
    new THREE.Vector3(-0.26, 1.026 - pivotY, 2.291),
    new THREE.Vector3(0.0, 1.028 - pivotY, 2.301),
    new THREE.Vector3(0.26, 1.026 - pivotY, 2.291),
    new THREE.Vector3(0.45, 1.022 - pivotY, 2.255),
    new THREE.Vector3(0.62, 1.018 - pivotY, 2.192),
  ]);
  const rearBarGroup = new THREE.Group();
  rearBarGroup.name = 'ego_contoured_rear_lightbar';
  const rearBezelGeom = new THREE.TubeGeometry(rearBarCurve, 28, 0.017, 6, false);
  const rearBezelMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x0c1016),
    metalness: 0.45,
    roughness: 0.22,
  });
  const rearBezelMesh = new THREE.Mesh(rearBezelGeom, rearBezelMat);
  rearBezelMesh.position.z = -0.008;
  rearBezelMesh.renderOrder = 2;
  rearBarGroup.add(rearBezelMesh);

  const rearLedGeom = new THREE.TubeGeometry(rearBarCurve, 28, 0.0115, 8, false);
  const rearLedMesh = new THREE.Mesh(rearLedGeom, tailLightMat);
  rearLedMesh.renderOrder = 2;
  rearBarGroup.add(rearLedMesh);
  const rearBarMesh = rearBarGroup;
  bodyPivot.add(rearBarMesh);

  // Curved CHMSL high-mount brake lamp inside upper edge of rear fastback glass (hidden when not braking!)
  const chmslCurve = new THREE.CatmullRomCurve3([
    new THREE.Vector3(-0.20, 1.324 - pivotY, 1.462),
    new THREE.Vector3(0.0, 1.334 - pivotY, 1.482),
    new THREE.Vector3(0.20, 1.324 - pivotY, 1.462),
  ]);
  const chmslMesh = new THREE.Mesh(new THREE.TubeGeometry(chmslCurve, 12, 0.008, 6, false), chmslMat);
  chmslMesh.visible = false;
  chmslMesh.renderOrder = 2;
  bodyPivot.add(chmslMesh);

  // 1b. Small crisp white LED projector lenses fitted inside each front headlamp housing (emissive 6.0 -> tight jewel bloom!)
  const headLensGroup = new THREE.Group();
  headLensGroup.name = 'ego_headlight_projectors';
  // Perception View: crisp thin LED blades
  const headProjGeom = LOOK_V3 ? new THREE.BoxGeometry(0.145, 0.044, 0.045) : new THREE.BoxGeometry(0.21, 0.016, 0.03);
  for (const sx of [-1, 1]) {
    const lens = new THREE.Mesh(headProjGeom, headLensMat);
    lens.position.set(sx * 0.62, 0.635 - pivotY, -2.135);
    lens.rotation.y = sx * -0.26;
    lens.renderOrder = 2;
    headLensGroup.add(lens);
  }
  bodyPivot.add(headLensGroup);

  // 2. Fitted physical AMBER hazard lenses: front corners + contoured rear corners + side-mirror repeaters!
  //    Hidden cleanly when not blinking so ZERO orange bars appear during cruising!
  const hazardMeshes = new THREE.Group();
  hazardMeshes.name = 'ego_hazard_lenses';
  hazardMeshes.visible = false;
  const frontCornerGeom = new THREE.BoxGeometry(0.115, 0.034, 0.07);
  const mirrorStripGeom = new THREE.BoxGeometry(0.095, 0.020, 0.030);

  for (const sx of [-1, 1]) {
    // Front outer corner amber lenses fitted along outer headlamp edges
    const fl = new THREE.Mesh(frontCornerGeom, hazardLampMat);
    fl.position.set(sx * 0.74, 0.615 - pivotY, -2.105);
    fl.rotation.y = sx * -0.36;
    hazardMeshes.add(fl);

    // Contoured rear amber hazard light strip hugging the lower taillight curve (NOT a protruding flat box!)
    const rearAmbCurve = new THREE.CatmullRomCurve3([
      new THREE.Vector3(sx * 0.49, 0.806 - pivotY, 2.238),
      new THREE.Vector3(sx * 0.59, 0.808 - pivotY, 2.202),
      new THREE.Vector3(sx * 0.68, 0.812 - pivotY, 2.156),
    ]);
    const rl = new THREE.Mesh(new THREE.TubeGeometry(rearAmbCurve, 10, 0.014, 6, false), hazardLampMat);
    rl.renderOrder = 2;
    hazardMeshes.add(rl);

    // Side-mirror LED repeaters fitted flush on the outer edge of the measured mirror caps
    const mr = new THREE.Mesh(mirrorStripGeom, hazardLampMat);
    mr.position.set(sx * 0.995, 0.965 - pivotY, -0.815);
    mr.rotation.y = sx * -0.18;
    hazardMeshes.add(mr);
  }
  bodyPivot.add(hazardMeshes);

  // 3. Real Ego Headlight SpotLight (angle 0.45, penumbra 0.6, distance 60, decay 2, no shadows)
  const headSpot = new THREE.SpotLight(0xf2f7ff, 44, 60, 0.45, 0.6, 2);
  headSpot.castShadow = false;
  headSpot.position.set(0, 0.68, frontZ + 0.15);
  const headTarget = new THREE.Object3D();
  headTarget.position.set(0, 0.0, frontZ - 26.0);
  root.add(headTarget);
  headSpot.target = headTarget;
  root.add(headSpot);

  // Ultra-subtle depth-faded & view-angle-faded headlight cone (opacity <= 0.035; fades to 0 when camera faces car!)
  const beamMat = new THREE.MeshBasicMaterial({
    map: shared.beamTex,
    transparent: true,
    opacity: 0.032,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const beamLen = 24.0;
  const beamGeom = new THREE.PlaneGeometry(5.2, beamLen);
  beamGeom.rotateX(-Math.PI / 2);
  const beamMesh = new THREE.Mesh(beamGeom, beamMat);
  beamMesh.position.set(0, 0.015, frontZ - 0.35 - beamLen * 0.5);
  beamMesh.renderOrder = 3;
  root.add(beamMesh);

  // 4. Faint SDR lamp-coloured road light-pool decals & camera-angle-scaled wet streaks (never bloom!)
  const tailPoolMat = new THREE.MeshBasicMaterial({
    map: LOOK_V3 ? shared.redPoolTex : shared.whitePoolTex,
    transparent: true,
    opacity: 0.24,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const tailPoolGeom = new THREE.PlaneGeometry(2.6, 4.2);
  tailPoolGeom.rotateX(-Math.PI / 2);
  const tailPool = new THREE.Mesh(tailPoolGeom, tailPoolMat);
  tailPool.position.set(0, 0.013, rearZ + 1.5);
  tailPool.renderOrder = 3;
  root.add(tailPool);

  const tailStreakMat = new THREE.MeshBasicMaterial({
    map: shared.redWetStreakTex,
    visible: LOOK_V3,
    transparent: true,
    opacity: 0.22,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const tailStreakGeom = new THREE.PlaneGeometry(0.75, 7.0);
  tailStreakGeom.rotateX(-Math.PI / 2);
  const tailStreaks = [];
  for (const sx of [-1, 1]) {
    const st = new THREE.Mesh(tailStreakGeom, tailStreakMat);
    st.position.set(sx * 0.56, 0.014, rearZ + 3.6);
    st.renderOrder = 3;
    root.add(st);
    tailStreaks.push(st);
  }

  const headPoolMat = new THREE.MeshBasicMaterial({
    map: shared.whitePoolTex,
    transparent: true,
    opacity: 0.14,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const headPoolGeom = new THREE.PlaneGeometry(3.4, 7.5);
  headPoolGeom.rotateX(-Math.PI / 2);
  const headPool = new THREE.Mesh(headPoolGeom, headPoolMat);
  headPool.position.set(0, 0.013, frontZ - 3.6);
  headPool.renderOrder = 3;
  root.add(headPool);

  const hazardPoolMat = new THREE.MeshBasicMaterial({
    map: shared.amberPoolTex,
    transparent: true,
    opacity: 0.0,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const hazardPoolGeom = new THREE.PlaneGeometry(1.6, 2.2);
  hazardPoolGeom.rotateX(-Math.PI / 2);
  const hazardPools = new THREE.Group();
  for (const c of [
    { x: -0.95, z: frontZ + 0.3 },
    { x: 0.95, z: frontZ + 0.3 },
    { x: -0.95, z: rearZ + 0.5 },
    { x: 0.95, z: rearZ + 0.5 },
  ]) {
    const p = new THREE.Mesh(hazardPoolGeom, hazardPoolMat);
    p.position.set(c.x, 0.014, c.z);
    p.renderOrder = 3;
    hazardPools.add(p);
  }
  hazardPools.visible = false;
  root.add(hazardPools);

  root.add(createContactShadow(sz.x * 1.22, sz.z * 1.1, 0.86));

  const state = {
    wheelSpinRad: 0,
    wheelRadius: sedanMap?.wheel_radius_m || 0.335,
    rollRad: 0,
    pitchRad: 0,
    hazardsActive: false,
    hazardFlashOn: false,
    braking: false,
    brakeLevel: 0,
  };

  let normalDebugMat = null;

  root.userData = {
    size: sz,
    bodyMat,
    glassMat,
    rimMat,
    bodyPivot,
    // The hero's own processed GLB subtree (body + grounded wheels): the twin is cloned from these
    glbModel: model,
    wheelsGroup,
    wheelPivots,
    state,
    setEnvMap(envTex) {
      bodyMat.envMap = envTex;
      glassMat.envMap = envTex;
      rimMat.envMap = envTex;
      bodyMat.needsUpdate = true;
      glassMat.needsUpdate = true;
      rimMat.needsUpdate = true;
    },
    setDebugNormals(enabled) {
      if (enabled) {
        if (!normalDebugMat) normalDebugMat = new THREE.MeshNormalMaterial({ flatShading: false });
        for (const [mesh] of savedMaterials.entries()) {
          mesh.material = normalDebugMat;
        }
        rearBarMesh.visible = false;
        chmslMesh.visible = false;
        headLensGroup.visible = false;
        hazardMeshes.visible = false;
      } else {
        for (const [mesh, mat] of savedMaterials.entries()) {
          mesh.material = mat;
        }
        rearBarMesh.visible = true;
        chmslMesh.visible = true;
        headLensGroup.visible = true;
        hazardMeshes.visible = true;
      }
    },
    updateTelemetry(ego, dtSec) {
      const dt = clamp(dtSec || 0, 0, 0.1);
      const speedMps = Math.max(0, (ego.speed_mm_s || 0) * 0.001);
      const accelMs2 = (ego.accel_mm_s2 || 0) * 0.001;
      const latAccelMs2 = (ego.lat_accel_mm_s2 || 0) * 0.001;
      const steerRad = clamp((ego.road_wheel_urad || 0) * 1e-6, -0.45, 0.45);

      state.wheelSpinRad = (state.wheelSpinRad - (speedMps / state.wheelRadius) * dt) % (Math.PI * 2);
      for (const wp of wheelPivots) {
        wp.node.rotation.x = state.wheelSpinRad;
        if (wp.isFront) wp.node.rotation.y = steerRad;
      }

      const targetRoll = clamp((-latAccelMs2 / 3.5) * MAX_ROLL_RAD, -MAX_ROLL_RAD, MAX_ROLL_RAD);
      const targetPitch = clamp((accelMs2 / 4.0) * MAX_PITCH_RAD, -MAX_PITCH_RAD, MAX_PITCH_RAD);
      const alpha = 1 - Math.exp(-8.5 * dt);
      state.rollRad = lerp(state.rollRad, targetRoll, alpha);
      state.pitchRad = lerp(state.pitchRad, targetPitch, alpha);
      bodyPivot.rotation.z = state.rollRad;
      bodyPivot.rotation.x = state.pitchRad;

      const egoStatus = Array.isArray(ego.status) ? ego.status : [];
      state.hazardsActive = egoStatus.includes('hazards');
      state.braking = accelMs2 < -0.05;
      state.brakeLevel = clamp((-accelMs2 - 0.05) / 2.2, 0, 1);
    },
    animate(animTime, camera) {
      const camPos = camera ? camera.position : _tmpV1.set(0, 3, 8);
      root.getWorldPosition(_tmpV2);
      const camDist = camPos.distanceTo(_tmpV2);
      const distAtten = clamp(1 - (camDist - 40) / 85, 0.15, 1);

      // View-angle fade for headlight cone (fades to 0 when camera faces front of car!)
      const toCam = _tmpV1.copy(camPos).sub(_tmpV2).normalize();
      // Car forward in world space (~(0,0,-1) rotated by parent yaw)
      const yaw = root.parent ? root.parent.rotation.y : 0;
      const fwdX = -Math.sin(yaw);
      const fwdZ = -Math.cos(yaw);
      const facingDot = toCam.x * fwdX + toCam.z * fwdZ; // +1 = camera directly in front facing headlights!
      const beamViewFade = 1.0 - smoothstep(-0.05, 0.35, facingDot);
      beamMat.opacity = 0.032 * beamViewFade * distAtten;
      headPoolMat.opacity = 0.14 * beamViewFade * distAtten;

      // Grazing-angle streak length scaling (low chase = longer, steep crane = shorter)
      const elevSin = clamp(Math.abs(toCam.y), 0.12, 0.92);
      const streakLenScale = clamp(1.25 - elevSin * 0.72, 0.45, 1.35);

      // 1.5 Hz hazards with 60 ms ease, emissive 5.0 — hide meshes completely when not blinking (no orange bars!)
      if (state.hazardsActive) {
        const env = evalHazardEnvelope(animTime);
        state.hazardFlashOn = env > 0.5;
        hazardMeshes.visible = env > 0.02;
        hazardLampMat.emissiveIntensity = 5.0 * env;
        hazardPools.visible = env > 0.01;
        hazardPoolMat.opacity = 0.24 * env * distAtten;
      } else {
        state.hazardFlashOn = false;
        hazardMeshes.visible = false;
        hazardLampMat.emissiveIntensity = 0.0;
        hazardPools.visible = false;
      }

      // Physical ruby-red tail/brake lamps: 1.8 running (pure red, never orange!), 3.0..4.6 braking
      const targetTailEmissive = LOOK_V3
        ? (state.braking ? lerp(3.0, 4.6, state.brakeLevel) : 1.8)
        : (state.braking ? lerp(3.2, 5.2, state.brakeLevel) : 1.35);
      if (heroUniforms) heroUniforms.uMwTime.value = animTime;
      if (glassUniforms) glassUniforms.uMwTime.value = animTime;
      tailLightMat.emissiveIntensity = targetTailEmissive;
      chmslMesh.visible = state.braking;
      chmslMat.emissiveIntensity = state.braking ? lerp(1.9, 4.2, state.brakeLevel) : 0.0;

      tailPoolMat.opacity = lerp(0.18, 0.34, state.brakeLevel) * distAtten * (LOOK_V3 ? 1 : 0.55);
      tailStreakMat.opacity = lerp(0.16, 0.32, state.brakeLevel) * distAtten;
      for (const st of tailStreaks) {
        st.scale.set(1, 1, streakLenScale);
        st.position.z = rearZ + 3.4 * streakLenScale;
      }
    },
  };

  return root;
}

/* -------------------------------------------------------------------------- */
/*  Red Holographic Ghost Twin (30° Edges + Fresnel Rim + Scanlines)          */
/* -------------------------------------------------------------------------- */

function createTwinFresnelMaterial() {
  return new THREE.ShaderMaterial({
    transparent: true,
    depthWrite: false,
    depthTest: true,
    side: THREE.FrontSide,
    polygonOffset: true,
    polygonOffsetFactor: 1,
    polygonOffsetUnits: 1,
    uniforms: {
      uColor: { value: new THREE.Color(0xff2438) },
      uRimColor: { value: new THREE.Color(0xff4254) },
      uOpacity: { value: 0.05 },
      uFade: { value: 0.0 },
      uTime: { value: 0.0 },
    },
    vertexShader: /* glsl */ `
      varying vec3 vNormalW;
      varying vec3 vViewDirW;
      varying float vWorldY;
      void main() {
        vec4 worldPos = modelMatrix * vec4(position, 1.0);
        vWorldY = worldPos.y;
        vNormalW = normalize(mat3(modelMatrix) * normal);
        vViewDirW = normalize(cameraPosition - worldPos.xyz);
        gl_Position = projectionMatrix * viewMatrix * worldPos;
      }
    `,
    fragmentShader: /* glsl */ `
      uniform vec3 uColor;
      uniform vec3 uRimColor;
      uniform float uOpacity;
      uniform float uFade;
      uniform float uTime;
      varying vec3 vNormalW;
      varying vec3 vViewDirW;
      varying float vWorldY;
      void main() {
        float ndv = clamp(abs(dot(normalize(vNormalW), normalize(vViewDirW))), 0.0, 1.0);
        float fresnel = pow(1.0 - ndv, 2.6);
        float scan = 0.78 + 0.22 * sin(vWorldY * 56.0 - uTime * 3.5);
        vec3 col = mix(uColor, uRimColor, fresnel);
        float alpha = (uOpacity + fresnel * 0.24) * scan * uFade;
        gl_FragColor = vec4(col, alpha);
      }
    `,
  });
}

function buildTwinGhost(sedanProto, sedanMap, egoRoot = null) {
  const shared = getSharedAssets();
  const twinRoot = new THREE.Group();
  twinRoot.name = 'red_ghost_twin';

  // Same car as the hero: clone the CURRENT ego_sedan subtree (identical geometry, same suspension
  // pivot and grounded wheels). Falls back to the raw prototype only if the hero is unavailable.
  let bodyClone;
  const egoUd = egoRoot && egoRoot.userData;
  if (egoUd && egoUd.glbModel && egoUd.wheelsGroup && egoUd.bodyPivot) {
    bodyClone = new THREE.Group();
    bodyClone.name = 'twin_from_hero';
    const pivot = new THREE.Group();
    pivot.position.copy(egoUd.bodyPivot.position);
    pivot.add(egoUd.glbModel.clone(true));
    bodyClone.add(egoUd.wheelsGroup.clone(true));
    bodyClone.add(pivot);
  } else {
    bodyClone = sedanProto.clone(true);
  }
  const fresnelMat = createTwinFresnelMaterial();

  // EdgesGeometry threshold 30°: crisp automotive feature lines ONLY, no noisy triangle mesh!
  const edgeMat = new THREE.LineBasicMaterial({
    color: new THREE.Color(0xff3548),
    transparent: true,
    opacity: 0.65,
    blending: THREE.AdditiveBlending,
    depthTest: true,
    depthWrite: false,
    toneMapped: true,
  });

  const meshes = [];
  bodyClone.traverse((obj) => {
    if (obj.isMesh && obj.geometry) meshes.push(obj);
  });

  for (const obj of meshes) {
    obj.material = fresnelMat;
    obj.renderOrder = 10;

    const edgesGeom = new THREE.EdgesGeometry(obj.geometry, 30);
    const lines = new THREE.LineSegments(edgesGeom, edgeMat);
    lines.renderOrder = 11;
    obj.add(lines);
  }

  bodyClone.scale.setScalar(1.003);
  twinRoot.add(bodyClone);

  const wheelPivots = collectWheelPivots(bodyClone, sedanMap);
  const wheelRadius = sedanMap?.wheel_radius_m || 0.335;
  let wheelSpinRad = 0;

  const box = new THREE.Box3().setFromObject(bodyClone);
  const sz = box.getSize(new THREE.Vector3());

  // Subtle red holographic wet-road reflection streak ONLY under the twin (SDR, never blows out)
  const streakMat = new THREE.MeshBasicMaterial({
    map: shared.twinRedStreakTex,
    transparent: true,
    opacity: 0.32,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const streakGeom = new THREE.PlaneGeometry(sz.x * 1.05, 8.5);
  streakGeom.rotateX(-Math.PI / 2);
  const streakMesh = new THREE.Mesh(streakGeom, streakMat);
  streakMesh.position.set(0, 0.014, box.max.z + 3.8);
  streakMesh.renderOrder = 3;
  twinRoot.add(streakMesh);

  let naturalFade = 0;
  let forceVisible = false;

  const applyOpacity = (alpha, camDist = 20) => {
    const a = clamp(alpha, 0, 1);
    const distAtten = clamp(1 - (camDist - 50) / 100, 0.15, 1);
    twinRoot.visible = a > 0.01;
    fresnelMat.uniforms.uFade.value = a;
    edgeMat.opacity = 0.65 * a;
    streakMat.opacity = 0.32 * a * distAtten;
  };

  twinRoot.userData = {
    size: sz,
    fresnelMat,
    edgeMat,
    get fade() {
      return forceVisible ? 1 : naturalFade;
    },
    setForceVisible(flag) {
      forceVisible = Boolean(flag);
      applyOpacity(forceVisible ? 1 : naturalFade);
    },
    updateTelemetry(twin, ego, dtSec, animTime = 0, camDist = 20) {
      const dt = clamp(dtSec || 0, 0, 0.1);
      fresnelMat.uniforms.uTime.value = animTime;
      const speedMps = Math.max(0, (twin.speed_mm_s || 0) * 0.001);
      wheelSpinRad = (wheelSpinRad - (speedMps / wheelRadius) * dt) % (Math.PI * 2);
      for (const wp of wheelPivots) {
        wp.node.rotation.x = wheelSpinRad;
      }

      const sepM = Math.hypot((twin.s_mm - ego.s_mm) * 0.001, (twin.d_mm - ego.d_mm) * 0.001);
      naturalFade = sepM < TWIN_HIDE_DIST_M ? 0 : smoothstep(TWIN_HIDE_DIST_M, TWIN_FULL_DIST_M, sepM);
      applyOpacity(forceVisible ? 1 : naturalFade, camDist);
      return forceVisible ? 1 : naturalFade;
    },
  };

  applyOpacity(0);
  return twinRoot;
}

/* -------------------------------------------------------------------------- */
/*  Semi-Truck (graphite clearcoat .5 cab + 12.2 m ribbed dry-van = 16.5 m)   */
/* -------------------------------------------------------------------------- */

function buildSemiTruck(cabProto, cabMap, totalLengthM = DEFAULT_TRUCK_LENGTH_M, totalWidthM = DEFAULT_TRUCK_WIDTH_M) {
  const shared = getSharedAssets();
  const rig = new THREE.Group();
  rig.name = 'semi_truck_18wheeler';

  const W = totalWidthM > 1.2 ? totalWidthM : DEFAULT_TRUCK_WIDTH_M;
  const L = totalLengthM > 8.0 ? totalLengthM : DEFAULT_TRUCK_LENGTH_M;
  const trailerLen = clamp(TRAILER_LENGTH_M, 8.0, L - 3.6);
  const frontZ = -L * 0.5;
  const rearZ = L * 0.5;
  const trailerFrontZ = rearZ - trailerLen;
  const trailerCenterZ = (trailerFrontZ + rearZ) * 0.5;
  const boxHeight = TRAILER_HEIGHT_M - TRAILER_DECK_Y;

  // 1. Graphite metallic tractor cab with clearcoat .5 (envMapIntensity .5) so it catches lamp light
  const cab = cabProto.clone(true);
  const cabBodyMat = new THREE.MeshPhysicalMaterial({
    color: new THREE.Color(0x364454),
    metalness: 0.62,
    roughness: 0.26,
    clearcoat: 0.5,
    clearcoatRoughness: 0.14,
    envMapIntensity: 0.5,
  });
  const cabGlassMat = new THREE.MeshPhysicalMaterial({
    color: new THREE.Color(0x0a0f16),
    metalness: 0.08,
    roughness: 0.04,
    clearcoat: 1.0,
    envMapIntensity: 0.95,
  });
  const cabTrimMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x131820),
    metalness: 0.35,
    roughness: 0.62,
    envMapIntensity: 0.35,
  });
  const cabMetalMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x738192),
    metalness: 0.86,
    roughness: 0.25,
    envMapIntensity: 0.5,
  });
  const tireMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x0e1117),
    metalness: 0.05,
    roughness: 0.9,
    envMapIntensity: 0.25,
  });
  const rimMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x5b6776),
    metalness: 0.84,
    roughness: 0.28,
    envMapIntensity: 0.5,
  });

  // Same real lamp rules: white headlights (4.2), red tail lamps (2.5), amber side/roof markers (3.0)
  const headLampMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0xe6eefc),
    emissive: new THREE.Color(0xf6f8ff),
    emissiveIntensity: 4.2,
    roughness: 0.1,
  });
  const redTailLampMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(LOOK_V3 ? 0x2c0604 : 0x2d1804),
    emissive: new THREE.Color(LOOK_V3 ? 0xff2a1a : 0xffa31a),
    emissiveIntensity: LOOK_V3 ? 2.5 : 1.05,
    roughness: 0.16,
  });
  const amberMarkerMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x2d1804),
    emissive: new THREE.Color(0xffa31a),
    emissiveIntensity: 3.0,
    roughness: 0.18,
  });

  applyMaterialMap(cab, cabMap, {
    body: cabBodyMat,
    glass: cabGlassMat,
    trim: cabTrimMat,
    metal: cabMetalMat,
    tire: tireMat,
    rim: rimMat,
    headlights: headLampMat,
    taillights: redTailLampMat,
  });

  const cabBox = new THREE.Box3().setFromObject(cab);
  const cabSz = cabBox.getSize(new THREE.Vector3());
  const cabScale = W / Math.max(cabSz.x, 1e-4);
  cab.scale.setScalar(cabScale);
  const scaledCabLen = cabSz.z * cabScale;
  cab.position.set(0, 0, frontZ + scaledCabLen * 0.5);
  rig.add(cab);

  // Subtle view-angle-faded forward cone for the truck (opacity <= 0.03)
  const truckBeamMat = new THREE.MeshBasicMaterial({
    map: shared.beamTex,
    transparent: true,
    opacity: 0.028,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const truckBeamGeom = new THREE.PlaneGeometry(5.6, 20.0);
  truckBeamGeom.rotateX(-Math.PI / 2);
  const truckBeam = new THREE.Mesh(truckBeamGeom, truckBeamMat);
  truckBeam.position.set(0, 0.015, frontZ - 10.3);
  truckBeam.renderOrder = 3;
  rig.add(truckBeam);

  // 2. Procedural 12.2 m Ribbed Dry-Van Trailer (envMapIntensity 0.5, ribs catch warm lamp rim light)
  const trailerMat = new THREE.MeshStandardMaterial({
    map: shared.panelMap,
    roughnessMap: shared.panelRough,
    normalMap: shared.panelNormal,
    normalScale: new THREE.Vector2(0.95, 0.95),
    color: new THREE.Color(0xd2dce8),
    metalness: 0.36,
    roughness: 0.65,
    envMapIntensity: 0.5,
  });
  const roofMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x323e4c),
    metalness: 0.36,
    roughness: 0.48,
    envMapIntensity: 0.5,
  });
  const frameMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x728396),
    metalness: 0.80,
    roughness: 0.26,
    envMapIntensity: 0.5,
  });
  const ribMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x627386),
    metalness: 0.70,
    roughness: 0.30,
    envMapIntensity: 0.5,
  });
  const hardwareMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0xa2b2c4),
    metalness: 0.86,
    roughness: 0.22,
    envMapIntensity: 0.5,
  });
  const doorMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x354150),
    metalness: 0.44,
    roughness: 0.42,
    envMapIntensity: 0.5,
  });
  const doorRecessMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x242e3a),
    metalness: 0.34,
    roughness: 0.54,
    envMapIntensity: 0.42,
  });
  const gasketMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x090c10),
    metalness: 0.06,
    roughness: 0.94,
  });
  const chassisMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x11151d),
    metalness: 0.48,
    roughness: 0.64,
    envMapIntensity: 0.35,
  });
  const dotAmberMat = new THREE.MeshStandardMaterial({
    map: shared.dotAmberMap,
    emissive: new THREE.Color(0xc47e14),
    emissiveMap: shared.dotAmberMap,
    emissiveIntensity: 0.45, // strictly below 1.0 bloom threshold
    roughness: 0.3,
    metalness: 0.15,
  });

  const bodyRecess = 0.07;
  const bodyLen = trailerLen - bodyRecess;
  const bodyCenterZ = trailerFrontZ + bodyLen * 0.5;
  const boxMaterials = [trailerMat, trailerMat, roofMat, chassisMat, doorRecessMat, trailerMat];
  const boxMesh = new THREE.Mesh(new THREE.BoxGeometry(W - 0.04, boxHeight - 0.04, bodyLen), boxMaterials);
  boxMesh.position.set(0, TRAILER_DECK_Y + boxHeight * 0.5, bodyCenterZ);
  rig.add(boxMesh);

  // Exterior structural side ribs catching lamp & moonlight rim
  const ribGeom = new THREE.BoxGeometry(0.028, boxHeight - 0.20, 0.052);
  const ribCount3d = 16;
  for (let i = 1; i < ribCount3d; i++) {
    const rz = lerp(trailerFrontZ + 0.35, rearZ - 0.35, i / ribCount3d);
    for (const sx of [-1, 1]) {
      const rib = new THREE.Mesh(ribGeom, ribMat);
      rib.position.set(sx * (W * 0.5 - 0.008), TRAILER_DECK_Y + boxHeight * 0.5, rz);
      rig.add(rib);
    }
  }

  // Portal posts, rub rails, aerodynamic side skirts
  const postW = 0.10;
  const postD = 0.11;
  const rearPortalZ = rearZ - postD * 0.5;
  for (const sx of [-1, 1]) {
    const cornerPost = new THREE.Mesh(new THREE.BoxGeometry(postW, boxHeight, postD), frameMat);
    cornerPost.position.set(sx * (W * 0.5 - postW * 0.5), TRAILER_DECK_Y + boxHeight * 0.5, rearPortalZ);
    rig.add(cornerPost);

    const topSideRail = new THREE.Mesh(new THREE.BoxGeometry(0.06, 0.095, trailerLen), frameMat);
    topSideRail.position.set(sx * (W * 0.5 - 0.015), TRAILER_HEIGHT_M - 0.048, trailerCenterZ);
    rig.add(topSideRail);

    const botSideRail = new THREE.Mesh(new THREE.BoxGeometry(0.065, 0.13, trailerLen), frameMat);
    botSideRail.position.set(sx * (W * 0.5 - 0.012), TRAILER_DECK_Y + 0.06, trailerCenterZ);
    rig.add(botSideRail);

    const skirt = new THREE.Mesh(new THREE.BoxGeometry(0.04, 0.56, trailerLen * 0.44), chassisMat);
    skirt.position.set(sx * (W * 0.5 - 0.08), TRAILER_DECK_Y - 0.34, trailerCenterZ - 0.5);
    rig.add(skirt);
  }
  const topHeader = new THREE.Mesh(new THREE.BoxGeometry(W, 0.13, postD), frameMat);
  topHeader.position.set(0, TRAILER_HEIGHT_M - 0.065, rearPortalZ);
  rig.add(topHeader);

  const botSill = new THREE.Mesh(new THREE.BoxGeometry(W, 0.16, postD + 0.03), frameMat);
  botSill.position.set(0, TRAILER_DECK_Y + 0.08, rearPortalZ);
  rig.add(botSill);

  // Recessed twin rear swing doors + 4 vertical cam-lock rods + handles + hinges
  const innerW = W - postW * 2 - 0.04;
  const innerH = boxHeight - 0.30;
  const doorMidY = TRAILER_DECK_Y + 0.16 + innerH * 0.5;
  const doorFaceZ = rearZ - 0.046;
  const singleDoorW = innerW * 0.5 - 0.016;

  const gasketBack = new THREE.Mesh(new THREE.BoxGeometry(innerW + 0.03, innerH + 0.03, 0.02), gasketMat);
  gasketBack.position.set(0, doorMidY, doorFaceZ - 0.014);
  rig.add(gasketBack);

  const lockRodGeom = new THREE.CylinderGeometry(0.015, 0.015, innerH - 0.08, 8);
  const latchGeom = new THREE.BoxGeometry(0.065, 0.13, 0.04);
  const hingeGeom = new THREE.BoxGeometry(0.08, 0.055, 0.035);

  for (const sx of [-1, 1]) {
    const doorCenterX = sx * (singleDoorW * 0.5 + 0.014);
    const doorLeaf = new THREE.Mesh(new THREE.BoxGeometry(singleDoorW, innerH, 0.022), doorMat);
    doorLeaf.position.set(doorCenterX, doorMidY, doorFaceZ);
    rig.add(doorLeaf);

    const innerPanel = new THREE.Mesh(new THREE.BoxGeometry(singleDoorW - 0.14, innerH - 0.22, 0.008), doorRecessMat);
    innerPanel.position.set(doorCenterX, doorMidY, doorFaceZ + 0.011);
    rig.add(innerPanel);

    for (const rodOff of [-0.21, 0.23]) {
      const rodX = doorCenterX + sx * rodOff;
      const rod = new THREE.Mesh(lockRodGeom, hardwareMat);
      rod.position.set(rodX, doorMidY, doorFaceZ + 0.028);
      rig.add(rod);

      const latch = new THREE.Mesh(latchGeom, hardwareMat);
      latch.position.set(rodX, TRAILER_DECK_Y + 0.48, doorFaceZ + 0.036);
      rig.add(latch);
    }

    for (const hyFrac of [0.12, 0.37, 0.63, 0.88]) {
      const hinge = new THREE.Mesh(hingeGeom, hardwareMat);
      hinge.position.set(sx * (W * 0.5 - postW * 0.70), TRAILER_DECK_Y + 0.16 + innerH * hyFrac, rearZ - 0.012);
      rig.add(hinge);
    }
  }

  // Lower chassis, landing gear, ICC underride guard bar, mudflaps
  const chassis = new THREE.Mesh(new THREE.BoxGeometry(W * 0.68, 0.26, trailerLen - 0.4), chassisMat);
  chassis.position.set(0, TRAILER_DECK_Y - 0.13, trailerCenterZ);
  rig.add(chassis);

  const legGeom = new THREE.BoxGeometry(0.12, 0.66, 0.14);
  for (const sx of [-1, 1]) {
    const leg = new THREE.Mesh(legGeom, chassisMat);
    leg.position.set(sx * (W * 0.34), TRAILER_DECK_Y - 0.44, trailerFrontZ + 2.35);
    rig.add(leg);
  }

  const underrideBar = new THREE.Mesh(new THREE.BoxGeometry(W * 0.94, 0.14, 0.12), frameMat);
  underrideBar.position.set(0, 0.54, rearZ - 0.04);
  rig.add(underrideBar);

  const strutGeom = new THREE.BoxGeometry(0.085, 0.56, 0.10);
  for (const sx of [-1, 1]) {
    const strut = new THREE.Mesh(strutGeom, frameMat);
    strut.position.set(sx * (W * 0.32), 0.84, rearZ - 0.10);
    rig.add(strut);

    const flap = new THREE.Mesh(new THREE.BoxGeometry(0.56, 0.62, 0.028), gasketMat);
    flap.position.set(sx * (W * 0.5 - 0.30), 0.52, rearZ - 0.68);
    rig.add(flap);
  }

  const bumperStrip = new THREE.Mesh(new THREE.PlaneGeometry(W * 0.92, 0.09), dotAmberMat);
  bumperStrip.position.set(0, 0.54, rearZ + 0.025);
  rig.add(bumperStrip);

  const sillStrip = new THREE.Mesh(new THREE.PlaneGeometry(W * 0.86, 0.048), dotAmberMat);
  sillStrip.position.set(0, TRAILER_DECK_Y + 0.08, rearZ + 0.026);
  rig.add(sillStrip);

  // Dual tandem rear trailer axles resting cleanly at y = 0
  const trailerWheelPivots = [];
  const wheelRadius = 0.51;
  const tireGeom = new THREE.CylinderGeometry(wheelRadius, wheelRadius, 0.25, 18);
  tireGeom.rotateZ(Math.PI / 2);
  const hubGeom = new THREE.CylinderGeometry(0.27, 0.27, 0.27, 14);
  hubGeom.rotateZ(Math.PI / 2);

  for (const dz of [rearZ - 2.75, rearZ - 1.42]) {
    const axlePivot = new THREE.Group();
    axlePivot.position.set(0, wheelRadius, dz);
    for (const sx of [-1, 1]) {
      for (const offsetX of [0.16, 0.44]) {
        const wx = sx * (W * 0.5 - offsetX);
        const wheel = new THREE.Mesh(tireGeom, tireMat);
        wheel.position.set(wx, 0, 0);
        axlePivot.add(wheel);

        const hub = new THREE.Mesh(hubGeom, rimMat);
        hub.position.set(wx, 0, 0);
        axlePivot.add(hub);
      }
    }
    rig.add(axlePivot);
    trailerWheelPivots.push(axlePivot);
  }

  // Real physical lamp meshes: red tail lamps (2.5), amber roof & side clearance markers (3.0) — ZERO huge halo sprites!
  const rearLampGeom = new THREE.BoxGeometry(0.28, 0.082, 0.042);
  const markerGeom = new THREE.BoxGeometry(0.085, 0.042, 0.032);
  for (const sx of [-1, 1]) {
    const tl = new THREE.Mesh(rearLampGeom, redTailLampMat);
    tl.position.set(sx * (W * 0.36), TRAILER_DECK_Y - 0.14, rearZ + 0.012);
    rig.add(tl);

    const topCorner = new THREE.Mesh(markerGeom, amberMarkerMat);
    topCorner.position.set(sx * (W * 0.44), TRAILER_HEIGHT_M - 0.07, rearZ + 0.015);
    rig.add(topCorner);
  }
  for (const ox of [-0.17, 0, 0.17]) {
    const icc = new THREE.Mesh(markerGeom, amberMarkerMat);
    icc.scale.set(0.7, 0.78, 1);
    icc.position.set(ox, TRAILER_HEIGHT_M - 0.07, rearZ + 0.015);
    rig.add(icc);
  }

  const sideMarkerGeom = new THREE.BoxGeometry(0.028, 0.044, 0.105);
  for (let i = 0; i < 5; i++) {
    const frac = (i + 0.5) / 5;
    const mz = lerp(trailerFrontZ + 0.6, rearZ - 0.6, frac);
    for (const sx of [-1, 1]) {
      const sm = new THREE.Mesh(sideMarkerGeom, amberMarkerMat);
      sm.position.set(sx * (W * 0.5 + 0.012), TRAILER_DECK_Y + 0.06, mz);
      rig.add(sm);
    }
  }
  for (const frac of [0.06, 0.5, 0.94]) {
    const mz = lerp(trailerFrontZ + 0.25, rearZ - 0.25, frac);
    for (const sx of [-1, 1]) {
      const rm = new THREE.Mesh(sideMarkerGeom, amberMarkerMat);
      rm.position.set(sx * (W * 0.5 + 0.012), TRAILER_HEIGHT_M - 0.05, mz);
      rig.add(rm);
    }
  }

  // Faint red road pool + camera-angle-scaled wet-patch streaks behind truck rear lamps
  const rearPoolMat = new THREE.MeshBasicMaterial({
    map: LOOK_V3 ? shared.redPoolTex : shared.amberPoolTex,
    transparent: true,
    opacity: 0.20,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const rearPoolGeom = new THREE.PlaneGeometry(3.2, 5.0);
  rearPoolGeom.rotateX(-Math.PI / 2);
  const rearPool = new THREE.Mesh(rearPoolGeom, rearPoolMat);
  rearPool.position.set(0, 0.012, rearZ + 2.1);
  rearPool.renderOrder = 3;
  rig.add(rearPool);

  const rearStreakMat = new THREE.MeshBasicMaterial({
    map: LOOK_V3 ? shared.redWetStreakTex : shared.amberWetStreakTex,
    transparent: true,
    opacity: 0.24,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const rearStreakGeom = new THREE.PlaneGeometry(0.95, 8.5);
  rearStreakGeom.rotateX(-Math.PI / 2);
  const rearStreaks = [];
  for (const sx of [-1, 1]) {
    const rs = new THREE.Mesh(rearStreakGeom, rearStreakMat);
    rs.position.set(sx * (W * 0.34), 0.013, rearZ + 4.0);
    rs.renderOrder = 3;
    rig.add(rs);
    rearStreaks.push(rs);
  }

  rig.add(createContactShadow(W * 1.24, L * 1.04, 0.86));

  const cabWheelPivots = collectWheelPivots(cab, cabMap);
  const cabWheelRadius = cabMap?.wheel_radius_m || 0.48;
  let cabSpin = 0;
  let trailerSpin = 0;

  rig.userData = {
    frontZ,
    updateMotion(speedMps, dtSec, camera) {
      const dt = clamp(dtSec || 0, 0, 0.1);
      cabSpin = (cabSpin - (speedMps / cabWheelRadius) * dt) % (Math.PI * 2);
      trailerSpin = (trailerSpin - (speedMps / wheelRadius) * dt) % (Math.PI * 2);
      for (const wp of cabWheelPivots) wp.node.rotation.x = cabSpin;
      for (const ap of trailerWheelPivots) ap.rotation.x = trailerSpin;

      if (camera) {
        rig.getWorldPosition(_tmpV2);
        const camDist = camera.position.distanceTo(_tmpV2);
        const distAtten = clamp(1 - (camDist - 45) / 100, 0.1, 1);
        const toCam = _tmpV1.copy(camera.position).sub(_tmpV2).normalize();
        const facingDot = -toCam.z; // truck travels -Z
        const beamViewFade = 1.0 - smoothstep(-0.05, 0.35, facingDot);
        truckBeamMat.opacity = 0.028 * beamViewFade * distAtten;

        const elevSin = clamp(Math.abs(toCam.y), 0.12, 0.92);
        const streakScale = clamp(1.25 - elevSin * 0.72, 0.45, 1.35);
        rearPoolMat.opacity = 0.20 * distAtten;
        rearStreakMat.opacity = 0.24 * distAtten;
        for (const rs of rearStreaks) {
          rs.scale.set(1, 1, streakScale);
          rs.position.z = rearZ + 3.8 * streakScale;
        }
      }
    },
  };

  return rig;
}

/* -------------------------------------------------------------------------- */
/*  Traffic Car Target (kind='car': dark-slate sedan w/ real red tail lamps)  */
/* -------------------------------------------------------------------------- */

function buildTrafficCar(sedanProto, sedanMap, lengthM = 4.6) {
  const shared = getSharedAssets();
  const root = new THREE.Group();
  root.name = 'traffic_car_sedan';

  const model = sedanProto.clone(true);

  // Perception View: other traffic is matte slate
  const bodyMat = new THREE.MeshPhysicalMaterial({
    color: new THREE.Color(LOOK_V3 ? 0x25303d : 0x3c4855),
    metalness: LOOK_V3 ? 0.65 : 0.18,
    roughness: LOOK_V3 ? 0.26 : 0.62,
    clearcoat: LOOK_V3 ? 0.7 : 0.12,
    clearcoatRoughness: 0.10,
    envMapIntensity: 0.55,
  });
  const glassMat = new THREE.MeshPhysicalMaterial({
    color: new THREE.Color(0x0a0f16),
    metalness: 0.08,
    roughness: 0.04,
    clearcoat: 1.0,
    envMapIntensity: 0.95,
  });
  const tireMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x101419),
    metalness: 0.04,
    roughness: 0.88,
  });
  const rimMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x4f5a68),
    metalness: 0.84,
    roughness: 0.28,
    envMapIntensity: 0.55,
  });
  const trimMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0x12161d),
    metalness: 0.32,
    roughness: 0.56,
  });
  const headMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(0xe4eeff),
    emissive: new THREE.Color(0xf4f8ff),
    emissiveIntensity: 5.0,
    roughness: 0.1,
  });
  const tailMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(LOOK_V3 ? 0x2c0604 : 0x2d1804),
    emissive: new THREE.Color(LOOK_V3 ? 0xff2a1a : 0xffa31a),
    emissiveIntensity: LOOK_V3 ? 2.5 : 1.05,
    roughness: 0.14,
  });

  applyMaterialMap(model, sedanMap, {
    body: bodyMat,
    glass: glassMat,
    tire: tireMat,
    rim: rimMat,
    trim: trimMat,
    headlights: headMat,
    taillights: tailMat,
  });

  const baseLen = sedanMap?.length_m || 4.72;
  const scaleFactor = lengthM > 2.0 ? lengthM / baseLen : 1.0;
  model.scale.setScalar(scaleFactor);
  root.add(model);

  const box = new THREE.Box3().setFromObject(root);
  const sz = box.getSize(new THREE.Vector3());

  const streakMat = new THREE.MeshBasicMaterial({
    map: LOOK_V3 ? shared.redWetStreakTex : shared.amberWetStreakTex,
    transparent: true,
    opacity: LOOK_V3 ? 0.22 : 0.1,
    blending: THREE.AdditiveBlending,
    depthWrite: false,
    toneMapped: true,
  });
  const streakGeom = new THREE.PlaneGeometry(0.8, 6.8);
  streakGeom.rotateX(-Math.PI / 2);
  const streaks = [];
  for (const sx of [-1, 1]) {
    const st = new THREE.Mesh(streakGeom, streakMat);
    st.position.set(sx * (sz.x * 0.32), 0.013, box.max.z + 3.2);
    st.renderOrder = 3;
    root.add(st);
    streaks.push(st);
  }

  root.add(createContactShadow(sz.x * 1.22, sz.z * 1.1, 0.80));

  const wheelPivots = collectWheelPivots(model, sedanMap);
  const wheelRadius = (sedanMap?.wheel_radius_m || 0.335) * scaleFactor;
  let spin = 0;

  root.userData = {
    frontZ: box.min.z,
    updateMotion(speedMps, dtSec, camera) {
      const dt = clamp(dtSec || 0, 0, 0.1);
      spin = (spin - (speedMps / wheelRadius) * dt) % (Math.PI * 2);
      for (const wp of wheelPivots) wp.node.rotation.x = spin;

      if (camera) {
        root.getWorldPosition(_tmpV2);
        const camDist = camera.position.distanceTo(_tmpV2);
        const distAtten = clamp(1 - (camDist - 45) / 100, 0.08, 1);
        const toCam = _tmpV1.copy(camera.position).sub(_tmpV2).normalize();
        const elevSin = clamp(Math.abs(toCam.y), 0.12, 0.92);
        const streakScale = clamp(1.25 - elevSin * 0.72, 0.45, 1.35);
        streakMat.opacity = 0.22 * distAtten;
        for (const st of streaks) {
          st.scale.set(1, 1, streakScale);
          st.position.z = box.max.z + 3.2 * streakScale;
        }
      }
    },
  };

  return root;
}

/* -------------------------------------------------------------------------- */
/*  VehicleAssetManager                                                       */
/* -------------------------------------------------------------------------- */

export class VehicleAssetManager {
  constructor() {
    this.loader = new GLTFLoader();
    this.map = null;
    this.sedanProto = null;
    this.sedanSize = new THREE.Vector3(1.98, 1.45, 4.72);
    this.truckProto = null;
    this.truckSize = new THREE.Vector3(2.55, 3.22, 6.04);
    this.egoLoaded = false;
    this.truckLoaded = false;
  }

  async loadAll({ onEgoReady, onTruckReady } = {}) {
    try {
      const res = await fetch('./assets/vehicle_map.json', { cache: 'no-store' });
      if (res.ok) this.map = await res.json();
    } catch {
      // Fall back to default paths if map unavailable
    }

    const sedanUrl = this.map?.ego_sedan?.asset || './assets/ego_sedan.glb';
    const truckUrl = this.map?.truck_cab?.asset || './assets/truck_cab.glb';
    const loadGltf = (url) => new Promise((resolve, reject) => this.loader.load(url, resolve, undefined, reject));

    const sedanPromise = loadGltf(sedanUrl)
      .then((gltf) => {
        this.sedanProto = gltf.scene;
        this.sedanProto.updateMatrixWorld(true);
        const box = new THREE.Box3().setFromObject(this.sedanProto);
        box.getSize(this.sedanSize);
        this.egoLoaded = true;
        if (onEgoReady) onEgoReady(this);
      })
      .catch((err) => console.error(`[MINDWIRE] Failed to load ${sedanUrl}:`, err));

    const truckPromise = loadGltf(truckUrl)
      .then((gltf) => {
        this.truckProto = gltf.scene;
        this.truckProto.updateMatrixWorld(true);
        const box = new THREE.Box3().setFromObject(this.truckProto);
        box.getSize(this.truckSize);
        this.truckLoaded = true;
        if (onTruckReady) onTruckReady(this);
      })
      .catch((err) => console.error(`[MINDWIRE] Failed to load ${truckUrl}:`, err));

    await Promise.all([sedanPromise, truckPromise]);
  }

  createEgo() {
    return this.sedanProto ? buildEgoSedan(this.sedanProto, this.map?.ego_sedan) : null;
  }

  createTwin(egoRoot = null) {
    return this.sedanProto ? buildTwinGhost(this.sedanProto, this.map?.ego_sedan, egoRoot) : null;
  }

  createSemiTruck(totalLengthM, totalWidthM) {
    return this.truckProto ? buildSemiTruck(this.truckProto, this.map?.truck_cab, totalLengthM, totalWidthM) : null;
  }

  createTrafficCar(lengthM) {
    return this.sedanProto ? buildTrafficCar(this.sedanProto, this.map?.ego_sedan, lengthM) : null;
  }
}
