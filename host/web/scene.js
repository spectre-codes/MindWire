/**
 * MINDWIRE Track C — Visual Pass 3 World, Road, Terrain, Vegetation & Sky (host/web/scene.js)
 *
 * Sections A–E:
 *   A. ONE WORLD, ONE MOTION:
 *      - Ego placed at world z = -(s - originS). Road, markings, studs, barriers, guardrails,
 *        lamps, terrain, grass tufts, shrubs, forest, and gantries are STATIC in world space.
 *      - Zero UV/texture scrolling anywhere on world surfaces.
 *      - 2 km floating origin shifts ego, camera, director, and 200 m chunks atomically in 1 frame.
 *      - 4 recycled 200 m world chunks cover [-200 m .. +600 m] around ego (zero popping within 150 m).
 *      - Built-in 10 s motion-rate verifier measuring actual 3D lane-dash & lamp crossings vs telemetry speed.
 *   B. ROAD:
 *      - Telemetry lane_width_mm / shoulder_width_mm (fallback 3.75 m lanes, 3.0 m shoulder),
 *        + 1.0 m left inner shoulder before median barrier + 0.5 m paved outer strip outside shoulder.
 *      - Camera FOV 52° (50–55° across all shots).
 *      - Procedural 2048x2048 asphalt: fine aggregate, subtle tar seams every ~15.38 m, slightly darker
 *        wheel tracks, edge wear, dry roughness 0.45, smooth large-scale wet mask (roughness 0.15)
 *        in wheel tracks & edges (no dark blotch puddles), milled right-edge rumble strip, lighter/rougher shoulder.
 *      - 0.20 m crisp slightly worn white edge lines, 3 m dash / 9 m gap (12 m exact across chunks),
 *        12 m road studs (WHITE lane divider, AMBER left edge, WHITE right edge — never red!).
 *      - Left low concrete barrier w/ 4 m reflectors; right W-beam guardrail w/ 4 m posts & reflectors.
 *   C. TERRAIN, 4-LAYER VEGETATION & GANTRIES:
 *      - Rolling periodic heightfield terrain (0.5–4 m hills + embankment down from guardrail), grass tips lit near road.
 *      - Layer 1 (2–8 m): instanced crossed-quad short grass tufts.
 *      - Layer 2 (10–20 m): instanced irregular multi-lobe shrub line (no spheres/blobs).
 *      - Layer 3 (25–90 m): dense clustered 4-variant forest (2 conifers + 2 broadleaf, scale/rot/lean, gaps, warm lamp rim).
 *      - Layer 4 (195–330 m): far layered hills fading into FogExp2.
 *      - 3 overhead highway steel truss gantries ("EXIT 2 km", "SHOULDER", "EXIT 1 km") + 100 m distance marker posts.
 *   D. DITHERED ANALYTICAL SKY + ~600 PINPOINT STARS:
 *      - Custom GLSL dithered navy-to-deep-blue gradient (zero banding), faint warm grey-orange distant city glow,
 *        wispy FBM clouds lit from below, crisp moon + soft halo, ~600 tiny 1–1.5 px non-twinkling stars.
 *   E. LAMP POSTS:
 *      - 11.0 m height (10–12 m), cantilevered arm over travel lanes, real light pools centered under each head,
 *        4 nearest heads powered by recycled SpotLights (max 8 real lights total).
 */

import * as THREE from 'three';
import { VehicleAssetManager, createWetStreakTexture } from './vehicles.js';
import { PostPipeline, parseQualityTier } from './post.js';
import {
  LOOK_V3,
  PV,
  createPointCloudGeometry,
  createPointCloudMaterial,
  createPerceptionSky,
  createPortalGantryGeometries,
  createPointCloudHills,
} from './perception.js';
import { PerceptionFx } from './pvfx.js';

const CHUNK_LEN_M = 200.0;
const CHUNK_COUNT = 3; // covers [egoChunk-1 .. egoChunk+1] -> >= 200 m behind & >= 200 m ahead (no pop within 150 m!)
const FLOATING_ORIGIN_LIMIT_M = 2000.0;

const ASPHALT_TILES_PER_CHUNK = 13; // 200 / 13 = 15.3846 m (~15 m tar seams, zero UV seam across chunks!)
const DASH_CYCLE_M = 12.0;          // 3 m dash + 9 m gap
const DASH_LEN_M = 3.0;
const STUD_SPACING_M = 12.0;
const POST_SPACING_M = 4.0;         // guardrail posts & barrier reflectors every 4 m
const LIGHT_SPACING_M = 40.0;       // 5 lamps per 200 m chunk
const LAMPS_PER_CHUNK = Math.round(CHUNK_LEN_M / LIGHT_SPACING_M); // 5

const REAR_BLOCKED_SENTINEL = 2147483647;
const REAR_DECEL_LIMIT_MM_S2 = 3700;
const EGO_TARGET_LENGTH_M = 4.72;
const TRUCK_TARGET_LENGTH_M = 16.5;
const TRUCK_TARGET_WIDTH_M = 2.55;

function lerp(a, b, t) {
  return a + (b - a) * t;
}

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function smoothstep(e0, e1, x) {
  const t = clamp((x - e0) / (e1 - e0), 0, 1);
  return t * t * (3 - 2 * t);
}

/* -------------------------------------------------------------------------- */
/*  Smooth Periodic 2D Value Noise & Rolling Terrain Heightfield              */
/* -------------------------------------------------------------------------- */

function makeTileableNoise(gridSize, seedInit) {
  let seed = seedInit >>> 0;
  const rand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 4294967296;
  };
  const grid = new Float32Array(gridSize * gridSize);
  for (let i = 0; i < grid.length; i++) grid[i] = rand();

  return (u, v) => {
    const gx = ((u * gridSize) % gridSize + gridSize) % gridSize;
    const gy = ((v * gridSize) % gridSize + gridSize) % gridSize;
    const x0 = Math.floor(gx);
    const y0 = Math.floor(gy);
    const x1 = (x0 + 1) % gridSize;
    const y1 = (y0 + 1) % gridSize;
    const fx = gx - x0;
    const fy = gy - y0;
    const sx = fx * fx * (3 - 2 * fx);
    const sy = fy * fy * (3 - 2 * fy);
    const a = grid[y0 * gridSize + x0];
    const b = grid[y0 * gridSize + x1];
    const c = grid[y1 * gridSize + x0];
    const d = grid[y1 * gridSize + x1];
    return lerp(lerp(a, b, sx), lerp(c, d, sx), sy);
  };
}

const terrainNoiseA = makeTileableNoise(6, 314159);
const terrainNoiseB = makeTileableNoise(12, 271828);

/**
 * Seamless periodic terrain heightfield along Z (exact period = CHUNK_LEN_M = 200 m so chunks stitch seamlessly!).
 *   - distFromEdge >= 0 measured outward from the barrier/guardrail outer line.
 *   - Gentle embankment dropping ~0.75 m over first 5 m, then gentle rolling 0.5–4.0 m terrain outward.
 */
function evalTerrainY(sideSign, distFromEdge, zLocal) {
  if (distFromEdge <= 0.15) return -0.02;
  const v = ((-zLocal % CHUNK_LEN_M) + CHUNK_LEN_M) % CHUNK_LEN_M / CHUNK_LEN_M;
  const u = (distFromEdge / 120.0) + (sideSign < 0 ? 0.37 : 0.0);

  // Embankment slope down right outside guardrail/barrier
  const emb = smoothstep(0.0, 5.5, distFromEdge);
  const ditch = -0.78 * emb * (1.0 - smoothstep(6.0, 26.0, distFromEdge) * 0.55);

  // Rolling gentle hills outward (0.5..4.0 m)
  const rollWeight = smoothstep(5.0, 32.0, distFromEdge);
  const n1 = terrainNoiseA(u, v);
  const n2 = terrainNoiseB(u * 1.4, v);
  const h = (n1 * 0.68 + n2 * 0.32) * 3.6 + 0.45 * Math.sin(v * Math.PI * 2 + sideSign * 1.3);
  return -0.02 + ditch + rollWeight * h;
}

/* -------------------------------------------------------------------------- */
/*  Section B: New Procedural 2048x2048 Clean Highway Asphalt                 */
/* -------------------------------------------------------------------------- */

/**
 * Procedural 2048x2048 highway asphalt tailored to exact road cross-section:
 *   - Fine realistic aggregate micro-grain (normalScale 0.22 -> zero sparkle)
 *   - Subtle dark tar expansion seam across the lanes (1 per 15.38 m tile -> every ~15 m!)
 *   - Slightly darker worn wheel tracks in each travel lane + light edge wear
 *   - Dry roughness 0.45; NO dark blotch puddles — low-contrast large-scale wet mask
 *     in wheel tracks and near lane edges down to roughness 0.15
 *   - Right shoulder slightly lighter and rougher (~0.56)
 *   - Milled right-edge rumble strip inside the right travel edge line
 */
function createAsphaltTextures2048(maxAniso, roadLayout) {
  const size = 2048;
  const nCoarse = makeTileableNoise(6, 20411);
  const nMid = makeTileableNoise(18, 65123);
  const nWet = makeTileableNoise(4, 88917);

  const albedoCanvas = document.createElement('canvas');
  albedoCanvas.width = size;
  albedoCanvas.height = size;
  const aCtx = albedoCanvas.getContext('2d');

  const roughCanvas = document.createElement('canvas');
  roughCanvas.width = size;
  roughCanvas.height = size;
  const rCtx = roughCanvas.getContext('2d');

  const normalCanvas = document.createElement('canvas');
  normalCanvas.width = size;
  normalCanvas.height = size;
  const nCtx = normalCanvas.getContext('2d');

  const aImg = aCtx.createImageData(size, size);
  const rImg = rCtx.createImageData(size, size);
  const nImg = nCtx.createImageData(size, size);

  const { asphaltMinX, asphaltW, leftTravelEdge, rightTravelEdge, laneW, nLanes } = roadLayout;
  const uFromX = (x) => (x - asphaltMinX) / asphaltW;

  // Compute exact wheel-track U centers for every telemetry travel lane
  const trackUs = [];
  for (let lane = 0; lane < nLanes; lane++) {
    const laneCenter = -(nLanes - 1 - lane) * laneW; // left lane = -laneW, right lane = 0
    trackUs.push(uFromX(laneCenter - 0.78));
    trackUs.push(uFromX(laneCenter + 0.78));
  }
  const uLeftEdge = uFromX(leftTravelEdge);
  const uRightEdge = uFromX(rightTravelEdge);
  const uRumbleCenter = uFromX(rightTravelEdge + 0.34);
  const uRumbleHalf = 0.18 / asphaltW;

  // Precompute 256x256 smooth low-frequency noise & wet mask grids for fast, crisp 2048 evaluation
  const gSize = 256;
  const gCoarse = new Float32Array(gSize * gSize);
  const gWet = new Float32Array(gSize * gSize);
  const gHeight = new Float32Array(gSize * gSize);
  for (let y = 0; y < gSize; y++) {
    const v = y / gSize;
    for (let x = 0; x < gSize; x++) {
      const u = x / gSize;
      const c = nCoarse(u, v) * 0.62 + nMid(u, v) * 0.38;
      gCoarse[y * gSize + x] = c;
      gWet[y * gSize + x] = nWet(u, v) * 0.68 + nCoarse(u * 1.5, v * 1.5) * 0.32;
      gHeight[y * gSize + x] = c;
    }
  }

  // Per-column cross-section profiles (precomputed once for 2048 columns)
  const colTrack = new Float32Array(size);
  const colEdgeWet = new Float32Array(size);
  const colShoulder = new Float32Array(size);
  const colLeftInner = new Float32Array(size);
  const colEdgeWear = new Float32Array(size);
  const colRumble = new Float32Array(size);

  for (let x = 0; x < size; x++) {
    const u = x / size;
    let tw = 0;
    for (let i = 0; i < trackUs.length; i++) {
      const d = (u - trackUs[i]) / 0.042;
      const w = Math.exp(-d * d);
      if (w > tw) tw = w;
    }
    colTrack[x] = tw;

    const dLE = Math.abs(u - uLeftEdge);
    const dRE = Math.abs(u - uRightEdge);
    colEdgeWet[x] = Math.max(Math.exp(-Math.pow(dLE / 0.055, 2)), Math.exp(-Math.pow(dRE / 0.055, 2)));
    colEdgeWear[x] = Math.max(Math.exp(-Math.pow(dLE / 0.032, 2)), Math.exp(-Math.pow(dRE / 0.032, 2)));
    colShoulder[x] = smoothstep(uRightEdge - 0.008, uRightEdge + 0.022, u);
    colLeftInner[x] = 1.0 - smoothstep(uLeftEdge - 0.02, uLeftEdge + 0.008, u);
    colRumble[x] = 1.0 - smoothstep(uRumbleHalf * 0.65, uRumbleHalf, Math.abs(u - uRumbleCenter));
  }

  let seed = 419283;
  const fastRand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return (seed >>> 24) / 255.0;
  };

  const aData = aImg.data;
  const rData = rImg.data;
  const nData = nImg.data;

  // 1 transverse tar expansion seam per 15.38 m tile (subtle narrow hairline at v = 0.50)
  for (let y = 0; y < size; y++) {
    const v = y / size;
    const gy = (y >> 3) & (gSize - 1);
    const gym = (gy - 1 + gSize) & (gSize - 1);
    const gyp = (gy + 1) & (gSize - 1);
    const rowOff = y * size;

    // Subtle transverse tar crack seam (slight organic wobble along U)
    const distToSeamBase = Math.abs(v - 0.5);
    // Rumble strip milled grooves: ~30 cm pitch along 15.38 m tile -> 50 grooves per tile!
    const rumblePhase = (v * 50.0) % 1.0;
    const rumbleGroove = rumblePhase < 0.42 ? Math.sin((rumblePhase / 0.42) * Math.PI) : 0.0;
    const rumbleSlopeY = rumblePhase < 0.42 ? Math.cos((rumblePhase / 0.42) * Math.PI) : 0.0;

    for (let x = 0; x < size; x++) {
      const idx = (rowOff + x) * 4;
      const gx = (x >> 3) & (gSize - 1);
      const gxm = (gx - 1 + gSize) & (gSize - 1);
      const gxp = (gx + 1) & (gSize - 1);
      const gi = gy * gSize + gx;

      const macro = gCoarse[gi];
      const wetBase = gWet[gi];
      const grain = fastRand(); // fine asphalt aggregate

      const tw = colTrack[x];
      const ew = colEdgeWet[x];
      const sh = colShoulder[x];
      const li = colLeftInner[x];
      const edgeWear = colEdgeWear[x];
      const rmb = colRumble[x] * rumbleGroove;

      // Subtle tar seam across travel lanes (with gentle sinusoidal organic wander)
      const seamV = 0.5 + (macro - 0.5) * 0.008;
      const seamMask =
        (1.0 - sh * 0.7) * (1.0 - li * 0.7) * Math.exp(-Math.pow((v - seamV) / 0.0014, 2));

      // Low-contrast, large-scale wet mask mostly in wheel tracks & near lane edges (NO blotchy dark puddles!)
      const wetRegion = clamp(tw * 0.75 + ew * 0.45 + 0.12, 0, 1) * (1.0 - sh * 0.62);
      const wetMask = smoothstep(0.30, 0.76, wetBase * 0.72 + wetRegion * 0.46) * (1.0 - sh * 0.55);

      // Clean dark highway asphalt albedo: subtle wheel tracks, light edge wear, lighter shoulder, faint tar seam
      let baseL = 29.0 + macro * 10.0 + (grain - 0.5) * 8.5;
      baseL -= tw * 5.2;          // slightly darker polished wheel tracks
      baseL += edgeWear * 3.8;    // light edge wear near markings
      baseL += sh * 10.5;         // right shoulder slightly lighter
      baseL += li * 5.5;          // left inner shoulder subtly lighter
      baseL -= wetMask * 3.2;     // gentle low-contrast damp darkening (never black blotches!)
      baseL -= seamMask * 14.0;   // subtle dark tar seam
      baseL -= rmb * 10.0;        // milled rumble strip recessed groove shadow
      baseL = clamp(baseL, 10, 68);

      aData[idx] = Math.round(baseL * 0.94);
      aData[idx + 1] = Math.round(baseL * 0.99);
      aData[idx + 2] = Math.round(baseL * 1.08);
      aData[idx + 3] = 255;

      // Roughness: 0.45 dry on lanes, 0.56 on shoulder, smoothly down to 0.15 in wet wheel tracks & edges!
      const dryR = lerp(0.45, 0.56, sh) + (macro - 0.5) * 0.05 + (grain - 0.5) * 0.04;
      let rough = lerp(dryR, 0.15, wetMask);
      if (seamMask > 0.25) rough = lerp(rough, 0.26, seamMask * 0.6); // slightly glossy bitumen tar
      if (rmb > 0.1) rough = Math.min(0.68, rough + rmb * 0.14);
      const rByte = Math.round(clamp(rough, 0.13, 0.74) * 255);
      rData[idx] = rByte;
      rData[idx + 1] = rByte;
      rData[idx + 2] = rByte;
      rData[idx + 3] = 255;

      // Smooth macro + fine aggregate normal + milled rumble grooves (dampened in wet tracks -> silky reflections!)
      const dampN = 1.0 - wetMask * 0.62;
      const hx = (gHeight[gy * gSize + gxp] - gHeight[gy * gSize + gxm]) * 2.2;
      const hy = (gHeight[gyp * gSize + gx] - gHeight[gym * gSize + gx]) * 2.2;
      let nx = (hx + (grain - 0.5) * 0.18) * dampN;
      let ny = (hy + (grain - 0.5) * 0.18) * dampN + colRumble[x] * rumbleSlopeY * 0.85;
      const nz = 1.0;
      const invLen = 1.0 / Math.hypot(nx, ny, nz);
      nData[idx] = Math.round((nx * invLen * 0.5 + 0.5) * 255);
      nData[idx + 1] = Math.round((ny * invLen * 0.5 + 0.5) * 255);
      nData[idx + 2] = Math.round((nz * invLen * 0.5 + 0.5) * 255);
      nData[idx + 3] = 255;
    }
  }

  aCtx.putImageData(aImg, 0, 0);
  rCtx.putImageData(rImg, 0, 0);
  nCtx.putImageData(nImg, 0, 0);

  const setup = (canvas, isColor, aniso) => {
    const tex = new THREE.CanvasTexture(canvas);
    tex.wrapS = THREE.ClampToEdgeWrapping;
    tex.wrapT = THREE.RepeatWrapping;
    tex.repeat.set(1, ASPHALT_TILES_PER_CHUNK); // exact 13 tiles per 200 m chunk -> ZERO UV scrolling & ZERO seams!
    tex.anisotropy = aniso;
    if (isColor) tex.colorSpace = THREE.SRGBColorSpace;
    tex.needsUpdate = true;
    return tex;
  };

  return {
    map: setup(albedoCanvas, true, maxAniso),
    roughnessMap: setup(roughCanvas, false, Math.min(4, maxAniso)),
    normalMap: setup(normalCanvas, false, Math.min(4, maxAniso)),
  };
}

/**
 * Slightly worn crisp white road-marking paint texture (edge lines & dashes; strictly SDR).
 */
function createMarkingPaintTexture(maxAniso) {
  const w = 64;
  const h = 256;
  const canvas = document.createElement('canvas');
  canvas.width = w;
  canvas.height = h;
  const ctx = canvas.getContext('2d');
  const img = ctx.createImageData(w, h);
  let seed = 918273;
  const rand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 4294967296;
  };
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const idx = (y * w + x) * 4;
      const edgeSoft = smoothstep(0.0, 0.14, x / w) * smoothstep(0.0, 0.14, 1.0 - x / w);
      const wear = 0.84 + rand() * 0.16;
      const chip = rand() > 0.94 ? 0.55 : 1.0;
      const v = Math.round(212 * wear * chip);
      img.data[idx] = Math.round(v * 0.96);
      img.data[idx + 1] = Math.round(v * 0.99);
      img.data[idx + 2] = Math.min(232, Math.round(v * 1.03));
      img.data[idx + 3] = Math.round(clamp(edgeSoft * wear * 238, 0, 245));
    }
  }
  ctx.putImageData(img, 0, 0);
  const tex = new THREE.CanvasTexture(canvas);
  tex.wrapS = THREE.ClampToEdgeWrapping;
  tex.wrapT = THREE.RepeatWrapping;
  tex.anisotropy = maxAniso;
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

function createConcreteTexture(maxAniso) {
  const size = 256;
  const canvas = document.createElement('canvas');
  canvas.width = size;
  canvas.height = size;
  const ctx = canvas.getContext('2d');
  ctx.fillStyle = '#5c6672';
  ctx.fillRect(0, 0, size, size);

  let seed = 77123;
  const rand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 4294967296;
  };
  for (let i = 0; i < 1800; i++) {
    const v = 64 + Math.floor(rand() * 48);
    ctx.fillStyle = `rgba(${v},${v + 3},${v + 8},0.22)`;
    ctx.fillRect(rand() * size, rand() * size, 2 + rand() * 6, 1 + rand() * 3);
  }
  ctx.fillStyle = 'rgba(12, 16, 22, 0.52)';
  ctx.fillRect(0, 0, size, 3);

  const tex = new THREE.CanvasTexture(canvas);
  tex.wrapS = THREE.RepeatWrapping;
  tex.wrapT = THREE.RepeatWrapping;
  tex.repeat.set(0.65, Math.round(CHUNK_LEN_M / 6.0));
  tex.anisotropy = maxAniso;
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

function createTerrainGrassTexture(maxAniso) {
  const size = 256;
  const canvas = document.createElement('canvas');
  canvas.width = size;
  canvas.height = size;
  const ctx = canvas.getContext('2d');
  ctx.fillStyle = '#141e17';
  ctx.fillRect(0, 0, size, size);

  let seed = 33891;
  const rand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 4294967296;
  };
  for (let i = 0; i < 3600; i++) {
    const g = 22 + Math.floor(rand() * 24);
    const r = Math.floor(g * 0.72 + rand() * 5);
    const b = Math.floor(g * 0.66 + rand() * 4);
    ctx.fillStyle = `rgba(${r},${g},${b},0.34)`;
    ctx.fillRect(rand() * size, rand() * size, 1.5 + rand() * 3.5, 3 + rand() * 8);
  }
  const tex = new THREE.CanvasTexture(canvas);
  tex.wrapS = THREE.RepeatWrapping;
  tex.wrapT = THREE.RepeatWrapping;
  tex.repeat.set(16, 20);
  tex.anisotropy = maxAniso;
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

function createGrassTuftTexture() {
  const w = 128;
  const h = 128;
  const canvas = document.createElement('canvas');
  canvas.width = w;
  canvas.height = h;
  const ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, w, h);

  let seed = 44512;
  const rand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 4294967296;
  };
  // Draw crisp individual dark green-grey grass blades with faintly warmer tips
  for (let i = 0; i < 24; i++) {
    const bx = 14 + rand() * (w - 28);
    const bh = 42 + rand() * 72;
    const sway = (rand() - 0.5) * 28;
    const grad = ctx.createLinearGradient(bx, h, bx + sway, h - bh);
    grad.addColorStop(0.0, 'rgba(12, 20, 15, 0.96)');
    grad.addColorStop(0.65, 'rgba(22, 35, 26, 0.92)');
    grad.addColorStop(1.0, 'rgba(46, 56, 40, 0.85)');
    ctx.strokeStyle = grad;
    ctx.lineWidth = 2.0 + rand() * 2.2;
    ctx.lineCap = 'round';
    ctx.beginPath();
    ctx.moveTo(bx, h);
    ctx.quadraticCurveTo(bx + sway * 0.35, h - bh * 0.55, bx + sway, h - bh);
    ctx.stroke();
  }
  const tex = new THREE.CanvasTexture(canvas);
  tex.colorSpace = THREE.SRGBColorSpace;
  tex.needsUpdate = true;
  return tex;
}

function createRadialTexture(innerColor, midColor, outerColor, size = 256) {
  const canvas = document.createElement('canvas');
  canvas.width = size;
  canvas.height = size;
  const ctx = canvas.getContext('2d');
  const g = ctx.createRadialGradient(size * 0.5, size * 0.5, 0, size * 0.5, size * 0.5, size * 0.5);
  g.addColorStop(0.0, innerColor);
  g.addColorStop(0.45, midColor);
  g.addColorStop(1.0, outerColor);
  ctx.fillStyle = g;
  ctx.fillRect(0, 0, size, size);
  const tex = new THREE.CanvasTexture(canvas);
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

/* -------------------------------------------------------------------------- */
/*  ADAS Path Ribbon, Blocked Zone & SDR Text Pill Textures                   */
/* -------------------------------------------------------------------------- */

function createPlannedPathTexture(maxAniso) {
  const w = 128;
  const h = 256;
  const canvas = document.createElement('canvas');
  canvas.width = w;
  canvas.height = h;
  const ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, w, h);

  const grad = ctx.createLinearGradient(0, 0, w, 0);
  grad.addColorStop(0.0, 'rgba(18, 175, 206, 0.0)');
  grad.addColorStop(0.14, 'rgba(28, 198, 224, 0.38)');
  grad.addColorStop(0.5, 'rgba(32, 192, 218, 0.22)');
  grad.addColorStop(0.86, 'rgba(28, 198, 224, 0.38)');
  grad.addColorStop(1.0, 'rgba(18, 175, 206, 0.0)');
  ctx.fillStyle = grad;
  ctx.fillRect(0, 0, w, h);

  ctx.strokeStyle = 'rgba(110, 220, 238, 0.42)';
  ctx.lineWidth = 4;
  ctx.lineCap = 'round';
  ctx.lineJoin = 'round';
  for (let i = 0; i < 2; i++) {
    const y = i * 128 + 86;
    ctx.beginPath();
    ctx.moveTo(w * 0.28, y);
    ctx.lineTo(w * 0.5, y - 28);
    ctx.lineTo(w * 0.72, y);
    ctx.stroke();
  }

  const tex = new THREE.CanvasTexture(canvas);
  tex.wrapS = THREE.ClampToEdgeWrapping;
  tex.wrapT = THREE.RepeatWrapping;
  tex.anisotropy = maxAniso;
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

function createDashedPathTexture(maxAniso) {
  const w = 64;
  const h = 128;
  const canvas = document.createElement('canvas');
  canvas.width = w;
  canvas.height = h;
  const ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, w, h);

  const g = ctx.createLinearGradient(0, 0, w, 0);
  g.addColorStop(0.0, 'rgba(38, 200, 224, 0.0)');
  g.addColorStop(0.32, 'rgba(56, 208, 228, 0.55)');
  g.addColorStop(0.5, 'rgba(120, 224, 240, 0.68)');
  g.addColorStop(0.68, 'rgba(56, 208, 228, 0.55)');
  g.addColorStop(1.0, 'rgba(38, 200, 224, 0.0)');
  ctx.fillStyle = g;
  ctx.fillRect(0, 12, w, 52);

  const tex = new THREE.CanvasTexture(canvas);
  tex.wrapS = THREE.ClampToEdgeWrapping;
  tex.wrapT = THREE.RepeatWrapping;
  tex.anisotropy = maxAniso;
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

function createBlockedZoneTexture(maxAniso) {
  const w = 256;
  const h = 512;
  const canvas = document.createElement('canvas');
  canvas.width = w;
  canvas.height = h;
  const ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, w, h);

  ctx.fillStyle = 'rgba(195, 126, 22, 0.14)';
  ctx.fillRect(8, 8, w - 16, h - 16);

  ctx.save();
  ctx.beginPath();
  ctx.rect(10, 10, w - 20, h - 20);
  ctx.clip();
  ctx.strokeStyle = 'rgba(218, 146, 28, 0.62)';
  ctx.lineWidth = 10;
  for (let offset = -h; offset < w + h; offset += 36) {
    ctx.beginPath();
    ctx.moveTo(offset, 0);
    ctx.lineTo(offset + w, w * 0.9);
    ctx.stroke();
  }
  ctx.restore();

  ctx.strokeStyle = 'rgba(225, 152, 32, 0.78)';
  ctx.lineWidth = 5;
  ctx.strokeRect(10, 10, w - 20, h - 20);

  const tex = new THREE.CanvasTexture(canvas);
  tex.anisotropy = maxAniso;
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

function createDynamicRibbonGeometry(segments) {
  const vertCount = (segments + 1) * 2;
  const positions = new Float32Array(vertCount * 3);
  const uvs = new Float32Array(vertCount * 2);
  const colors = new Float32Array(vertCount * 3);
  const indices = [];

  for (let i = 0; i <= segments; i++) {
    const t = i / segments;
    uvs[i * 4 + 0] = 0;
    uvs[i * 4 + 1] = t;
    uvs[i * 4 + 2] = 1;
    uvs[i * 4 + 3] = t;
    if (i < segments) {
      const a = i * 2;
      const b = a + 1;
      const c = a + 2;
      const d = a + 3;
      indices.push(a, b, c, b, d, c);
    }
  }

  const geom = new THREE.BufferGeometry();
  geom.setAttribute('position', new THREE.BufferAttribute(positions, 3));
  geom.setAttribute('uv', new THREE.BufferAttribute(uvs, 2));
  geom.setAttribute('color', new THREE.BufferAttribute(colors, 3));
  geom.setIndex(indices);
  return geom;
}

function updateDynamicRibbonGeometry(geom, segments, halfWidth, y, sampleFn, fadeEnds = true) {
  const pos = geom.attributes.position;
  const col = geom.attributes.color;
  const ptsX = new Float32Array(segments + 1);
  const ptsZ = new Float32Array(segments + 1);

  for (let i = 0; i <= segments; i++) {
    const p = sampleFn(i / segments);
    ptsX[i] = p.x;
    ptsZ[i] = p.z;
  }

  for (let i = 0; i <= segments; i++) {
    const i0 = Math.max(0, i - 1);
    const i1 = Math.min(segments, i + 1);
    const tx = ptsX[i1] - ptsX[i0];
    const tz = ptsZ[i1] - ptsZ[i0];
    const len = Math.hypot(tx, tz) || 1;
    const rx = -tz / len;
    const rz = tx / len;

    const cx = ptsX[i];
    const cz = ptsZ[i];
    pos.setXYZ(i * 2, cx - rx * halfWidth, y, cz - rz * halfWidth);
    pos.setXYZ(i * 2 + 1, cx + rx * halfWidth, y, cz + rz * halfWidth);

    const t = i / segments;
    let fade = 1.0;
    if (fadeEnds) {
      fade = clamp(t / 0.08, 0, 1) * clamp((1 - t) / 0.24, 0, 1);
    }
    col.setXYZ(i * 2, fade, fade, fade);
    col.setXYZ(i * 2 + 1, fade, fade, fade);
  }

  pos.needsUpdate = true;
  col.needsUpdate = true;
  geom.computeBoundingSphere();
}

function drawRoundedRectPath(ctx, x, y, w, h, r) {
  ctx.beginPath();
  ctx.moveTo(x + r, y);
  ctx.lineTo(x + w - r, y);
  ctx.quadraticCurveTo(x + w, y, x + w, y + r);
  ctx.lineTo(x + w, y + h - r);
  ctx.quadraticCurveTo(x + w, y + h, x + w - r, y + h);
  ctx.lineTo(x + r, y + h);
  ctx.quadraticCurveTo(x, y + h, x, y + h - r);
  ctx.lineTo(x, y + r);
  ctx.quadraticCurveTo(x, y, x + r, y);
  ctx.closePath();
}

function createTextPillSprite(
  text,
  {
    width = 512,
    height = 84,
    bg = 'rgba(8, 14, 22, 0.86)',
    border = 'rgba(40, 198, 222, 0.78)',
    color = '#8ce4f2',
    fontSize = 26,
  } = {}
) {
  const canvas = document.createElement('canvas');
  canvas.width = width;
  canvas.height = height;
  const ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, width, height);

  drawRoundedRectPath(ctx, 6, 6, width - 12, height - 12, 16);
  ctx.fillStyle = bg;
  ctx.fill();
  ctx.lineWidth = 3;
  ctx.strokeStyle = border;
  ctx.stroke();

  ctx.font = `700 ${fontSize}px ui-monospace, "JetBrains Mono", Menlo, Consolas, monospace`;
  ctx.fillStyle = color;
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.fillText(text, width * 0.5, height * 0.52);

  const tex = new THREE.CanvasTexture(canvas);
  tex.colorSpace = THREE.SRGBColorSpace;
  tex.needsUpdate = true;

  const mat = new THREE.SpriteMaterial({
    map: tex,
    color: new THREE.Color(0xd8e0ea),
    transparent: true,
    depthTest: false,
    depthWrite: false,
    fog: false,
    toneMapped: true,
  });
  const sprite = new THREE.Sprite(mat);
  sprite.renderOrder = 20;
  sprite.userData.aspect = width / height;
  return sprite;
}

function createTwinDmsCallout(container) {
  const group = new THREE.Group();
  group.name = 'twin_dms_callout';
  group.visible = false;

  const el = document.createElement('div');
  el.className = 'dms-callout';
  el.hidden = true;
  el.innerHTML =
    '<div class="dms-callout-pill">' +
    '<span class="dms-callout-prefix">TODAY\'S DMS:</span>' +
    '<span class="dms-callout-item">EYES <span class="dms-callout-mark" data-field="eyes">✓</span></span>' +
    '<span class="dms-callout-item">HANDS <span class="dms-callout-mark" data-field="hands">✓</span></span>' +
    '<span class="dms-callout-item">ACTIVE <span class="dms-callout-mark" data-field="active">✓</span></span>' +
    '</div>' +
    '<div class="dms-callout-leader"></div>' +
    '<div class="dms-callout-dot"></div>';

  if (container) container.appendChild(el);

  const leaderEl = el.querySelector('.dms-callout-leader');
  const markEls = {
    eyes: el.querySelector('[data-field="eyes"]'),
    hands: el.querySelector('[data-field="hands"]'),
    active: el.querySelector('[data-field="active"]'),
  };

  let lastKey = '';
  const redraw = (checks) => {
    const eyes = Boolean(checks && checks.eyes);
    const hands = Boolean(checks && checks.hands);
    const active = Boolean(checks && checks.active);
    const key = `${eyes ? 1 : 0}${hands ? 1 : 0}${active ? 1 : 0}`;
    if (key === lastKey) return;
    lastKey = key;
    const applyMark = (node, ok) => {
      if (!node) return;
      node.textContent = ok ? '✓' : '✕';
      node.dataset.ok = ok ? '1' : '0';
    };
    applyMark(markEls.eyes, eyes);
    applyMark(markEls.hands, hands);
    applyMark(markEls.active, active);
  };

  group.userData = {
    el,
    leaderEl,
    redraw,
    fadeAlpha: 0,
    setFade(alpha) {
      const a = clamp(alpha, 0, 1);
      this.fadeAlpha = a;
      group.visible = a > 0.02;
      if (!group.visible) el.hidden = true;
    },
  };
  return group;
}

/* -------------------------------------------------------------------------- */
/*  Night PMREM Environment (replaces RoomEnvironment)                        */
/* -------------------------------------------------------------------------- */

function createNightPMREMEnv(renderer) {
  const pmrem = new THREE.PMREMGenerator(renderer);
  pmrem.compileEquirectangularShader();

  const envScene = new THREE.Scene();

  const c = document.createElement('canvas');
  c.width = 64;
  c.height = 256;
  const ctx = c.getContext('2d');
  const g = ctx.createLinearGradient(0, 0, 0, 256);
  g.addColorStop(0.0, '#071122');
  g.addColorStop(0.32, '#10213d');
  g.addColorStop(0.47, '#263d5e');
  g.addColorStop(0.505, '#2b221e'); // faint warm horizon bounce
  g.addColorStop(0.53, '#0b1422');
  g.addColorStop(1.0, '#050911');
  ctx.fillStyle = g;
  ctx.fillRect(0, 0, 64, 256);
  const skyTex = new THREE.CanvasTexture(c);
  skyTex.colorSpace = THREE.SRGBColorSpace;
  envScene.add(
    new THREE.Mesh(
      new THREE.SphereGeometry(50, 20, 14),
      new THREE.MeshBasicMaterial({ map: skyTex, side: THREE.BackSide })
    )
  );

  const groundMesh = new THREE.Mesh(
    new THREE.CircleGeometry(48, 24),
    new THREE.MeshBasicMaterial({ color: 0x09111c })
  );
  groundMesh.rotation.x = -Math.PI / 2;
  groundMesh.position.y = -2.0;
  envScene.add(groundMesh);

  const moonTex = createRadialTexture(
    'rgba(225, 238, 255, 1.0)',
    'rgba(165, 198, 240, 0.42)',
    'rgba(80, 115, 170, 0.0)'
  );
  const moonSprite = new THREE.Sprite(
    new THREE.SpriteMaterial({
      map: moonTex,
      color: new THREE.Color(2.8, 3.0, 3.4),
      transparent: true,
      blending: THREE.AdditiveBlending,
    })
  );
  moonSprite.position.set(-14, 22, -26);
  moonSprite.scale.set(11, 11, 1);
  if (LOOK_V3) envScene.add(moonSprite);

  const lampTex = createRadialTexture(
    'rgba(255, 242, 218, 1.0)',
    'rgba(255, 216, 168, 0.55)',
    'rgba(255, 190, 128, 0.0)'
  );
  const lampMat = new THREE.SpriteMaterial({
    map: lampTex,
    color: new THREE.Color(5.0, 4.2, 3.2),
    transparent: true,
    blending: THREE.AdditiveBlending,
  });
  for (let i = -3; i <= 3; i++) {
    const z = i * 9.0;
    for (const sx of [-1, 1]) {
      const sp = new THREE.Sprite(lampMat);
      sp.position.set(sx * 9.0, 7.6, z);
      sp.scale.set(5.8, 5.8, 1);
      envScene.add(sp);
    }
  }

  const topStrip = new THREE.Mesh(
    new THREE.PlaneGeometry(14, 42),
    new THREE.MeshBasicMaterial({ color: new THREE.Color(0.52, 0.78, 1.15), side: THREE.DoubleSide })
  );
  topStrip.rotation.x = Math.PI / 2;
  topStrip.position.set(0, 17, 0);
  envScene.add(topStrip);

  const sideBandMat = new THREE.MeshBasicMaterial({
    color: new THREE.Color(0.38, 0.58, 0.84),
    side: THREE.DoubleSide,
  });
  for (const sx of [-1, 1]) {
    const band = new THREE.Mesh(new THREE.PlaneGeometry(38, 2.8), sideBandMat);
    band.rotation.y = sx * Math.PI * 0.5;
    band.position.set(sx * 16, 3.2, 0);
    envScene.add(band);
  }

  const envRT = pmrem.fromScene(envScene, 0.02);

  envScene.traverse((obj) => {
    if (obj.geometry) obj.geometry.dispose();
    if (obj.material) {
      if (obj.material.map) obj.material.map.dispose();
      obj.material.dispose();
    }
  });
  pmrem.dispose();
  return envRT;
}

/* -------------------------------------------------------------------------- */
/*  Section D: Dithered Analytical Sky Dome + ~600 Pinpoint Stars (No Snow!)  */
/* -------------------------------------------------------------------------- */

function createDitheredNightSkyGroup(renderer) {
  const skyGroup = new THREE.Group();
  skyGroup.name = 'night_sky_group';

  // 1. Pre-bake the wispy clouds, navy-to-deep-blue gradient, and faint warm city glow ONCE into a native
  //    hardware RGBA8 (UnsignedByteType) 1024x512 texture; compute crisp analytical moon + IGN dither live!
  const skyBakeRT = new THREE.WebGLRenderTarget(1024, 512, {
    type: THREE.UnsignedByteType,
    minFilter: THREE.LinearFilter,
    magFilter: THREE.LinearFilter,
    depthBuffer: false,
    stencilBuffer: false,
  });

  const moonDirVec = new THREE.Vector3(-0.24, 0.29, -0.925).normalize();

  const bakeMat = new THREE.ShaderMaterial({
    depthTest: false,
    depthWrite: false,
    uniforms: {
      uMoonDir: { value: moonDirVec },
      uCityDir: { value: new THREE.Vector3(0.08, 0.0, -0.996).normalize() },
    },
    vertexShader: /* glsl */ `
      varying vec2 vUv;
      void main() {
        vUv = uv;
        gl_Position = vec4(position.xy, 0.0, 1.0);
      }
    `,
    fragmentShader: /* glsl */ `
      uniform vec3 uMoonDir;
      uniform vec3 uCityDir;
      varying vec2 vUv;

      float hash21(vec2 p) {
        p = fract(p * vec2(123.34, 456.21));
        p += dot(p, p + 45.32);
        return fract(p.x * p.y);
      }

      float noise2D(vec2 p) {
        vec2 i = floor(p);
        vec2 f = fract(p);
        f = f * f * (3.0 - 2.0 * f);
        float a = hash21(i);
        float b = hash21(i + vec2(1.0, 0.0));
        float c = hash21(i + vec2(0.0, 1.0));
        float d = hash21(i + vec2(1.0, 1.0));
        return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
      }

      float fbm(vec2 p) {
        float v = 0.0;
        float amp = 0.52;
        for (int i = 0; i < 4; i++) {
          v += amp * noise2D(p);
          p = p * 2.06 + vec2(13.7, 7.3);
          amp *= 0.48;
        }
        return v;
      }

      void main() {
        float phi = vUv.x * 6.28318530718;
        float theta = (1.0 - vUv.y) * 3.14159265359;
        vec3 d = normalize(vec3(-cos(phi) * sin(theta), cos(theta), sin(phi) * sin(theta)));

        float h = clamp(d.y, -0.1, 1.0);
        float elev = max(0.0, d.y);

        vec3 zenithCol = vec3(0.005, 0.011, 0.028);
        vec3 midSkyCol = vec3(0.014, 0.032, 0.072);
        vec3 lowerCol  = vec3(0.032, 0.056, 0.102);

        vec3 col = mix(lowerCol, midSkyCol, smoothstep(0.0, 0.28, elev));
        col = mix(col, zenithCol, smoothstep(0.22, 0.85, elev));

        // Faint warm grey-orange distant city glow along forward horizon
        vec2 horizDir = normalize(vec2(d.x, d.z) + vec2(1e-5));
        vec2 cityH = normalize(uCityDir.xz);
        float cityAz = pow(max(0.0, dot(horizDir, cityH)), 3.2);
        float horizonBand = exp(-elev * 13.5);
        float lowBroadGlow = exp(-elev * 5.8);
        vec3 warmCityCol = vec3(0.16, 0.095, 0.062);
        col += warmCityCol * (horizonBand * (0.28 + 0.58 * cityAz) + lowBroadGlow * 0.14 * cityAz);

        // Full 4-octave wispy clouds baked ONCE at startup, lit from underneath by warm horizon glow!
        if (elev > 0.025) {
          vec2 cloudUv = d.xz / (elev + 0.22) * 1.15;
          vec2 wispUv = vec2(cloudUv.x * 0.72, cloudUv.y * 1.55) + vec2(4.2, -2.6);
          float c1 = fbm(wispUv);
          float c2 = fbm(wispUv * 2.1 + vec2(c1 * 1.3, -c1 * 0.8));
          float wisps = smoothstep(0.56, 0.84, c1 * 0.62 + c2 * 0.38);
          float cloudEnv = smoothstep(0.025, 0.12, elev) * (1.0 - smoothstep(0.36, 0.72, elev));
          float cloudAlpha = wisps * cloudEnv * 0.42;

          float underGlow = exp(-elev * 6.5) * (0.45 + 0.55 * cityAz);
          float moonScatter = pow(max(0.0, dot(d, uMoonDir)), 6.0);
          vec3 cloudDark = vec3(0.012, 0.022, 0.044);
          vec3 cloudWarmRim = vec3(0.17, 0.11, 0.082) * underGlow;
          vec3 cloudMoonRim = vec3(0.14, 0.18, 0.26) * moonScatter;
          vec3 cloudCol = cloudDark + cloudWarmRim + cloudMoonRim;
          col = mix(col, cloudCol, cloudAlpha);
        }

        // Bake soft atmospheric moon halo cleanly into the 1024x512 sky texture (zero exp() per frame!)
        float mDot = max(0.0, dot(d, uMoonDir));
        float mDist = sqrt(max(0.0, 2.0 - 2.0 * mDot));
        float haloInner = exp(-mDist * 28.0) * 0.28;
        float haloOuter = exp(-mDist * 7.2) * 0.055;
        col += vec3(0.36, 0.50, 0.72) * (haloInner + haloOuter);

        if (h < 0.0) {
          col = mix(col, vec3(0.006, 0.012, 0.022), smoothstep(0.0, -0.05, h));
        }

        // Encode linear sky cleanly into RGBA8 via sqrt-gamma (preserves dark night precision with zero banding!)
        gl_FragColor = vec4(sqrt(clamp(col, 0.0, 1.0)), 1.0);
      }
    `,
  });

  const bakeScene = new THREE.Scene();
  const bakeCam = new THREE.OrthographicCamera(-1, 1, 1, -1, 0, 1);
  const quadGeom = new THREE.PlaneGeometry(2, 2);
  bakeScene.add(new THREE.Mesh(quadGeom, bakeMat));
  const prevTarget = renderer.getRenderTarget();
  renderer.setRenderTarget(skyBakeRT);
  renderer.render(bakeScene, bakeCam);
  renderer.setRenderTarget(prevTarget);
  quadGeom.dispose();
  bakeMat.dispose();

  // Ultra-fast runtime sky dome shader: 1 RGBA8 tap + crisp analytical moon disk + live IGN dither (zero exp()!)
  const skyMat = new THREE.ShaderMaterial({
    side: THREE.BackSide,
    depthWrite: false,
    fog: false,
    toneMapped: true,
    uniforms: {
      uSkyTex: { value: skyBakeRT.texture },
      uMoonDir: { value: moonDirVec },
    },
    vertexShader: /* glsl */ `
      varying vec2 vUv;
      varying vec3 vDir;
      void main() {
        vUv = uv;
        vDir = normalize(position);
        gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0);
      }
    `,
    fragmentShader: /* glsl */ `
      uniform sampler2D uSkyTex;
      uniform vec3 uMoonDir;
      varying vec2 vUv;
      varying vec3 vDir;
      float ign(vec2 fragCoord) {
        return fract(52.9829189 * fract(dot(fragCoord, vec2(0.06711056, 0.00583715))));
      }
      void main() {
        vec3 enc = texture2D(uSkyTex, vUv).rgb;
        vec3 col = enc * enc;

        // Crisp analytical moon disk (zero texture pixelation, strictly SDR below bloom 1.0!)
        float mDot = dot(normalize(vDir), uMoonDir);
        float moonDisk = smoothstep(0.999912, 0.999938, mDot);
        col += vec3(0.72, 0.80, 0.92) * moonDisk * 0.86;

        float dither = (ign(gl_FragCoord.xy) - 0.5) * (1.5 / 255.0);
        gl_FragColor = vec4(max(vec3(0.0), col + vec3(dither)), 1.0);
      }
    `,
  });

  const dome = new THREE.Mesh(new THREE.SphereGeometry(410, 28, 16), skyMat);
  skyGroup.add(dome);

  // 2. ~600 crisp pinpoint stars (1.0 - 1.5 px, NO twinkle, fewer near horizon, strictly SDR so zero snow-dot bloom!)
  const starCount = 600;
  const starPos = new Float32Array(starCount * 3);
  const starCol = new Float32Array(starCount * 3);
  const starSize = new Float32Array(starCount);
  let seed = 827341;
  const rand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 4294967296;
  };

  const starRadius = 395.0;
  for (let i = 0; i < starCount; i++) {
    const az = rand() * Math.PI * 2;
    // Bias altitude away from horizon so fewer stars appear low near the horizon glow
    const sinAlt = 0.09 + Math.pow(rand(), 0.72) * 0.89;
    const cosAlt = Math.sqrt(Math.max(0, 1 - sinAlt * sinAlt));
    starPos[i * 3 + 0] = Math.cos(az) * cosAlt * starRadius;
    starPos[i * 3 + 1] = sinAlt * starRadius;
    starPos[i * 3 + 2] = Math.sin(az) * cosAlt * starRadius;

    // Fade dim near horizon, keep strictly SDR (0.16..0.72)
    const horizFade = smoothstep(0.09, 0.34, sinAlt);
    const mag = (0.18 + Math.pow(rand(), 2.2) * 0.56) * horizFade;
    const temp = rand();
    // Subtle realistic star colour temperatures (cool white / warm ivory / faint blue)
    const cr = temp > 0.72 ? 1.0 : temp < 0.25 ? 0.80 : 0.92;
    const cg = temp > 0.72 ? 0.93 : temp < 0.25 ? 0.88 : 0.96;
    const cb = temp > 0.72 ? 0.82 : 1.0;
    starCol[i * 3 + 0] = cr * mag;
    starCol[i * 3 + 1] = cg * mag;
    starCol[i * 3 + 2] = cb * mag;

    starSize[i] = 1.0 + rand() * 0.5; // strictly 1.0 - 1.5 px!
  }

  const starGeom = new THREE.BufferGeometry();
  starGeom.setAttribute('position', new THREE.BufferAttribute(starPos, 3));
  starGeom.setAttribute('color', new THREE.BufferAttribute(starCol, 3));
  starGeom.setAttribute('aSize', new THREE.BufferAttribute(starSize, 1));

  const starMat = new THREE.ShaderMaterial({
    transparent: true,
    depthWrite: false,
    fog: false,
    toneMapped: true,
    blending: THREE.AdditiveBlending,
    vertexShader: /* glsl */ `
      attribute float aSize;
      attribute vec3 color;
      varying vec3 vColor;
      void main() {
        vColor = color;
        gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0);
        gl_PointSize = aSize;
      }
    `,
    fragmentShader: /* glsl */ `
      varying vec3 vColor;
      void main() {
        vec2 c = gl_PointCoord - vec2(0.5);
        float r = length(c);
        if (r > 0.5) discard;
        float a = smoothstep(0.5, 0.12, r);
        gl_FragColor = vec4(vColor, a);
      }
    `,
  });

  const stars = new THREE.Points(starGeom, starMat);
  stars.frustumCulled = false;
  skyGroup.add(stars);

  return skyGroup;
}

/* -------------------------------------------------------------------------- */
/*  Section C: 4-Variant Forest Trees + Irregular Shrubs + Grass Tufts        */
/* -------------------------------------------------------------------------- */

function mergeGeometriesWithColors(parts) {
  let totalVerts = 0;
  for (const p of parts) {
    const g = p.geom.index ? p.geom.toNonIndexed() : p.geom;
    p._nonIdx = g;
    totalVerts += g.attributes.position.count;
  }

  const pos = new Float32Array(totalVerts * 3);
  const norm = new Float32Array(totalVerts * 3);
  const col = new Float32Array(totalVerts * 3);

  let offset = 0;
  for (const p of parts) {
    const g = p._nonIdx;
    const pa = g.attributes.position.array;
    const na = g.attributes.normal.array;
    const count = g.attributes.position.count;
    pos.set(pa, offset * 3);
    norm.set(na, offset * 3);

    const baseCol = p.color;
    const rimCol = p.rimColor || baseCol;
    for (let i = 0; i < count; i++) {
      const nx = na[i * 3];
      const ny = na[i * 3 + 1];
      // Bake soft moonlight sky-top shading + faint warm lamp-facing rim on +X local side (faces highway!)
      const skyShade = 0.58 + 0.42 * clamp(ny * 0.5 + 0.5, 0, 1);
      const rimFactor = clamp(nx * 0.72 + Math.max(0, ny) * 0.18, 0, 1);
      col[(offset + i) * 3] = lerp(baseCol.r * skyShade, rimCol.r, rimFactor);
      col[(offset + i) * 3 + 1] = lerp(baseCol.g * skyShade, rimCol.g, rimFactor);
      col[(offset + i) * 3 + 2] = lerp(baseCol.b * skyShade, rimCol.b, rimFactor);
    }
    offset += count;
    if (g !== p.geom) g.dispose();
    p.geom.dispose();
  }

  const merged = new THREE.BufferGeometry();
  merged.setAttribute('position', new THREE.BufferAttribute(pos, 3));
  merged.setAttribute('normal', new THREE.BufferAttribute(norm, 3));
  merged.setAttribute('color', new THREE.BufferAttribute(col, 3));
  return merged;
}

function createVegetationGeometries() {
  const coniferDark = new THREE.Color(0x0b1611);
  const coniferRim = new THREE.Color(0x2d291e);
  const pineBase = new THREE.Color(0x0e1913);
  const pineRim = new THREE.Color(0x302b1f);
  const broadBase = new THREE.Color(0x101c15);
  const broadRim = new THREE.Color(0x332d21);
  const trunkBase = new THREE.Color(0x0c0a09);
  const trunkRim = new THREE.Color(0x1f1a15);

  // Variant 0: Tall narrow Nordic spruce conifer (4 jagged tiers)
  const t0 = new THREE.CylinderGeometry(0.025, 0.048, 0.26, 5);
  t0.translate(0, 0.13, 0);
  const c0a = new THREE.ConeGeometry(0.24, 0.34, 6);
  c0a.translate(0, 0.36, 0);
  const c0b = new THREE.ConeGeometry(0.19, 0.32, 6);
  c0b.rotateY(0.5);
  c0b.translate(0, 0.56, 0);
  const c0c = new THREE.ConeGeometry(0.14, 0.28, 6);
  c0c.rotateY(1.0);
  c0c.translate(0, 0.74, 0);
  const c0d = new THREE.ConeGeometry(0.085, 0.22, 5);
  c0d.translate(0, 0.90, 0);
  const tree0 = mergeGeometriesWithColors([
    { geom: t0, color: trunkBase, rimColor: trunkRim },
    { geom: c0a, color: coniferDark, rimColor: coniferRim },
    { geom: c0b, color: coniferDark, rimColor: coniferRim },
    { geom: c0c, color: coniferDark, rimColor: coniferRim },
    { geom: c0d, color: coniferDark, rimColor: coniferRim },
  ]);

  // Variant 1: Broad asymmetric highland pine (2-tier spread boughs)
  const t1 = new THREE.CylinderGeometry(0.036, 0.062, 0.38, 5);
  t1.translate(0, 0.19, 0);
  const c1a = new THREE.ConeGeometry(0.32, 0.36, 7);
  c1a.translate(0.02, 0.48, -0.01);
  const c1b = new THREE.ConeGeometry(0.25, 0.34, 7);
  c1b.rotateY(0.42);
  c1b.translate(-0.02, 0.70, 0.01);
  const c1c = new THREE.ConeGeometry(0.15, 0.24, 6);
  c1c.translate(0.01, 0.89, 0);
  const tree1 = mergeGeometriesWithColors([
    { geom: t1, color: trunkBase, rimColor: trunkRim },
    { geom: c1a, color: pineBase, rimColor: pineRim },
    { geom: c1b, color: pineBase, rimColor: pineRim },
    { geom: c1c, color: pineBase, rimColor: pineRim },
  ]);

  // Variant 2: Multi-crown broadleaf oak/maple (asymmetric clustered canopy, lean low-poly geometry!)
  const t2 = new THREE.CylinderGeometry(0.042, 0.072, 0.44, 5);
  t2.translate(0, 0.22, 0);
  const b2a = new THREE.OctahedronGeometry(0.25, 0);
  b2a.scale(1.22, 0.88, 1.05);
  b2a.translate(-0.09, 0.62, 0.06);
  const b2b = new THREE.OctahedronGeometry(0.22, 0);
  b2b.scale(1.12, 0.92, 1.14);
  b2b.rotateY(0.6);
  b2b.translate(0.12, 0.68, -0.06);
  const b2c = new THREE.OctahedronGeometry(0.19, 0);
  b2c.scale(1.05, 0.85, 0.95);
  b2c.rotateY(1.2);
  b2c.translate(0.01, 0.84, 0.02);
  const tree2 = mergeGeometriesWithColors([
    { geom: t2, color: trunkBase, rimColor: trunkRim },
    { geom: b2a, color: broadBase, rimColor: broadRim },
    { geom: b2b, color: broadBase, rimColor: broadRim },
    { geom: b2c, color: broadBase, rimColor: broadRim },
  ]);

  // Variant 3: Tall slender broadleaf birch/poplar (stacked irregular vertical crowns)
  const t3 = new THREE.CylinderGeometry(0.026, 0.048, 0.52, 5);
  t3.translate(0, 0.26, 0);
  const b3a = new THREE.OctahedronGeometry(0.19, 0);
  b3a.scale(0.95, 1.35, 0.88);
  b3a.translate(0.04, 0.52, -0.03);
  const b3b = new THREE.OctahedronGeometry(0.17, 0);
  b3b.scale(0.88, 1.42, 0.96);
  b3b.rotateY(0.7);
  b3b.translate(-0.04, 0.72, 0.04);
  const b3c = new THREE.OctahedronGeometry(0.12, 0);
  b3c.scale(0.82, 1.35, 0.85);
  b3c.translate(0.01, 0.90, 0);
  const tree3 = mergeGeometriesWithColors([
    { geom: t3, color: trunkBase, rimColor: trunkRim },
    { geom: b3a, color: broadBase, rimColor: broadRim },
    { geom: b3b, color: broadBase, rimColor: broadRim },
    { geom: b3c, color: broadBase, rimColor: broadRim },
  ]);

  // Layer 2: Irregular multi-lobe woody shrub (organic gnarled bush clusters — NEVER spheres and NEVER sharp pyramids!)
  const shrubCol = new THREE.Color(0x0d1912);
  const shrubRim = new THREE.Color(0x282d1f);
  const s1 = new THREE.OctahedronGeometry(0.56, 0);
  s1.scale(1.32, 0.82, 0.96);
  s1.rotateY(0.4);
  s1.rotateZ(0.18);
  s1.translate(-0.34, 0.42, 0.14);
  const s2 = new THREE.OctahedronGeometry(0.62, 0);
  s2.scale(1.15, 0.92, 1.24);
  s2.rotateY(1.1);
  s2.rotateZ(-0.22);
  s2.translate(0.30, 0.48, -0.14);
  const s3 = new THREE.OctahedronGeometry(0.45, 0);
  s3.scale(1.25, 0.76, 0.88);
  s3.rotateX(-0.24);
  s3.translate(0.04, 0.36, 0.38);
  const s4 = new THREE.OctahedronGeometry(0.38, 0);
  s4.scale(0.95, 0.98, 1.18);
  s4.translate(-0.12, 0.58, -0.22);
  const shrubGeom = mergeGeometriesWithColors([
    { geom: s1, color: shrubCol, rimColor: shrubRim },
    { geom: s2, color: shrubCol, rimColor: shrubRim },
    { geom: s3, color: shrubCol, rimColor: shrubRim },
    { geom: s4, color: shrubCol, rimColor: shrubRim },
  ]);

  // Layer 1: Ultra-light solid 4-blade tapered grass tuft (4 triangles total -> 12x faster, zero alpha-test, warm tips!)
  const gPositions = new Float32Array([
    // Blade 1
    -0.16, 0.0, 0.02, -0.05, 0.0, 0.04, -0.14, 0.56, 0.06,
    // Blade 2
    0.04, 0.0, -0.04, 0.16, 0.0, -0.02, 0.15, 0.62, -0.08,
    // Blade 3
    -0.05, 0.0, 0.08, 0.06, 0.0, 0.10, 0.02, 0.48, 0.16,
    // Blade 4
    -0.04, 0.0, -0.12, 0.05, 0.0, -0.08, -0.03, 0.44, -0.15,
  ]);
  const gColors = new Float32Array([
    0.014, 0.026, 0.019, 0.014, 0.026, 0.019, 0.056, 0.068, 0.048,
    0.014, 0.026, 0.019, 0.014, 0.026, 0.019, 0.062, 0.072, 0.050,
    0.014, 0.026, 0.019, 0.014, 0.026, 0.019, 0.050, 0.062, 0.044,
    0.014, 0.026, 0.019, 0.014, 0.026, 0.019, 0.048, 0.058, 0.042,
  ]);
  const grassTuftGeom = new THREE.BufferGeometry();
  grassTuftGeom.setAttribute('position', new THREE.BufferAttribute(gPositions, 3));
  grassTuftGeom.setAttribute('color', new THREE.BufferAttribute(gColors, 3));
  grassTuftGeom.computeVertexNormals();

  return { trees: [tree0, tree1, tree2, tree3], shrubGeom, grassTuftGeom };
}

/**
 * Far layered distant hill silhouettes (tracks viewer Z so horizon silhouettes never recede).
 */
function createDistantHillsGroup() {
  const group = new THREE.Group();
  group.name = 'distant_hills';

  const layers = [
    { radius: 195, baseH: 13, amp1: 10, amp2: 5.5, freq1: 5, freq2: 11, phase: 0.4, color: 0x060f17 },
    { radius: 255, baseH: 21, amp1: 15, amp2: 8.5, freq1: 4, freq2: 9, phase: 1.7, color: 0x071322 },
    { radius: 325, baseH: 30, amp1: 20, amp2: 11, freq1: 3, freq2: 7, phase: 3.1, color: 0x09172a },
  ];

  for (const cfg of layers) {
    const segs = 96;
    const positions = new Float32Array((segs + 1) * 2 * 3);
    const indices = [];
    for (let i = 0; i <= segs; i++) {
      const ang = (i / segs) * Math.PI * 2;
      const x = Math.cos(ang) * cfg.radius;
      const z = Math.sin(ang) * cfg.radius;
      // Dip slightly along forward highway axis (-Z) so distant warm glow peeks over the valley
      const h =
        (cfg.baseH +
          Math.sin(ang * cfg.freq1 + cfg.phase) * cfg.amp1 +
          Math.cos(ang * cfg.freq2 - cfg.phase * 1.4) * cfg.amp2) *
        (1.0 - 0.56 * Math.pow(Math.max(0, -Math.sin(ang)), 6));

      positions[i * 6 + 0] = x;
      positions[i * 6 + 1] = -3.0;
      positions[i * 6 + 2] = z;
      positions[i * 6 + 3] = x;
      positions[i * 6 + 4] = Math.max(3.5, h);
      positions[i * 6 + 5] = z;

      if (i < segs) {
        const a = i * 2;
        indices.push(a, a + 2, a + 1, a + 1, a + 2, a + 3);
      }
    }
    const geom = new THREE.BufferGeometry();
    geom.setAttribute('position', new THREE.BufferAttribute(positions, 3));
    geom.setIndex(indices);
    geom.computeVertexNormals();

    group.add(
      new THREE.Mesh(
        geom,
        new THREE.MeshBasicMaterial({
          color: cfg.color,
          side: THREE.DoubleSide,
          fog: true,
          toneMapped: true,
        })
      )
    );
  }
  return group;
}

/* -------------------------------------------------------------------------- */
/*  Section C: Overhead Highway Truss Gantries (Generic Text, Strictly SDR)   */
/* -------------------------------------------------------------------------- */

function createHighwaySignTexture(mainText, subText, rightArrow = false) {
  const w = 512;
  const h = 192;
  const canvas = document.createElement('canvas');
  canvas.width = w;
  canvas.height = h;
  const ctx = canvas.getContext('2d');

  // Authentic dark night highway green-slate reflective board (strictly SDR -> zero bloom!)
  ctx.fillStyle = '#0d2e24';
  ctx.fillRect(0, 0, w, h);

  // Subtle metallic highway sign border
  drawRoundedRectPath(ctx, 10, 10, w - 20, h - 20, 12);
  ctx.lineWidth = 6;
  ctx.strokeStyle = '#b4c4d0';
  ctx.stroke();

  ctx.fillStyle = '#cedae4';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.font = '700 56px -apple-system, BlinkMacSystemFont, "Inter", "Segoe UI", sans-serif';
  ctx.fillText(mainText, w * 0.5, subText ? h * 0.42 : h * 0.50);

  if (subText) {
    ctx.font = '600 28px ui-monospace, "JetBrains Mono", Menlo, monospace';
    ctx.fillStyle = '#a2b6c4';
    ctx.fillText(subText, w * 0.5, h * 0.74);
  }

  if (rightArrow) {
    ctx.strokeStyle = '#cedae4';
    ctx.lineWidth = 7;
    ctx.lineCap = 'round';
    ctx.lineJoin = 'round';
    ctx.beginPath();
    ctx.moveTo(w - 72, h * 0.5);
    ctx.lineTo(w - 36, h * 0.5);
    ctx.lineTo(w - 50, h * 0.36);
    ctx.moveTo(w - 36, h * 0.5);
    ctx.lineTo(w - 50, h * 0.64);
    ctx.stroke();
  }

  const tex = new THREE.CanvasTexture(canvas);
  tex.colorSpace = THREE.SRGBColorSpace;
  tex.needsUpdate = true;
  return tex;
}

function buildOverheadGantry(leftLegX, rightLegX, mainText, subText, rightArrow, steelMat) {
  const g = new THREE.Group();
  const spanW = rightLegX - leftLegX;
  const centerX = (leftLegX + rightLegX) * 0.5;
  const beamY = 6.4;
  const postH = 7.4;

  // Merge ALL gantry portal legs, truss chords, and struts into ONE single mesh (1 draw call per gantry!)
  const white = new THREE.Color(0xffffff);
  const steelParts = [];
  for (const lx of [leftLegX, rightLegX]) {
    for (const dz of [-0.32, 0.32]) {
      const col = new THREE.CylinderGeometry(0.14, 0.17, postH, 6);
      col.translate(lx, postH * 0.5 - 0.5, dz);
      steelParts.push({ geom: col, color: white });
    }
  }
  for (const cy of [beamY - 0.38, beamY + 0.38]) {
    for (const cz of [-0.30, 0.30]) {
      const chord = new THREE.BoxGeometry(spanW + 0.5, 0.13, 0.13);
      chord.translate(centerX, cy, cz);
      steelParts.push({ geom: chord, color: white });
    }
  }
  const strutCount = Math.floor(spanW / 2.2);
  for (let i = 1; i < strutCount; i++) {
    const sx = lerp(leftLegX, rightLegX, i / strutCount);
    const strut = new THREE.BoxGeometry(0.08, 0.78, 0.08);
    strut.translate(sx, beamY, 0);
    steelParts.push({ geom: strut, color: white });
  }
  g.add(new THREE.Mesh(mergeGeometriesWithColors(steelParts), steelMat));

  // Main highway sign board (faces +Z toward oncoming ego traffic, SDR reflective finish!)
  const boardW = 4.6;
  const boardH = 1.65;
  const signTex = createHighwaySignTexture(mainText, subText, rightArrow);
  const signFrontMat = new THREE.MeshStandardMaterial({
    map: signTex,
    emissiveMap: signTex,
    emissive: new THREE.Color(0x4b626c),
    emissiveIntensity: 0.42, // gently readable in headlights/night, strictly below 1.0 bloom threshold!
    roughness: 0.42,
    metalness: 0.12,
  });
  const signBackMat = steelMat;
  const boardMats = [signBackMat, signBackMat, signBackMat, signBackMat, signFrontMat, signBackMat];
  const board = new THREE.Mesh(new THREE.BoxGeometry(boardW, boardH, 0.08), boardMats);
  board.position.set(centerX + 0.4, beamY + 0.12, 0.38);
  g.add(board);

  return g;
}

/* -------------------------------------------------------------------------- */
/*  Rolling Seamless 200 m Terrain Geometry Builder                           */
/* -------------------------------------------------------------------------- */

function buildChunkTerrainGeometry(sideSign, innerEdgeX, widthM, segX, segZ) {
  const geom = new THREE.BufferGeometry();
  const cols = segX + 1;
  const rows = segZ + 1;
  const vertCount = cols * rows;
  const positions = new Float32Array(vertCount * 3);
  const uvs = new Float32Array(vertCount * 2);
  const colors = new Float32Array(vertCount * 3);
  const indices = [];

  // Dark green-grey grass base, subtle warm lamp-lit tips close to the road (0..18 m)
  const nearCol = new THREE.Color(0x3a4c3e);
  const warmRoadCol = new THREE.Color(0x585c46);
  const farCol = new THREE.Color(0x1e2c23);

  let vi = 0;
  for (let iz = 0; iz <= segZ; iz++) {
    const vz = iz / segZ;
    const zLocal = -vz * CHUNK_LEN_M;
    for (let ix = 0; ix <= segX; ix++) {
      const ux = ix / segX;
      // Non-linear spacing gives extra detail along the embankment & verge (0..22 m)
      const dist = Math.pow(ux, 1.35) * widthM;
      const x = innerEdgeX + sideSign * dist;
      const y = evalTerrainY(sideSign, dist, zLocal);

      positions[vi * 3 + 0] = x;
      positions[vi * 3 + 1] = y;
      positions[vi * 3 + 2] = zLocal;
      uvs[vi * 2 + 0] = dist / 14.0;
      uvs[vi * 2 + 1] = vz * 14.0;

      // Subtle warm tip sheen near the highway lamps (0..15 m), darker woodland floor farther out
      const nearWarm = (1.0 - smoothstep(0.0, 16.0, dist)) * (sideSign > 0 ? 0.65 : 0.35);
      const farBlend = smoothstep(12.0, 65.0, dist);
      const r = lerp(lerp(nearCol.r, warmRoadCol.r, nearWarm), farCol.r, farBlend);
      const g = lerp(lerp(nearCol.g, warmRoadCol.g, nearWarm), farCol.g, farBlend);
      const b = lerp(lerp(nearCol.b, warmRoadCol.b, nearWarm), farCol.b, farBlend);
      colors[vi * 3 + 0] = r;
      colors[vi * 3 + 1] = g;
      colors[vi * 3 + 2] = b;
      vi++;
    }
  }

  for (let iz = 0; iz < segZ; iz++) {
    for (let ix = 0; ix < segX; ix++) {
      const a = iz * cols + ix;
      const b = a + 1;
      const c = a + cols;
      const d = c + 1;
      if (sideSign > 0) {
        indices.push(a, b, c, b, d, c);
      } else {
        indices.push(a, c, b, b, c, d);
      }
    }
  }

  geom.setAttribute('position', new THREE.BufferAttribute(positions, 3));
  geom.setAttribute('uv', new THREE.BufferAttribute(uvs, 2));
  geom.setAttribute('color', new THREE.BufferAttribute(colors, 3));
  geom.setIndex(indices);
  geom.computeVertexNormals();
  return geom;
}

/* -------------------------------------------------------------------------- */
/*  Main Three.js Scene (Visual Pass 3 — One World, Static Chunks)            */
/* -------------------------------------------------------------------------- */

export class MindwireScene {
  constructor(container) {
    this.container = container;
    this.qualityTier = parseQualityTier(window.location.search);
    const params = new URLSearchParams(window.location.search);
    this.debugNormals = params.get('debug') === 'normals';

    this.renderer = new THREE.WebGLRenderer({
      antialias: false,
      powerPreference: 'high-performance',
    });
    this.renderer.shadowMap.enabled = false;
    container.appendChild(this.renderer.domElement);

    this.maxAniso = Math.min(16, this.renderer.capabilities.getMaxAnisotropy());

    // Deep navy FogExp2 (~70% fogged at 80 m)
    this.scene = new THREE.Scene();
    this.lookV3 = LOOK_V3;
    this.scene.background = new THREE.Color(LOOK_V3 ? 0x060d1a : PV.navy);
    this.scene.fog = new THREE.FogExp2(LOOK_V3 ? 0x060d1a : PV.fog, 0.0128);

    // Perception View: smooth dithered navy sky, a few hundred 1 px stars, no moon (?look=v3 keeps the old sky)
    this.skyGroup = LOOK_V3 ? createDitheredNightSkyGroup(this.renderer) : createPerceptionSky(280);
    this.scene.add(this.skyGroup);

    this.distantHills = createDistantHillsGroup();
    this.distantHills.visible = LOOK_V3;
    this.scene.add(this.distantHills);

    // LiDAR-style point cloud material (shared by all chunks; static in world space)
    this.pointCloudMat = null;
    this._pointsPerChunk = 0;

    // Night PMREM environment (replaces RoomEnvironment)
    this.envRT = createNightPMREMEnv(this.renderer);
    this.scene.environment = this.envRT.texture;
    this.scene.environmentIntensity = 1.0;

    // Cameras (FOV 52° — cleanly inside 50–55° so highway never looks pinched!)
    const w = container.clientWidth || window.innerWidth;
    const h = Math.max(1, container.clientHeight || window.innerHeight);
    this._viewW = w;
    this._viewH = h;
    const aspect = w / h;
    this.camera = new THREE.PerspectiveCamera(52, aspect, 0.2, 480);
    this.twinCamera = new THREE.PerspectiveCamera(52, aspect * 0.5, 0.2, 480);
    this.cameraOffset = new THREE.Vector3(-1.15, 3.05, 8.4);
    this.cameraLookOffset = new THREE.Vector3(1.25, 0.92, -22.0);
    this.cameraPos = new THREE.Vector3(-4.5, 3.05, 8.4);
    this.cameraLook = new THREE.Vector3(-2.0, 0.92, -22.0);
    this.cameraInitialized = false;
    this.cameraOverride = null;
    this.splitMode = false;
    this.camera.position.copy(this.cameraPos);
    this.camera.lookAt(this.cameraLook);

    // Floating-origin & true world motion state (Section A)
    this.originS_m = 0.0;
    this.egoS_m = 0.0;
    this._egoSInitialized = false;
    this._integratedS_m = 0.0;
    this._onOriginShift = null;

    // Built-in 10 s motion-rate proof tracker (Section A: dashes & lamps crossing camera Z)
    this._motion = {
      active: false,
      done: false,
      elapsedSec: 0,
      speedDistM: 0,
      prevCamZ: null,
      dashCrossings: 0,
      firstDashT: null,
      lastDashT: null,
      lampCrossings: 0,
      firstLampT: null,
      lastLampT: null,
      logged: false,
      summary: null,
    };

    // Post-processing pipeline (ACESFilmic @ 0.85, Bloom thresh 1.0 / strength 0.45 / radius 0.35, Vignette, SMAA, Output)
    this.post = new PostPipeline(this.renderer, this.scene, this.camera, w, h, this.qualityTier);
    this.composer = this.post.composer;
    this.bloomPass = this.post.bloomPass;
    if (!LOOK_V3) {
      const pxr = Math.min(window.devicePixelRatio || 1, this.post.config.maxDpr || 1);
      this.pointCloudMat = createPointCloudMaterial(pxr);
      const total = this.qualityTier === 'high' ? 250000 : this.qualityTier === 'low' ? 60000 : 120000;
      this._pointsPerChunk = Math.floor(total / CHUNK_COUNT);
      this.farHills = createPointCloudHills(this.pointCloudMat, this.qualityTier === 'low' ? 4000 : 9000);
      this.scene.add(this.farHills);
    }

    // Low-res CubeCamera at ego (every 10 frames at q=med, every 3 at q=high)
    const qCfg = this.post.config;
    this.cubeInterval = qCfg.cubeInterval || 0;
    this._cubeFrame = 0;
    this.cubeRT = null;
    this.cubeCamera = null;
    if (qCfg.cubeSize > 0) {
      this.cubeRT = new THREE.WebGLCubeRenderTarget(qCfg.cubeSize, {
        generateMipmaps: true,
        minFilter: THREE.LinearMipmapLinearFilter,
        type: this.qualityTier === 'high' ? THREE.HalfFloatType : THREE.UnsignedByteType,
      });
      this.cubeCamera = new THREE.CubeCamera(0.45, 220, this.cubeRT);
      this.scene.add(this.cubeCamera);
    }

    // Strict 8-Light Rig (1 Hemi + 1 Moon + 4 recycled nearest Streetlamps + 1 Ego Headlight + 1 Target Headlight = 8!)
    const hemi = new THREE.HemisphereLight(0x1b2a44, 0x07090d, LOOK_V3 ? 0.35 : 0.38);
    this.scene.add(hemi);

    const moonDir = new THREE.DirectionalLight(0x8fa8d8, 0.25);
    moonDir.position.set(-32, 62, -75);
    this.scene.add(moonDir);

    // 4 recycled warm LED SpotLights (#ffe2bd, angle 1.0, penumbra 0.8, decay 2, distance 30, no shadows)
    this.lampSpotLights = [];
    for (let i = 0; i < 4; i++) {
      const spot = new THREE.SpotLight(0xffe2bd, 118, 34, 1.0, 0.8, 2);
      spot.castShadow = false;
      const target = new THREE.Object3D();
      this.scene.add(target);
      spot.target = target;
      this.scene.add(spot);
      this.lampSpotLights.push({ spot, target });
    }

    // 1 recycled nearest target/truck headlight SpotLight
    this.targetHeadSpot = new THREE.SpotLight(0xf2f7ff, 36, 60, 0.45, 0.6, 2);
    this.targetHeadSpot.castShadow = false;
    this.targetHeadSpotTarget = new THREE.Object3D();
    this.scene.add(this.targetHeadSpotTarget);
    this.targetHeadSpot.target = this.targetHeadSpotTarget;
    this.targetHeadSpot.visible = false;
    this.scene.add(this.targetHeadSpot);

    // Shared procedural textures (built once!)
    this.markingTex = createMarkingPaintTexture(this.maxAniso);
    this.concreteTex = createConcreteTexture(this.maxAniso);
    this.grassTex = createTerrainGrassTexture(this.maxAniso);
    this.grassTuftTex = createGrassTuftTexture();
    this.poolTex = createRadialTexture(
      'rgba(255, 226, 188, 0.30)',
      'rgba(218, 200, 174, 0.11)',
      'rgba(140, 150, 168, 0.0)'
    );
    this.wetLampStreakTex = createWetStreakTexture(
      'rgba(255, 226, 188, 0.44)',
      'rgba(218, 206, 192, 0.16)',
      'rgba(120, 145, 178, 0.0)'
    );

    this.vegGeoms = createVegetationGeometries();

    // Static chunked world container
    this.roadConfigKey = '';
    this.roadConfig = { nLanes: 2, laneW: 3.75, shoulderW: 3.0 };
    this.worldGroup = new THREE.Group();
    this.worldGroup.name = 'static_chunked_world';
    this.scene.add(this.worldGroup);

    this.chunks = [];
    this.gantries = [];
    this.asphaltTex = null;
    this.worldSharedMats = [];
    this.worldSharedGeoms = [];

    // Initial road build (rebuilt automatically if telemetry reports different laneW / shoulderW / nLanes)
    this._buildChunkedWorld(2, 3.5, 3.0);

    // Vehicle containers
    this.egoGroup = new THREE.Group();
    this.egoGroup.name = 'ego_vehicle';
    this.scene.add(this.egoGroup);

    this.twinGroup = new THREE.Group();
    this.twinGroup.name = 'twin_vehicle';
    this.scene.add(this.twinGroup);

    this.targetsGroup = new THREE.Group();
    this.targetsGroup.name = 'traffic_targets';
    this.scene.add(this.targetsGroup);

    // ADAS overlays (positioned in world space around egoZ!)
    this.overlayGroup = new THREE.Group();
    this.overlayGroup.name = 'adas_overlays';
    this.scene.add(this.overlayGroup);
    this._overlayHooks = [];
    this._animTime = 0;
    this._lastPhase = 'NORMAL';
    this._lcTargetX = null;
    this._pathCurveBlend = 0;
    this._blockedActive = false;
    this._plannedPathActive = false;
    this._initOverlays();
    this.pvfx = LOOK_V3
      ? null
      : new PerceptionFx(this, { createDynamicRibbonGeometry, updateDynamicRibbonGeometry });

    this._cornerV = new THREE.Vector3();
    this._tmpProjA = new THREE.Vector3();
    this._tmpProjB = new THREE.Vector3();
    this._tmpWorldPos = new THREE.Vector3();
    this._tmpDummy = new THREE.Object3D();

    // Vehicle asset manager (cars approved — zero changes to vehicle models or paint/glass materials!)
    this.vehicleAssets = new VehicleAssetManager();
    this.models = {
      egoLoaded: false,
      truckLoaded: false,
      egoMesh: null,
      twinMesh: null,
      sedanSize: new THREE.Vector3(1.98, 1.45, EGO_TARGET_LENGTH_M),
      truckSize: new THREE.Vector3(2.55, 3.88, TRUCK_TARGET_LENGTH_M),
    };
    this.targetEntries = new Map();
    this.latestState = null;

    this._loadModels();

    this._onResize = this._handleResize.bind(this);
    window.addEventListener('resize', this._onResize);
  }

  registerOverlayHook(fn) {
    this._overlayHooks.push(fn);
  }

  setOriginShiftCallback(fn) {
    this._onOriginShift = typeof fn === 'function' ? fn : null;
  }

  getEgoWorldZ() {
    return this.egoGroup.position.z;
  }

  getMotionMetrics() {
    return this._motion.summary;
  }

  /**
   * True world-space coordinate conversion (floating-origin offset applied uniformly to EVERY entity!).
   */
  worldFromTelemetry(s_mm, d_mm, ego_s_mm = 0, kappa = 0) {
    const s_m = s_mm * 0.001;
    const z = -(s_m - this.originS_m);
    const ds = (s_mm - ego_s_mm) * 0.001;
    const curveDx = kappa !== 0 ? -0.5 * kappa * ds * ds : 0;
    const x = -d_mm * 0.001 + curveDx;
    return { x, z, curveYaw: kappa * ds };
  }

  _loadModels() {
    this.vehicleAssets.loadAll({
      onEgoReady: (assets) => {
        this.models.sedanSize.copy(assets.sedanSize);
        const egoMesh = assets.createEgo();
        if (egoMesh) {
          this.models.egoMesh = egoMesh;
          if (this.cubeRT && egoMesh.userData.setEnvMap) {
            egoMesh.userData.setEnvMap(this.cubeRT.texture);
          } else if (this.envRT && egoMesh.userData.setEnvMap) {
            egoMesh.userData.setEnvMap(this.envRT.texture);
          }
          if (this.debugNormals && egoMesh.userData.setDebugNormals) {
            egoMesh.userData.setDebugNormals(true);
          }
          this.egoGroup.add(egoMesh);
          this._cubeFrame = 0;
        }

        const twinMesh = assets.createTwin(egoMesh);
        if (twinMesh) {
          this.models.twinMesh = twinMesh;
          this.twinGroup.add(twinMesh);
        }

        this.models.egoLoaded = true;
        if (this.latestState) {
          this._syncVehicles(this.latestState, 1 / 60);
          this._syncTargets(this.latestState, 1 / 60);
          this._updateOverlays(this.latestState, 1 / 60);
        }
      },
      onTruckReady: (assets) => {
        this.models.truckSize.copy(assets.truckSize);
        this.models.truckLoaded = true;
        if (this.latestState) {
          this._syncTargets(this.latestState, 1 / 60);
        }
      },
    });
  }

  _clearWorldGroup() {
    while (this.worldGroup.children.length > 0) {
      this.worldGroup.remove(this.worldGroup.children[0]);
    }
    for (const g of this.worldSharedGeoms) g.dispose();
    for (const m of this.worldSharedMats) m.dispose();
    if (this.asphaltTex) {
      this.asphaltTex.map.dispose();
      this.asphaltTex.roughnessMap.dispose();
      this.asphaltTex.normalMap.dispose();
      this.asphaltTex = null;
    }
    this.worldSharedGeoms = [];
    this.worldSharedMats = [];
    this.chunks = [];
    this.gantries = [];
  }

  /**
   * Build 4 recyclable 200 m static world chunks + 3 overhead highway truss gantries.
   * ZERO per-frame scroll/matrix rebuilds — chunks sit completely static in world space!
   */
  _buildChunkedWorld(nLanes, laneW, shoulderW) {
    const key = `${nLanes}:${laneW.toFixed(3)}:${shoulderW.toFixed(3)}`;
    if (key === this.roadConfigKey) return;
    this.roadConfigKey = key;
    this.roadConfig = { nLanes, laneW, shoulderW };

    this._clearWorldGroup();

    // Section B exact road geometry:
    //   - Telemetry lanes (fallback 3.75 m) & shoulder (fallback 3.0 m)
    //   - +1.0 m left inner shoulder before median barrier
    //   - +0.5 m paved strip outside right shoulder edge
    const leftTravelEdge = -(nLanes - 0.5) * laneW;
    const rightTravelEdge = 0.5 * laneW;
    const rightShoulderEdge = rightTravelEdge + shoulderW;
    const asphaltMinX = leftTravelEdge - 1.0;        // 1.0 m left inner shoulder
    const asphaltMaxX = rightShoulderEdge + 0.5;     // 0.5 m paved outer strip
    const asphaltW = asphaltMaxX - asphaltMinX;
    const asphaltCenterX = (asphaltMinX + asphaltMaxX) * 0.5;
    const barrierCenterX = asphaltMinX - 0.36;
    const railX = rightShoulderEdge + 0.50;          // guardrail at shoulder outer edge
    const leftTerrainEdgeX = barrierCenterX - 0.36;
    const rightTerrainEdgeX = railX + 0.06;

    const dividerXs = [];
    for (let k = 0; k < nLanes - 1; k++) {
      dividerXs.push(-(k + 0.5) * laneW);
    }

    this.roadLayout = {
      nLanes,
      laneW,
      shoulderW,
      leftTravelEdge,
      rightTravelEdge,
      rightShoulderEdge,
      asphaltMinX,
      asphaltMaxX,
      asphaltW,
      asphaltCenterX,
      barrierCenterX,
      railX,
      dividerXs,
    };

    // Build tailored 2048x2048 asphalt texture matching exact lane/track/shoulder/rumble positions
    this.asphaltTex = createAsphaltTextures2048(this.maxAniso, this.roadLayout);

    // Shared materials (created once, shared across all 4 chunks!)
    const roadMat = new THREE.MeshStandardMaterial({
      map: this.asphaltTex.map,
      roughnessMap: this.asphaltTex.roughnessMap,
      normalMap: this.asphaltTex.normalMap,
      normalScale: new THREE.Vector2(0.22, 0.22),
      roughness: 1.0,
      metalness: 0.08,
      envMapIntensity: 0.92,
    });

    const markingMat = new THREE.MeshLambertMaterial({
      map: this.markingTex,
      color: new THREE.Color(0xd2dde8),
      emissive: new THREE.Color(0x18212c),
      emissiveIntensity: 0.20,
    });

    const studHousingMat = new THREE.MeshStandardMaterial({
      color: new THREE.Color(0x1a222c),
      metalness: 0.72,
      roughness: 0.36,
    });
    const whiteLensMat = new THREE.MeshBasicMaterial({
      color: new THREE.Color(0xdbe6f4),
      toneMapped: true,
      fog: true,
    });
    const amberLensMat = new THREE.MeshBasicMaterial({
      color: new THREE.Color(0xf2a222),
      toneMapped: true,
      fog: true,
    });
    // Never render studs/reflectors within 6 m of the camera (no giant blobs in low/crane shots)
    for (const m of [studHousingMat, whiteLensMat, amberLensMat]) {
      m.onBeforeCompile = (shader) => {
        shader.vertexShader = shader.vertexShader.replace(
          '#include <project_vertex>',
          '#include <project_vertex>\n  if (length(mvPosition.xyz) < 6.0) gl_Position = vec4(0.0, 0.0, 2.0, 1.0);'
        );
      };
      m.customProgramCacheKey = () => 'mw_near_cull_6m';
    }

    const barrierMat = new THREE.MeshLambertMaterial({
      map: this.concreteTex,
      color: new THREE.Color(0x6d7886),
    });

    const railMat = new THREE.MeshStandardMaterial({
      color: new THREE.Color(0x98a8ba),
      metalness: 0.86,
      roughness: 0.26,
      envMapIntensity: 0.80,
    });

    const postMat = new THREE.MeshLambertMaterial({
      color: new THREE.Color(0x525e6d),
    });

    const poleMat = new THREE.MeshLambertMaterial({
      color: new THREE.Color(0x2d3744),
    });

    // Warm LED lamp head (#ffe2bd, emissive 3.6 -> crisp selective bloom above threshold 1.0!)
    const bulbMat = new THREE.MeshStandardMaterial({
      color: new THREE.Color(0xfff1dc),
      emissive: new THREE.Color(0xffe2bd),
      emissiveIntensity: LOOK_V3 ? 3.6 : 1.25,
      roughness: 0.1,
    });

    const cubeReflMat = new THREE.MeshBasicMaterial({
      color: new THREE.Color(7.2, 6.2, 4.7),
      side: THREE.DoubleSide,
      fog: false,
    });

    // Pre-lit vertex-colored foliage & grass tufts (skips 8-light fragment loop on 25–90 m trees & shrubs, fades cleanly into FogExp2!)
    const terrainMat = LOOK_V3
      ? new THREE.MeshLambertMaterial({
          map: this.grassTex,
          vertexColors: true,
        })
      : new THREE.MeshBasicMaterial({
          // Perception View: near-black navy ground under the point cloud (unlit: lamp pools stay on the road)
          color: new THREE.Color(0x070d18),
          polygonOffset: true,
          polygonOffsetFactor: 3,
          polygonOffsetUnits: 3,
        });

    const grassTuftMat = new THREE.MeshBasicMaterial({
      vertexColors: true,
      side: THREE.DoubleSide,
      fog: true,
    });

    const foliageMat = new THREE.MeshBasicMaterial({
      vertexColors: true,
      fog: true,
    });

    const markerPostMat = new THREE.MeshLambertMaterial({
      color: new THREE.Color(0xc4ced8),
    });

    const gantrySteelMat = new THREE.MeshStandardMaterial({
      color: new THREE.Color(0x4b5868),
      metalness: 0.78,
      roughness: 0.34,
      envMapIntensity: 0.55,
    });

    this.worldSharedMats.push(
      roadMat,
      markingMat,
      studHousingMat,
      whiteLensMat,
      amberLensMat,
      barrierMat,
      railMat,
      postMat,
      poleMat,
      bulbMat,
      cubeReflMat,
      terrainMat,
      grassTuftMat,
      foliageMat,
      markerPostMat,
      gantrySteelMat
    );

    // Shared static 200 m chunk geometries (built ONCE, instanced across all 4 chunks!)
    const roadGeom = new THREE.PlaneGeometry(asphaltW, CHUNK_LEN_M, 1, 16);
    roadGeom.rotateX(-Math.PI / 2);
    roadGeom.translate(asphaltCenterX, 0, -CHUNK_LEN_M * 0.5);

    // Crisp 0.20 m wide edge lines (Section B!)
    const edgeLineGeom = new THREE.PlaneGeometry(0.20, CHUNK_LEN_M, 1, 4);
    edgeLineGeom.rotateX(-Math.PI / 2);

    const dashGeom = new THREE.PlaneGeometry(0.15, DASH_LEN_M);
    dashGeom.rotateX(-Math.PI / 2);

    // Studs & reflectors: max 0.12 m in any dimension
    const studHousingGeom = new THREE.BoxGeometry(0.12, 0.022, 0.12);
    const studLensGeom = new THREE.BoxGeometry(0.10, 0.016, 0.03);

    // Low concrete Jersey barrier (0.86 m tall, static 200 m extrusion)
    const jerseyShape = new THREE.Shape();
    jerseyShape.moveTo(-0.34, 0.0);
    jerseyShape.lineTo(0.34, 0.0);
    jerseyShape.lineTo(0.34, 0.13);
    jerseyShape.lineTo(0.18, 0.34);
    jerseyShape.lineTo(0.12, 0.82);
    jerseyShape.lineTo(0.08, 0.88);
    jerseyShape.lineTo(-0.08, 0.88);
    jerseyShape.lineTo(-0.12, 0.82);
    jerseyShape.lineTo(-0.18, 0.34);
    jerseyShape.lineTo(-0.34, 0.13);
    jerseyShape.closePath();
    const barrierGeom = new THREE.ExtrudeGeometry(jerseyShape, {
      depth: CHUNK_LEN_M,
      bevelEnabled: false,
      steps: 8,
    });
    barrierGeom.translate(barrierCenterX, 0, -CHUNK_LEN_M);

    // Galvanized W-beam guardrail at shoulder's outer edge
    const wBeamShape = new THREE.Shape();
    wBeamShape.moveTo(0.045, 0.50);
    wBeamShape.lineTo(0.045, 0.82);
    wBeamShape.lineTo(0.015, 0.82);
    wBeamShape.lineTo(-0.045, 0.77);
    wBeamShape.lineTo(-0.045, 0.71);
    wBeamShape.lineTo(0.010, 0.68);
    wBeamShape.lineTo(0.010, 0.64);
    wBeamShape.lineTo(-0.045, 0.61);
    wBeamShape.lineTo(-0.045, 0.55);
    wBeamShape.lineTo(0.015, 0.50);
    wBeamShape.closePath();
    const wBeamGeom = new THREE.ExtrudeGeometry(wBeamShape, {
      depth: CHUNK_LEN_M,
      bevelEnabled: false,
      steps: 8,
    });
    wBeamGeom.translate(railX, 0, -CHUNK_LEN_M);

    const guardPostGeom = new THREE.BoxGeometry(0.09, 0.86, 0.09);
    const reflectorTabGeom = new THREE.BoxGeometry(0.03, 0.075, 0.11);

    // Lamp post geometries (Section E: 11.0 m tall, cantilevered arm reaching 4.6 m over lanes!)
    const poleH = 11.0;
    const armReach = 4.6;
    const poleX = railX + 0.85;
    const headX = poleX - armReach * 0.96; // reaches directly out over the travel lanes!
    const headY = poleH + 0.36;

    // Merge lamp pole + cantilevered arm + housing into ONE static geometry (cuts 60 lamp draw calls to 4!)
    const poleGeom = new THREE.CylinderGeometry(0.085, 0.15, poleH, 7);
    poleGeom.translate(poleX, poleH * 0.5, 0);
    const armGeom = new THREE.CylinderGeometry(0.055, 0.08, armReach, 6);
    armGeom.rotateZ(Math.PI / 2 - 0.12);
    armGeom.translate(poleX - armReach * 0.48, poleH + 0.16, 0);
    const headGeom = new THREE.BoxGeometry(0.62, 0.12, 0.26);
    headGeom.translate(headX, headY, 0);
    const lampAssemblyGeom = mergeGeometriesWithColors([
      { geom: poleGeom, color: new THREE.Color(0xffffff) },
      { geom: armGeom, color: new THREE.Color(0xffffff) },
      { geom: headGeom, color: new THREE.Color(0xffffff) },
    ]);
    const bulbGeom = new THREE.BoxGeometry(0.48, 0.04, 0.18);
    bulbGeom.translate(headX, headY - 0.06, 0);
    const cubeReflGeom = new THREE.PlaneGeometry(4.4, 3.4);
    cubeReflGeom.rotateX(Math.PI * 0.5);
    const poolGeom = new THREE.PlaneGeometry(Math.max(asphaltW * 0.92, 10.5), 18.0);
    poolGeom.rotateX(-Math.PI / 2);
    const streakGeom = new THREE.PlaneGeometry(1.75, 22.0);
    streakGeom.rotateX(-Math.PI / 2);

    // Distance marker post geometry (every 100 m along outer verge)
    const distPostGeom = new THREE.BoxGeometry(0.11, 1.05, 0.04);
    const distReflectGeom = new THREE.BoxGeometry(0.115, 0.12, 0.045);

    // Seamless periodic rolling terrain geometries (left & right, 115 m wide outward)
    const leftTerrainGeom = buildChunkTerrainGeometry(-1, leftTerrainEdgeX, 115, 12, 12);
    const rightTerrainGeom = buildChunkTerrainGeometry(1, rightTerrainEdgeX, 115, 12, 12);

    this.worldSharedGeoms.push(
      roadGeom,
      edgeLineGeom,
      dashGeom,
      studHousingGeom,
      studLensGeom,
      barrierGeom,
      wBeamGeom,
      guardPostGeom,
      reflectorTabGeom,
      lampAssemblyGeom,
      bulbGeom,
      cubeReflGeom,
      poolGeom,
      streakGeom,
      distPostGeom,
      distReflectGeom,
      leftTerrainGeom,
      rightTerrainGeom
    );

    const postsPerChunk = Math.round(CHUNK_LEN_M / POST_SPACING_M); // 50 exact!
    const maxDashesPerChunk = Math.ceil(CHUNK_LEN_M / DASH_CYCLE_M) + 1; // 17
    const dummy = new THREE.Object3D();
    // Pre-sized local chunk bounding spheres so Three.js automatically frustum-culls chunks behind the camera!
    const chunkRoadSphere = new THREE.Sphere(new THREE.Vector3(asphaltCenterX, 2.0, -CHUNK_LEN_M * 0.5), 115.0);
    const chunkFullSphere = new THREE.Sphere(new THREE.Vector3(asphaltCenterX, 6.0, -CHUNK_LEN_M * 0.5), 155.0);
    const bindChunkBounds = (im, sphere) => {
      im.boundingSphere = sphere;
      im.frustumCulled = true;
      return im;
    };

    // Perception View: slim light portals every 45 m (positioned per chunk index in _assignChunkIndex)
    let portalGeoms = null;
    let portalLedMat = null;
    if (!LOOK_V3) {
      portalGeoms = createPortalGantryGeometries(barrierCenterX - 0.9, railX + 1.1, 6.4);
      portalLedMat = new THREE.MeshBasicMaterial({ color: new THREE.Color(0.62, 0.78, 0.86), fog: true });
      this.worldSharedGeoms.push(portalGeoms.steel, portalGeoms.led);
      this.worldSharedMats.push(portalLedMat);
    }

    // Build 4 complete static 200 m chunks with distinct deterministic vegetation seeds!
    for (let c = 0; c < CHUNK_COUNT; c++) {
      const group = new THREE.Group();
      group.name = `world_chunk_${c}`;

      // 1. Road deck & 0.20 m crisp white edge lines
      const roadMesh = new THREE.Mesh(roadGeom, roadMat);
      group.add(roadMesh);

      const leftEdgeMesh = new THREE.Mesh(edgeLineGeom, markingMat);
      leftEdgeMesh.position.set(leftTravelEdge, 0.008, -CHUNK_LEN_M * 0.5);
      group.add(leftEdgeMesh);

      const rightEdgeMesh = new THREE.Mesh(edgeLineGeom, markingMat);
      rightEdgeMesh.position.set(rightTravelEdge, 0.008, -CHUNK_LEN_M * 0.5);
      group.add(rightEdgeMesh);

      // 2. Static 3D lane dashes (3 m dash / 9 m gap, phase-aligned to exact world 12 m multiples on recycle!)
      const dashInst =
        dividerXs.length > 0
          ? bindChunkBounds(
              new THREE.InstancedMesh(dashGeom, markingMat, dividerXs.length * maxDashesPerChunk),
              chunkRoadSphere
            )
          : null;
      if (dashInst) group.add(dashInst);

      // 3. Static 3D road studs (12 m): WHITE on lane divider, AMBER on left edge, WHITE on right edge (NO red!)
      const totalStudSlots = (dividerXs.length + 2) * maxDashesPerChunk;
      const studHousings = bindChunkBounds(
        new THREE.InstancedMesh(studHousingGeom, studHousingMat, totalStudSlots),
        chunkRoadSphere
      );
      group.add(studHousings);

      const whiteStudCount = (dividerXs.length + 1) * maxDashesPerChunk; // lane divider + right edge!
      const whiteStudLenses = bindChunkBounds(
        new THREE.InstancedMesh(studLensGeom, whiteLensMat, whiteStudCount),
        chunkRoadSphere
      );
      group.add(whiteStudLenses);

      const amberStudLenses = bindChunkBounds(
        new THREE.InstancedMesh(studLensGeom, amberLensMat, maxDashesPerChunk),
        chunkRoadSphere
      );
      group.add(amberStudLenses);

      // 4. Concrete left barrier + amber reflectors every 4 m
      group.add(new THREE.Mesh(barrierGeom, barrierMat));
      const barrierReflectors = bindChunkBounds(
        new THREE.InstancedMesh(reflectorTabGeom, amberLensMat, postsPerChunk),
        chunkRoadSphere
      );
      for (let i = 0; i < postsPerChunk; i++) {
        const zL = -(i * POST_SPACING_M + 2.0);
        dummy.position.set(barrierCenterX + 0.16, 0.68, zL);
        dummy.rotation.set(0, 0, 0);
        dummy.scale.set(1, 1, 1);
        dummy.updateMatrix();
        barrierReflectors.setMatrixAt(i, dummy.matrix);
      }
      barrierReflectors.instanceMatrix.needsUpdate = true;
      group.add(barrierReflectors);

      // 5. Right W-beam guardrail + posts every 4 m + white reflectors every 4 m
      group.add(new THREE.Mesh(wBeamGeom, railMat));
      const guardPosts = bindChunkBounds(
        new THREE.InstancedMesh(guardPostGeom, postMat, postsPerChunk),
        chunkRoadSphere
      );
      const railReflectors = bindChunkBounds(
        new THREE.InstancedMesh(reflectorTabGeom, whiteLensMat, postsPerChunk),
        chunkRoadSphere
      );
      for (let i = 0; i < postsPerChunk; i++) {
        const zL = -(i * POST_SPACING_M + 2.0);
        dummy.position.set(railX + 0.075, 0.43, zL);
        dummy.rotation.set(0, 0, 0);
        dummy.scale.set(1, 1, 1);
        dummy.updateMatrix();
        guardPosts.setMatrixAt(i, dummy.matrix);

        dummy.position.set(railX - 0.048, 0.66, zL);
        dummy.updateMatrix();
        railReflectors.setMatrixAt(i, dummy.matrix);
      }
      guardPosts.instanceMatrix.needsUpdate = true;
      railReflectors.instanceMatrix.needsUpdate = true;
      group.add(guardPosts);
      group.add(railReflectors);

      // 6. 5 Lamp posts per chunk (40 m exact spacing, height 11.0 m, arm over lanes) — instanced into just 2 draw calls!
      const lampPolesInst = bindChunkBounds(
        new THREE.InstancedMesh(lampAssemblyGeom, poleMat, LAMPS_PER_CHUNK),
        chunkRoadSphere
      );
      const lampBulbsInst = bindChunkBounds(
        new THREE.InstancedMesh(bulbGeom, bulbMat, LAMPS_PER_CHUNK),
        chunkRoadSphere
      );
      const lamps = [];
      for (let i = 0; i < LAMPS_PER_CHUNK; i++) {
        const sLocal = i * LIGHT_SPACING_M + 20.0; // 20, 60, 100, 140, 180 m
        const zLocal = -sLocal;

        dummy.position.set(0, 0, zLocal);
        dummy.rotation.set(0, 0, 0);
        dummy.scale.set(1, 1, 1);
        dummy.updateMatrix();
        lampPolesInst.setMatrixAt(i, dummy.matrix);
        lampBulbsInst.setMatrixAt(i, dummy.matrix);

        const cubeRefl = new THREE.Mesh(cubeReflGeom, cubeReflMat);
        cubeRefl.position.set(headX, headY - 0.16, zLocal);
        cubeRefl.visible = false;
        group.add(cubeRefl);

        // Real road light-pool decal centered directly beneath this lamp head (headX, 0.011, zLocal)!
        const poolMat = new THREE.MeshBasicMaterial({
          map: this.poolTex,
          transparent: true,
          opacity: 0.22,
          blending: THREE.AdditiveBlending,
          depthWrite: false,
          toneMapped: true,
        });
        const pool = new THREE.Mesh(poolGeom, poolMat);
        pool.position.set(headX, 0.011, zLocal);
        pool.renderOrder = 1;
        group.add(pool);

        // Wet wheel-track reflection streak aligned with the wet travel track (subtle SDR below bloom!)
        const wetStreakMat = new THREE.MeshBasicMaterial({
          map: this.wetLampStreakTex,
          transparent: true,
          opacity: 0.20,
          blending: THREE.AdditiveBlending,
          depthWrite: false,
          toneMapped: true,
        });
        const streak = new THREE.Mesh(streakGeom, wetStreakMat);
        streak.position.set(clamp(headX - 0.4, leftTravelEdge + 0.6, rightTravelEdge - 0.6), 0.013, zLocal + 4.0);
        streak.renderOrder = 1;
        group.add(streak);

        this.worldSharedMats.push(poolMat, wetStreakMat);
        lamps.push({ sLocal, zLocal, headX, headY: headY - 0.14, pool, poolMat, wetStreakMat, streak, cubeRefl });
      }
      lampPolesInst.instanceMatrix.needsUpdate = true;
      lampBulbsInst.instanceMatrix.needsUpdate = true;
      group.add(lampPolesInst);
      group.add(lampBulbsInst);

      // 7. Distance marker posts every 100 m along outer right verge (2 instanced calls)
      const distPostsInst = bindChunkBounds(new THREE.InstancedMesh(distPostGeom, markerPostMat, 2), chunkRoadSphere);
      const distRefsInst = bindChunkBounds(new THREE.InstancedMesh(distReflectGeom, whiteLensMat, 2), chunkRoadSphere);
      const markerSLocals = [50.0, 150.0];
      for (let i = 0; i < markerSLocals.length; i++) {
        const sLocal = markerSLocals[i];
        const mx = rightTerrainEdgeX + 0.65;
        const my = evalTerrainY(1, 0.65, -sLocal);
        dummy.position.set(mx, my + 0.52, -sLocal);
        dummy.rotation.set(0, 0, 0);
        dummy.scale.set(1, 1, 1);
        dummy.updateMatrix();
        distPostsInst.setMatrixAt(i, dummy.matrix);
        dummy.position.set(mx, my + 0.84, -sLocal + 0.005);
        dummy.updateMatrix();
        distRefsInst.setMatrixAt(i, dummy.matrix);
      }
      distPostsInst.instanceMatrix.needsUpdate = true;
      distRefsInst.instanceMatrix.needsUpdate = true;
      group.add(distPostsInst);
      group.add(distRefsInst);

      // 8. Seamless rolling terrain meshes (left & right)
      const leftTerrainMesh = new THREE.Mesh(leftTerrainGeom, terrainMat);
      const rightTerrainMesh = new THREE.Mesh(rightTerrainGeom, terrainMat);
      group.add(leftTerrainMesh);
      group.add(rightTerrainMesh);

      // 9. Static 4-layer vegetation grounded on evalTerrainY (ZERO per-frame updates, ZERO alpha-test, ZERO sphere blobs!)
      let seed = (71291 + c * 9973) >>> 0;
      const rand = () => {
        seed = (seed * 1664525 + 1013904223) >>> 0;
        return seed / 4294967296;
      };

      // Layer 1 (2–8 m from road edge): Solid tapered short grass tufts
      const grassMatrices = [];
      for (const [sideSign, edgeX, count] of [
        [-1, leftTerrainEdgeX, 55],
        [1, rightTerrainEdgeX, 60],
      ]) {
        for (let i = 0; i < count; i++) {
          const dist = 2.0 + rand() * 6.0; // strictly 2..8 m
          const zL = -rand() * CHUNK_LEN_M;
          const x = edgeX + sideSign * dist;
          const y = evalTerrainY(sideSign, dist, zL) - 0.04;
          dummy.position.set(x, y, zL);
          const baseFacing = sideSign < 0 ? 0 : Math.PI;
          dummy.rotation.set(0, baseFacing + (rand() - 0.5) * 1.4, 0);
          const s = 0.72 + rand() * 0.75;
          dummy.scale.set(s, s * (0.75 + rand() * 0.55), s);
          dummy.updateMatrix();
          grassMatrices.push(dummy.matrix.clone());
        }
      }
      const grassTufts = bindChunkBounds(
        new THREE.InstancedMesh(this.vegGeoms.grassTuftGeom, grassTuftMat, grassMatrices.length),
        chunkFullSphere
      );
      for (let i = 0; i < grassMatrices.length; i++) grassTufts.setMatrixAt(i, grassMatrices[i]);
      grassTufts.instanceMatrix.needsUpdate = true;
      group.add(grassTufts);

      // Layer 2 (10–20 m from road edge): Irregular organic shrub line (NO sphere blobs, NO sharp pyramids!)
      const shrubMatrices = [];
      for (const [sideSign, edgeX, count] of [
        [-1, leftTerrainEdgeX, 24],
        [1, rightTerrainEdgeX, 24],
      ]) {
        for (let i = 0; i < count; i++) {
          const dist = 10.0 + rand() * 10.0; // strictly 10..20 m
          const zL = -rand() * CHUNK_LEN_M;
          const cluster = Math.sin(zL * 0.065 + sideSign * 2.1 + c * 1.4);
          if (cluster < -0.45 && rand() > 0.25) continue;
          const x = edgeX + sideSign * dist;
          const y = evalTerrainY(sideSign, dist, zL) - 0.08;
          dummy.position.set(x, y, zL);
          const baseFacing = sideSign < 0 ? 0 : Math.PI;
          dummy.rotation.set((rand() - 0.5) * 0.14, baseFacing + (rand() - 0.5) * 1.6, (rand() - 0.5) * 0.14);
          const sxz = 1.05 + rand() * 1.35;
          const sy = 0.85 + rand() * 1.15;
          dummy.scale.set(sxz, sy, sxz);
          dummy.updateMatrix();
          shrubMatrices.push(dummy.matrix.clone());
        }
      }
      const shrubsInst = bindChunkBounds(
        new THREE.InstancedMesh(this.vegGeoms.shrubGeom, foliageMat, Math.max(1, shrubMatrices.length)),
        chunkFullSphere
      );
      for (let i = 0; i < shrubMatrices.length; i++) shrubsInst.setMatrixAt(i, shrubMatrices[i]);
      shrubsInst.instanceMatrix.needsUpdate = true;
      group.add(shrubsInst);

      // Layer 3 (25–90 m from road edge): Dense clustered 4-variant forest (2 conifers + 2 broadleaf, scale/rot/lean + gaps!)
      const treeMatsByVar = [[], [], [], []];
      for (const [sideSign, edgeX, attempts] of [
        [-1, leftTerrainEdgeX, 72],
        [1, rightTerrainEdgeX, 66],
      ]) {
        for (let i = 0; i < attempts; i++) {
          const dist = 25.0 + Math.pow(rand(), 1.05) * 65.0; // strictly 25..90 m from road edge
          const zL = -rand() * CHUNK_LEN_M;
          const gapWave =
            Math.sin(zL * 0.042 + dist * 0.055 + sideSign * 1.7 + c * 2.1) +
            0.5 * Math.cos(zL * 0.09 - dist * 0.035);
          if (gapWave < -0.58) continue;

          const x = edgeX + sideSign * dist;
          const y = evalTerrainY(sideSign, dist, zL) - 0.25;
          const heightM = 8.5 + rand() * 10.0; // 8.5..18.5 m
          const sXZ = heightM * (0.76 + rand() * 0.36);
          const variant = Math.floor(rand() * 4);
          const baseFacing = sideSign < 0 ? 0 : Math.PI;
          const rotY = baseFacing + (rand() - 0.5) * 0.85;
          const leanX = (rand() - 0.5) * 0.12;
          const leanZ = (rand() - 0.5) * 0.12;

          dummy.position.set(x, y, zL);
          dummy.rotation.set(leanX, rotY, leanZ);
          dummy.scale.set(sXZ, heightM, sXZ);
          dummy.updateMatrix();
          treeMatsByVar[variant].push(dummy.matrix.clone());
        }
      }

      const treeMeshes = [];
      for (let v = 0; v < 4; v++) {
        const list = treeMatsByVar[v];
        const im = bindChunkBounds(
          new THREE.InstancedMesh(this.vegGeoms.trees[v], foliageMat, Math.max(1, list.length)),
          chunkFullSphere
        );
        for (let i = 0; i < list.length; i++) im.setMatrixAt(i, list[i]);
        im.instanceMatrix.needsUpdate = true;
        group.add(im);
        treeMeshes.push(im);
      }

      // Perception View: vegetation code kept for ?look=v3; replaced by a static LiDAR point cloud
      let pointCloud = null;
      let portalSteel = null;
      let portalLed = null;
      if (!LOOK_V3) {
        group.remove(grassTufts, shrubsInst, ...treeMeshes);
        const pcGeom = createPointCloudGeometry({
          seed: 7349 + c * 7919 + Math.round(laneW * 100),
          count: this._pointsPerChunk,
          leftEdgeX: leftTerrainEdgeX,
          rightEdgeX: rightTerrainEdgeX,
          chunkLen: CHUNK_LEN_M,
          evalTerrainY,
          nearBoost: this.qualityTier !== 'low',
        });
        this.worldSharedGeoms.push(pcGeom);
        pointCloud = new THREE.Points(pcGeom, this.pointCloudMat);
        pointCloud.name = `lidar_cloud_${c}`;
        group.add(pointCloud);
        portalSteel = new THREE.InstancedMesh(portalGeoms.steel, gantrySteelMat, 5);
        portalLed = new THREE.InstancedMesh(portalGeoms.led, portalLedMat, 5);
        portalSteel.count = 0;
        portalLed.count = 0;
        portalSteel.frustumCulled = false;
        portalLed.frustumCulled = false;
        group.add(portalSteel, portalLed);
      }

      const chunk = {
        idx: -999999,
        pointCloud,
        portalSteel,
        portalLed,
        group,
        roadMesh,
        leftEdgeMesh,
        rightEdgeMesh,
        dashInst,
        studHousings,
        whiteStudLenses,
        amberStudLenses,
        barrierReflectors,
        guardPosts,
        railReflectors,
        lampPolesInst,
        lampBulbsInst,
        distPostsInst,
        distRefsInst,
        leftTerrainMesh,
        rightTerrainMesh,
        grassTufts,
        shrubsInst,
        treeMeshes,
        lamps,
        dashWorldS: [],
        lampWorldS: [],
      };

      this.worldGroup.add(group);
      this.chunks.push(chunk);
    }

    // 3 Overhead steel truss gantry signs placed at fixed static world S coordinates along the route!
    // (Generic highway text only: "EXIT 2 km", "SHOULDER", "EXIT 1 km" — zero real place names!)
    const gantrySpecs = [
      { s_m: 205.0, main: 'EXIT 2 km', sub: 'KEEP LANE · 110', arrow: true },
      { s_m: 768.0, main: 'SHOULDER', sub: 'EMERGENCY STOP ONLY', arrow: true },
      { s_m: 975.0, main: 'EXIT 1 km', sub: 'RIGHT LANE · SHOULDER', arrow: true },
    ];
    for (const gs of gantrySpecs) {
      const gantry = buildOverheadGantry(
        barrierCenterX - 1.05,
        railX + 1.35,
        gs.main,
        gs.sub,
        gs.arrow,
        gantrySteelMat
      );
      gantry.userData.s_m = gs.s_m;
      gantry.position.set(0, 0, -(gs.s_m - this.originS_m));
      this.worldGroup.add(gantry);
      this.gantries.push(gantry);
    }

    // Place chunks around initial origin
    this._syncChunks(this.egoS_m);
  }

  /**
   * Align a 200 m chunk to exact world chunk index `k` (s ∈ [k*200, (k+1)*200)).
   * Updates its 12 m dashes and 12 m studs ONCE so 12 m cycles are 100% seamless across 200 m boundaries!
   */
  _assignChunkIndex(chunk, k) {
    chunk.idx = k;
    const sStart = k * CHUNK_LEN_M;
    const sEnd = sStart + CHUNK_LEN_M;
    chunk.group.position.set(0, 0, -(sStart - this.originS_m));

    const { dividerXs, leftTravelEdge, rightTravelEdge } = this.roadLayout;
    const firstS = Math.ceil(sStart / DASH_CYCLE_M) * DASH_CYCLE_M;
    const dummy = this._tmpDummy || new THREE.Object3D();

    // Perception View: portal gantries at s = 45*n (skip where a sign gantry stands)
    if (chunk.portalSteel) {
      let pc = 0;
      for (let s = Math.ceil(sStart / 45) * 45; s < sEnd && pc < 5; s += 45) {
        if (this.gantries.some((g) => Math.abs(g.userData.s_m - s) < 10)) continue;
        dummy.position.set(0, 0, -(s - sStart));
        dummy.rotation.set(0, 0, 0);
        dummy.scale.set(1, 1, 1);
        dummy.updateMatrix();
        chunk.portalSteel.setMatrixAt(pc, dummy.matrix);
        chunk.portalLed.setMatrixAt(pc, dummy.matrix);
        pc++;
      }
      chunk.portalLocalZ = [];
      for (let s = Math.ceil(sStart / 45) * 45; s < sEnd && chunk.portalLocalZ.length < 5; s += 45) {
        if (this.gantries.some((g) => Math.abs(g.userData.s_m - s) < 10)) continue;
        chunk.portalLocalZ.push(-(s - sStart));
      }
      chunk.portalKey = '';
      chunk.portalSteel.count = pc;
      chunk.portalLed.count = pc;
      chunk.portalSteel.instanceMatrix.needsUpdate = true;
      chunk.portalLed.instanceMatrix.needsUpdate = true;
    }

    // Exact static 3 m dashes at s = 12*n (never cross chunk boundaries!)
    chunk.dashWorldS.length = 0;
    let dashCount = 0;
    if (chunk.dashInst) {
      for (let s = firstS; s < sEnd - 0.1; s += DASH_CYCLE_M) {
        const sLocalCenter = s - sStart + DASH_LEN_M * 0.5;
        chunk.dashWorldS.push(s);
        for (let d = 0; d < dividerXs.length; d++) {
          dummy.position.set(dividerXs[d], 0.009, -sLocalCenter);
          dummy.rotation.set(0, 0, 0);
          dummy.scale.set(1, 1, 1);
          dummy.updateMatrix();
          chunk.dashInst.setMatrixAt(dashCount++, dummy.matrix);
        }
      }
      chunk.dashInst.count = dashCount;
      chunk.dashInst.instanceMatrix.needsUpdate = true;
    }

    // Exact static 12 m road studs: WHITE on lane divider, AMBER on left edge, WHITE on right edge!
    let hCount = 0;
    let wCount = 0;
    let aCount = 0;
    for (let s = firstS; s < sEnd - 0.1; s += STUD_SPACING_M) {
      const zLocal = -(s - sStart);
      // Lane divider(s): WHITE
      for (let d = 0; d < dividerXs.length; d++) {
        const x = dividerXs[d];
        dummy.position.set(x, 0.011, zLocal - 0.5);
        dummy.rotation.set(0, 0, 0);
        dummy.scale.set(1, 1, 1);
        dummy.updateMatrix();
        chunk.studHousings.setMatrixAt(hCount++, dummy.matrix);
        dummy.position.set(x, 0.019, zLocal - 0.438);
        dummy.updateMatrix();
        chunk.whiteStudLenses.setMatrixAt(wCount++, dummy.matrix);
      }
      // Left edge: AMBER
      dummy.position.set(leftTravelEdge, 0.011, zLocal);
      dummy.updateMatrix();
      chunk.studHousings.setMatrixAt(hCount++, dummy.matrix);
      dummy.position.set(leftTravelEdge, 0.019, zLocal + 0.062);
      dummy.updateMatrix();
      chunk.amberStudLenses.setMatrixAt(aCount++, dummy.matrix);

      // Right edge: WHITE (red strictly NOT allowed!)
      dummy.position.set(rightTravelEdge, 0.011, zLocal);
      dummy.updateMatrix();
      chunk.studHousings.setMatrixAt(hCount++, dummy.matrix);
      dummy.position.set(rightTravelEdge, 0.019, zLocal + 0.062);
      dummy.updateMatrix();
      chunk.whiteStudLenses.setMatrixAt(wCount++, dummy.matrix);
    }
    chunk.studHousings.count = hCount;
    chunk.whiteStudLenses.count = wCount;
    chunk.amberStudLenses.count = aCount;
    chunk.studHousings.instanceMatrix.needsUpdate = true;
    chunk.whiteStudLenses.instanceMatrix.needsUpdate = true;
    chunk.amberStudLenses.instanceMatrix.needsUpdate = true;

    // Record exact world S of all 5 static lamp posts in this chunk
    chunk.lampWorldS.length = 0;
    for (let i = 0; i < chunk.lamps.length; i++) {
      chunk.lampWorldS.push(sStart + chunk.lamps[i].sLocal);
    }
  }

  /**
   * Recycle 200 m static chunks cleanly far ahead of ego (> 200 m behind -> +400..600 m ahead; ZERO popping within 150 m!).
   */
  _syncChunks(egoS_m) {
    const egoChunkIdx = Math.floor(egoS_m / CHUNK_LEN_M);
    const wanted = [egoChunkIdx - 1, egoChunkIdx, egoChunkIdx + 1];
    const wantedSet = new Set(wanted);

    // Keep chunks already matching a desired index (just refresh position.z in case floating origin shifted!)
    const present = new Set();
    const freeChunks = [];
    for (const chunk of this.chunks) {
      if (wantedSet.has(chunk.idx)) {
        chunk.group.position.z = -(chunk.idx * CHUNK_LEN_M - this.originS_m);
        present.add(chunk.idx);
      } else {
        freeChunks.push(chunk);
      }
    }

    // Assign recycled chunks to missing indices
    for (const k of wanted) {
      if (!present.has(k) && freeChunks.length > 0) {
        const chunk = freeChunks.pop();
        this._assignChunkIndex(chunk, k);
      }
    }

    // Hide any chunk entirely behind a forward-looking camera (zero traversal overhead, zero popping!)
    const camZ = this.camera ? this.camera.position.z : 10;
    const lookingFwd = this.cameraLook && this.cameraPos ? this.cameraLook.z < this.cameraPos.z - 2.0 : true;
    for (const chunk of this.chunks) {
      const chunkFrontZ = chunk.group.position.z - CHUNK_LEN_M; // more negative Z end
      const chunkBackZ = chunk.group.position.z;                // less negative Z end
      chunk.group.visible = !(lookingFwd && chunkFrontZ > camZ + 8.0) && !( !lookingFwd && chunkBackZ < camZ - 260.0 );
    }

    // Position static overhead gantries in current floating-origin coordinates & distance-cull far gantries
    for (const gantry of this.gantries) {
      gantry.position.z = -(gantry.userData.s_m - this.originS_m);
      gantry.visible = Math.abs(gantry.userData.s_m - egoS_m) < 260.0;
    }
  }

  /**
   * Attach the 4 real warm LED SpotLights to the 4 static lamp heads nearest the ego,
   * and scale wet wheel-track reflections by camera grazing angle & distance.
   */
  _syncLampSpotLights() {
    const egoZ = this.egoGroup.position.z;
    const camPos = this.camera.position;
    const candidates = [];

    for (let c = 0; c < this.chunks.length; c++) {
      const chunk = this.chunks[c];
      const baseZ = chunk.group.position.z;
      for (let i = 0; i < chunk.lamps.length; i++) {
        const lamp = chunk.lamps[i];
        const wz = baseZ + lamp.zLocal;
        const wx = lamp.headX;
        const wy = lamp.headY;

        const dzCam = wz - camPos.z;
        const camDist = Math.hypot(wx - camPos.x, camPos.y, dzCam);
        const visibleDecal = camDist < 175.0;
        lamp.pool.visible = visibleDecal;
        lamp.streak.visible = visibleDecal;
        if (visibleDecal) {
          const elevSin = clamp(camPos.y / Math.max(camDist, 1.0), 0.08, 0.9);
          const angleScale = clamp(1.30 - elevSin * 0.82, 0.42, 1.32);
          const distFade = clamp(1 - (camDist - 24) / 145, 0.04, 1.0);
          lamp.streak.scale.set(1, 1, angleScale);
          lamp.streak.position.z = lamp.zLocal + 3.8 * angleScale;
          lamp.wetStreakMat.opacity = 0.21 * distFade;
          lamp.poolMat.opacity = 0.24 * distFade;
        }

        candidates.push({ lamp, wx, wy, wz, distToEgo: Math.abs(wz - (egoZ - 4.0)) });
      }
    }

    candidates.sort((a, b) => a.distToEgo - b.distToEgo);
    for (let s = 0; s < this.lampSpotLights.length; s++) {
      const pair = this.lampSpotLights[s];
      const cand = candidates[s];
      if (!cand) {
        pair.spot.visible = false;
        continue;
      }
      pair.spot.visible = true;
      pair.spot.position.set(cand.wx, cand.wy, cand.wz);
      // Aim directly down onto the highway lanes right beneath the cantilevered lamp head!
      pair.target.position.set(cand.wx - 0.6, 0.0, cand.wz);
      pair.target.updateMatrixWorld();
      // Gently tone down decal pool under the 4 active real SpotLights to avoid double exposure
      cand.lamp.poolMat.opacity *= 0.38;
    }
  }

  /**
   * Section A Motion Proof: count actual static 3D lane dashes (12 m) & lamp posts (40 m)
   * passing camera.position.z vs integrated telemetry speed over a 10.0 s live window!
   */
  _updateMotionTracker(state, dtSec) {
    const m = this._motion;
    if (m.done || !state || !state.ego) return;
    const speedMps = Math.max(0, (state.ego.speed_mm_s || 0) * 0.001);
    if (speedMps < 5.0 || dtSec <= 0 || dtSec > 0.1) return;

    // Convert current camera world Z to continuous absolute highway S: camS = originS - camZ
    const camS = this.originS_m - this.camera.position.z;
    if (m.prevCamZ === null) {
      m.prevCamZ = camS;
      return;
    }
    const prevCamS = m.prevCamZ;
    m.prevCamZ = camS;

    // Ignore seek / loop jumps
    if (camS < prevCamS || camS - prevCamS > 40.0) {
      return;
    }

    const t0 = m.elapsedSec;
    const t1 = t0 + dtSec;
    m.elapsedSec = t1;
    m.speedDistM += speedMps * dtSec;

    // Count ACTUAL static 3D lane dashes & lamp posts in our world chunks whose world S lies in (prevCamS, camS]
    const dsStep = camS - prevCamS;
    if (dsStep > 1e-6) {
      for (let c = 0; c < this.chunks.length; c++) {
        const ch = this.chunks[c];
        for (let i = 0; i < ch.dashWorldS.length; i++) {
          const ds = ch.dashWorldS[i];
          if (ds > prevCamS && ds <= camS) {
            const frac = (ds - prevCamS) / dsStep;
            const tCross = t0 + frac * dtSec;
            if (m.firstDashT === null) m.firstDashT = tCross;
            m.lastDashT = tCross;
            m.dashCrossings++;
          }
        }
        for (let i = 0; i < ch.lampWorldS.length; i++) {
          const ls = ch.lampWorldS[i];
          if (ls > prevCamS && ls <= camS) {
            const frac = (ls - prevCamS) / dsStep;
            const tCross = t0 + frac * dtSec;
            if (m.firstLampT === null) m.firstLampT = tCross;
            m.lastLampT = tCross;
            m.lampCrossings++;
          }
        }
      }
    }

    if (m.elapsedSec >= 10.0) {
      m.done = true;
      const avgSpeedMps = m.speedDistM / m.elapsedSec;
      const expectedDashRate = avgSpeedMps / DASH_CYCLE_M;
      const dashSpan = (m.lastDashT ?? 0) - (m.firstDashT ?? 0);
      const measuredDashRate = m.dashCrossings >= 2 && dashSpan > 0.5 ? (m.dashCrossings - 1) / dashSpan : 0;
      const dashErrPct =
        expectedDashRate > 0 ? (Math.abs(measuredDashRate - expectedDashRate) / expectedDashRate) * 100.0 : 0;

      const expectedLampRate = avgSpeedMps / LIGHT_SPACING_M;
      const lampSpan = (m.lastLampT ?? 0) - (m.firstLampT ?? 0);
      const measuredLampRate = m.lampCrossings >= 2 && lampSpan > 0.5 ? (m.lampCrossings - 1) / lampSpan : 0;
      const lampErrPct =
        expectedLampRate > 0 ? (Math.abs(measuredLampRate - expectedLampRate) / expectedLampRate) * 100.0 : 0;

      m.summary = {
        windowSec: Number(m.elapsedSec.toFixed(2)),
        avgSpeedMps: Number(avgSpeedMps.toFixed(3)),
        dashCrossings: m.dashCrossings,
        measuredDashRate: Number(measuredDashRate.toFixed(4)),
        expectedDashRate: Number(expectedDashRate.toFixed(4)),
        dashErrPct: Number(dashErrPct.toFixed(3)),
        lampCrossings: m.lampCrossings,
        measuredLampRate: Number(measuredLampRate.toFixed(4)),
        expectedLampRate: Number(expectedLampRate.toFixed(4)),
        lampErrPct: Number(lampErrPct.toFixed(3)),
      };
      if (!m.logged) {
        m.logged = true;
        console.log('[MOTION_CHECK]', JSON.stringify(m.summary));
      }
    }
  }

  _initOverlays() {
    this.pathSegments = 44;
    this.blockedSegments = 20;

    this.plannedPathTex = createPlannedPathTexture(this.maxAniso);
    this.plannedPathTex.repeat.set(1, 5.5);
    this.plannedPathMat = new THREE.MeshBasicMaterial({
      map: this.plannedPathTex,
      color: new THREE.Color(0.75, 0.78, 0.80),
      vertexColors: true,
      transparent: true,
      opacity: 0.55,
      blending: THREE.NormalBlending,
      depthWrite: false,
      side: THREE.DoubleSide,
      toneMapped: true,
    });
    this.plannedPathMesh = new THREE.Mesh(createDynamicRibbonGeometry(this.pathSegments), this.plannedPathMat);
    this.plannedPathMesh.name = 'planned_path_ribbon';
    this.plannedPathMesh.renderOrder = 5;
    this.plannedPathMesh.frustumCulled = false;
    this.plannedPathMesh.visible = false;
    this.overlayGroup.add(this.plannedPathMesh);

    this.lcWaitTex = createDashedPathTexture(this.maxAniso);
    this.lcWaitTex.repeat.set(1, 7.5);
    this.lcWaitMat = new THREE.MeshBasicMaterial({
      map: this.lcWaitTex,
      color: new THREE.Color(0.72, 0.76, 0.78),
      vertexColors: true,
      transparent: true,
      opacity: 0.42,
      blending: THREE.NormalBlending,
      depthWrite: false,
      side: THREE.DoubleSide,
      toneMapped: true,
    });
    this.lcWaitBranchMesh = new THREE.Mesh(createDynamicRibbonGeometry(this.pathSegments), this.lcWaitMat);
    this.lcWaitBranchMesh.name = 'lc_waiting_branch';
    this.lcWaitBranchMesh.renderOrder = 3;
    this.lcWaitBranchMesh.frustumCulled = false;
    this.lcWaitBranchMesh.visible = false;
    this.overlayGroup.add(this.lcWaitBranchMesh);

    this.lcWaitSprite = createTextPillSprite('LC WAITING', {
      width: 300,
      height: 70,
      bg: 'rgba(6, 14, 22, 0.86)',
      border: 'rgba(42, 198, 222, 0.62)',
      color: '#7cdce8',
      fontSize: 28,
    });
    this.lcWaitSprite.name = 'lc_waiting_label';
    this.lcWaitSprite.visible = false;
    this.overlayGroup.add(this.lcWaitSprite);

    this.blockedZoneTex = createBlockedZoneTexture(this.maxAniso);
    this.blockedZoneMat = new THREE.MeshBasicMaterial({
      map: this.blockedZoneTex,
      vertexColors: true,
      transparent: true,
      opacity: 0.74,
      blending: THREE.NormalBlending,
      depthWrite: false,
      side: THREE.DoubleSide,
      toneMapped: true,
    });
    this.blockedZoneMesh = new THREE.Mesh(createDynamicRibbonGeometry(this.blockedSegments), this.blockedZoneMat);
    this.blockedZoneMesh.name = 'blocked_zone_panel';
    this.blockedZoneMesh.renderOrder = 4;
    this.blockedZoneMesh.frustumCulled = false;
    this.blockedZoneMesh.visible = false;
    this.overlayGroup.add(this.blockedZoneMesh);

    this.blockedSprite = createTextPillSprite('LANE CHANGE BLOCKED · REAR > 3.7 m/s²', {
      width: 720,
      height: 76,
      bg: 'rgba(14, 10, 6, 0.88)',
      border: 'rgba(222, 152, 32, 0.78)',
      color: '#e6b868',
      fontSize: 24,
    });
    this.blockedSprite.name = 'blocked_zone_label';
    this.blockedSprite.visible = false;
    this.overlayGroup.add(this.blockedSprite);

    this.twinCallout = createTwinDmsCallout(this.container);
    this.overlayGroup.add(this.twinCallout);
  }

  _scaleBillboard(sprite, heightPerMeter, minH, maxH) {
    const dist = this.camera.position.distanceTo(sprite.position);
    const h = clamp(dist * heightPerMeter, minH, maxH);
    const aspect = sprite.userData.aspect || 4.0;
    sprite.scale.set(h * aspect, h, 1);
  }

  _updateOverlays(state, dtSec) {
    if (!state || !state.mw || !state.ego || !state.road) return;

    const mw = state.mw;
    const phase = mw.phase;
    const road = state.road;
    const laneW = road.lane_width_mm > 0 ? road.lane_width_mm * 0.001 : 3.75;
    const shoulderW = road.shoulder_width_mm > 0 ? road.shoulder_width_mm * 0.001 : 3.0;
    const nLanes = road.n_lanes > 0 ? road.n_lanes : 2;
    const kappa = ((road.curv_upm && road.curv_upm[0]) || 0) * 1e-6;
    const egoX = -state.ego.d_mm * 0.001;
    const egoZ = this.egoGroup.position.z;

    const rightTravelEdge = 0.5 * laneW;
    const shoulderCenterX = rightTravelEdge + 0.5 * shoulderW;
    const laneCenters = [];
    for (let k = nLanes - 1; k >= 0; k--) laneCenters.push(-k * laneW);

    let currLaneIdx = 0;
    let bestDist = Infinity;
    for (let i = 0; i < laneCenters.length; i++) {
      const d = Math.abs(egoX - laneCenters[i]);
      if (d < bestDist) {
        bestDist = d;
        currLaneIdx = i;
      }
    }
    const currLaneCenterX = laneCenters[currLaneIdx];
    const onShoulder = egoX > rightTravelEdge - 0.15;
    const hasRightTarget = !onShoulder;
    const nextRightX =
      currLaneIdx < laneCenters.length - 1 ? laneCenters[currLaneIdx + 1] : shoulderCenterX;
    const nextTargetWidth = currLaneIdx < laneCenters.length - 1 ? laneW : shoulderW;

    if (phase === 'RMF_LANE_CHANGE' && this._lastPhase !== 'RMF_LANE_CHANGE') {
      this._lcTargetX = nextRightX;
    } else if (phase !== 'RMF_LANE_CHANGE') {
      this._lcTargetX = null;
    }
    this._lastPhase = phase;

    const blendTarget = phase === 'RMF_LANE_CHANGE' ? 1 : 0;
    const blendAlpha = 1 - Math.exp(-5.0 * clamp(dtSec || 1 / 60, 0.001, 0.1));
    this._pathCurveBlend = lerp(this._pathCurveBlend, blendTarget, blendAlpha);

    const showPath = phase === 'RMF_HOLD' || phase === 'RMF_LANE_CHANGE' || phase === 'RMF_STOPPING';
    this._plannedPathActive = showPath;
    this.plannedPathMesh.visible = showPath;
    if (showPath) {
      const targetX = this._lcTargetX !== null ? this._lcTargetX : egoX;
      const startDs = 2.6;
      const endDs = 58.0;
      const curveEndDs = 30.0;
      const curveBlend = this._pathCurveBlend;
      const startX = egoX;

      updateDynamicRibbonGeometry(
        this.plannedPathMesh.geometry,
        this.pathSegments,
        0.52,
        0.025,
        (t) => {
          const ds = lerp(startDs, endDs, t);
          let latX = startX;
          if (curveBlend > 0.005) {
            const u = clamp((ds - startDs) / (curveEndDs - startDs), 0, 1);
            const s = u * u * (3 - 2 * u);
            latX = lerp(startX, targetX, s * curveBlend);
          }
          const curveDx = kappa !== 0 ? -0.5 * kappa * ds * ds : 0;
          return { x: latX + curveDx, z: egoZ - ds };
        },
        true
      );
    }

    const showLcWaiting = phase === 'RMF_HOLD' && hasRightTarget;
    this.lcWaitBranchMesh.visible = showLcWaiting;
    this.lcWaitSprite.visible = showLcWaiting;
    if (showLcWaiting) {
      const bStart = 6.0;
      const bEnd = 36.0;
      const turnSpan = 18.0;
      updateDynamicRibbonGeometry(
        this.lcWaitBranchMesh.geometry,
        this.pathSegments,
        0.16,
        0.028,
        (t) => {
          const ds = lerp(bStart, bEnd, t);
          const u = clamp((ds - bStart) / turnSpan, 0, 1);
          const s = u * u * (3 - 2 * u);
          const laneX = lerp(currLaneCenterX, nextRightX, s);
          const curveDx = kappa !== 0 ? -0.5 * kappa * ds * ds : 0;
          return { x: laneX + curveDx, z: egoZ - ds };
        },
        true
      );

      const labelDs = 15.5;
      const labelU = clamp((labelDs - bStart) / turnSpan, 0, 1);
      const labelS = labelU * labelU * (3 - 2 * labelU);
      const labelX = lerp(currLaneCenterX, nextRightX, labelS) - 0.5 * kappa * labelDs * labelDs;
      this.lcWaitSprite.position.set(labelX, 0.92, egoZ - labelDs);
      this._scaleBillboard(this.lcWaitSprite, 0.036, 0.48, 0.92);
    }

    const isBlocked =
      (phase === 'RMF_HOLD' || phase === 'RMF_LANE_CHANGE') &&
      hasRightTarget &&
      (mw.rear_decel_req_mm_s2 === REAR_BLOCKED_SENTINEL || mw.rear_decel_req_mm_s2 > REAR_DECEL_LIMIT_MM_S2);
    this._blockedActive = isBlocked;
    this.blockedZoneMesh.visible = isBlocked;
    this.blockedSprite.visible = isBlocked;
    if (isBlocked) {
      const zBackDs = -7.0;
      const zFrontDs = 27.0;
      updateDynamicRibbonGeometry(
        this.blockedZoneMesh.geometry,
        this.blockedSegments,
        nextTargetWidth * 0.42,
        0.024,
        (t) => {
          const ds = lerp(zBackDs, zFrontDs, t);
          const curveDx = kappa !== 0 ? -0.5 * kappa * ds * ds : 0;
          return { x: nextRightX + curveDx, z: egoZ - ds };
        },
        false
      );

      const bLabelDs = 17.0;
      const bLabelX = nextRightX - 0.5 * kappa * bLabelDs * bLabelDs;
      this.blockedSprite.position.set(bLabelX, 2.65, egoZ - bLabelDs);
      this._scaleBillboard(this.blockedSprite, 0.042, 0.62, 1.25);
    }

    if (this.pvfx) {
      this.pvfx.update(state, dtSec, {
        egoX,
        egoZ,
        kappa,
        laneW,
        shoulderW,
        phase,
        currLaneCenterX,
        nextRightX,
        nextTargetWidth,
        hasRightTarget,
      });
    }
  }

  _animateOverlays(dtSec) {
    const dt = clamp(dtSec || 0, 0, 0.1);
    this._animTime += dt;

    // Only ADAS holographic trajectory chevrons animate (ZERO world-texture UV scrolling!)
    if (this._plannedPathActive && this.plannedPathTex) {
      this.plannedPathTex.offset.y = ((this.plannedPathTex.offset.y - dt * 1.35) % 1 + 1) % 1;
    }
    if (this.lcWaitBranchMesh && this.lcWaitBranchMesh.visible && this.lcWaitTex) {
      this.lcWaitTex.offset.y = ((this.lcWaitTex.offset.y - dt * 0.65) % 1 + 1) % 1;
    }
    if (this._blockedActive && this.blockedZoneMat) {
      this.blockedZoneMat.opacity = 0.68 + 0.14 * (0.5 + 0.5 * Math.sin(this._animTime * Math.PI * 3.0));
    }
    if (this.pvfx) this.pvfx.animate(dt);
    if (this.models.egoMesh && this.models.egoMesh.userData.animate) {
      const hazardClock =
        this.latestState && typeof this.latestState.sim_ms === 'number'
          ? this.latestState.sim_ms * 0.001 + 0.08
          : this._animTime;
      this.models.egoMesh.userData.animate(hazardClock, this.camera);
    }
  }

  _updateTwinCalloutProjection() {
    if (!this.twinCallout) return;
    const data = this.twinCallout.userData;
    const el = data && data.el;
    if (!el) return;

    const fade = data.fadeAlpha || 0;
    if (!this.twinCallout.visible || fade <= 0.02) {
      if (!el.hidden) el.hidden = true;
      return;
    }

    const tx = this.twinGroup.position.x;
    const tz = this.twinGroup.position.z;
    const roofY = (this.models.sedanSize ? this.models.sedanSize.y : 1.45) + 0.08;

    this.camera.updateMatrixWorld();
    this._tmpProjA.set(tx, roofY, tz).project(this.camera);
    this._tmpProjB.set(tx, roofY + 1.05, tz).project(this.camera);

    if (this._tmpProjA.z >= 1 || this._tmpProjA.z <= -1 || tz >= this.camera.position.z - 0.6) {
      if (!el.hidden) el.hidden = true;
      return;
    }

    const w = this._viewW || window.innerWidth;
    const h = this._viewH || window.innerHeight;
    const sx = (this._tmpProjA.x * 0.5 + 0.5) * w;
    const roofSy = (-this._tmpProjA.y * 0.5 + 0.5) * h;
    const topSy = (-this._tmpProjB.y * 0.5 + 0.5) * h;

    if (sx < -140 || sx > w + 140 || roofSy < 24 || roofSy > h + 60) {
      if (!el.hidden) el.hidden = true;
      return;
    }

    const dist = this.camera.position.distanceTo(this._tmpWorldPos.set(tx, roofY, tz));
    const distFade = clamp(1 - (dist - 70) / 55, 0, 1);
    const alpha = fade * distFade;
    if (alpha <= 0.02) {
      if (!el.hidden) el.hidden = true;
      return;
    }

    const leaderH = clamp(roofSy - topSy, 20, 42);
    if (el.hidden) el.hidden = false;
    el.style.opacity = alpha.toFixed(3);
    el.style.transform = `translate3d(${sx.toFixed(1)}px, ${(roofSy - 2).toFixed(1)}px, 0) translate(-50%, -100%)`;
    if (data.leaderEl) data.leaderEl.style.height = `${leaderH.toFixed(1)}px`;
  }

  getEgoScreenBox() {
    if (!this.models.egoLoaded || this.splitMode) return null;
    const w = this._viewW || window.innerWidth;
    const h = this._viewH || window.innerHeight;
    const sz = this.models.sedanSize;
    const ex = this.egoGroup.position.x;
    const ez = this.egoGroup.position.z;
    const hw = sz.x * 0.44;
    const hl = sz.z * 0.44;

    this.camera.updateMatrixWorld();
    let minX = Infinity;
    let maxX = -Infinity;
    let minY = Infinity;
    let maxY = -Infinity;
    let anyInFront = false;

    for (const dx of [-hw, hw]) {
      for (const dy of [0, sz.y]) {
        for (const dz of [-hl, hl]) {
          this._cornerV.set(ex + dx, dy, ez + dz).project(this.camera);
          if (this._cornerV.z > -1 && this._cornerV.z < 1) {
            anyInFront = true;
            const px = (this._cornerV.x * 0.5 + 0.5) * w;
            const py = (-this._cornerV.y * 0.5 + 0.5) * h;
            if (px < minX) minX = px;
            if (px > maxX) maxX = px;
            if (py < minY) minY = py;
            if (py > maxY) maxY = py;
          }
        }
      }
    }

    if (!anyInFront || !Number.isFinite(minX)) return null;
    return { minX, maxX, minY, maxY, vw: w, vh: h };
  }

  _syncVehicles(state, dtSec = 1 / 60) {
    const ego = state.ego;
    const twin = state.twin;
    const kappa = ((state.road && state.road.curv_upm && state.road.curv_upm[0]) || 0) * 1e-6;

    const egoX = -ego.d_mm * 0.001;
    const egoZ = -(this.egoS_m - this.originS_m);
    const egoYaw = ego.heading_urad * 1e-6;
    this.egoGroup.position.set(egoX, 0, egoZ);
    this.egoGroup.rotation.set(0, egoYaw, 0);

    if (this.models.egoMesh && this.models.egoMesh.userData.updateTelemetry) {
      this.models.egoMesh.userData.updateTelemetry(ego, dtSec);
    }

    const twinWorld = this.worldFromTelemetry(twin.s_mm, twin.d_mm, ego.s_mm, kappa);
    const twinYaw = twin.heading_urad * 1e-6 + twinWorld.curveYaw;
    this.twinGroup.position.set(twinWorld.x, 0, twinWorld.z);
    this.twinGroup.rotation.set(0, twinYaw, 0);

    let fade = 0;
    if (this.models.twinMesh && this.models.twinMesh.userData.updateTelemetry) {
      const twinCamDist = this.camera.position.distanceTo(this.twinGroup.position);
      fade = this.models.twinMesh.userData.updateTelemetry(twin, ego, dtSec, this._animTime, twinCamDist);
    }
    if (this.twinCallout) {
      this.twinCallout.userData.redraw(state.twin_checks);
      const inFrontOfCam = twinWorld.z < this.camera.position.z - 0.5;
      this.twinCallout.userData.setFade(inFrontOfCam ? fade : 0);
    }
  }

  _syncTargets(state, dtSec = 1 / 60) {
    const egoS = state.ego.s_mm;
    const egoZ = this.egoGroup.position.z;
    const kappa = ((state.road && state.road.curv_upm && state.road.curv_upm[0]) || 0) * 1e-6;
    const targets = state.targets || [];
    const seenIds = new Set();

    let nearestForHeadSpot = null;
    let nearestDist = Infinity;

    for (const tgt of targets) {
      seenIds.add(tgt.id);
      let entry = this.targetEntries.get(tgt.id);

      if (!entry) {
        if (tgt.kind === 'truck' && this.models.truckLoaded) {
          const totalLenM = tgt.length_mm > 0 ? tgt.length_mm * 0.001 : TRUCK_TARGET_LENGTH_M;
          const totalWidM = tgt.width_mm > 0 ? tgt.width_mm * 0.001 : TRUCK_TARGET_WIDTH_M;
          const group = this.vehicleAssets.createSemiTruck(totalLenM, totalWidM);
          if (group) {
            this.targetsGroup.add(group);
            entry = { group, kind: 'truck', lengthMm: tgt.length_mm, widthMm: tgt.width_mm };
            this.targetEntries.set(tgt.id, entry);
          }
        } else if (tgt.kind === 'car' && this.models.egoLoaded) {
          const totalLenM = tgt.length_mm > 0 ? tgt.length_mm * 0.001 : EGO_TARGET_LENGTH_M;
          const group = this.vehicleAssets.createTrafficCar(totalLenM);
          if (group) {
            this.targetsGroup.add(group);
            entry = { group, kind: 'car', lengthMm: tgt.length_mm };
            this.targetEntries.set(tgt.id, entry);
          }
        }
      }

      if (entry) {
        const pos = this.worldFromTelemetry(tgt.s_mm, tgt.d_mm, egoS, kappa);
        entry.group.position.set(pos.x, 0, pos.z);
        entry.group.rotation.set(0, pos.curveYaw, 0);
        if (entry.group.userData && entry.group.userData.updateMotion) {
          entry.group.userData.updateMotion(Math.max(0, (tgt.speed_mm_s || 0) * 0.001), dtSec, this.camera);
        }
        const d = Math.hypot(pos.x - this.egoGroup.position.x, pos.z - egoZ);
        if (d < nearestDist && d < 85) {
          nearestDist = d;
          nearestForHeadSpot = { entry, pos };
        }
      }
    }

    if (nearestForHeadSpot) {
      const fz = nearestForHeadSpot.entry.group.userData?.frontZ ?? -4.0;
      const px = nearestForHeadSpot.pos.x;
      const pz = nearestForHeadSpot.pos.z + fz;
      this.targetHeadSpot.visible = true;
      this.targetHeadSpot.position.set(px, 0.85, pz);
      this.targetHeadSpotTarget.position.set(px, 0.0, pz - 26.0);
      this.targetHeadSpotTarget.updateMatrixWorld();
    } else {
      this.targetHeadSpot.visible = false;
    }

    for (const [id, entry] of this.targetEntries.entries()) {
      if (!seenIds.has(id)) {
        this.targetsGroup.remove(entry.group);
        this.targetEntries.delete(id);
      }
    }
  }

  /**
   * Advance ego longitudinal distance & floating origin BEFORE director computes camera pose
   * so camera and ego share the exact same world Z on every single frame (zero 1-frame lag!).
   */
  advanceOrigin(state, dtSec = 1 / 60) {
    if (!state || !state.ego) return;
    let nextS_m;
    if (typeof state.ego.s_mm === 'number' && Number.isFinite(state.ego.s_mm)) {
      nextS_m = state.ego.s_mm * 0.001;
    } else {
      this._integratedS_m += Math.max(0, (state.ego.speed_mm_s || 0) * 0.001) * clamp(dtSec, 0, 0.1);
      nextS_m = this._integratedS_m;
    }

    if (!this._egoSInitialized) {
      this.egoS_m = nextS_m;
      this.originS_m = Math.floor(nextS_m / CHUNK_LEN_M) * CHUNK_LEN_M;
      this._egoSInitialized = true;
    } else {
      const jumpM = Math.abs(nextS_m - this.egoS_m);
      this.egoS_m = nextS_m;
      if (jumpM > 100.0) {
        const prevOrigin = this.originS_m;
        this.originS_m = Math.floor(nextS_m / CHUNK_LEN_M) * CHUNK_LEN_M;
        const deltaZ = this.originS_m - prevOrigin;
        this.cameraInitialized = false;
        this._shiftFx(deltaZ);
        if (this._onOriginShift) this._onOriginShift(deltaZ);
      } else if (Math.abs(this.egoS_m - this.originS_m) > FLOATING_ORIGIN_LIMIT_M) {
        const prevOrigin = this.originS_m;
        const nextOrigin = Math.floor(this.egoS_m / CHUNK_LEN_M) * CHUNK_LEN_M;
        const deltaZ = nextOrigin - prevOrigin;
        this.originS_m = nextOrigin;
        this.cameraPos.z += deltaZ;
        this.cameraLook.z += deltaZ;
        this._shiftFx(deltaZ);
        if (this._onOriginShift) this._onOriginShift(deltaZ);
      }
    }

    const egoX = -state.ego.d_mm * 0.001;
    const egoZ = -(this.egoS_m - this.originS_m);
    this.egoGroup.position.set(egoX, 0, egoZ);
    this._originAdvancedThisTick = true;
  }

  updateState(state, dtSec = 1 / 60) {
    if (!state || !state.ego || !state.road) return;
    this.latestState = state;

    const road = state.road;
    const laneW = road.lane_width_mm > 0 ? road.lane_width_mm * 0.001 : 3.75;
    const shoulderW = road.shoulder_width_mm > 0 ? road.shoulder_width_mm * 0.001 : 3.0;
    const nLanes = road.n_lanes > 0 ? road.n_lanes : 2;
    this._buildChunkedWorld(nLanes, laneW, shoulderW);

    if (!this._originAdvancedThisTick) {
      this.advanceOrigin(state, dtSec);
    }
    this._originAdvancedThisTick = false;

    const kappa = ((road.curv_upm && road.curv_upm[0]) || 0) * 1e-6;
    const egoX = -state.ego.d_mm * 0.001;
    const egoZ = -(this.egoS_m - this.originS_m);

    // 3. Position Ego, Twin, Targets, and Static Chunks in ONE unified world frame
    this.egoGroup.position.set(egoX, 0, egoZ);
    this._syncChunks(this.egoS_m);

    // Sky dome & far distant hills follow ego Z (infinitely far backdrop!)
    this.skyGroup.position.set(0, 0, egoZ);
    this.distantHills.position.set(0, 0, egoZ);
    if (this.farHills) this.farHills.position.set(0, 0, egoZ);

    // 4. Camera follows ego in true world space (FOV 52° default, or director override)
    const lookCurveDx = kappa !== 0 ? -0.5 * kappa * (22.0 * 22.0) : 0;
    const desiredPosX = Math.max(egoX + this.cameraOffset.x, -5.1);
    const desiredPosY = this.cameraOffset.y;
    const desiredPosZ = egoZ + this.cameraOffset.z;
    const desiredLookX = egoX + this.cameraLookOffset.x + lookCurveDx;
    const desiredLookY = this.cameraLookOffset.y;
    const desiredLookZ = egoZ + this.cameraLookOffset.z;

    if (this.cameraOverride) {
      this.cameraPos.copy(this.cameraOverride.pos);
      this.cameraLook.copy(this.cameraOverride.look);
      if (this.cameraOverride.fov && Math.abs(this.camera.fov - this.cameraOverride.fov) > 0.05) {
        this.camera.fov = this.cameraOverride.fov;
        this.camera.updateProjectionMatrix();
      }
      if (this.cameraOverride.exposure !== undefined) {
        this.post.setExposure(this.cameraOverride.exposure);
      }
    } else {
      if (Math.abs(this.camera.fov - 52) > 0.05) {
        this.camera.fov = 52;
        this.camera.updateProjectionMatrix();
      }
      this.post.setExposure(LOOK_V3 ? 0.85 : this.post.baseExposure * 0.85);
      if (!this.cameraInitialized) {
        this.cameraPos.set(desiredPosX, desiredPosY, desiredPosZ);
        this.cameraLook.set(desiredLookX, desiredLookY, desiredLookZ);
        this.cameraInitialized = true;
      } else {
        const dt = Math.min(Math.max(dtSec, 0.001), 0.1);
        const posAlpha = 1 - Math.exp(-5.5 * dt);
        const lookAlpha = 1 - Math.exp(-6.8 * dt);
        this.cameraPos.x = lerp(this.cameraPos.x, desiredPosX, posAlpha);
        this.cameraPos.y = lerp(this.cameraPos.y, desiredPosY, posAlpha);
        // Lock camera Z rigidly to ego Z (zero elastic lag/speed distortion!)
        this.cameraPos.z = desiredPosZ;
        this.cameraLook.x = lerp(this.cameraLook.x, desiredLookX, lookAlpha);
        this.cameraLook.y = lerp(this.cameraLook.y, desiredLookY, lookAlpha);
        this.cameraLook.z = desiredLookZ;
      }
    }

    this.camera.position.copy(this.cameraPos);
    this.camera.lookAt(this.cameraLook);
    this._applyNearHide();

    this._syncLampSpotLights();
    this._syncVehicles(state, dtSec);
    this._syncTargets(state, dtSec);
    this._updateOverlays(state, dtSec);
    this._updateMotionTracker(state, dtSec);

    for (const hook of this._overlayHooks) {
      hook(state, dtSec, this);
    }
  }

  /**
   * Director crane/orbit: hide sign gantries and portal gantries within 18 m of the camera so no
   * beam crosses the frame. Sign gantry visibility is re-derived every frame in _syncChunks.
   */
  _applyNearHide() {
    const shot = this.cameraOverride && this.cameraOverride.shot;
    const active = shot === 'crane' || shot === 'orbit';
    const camZ = this.camera.position.z;
    if (active) {
      for (const g of this.gantries) {
        if (Math.abs(g.position.z - camZ) < 18) g.visible = false;
      }
    }
    const dummy = this._tmpDummy;
    for (const ch of this.chunks) {
      if (!ch.portalSteel || !ch.portalLocalZ) continue;
      const keep = ch.portalLocalZ.filter((z) => !active || Math.abs(ch.group.position.z + z - camZ) >= 18);
      const key = keep.join(',');
      if (key === ch.portalKey) continue;
      ch.portalKey = key;
      for (let i = 0; i < keep.length; i++) {
        dummy.position.set(0, 0, keep[i]);
        dummy.rotation.set(0, 0, 0);
        dummy.scale.set(1, 1, 1);
        dummy.updateMatrix();
        ch.portalSteel.setMatrixAt(i, dummy.matrix);
        ch.portalLed.setMatrixAt(i, dummy.matrix);
      }
      ch.portalSteel.count = keep.length;
      ch.portalLed.count = keep.length;
      ch.portalSteel.instanceMatrix.needsUpdate = true;
      ch.portalLed.instanceMatrix.needsUpdate = true;
    }
  }

  setCameraOverride(override) {
    this.cameraOverride = override || null;
  }

  setSplitMode(enabled) {
    this.splitMode = Boolean(enabled);
    this._handleResize();
  }

  getHazardFlashOn() {
    return Boolean(this.models.egoMesh?.userData?.state?.hazardFlashOn);
  }

  getHazardsActive() {
    return Boolean(this.models.egoMesh?.userData?.state?.hazardsActive);
  }

  isBlocked() {
    return Boolean(this._blockedActive);
  }

  countRealLights() {
    let n = 0;
    this.scene.traverse((o) => {
      if (o.isLight) n++;
    });
    return n;
  }

  _updateCubeEnv() {
    if (!this.cubeCamera || this.cubeInterval <= 0 || !this.models.egoLoaded || this.debugNormals) {
      return;
    }
    if (this._cubeFrame % this.cubeInterval === 0) {
      this.cubeCamera.position.set(this.egoGroup.position.x, 1.15, this.egoGroup.position.z);
      const prevEgoVis = this.egoGroup.visible;
      const prevTwinVis = this.twinGroup.visible;
      const prevOverlayVis = this.overlayGroup.visible;
      const prevHillsVis = this.distantHills.visible;
      const prevFogDensity = this.scene.fog ? this.scene.fog.density : 0.0128;

      this.egoGroup.visible = false;
      this.twinGroup.visible = false;
      this.overlayGroup.visible = false;
      this.distantHills.visible = false;
      if (this.scene.fog) this.scene.fog.density = 0.0022;

      // Hide dense micro-meshes, terrain, and gantries during 32x32 cube capture (< 0.3 ms total) & show warm lamp cards!
      const prevGantryVis = [];
      for (let g = 0; g < this.gantries.length; g++) {
        prevGantryVis.push(this.gantries[g].visible);
        this.gantries[g].visible = false;
      }
      const prevLampVis = [];
      for (let c = 0; c < this.chunks.length; c++) {
        const ch = this.chunks[c];
        ch.leftEdgeMesh.visible = false;
        ch.rightEdgeMesh.visible = false;
        if (ch.dashInst) ch.dashInst.visible = false;
        ch.studHousings.visible = false;
        ch.whiteStudLenses.visible = false;
        ch.amberStudLenses.visible = false;
        ch.barrierReflectors.visible = false;
        ch.guardPosts.visible = false;
        ch.railReflectors.visible = false;
        ch.lampPolesInst.visible = false;
        ch.distPostsInst.visible = false;
        ch.distRefsInst.visible = false;
        ch.leftTerrainMesh.visible = false;
        ch.rightTerrainMesh.visible = false;
        ch.grassTufts.visible = false;
        ch.shrubsInst.visible = false;
        for (let v = 0; v < ch.treeMeshes.length; v++) ch.treeMeshes[v].visible = false;
        for (let i = 0; i < ch.lamps.length; i++) {
          prevLampVis.push(ch.lamps[i].pool.visible);
          ch.lamps[i].pool.visible = false;
          ch.lamps[i].streak.visible = false;
          ch.lamps[i].cubeRefl.visible = true;
        }
      }

      this.cubeCamera.update(this.renderer, this.scene);

      for (let g = 0; g < this.gantries.length; g++) {
        this.gantries[g].visible = prevGantryVis[g];
      }
      let lvIdx = 0;
      for (let c = 0; c < this.chunks.length; c++) {
        const ch = this.chunks[c];
        ch.leftEdgeMesh.visible = true;
        ch.rightEdgeMesh.visible = true;
        if (ch.dashInst) ch.dashInst.visible = true;
        ch.studHousings.visible = true;
        ch.whiteStudLenses.visible = true;
        ch.amberStudLenses.visible = true;
        ch.barrierReflectors.visible = true;
        ch.guardPosts.visible = true;
        ch.railReflectors.visible = true;
        ch.lampPolesInst.visible = true;
        ch.distPostsInst.visible = true;
        ch.distRefsInst.visible = true;
        ch.leftTerrainMesh.visible = true;
        ch.rightTerrainMesh.visible = true;
        ch.grassTufts.visible = true;
        ch.shrubsInst.visible = true;
        for (let v = 0; v < ch.treeMeshes.length; v++) ch.treeMeshes[v].visible = true;
        for (let i = 0; i < ch.lamps.length; i++) {
          const pv = prevLampVis[lvIdx++];
          ch.lamps[i].pool.visible = pv;
          ch.lamps[i].streak.visible = pv;
          ch.lamps[i].cubeRefl.visible = false;
        }
      }

      this.egoGroup.visible = prevEgoVis;
      this.twinGroup.visible = prevTwinVis;
      this.overlayGroup.visible = prevOverlayVis;
      this.distantHills.visible = prevHillsVis;
      if (this.scene.fog) this.scene.fog.density = prevFogDensity;
    }
    this._cubeFrame++;
  }

  render(dtSec = 1 / 60) {
    if (this.pointCloudMat) {
      const u = this.pointCloudMat.uniforms;
      u.uTime.value += Math.min(Math.max(dtSec, 0), 0.1);
      u.uEgo.value.copy(this.egoGroup.position);
    }
    this._animateOverlays(dtSec);
    this._updateCubeEnv();

    if (this.splitMode && this.latestState) {
      this._renderSplit();
    } else {
      this.post.render();
      this._updateTwinCalloutProjection();
    }
    if (this.pvfx) this.pvfx.layoutLabels();
  }

  _shiftFx(deltaZ) {
    if (this._frozenTwinCam) this._frozenTwinCam.position.z += deltaZ;
    if (this.pvfx && this.pvfx.twinFx) this.pvfx.twinFx.position.z += deltaZ;
  }

  /** Split view: snapshot + 60% desaturate pass for the frozen left half (after the twin crash). */
  _ensureFreezeAssets(pw, ph) {
    if (!this._freezeRT) {
      this._freezeRT = new THREE.WebGLRenderTarget(pw, ph, { type: THREE.HalfFloatType });
      this._freezeMat = new THREE.ShaderMaterial({
        uniforms: { tSnap: { value: this._freezeRT.texture }, uDesat: { value: 0.6 } },
        vertexShader: /* glsl */ `
          varying vec2 vUv;
          void main() { vUv = uv; gl_Position = vec4(position.xy, 0.0, 1.0); }
        `,
        fragmentShader: /* glsl */ `
          uniform sampler2D tSnap;
          uniform float uDesat;
          varying vec2 vUv;
          void main() {
            vec4 c = texture2D(tSnap, vUv);
            float l = dot(c.rgb, vec3(0.2126, 0.7152, 0.0722));
            gl_FragColor = vec4(mix(c.rgb, vec3(l), uDesat), 1.0);
            #include <tonemapping_fragment>
            #include <colorspace_fragment>
          }
        `,
        depthTest: false,
        depthWrite: false,
      });
      this._freezeQuad = new THREE.Mesh(new THREE.PlaneGeometry(2, 2), this._freezeMat);
      this._freezeQuad.frustumCulled = false;
      this._freezeOrtho = new THREE.OrthographicCamera(-1, 1, 1, -1, 0, 1);
    } else if (this._freezeRT.width !== pw || this._freezeRT.height !== ph) {
      this._freezeRT.setSize(pw, ph);
    }
  }

  _renderSplit() {
    const w = this._viewW || window.innerWidth;
    const h = Math.max(1, this._viewH || window.innerHeight);
    const halfW = Math.floor(w * 0.5);
    const rightW = w - halfW;

    // Freeze bookkeeping: request comes from the twin-crash rising edge; a replay restart unfreezes
    const pv = this.pvfx;
    if (pv && pv.freezeRequested) {
      pv.freezeRequested = false;
      this._leftFreezePending = true;
    }
    if (pv && pv._twinCrashed === false && (this._leftFrozen || this._leftFreezePending)) {
      this._leftFrozen = false;
      this._leftFreezePending = false;
      this._frozenTwinCam = null;
    }

    const tx = this.twinGroup.position.x;
    const tz = this.twinGroup.position.z;
    const tyaw = this.twinGroup.rotation.y;
    const fwdX = -Math.sin(tyaw);
    const fwdZ = -Math.cos(tyaw);
    this.twinCamera.aspect = halfW / h;
    this.twinCamera.updateProjectionMatrix();
    this.twinCamera.position.set(Math.max(tx - fwdX * 8.2 - 1.1, -5.2), 2.95, tz - fwdZ * 8.2);
    this.twinCamera.lookAt(tx + fwdX * 16.0 + 0.6, 0.95, tz + fwdZ * 16.0);

    this.camera.aspect = rightW / h;
    this.camera.updateProjectionMatrix();

    const prevScissorTest = this.renderer.getScissorTest();
    this.renderer.setScissorTest(true);

    // LEFT: TODAY'S CAR
    const prevEgoVis = this.egoGroup.visible;
    const prevOverlayVis = this.overlayGroup.visible;
    this.egoGroup.visible = false;
    this.overlayGroup.visible = false;
    if (this.models.twinMesh?.userData?.setForceVisible) {
      this.models.twinMesh.userData.setForceVisible(true);
    }
    if (this._leftFreezePending) {
      // Crash frame: capture the left half once, then stop updating that camera
      const pr = this.renderer.getPixelRatio();
      this._ensureFreezeAssets(Math.max(1, Math.round(halfW * pr)), Math.max(1, Math.round(h * pr)));
      this.renderer.setScissorTest(false);
      this.renderer.setRenderTarget(this._freezeRT);
      this.renderer.clear();
      this.renderer.render(this.scene, this.twinCamera);
      this.renderer.setRenderTarget(null);
      this.renderer.setScissorTest(true);
      this._frozenTwinCam = this.twinCamera.clone();
      this._leftFrozen = true;
      this._leftFreezePending = false;
    }
    this.renderer.setViewport(0, 0, halfW, h);
    this.renderer.setScissor(0, 0, halfW, h);
    if (this._leftFrozen && this._freezeQuad) {
      this.renderer.render(this._freezeQuad, this._freezeOrtho);
      // impact flash / sparks / shockwave play once on top of the frozen frame
      if (pv && pv.twinFx) {
        const prevAuto = this.renderer.autoClear;
        this.renderer.autoClear = false;
        this.renderer.clearDepth();
        this.renderer.render(pv.twinFx, this._frozenTwinCam);
        this.renderer.autoClear = prevAuto;
      }
    } else {
      this.renderer.render(this.scene, this.twinCamera);
    }

    // RIGHT: MINDWIRE
    this.egoGroup.visible = prevEgoVis;
    this.overlayGroup.visible = prevOverlayVis;
    if (this.models.twinMesh?.userData?.setForceVisible) {
      this.models.twinMesh.userData.setForceVisible(false);
    }
    this.renderer.setViewport(halfW, 0, rightW, h);
    this.renderer.setScissor(halfW, 0, rightW, h);
    this.renderer.render(this.scene, this.camera);

    this.renderer.setScissorTest(prevScissorTest);
    this.renderer.setViewport(0, 0, w, h);

    if (this.twinCallout?.userData?.el) {
      this.twinCallout.userData.el.hidden = true;
    }
  }

  _handleResize() {
    const w = this.container.clientWidth || window.innerWidth;
    const h = Math.max(1, this.container.clientHeight || window.innerHeight);
    this._viewW = w;
    this._viewH = h;
    this.camera.aspect = this.splitMode ? (w * 0.5) / h : w / h;
    this.camera.updateProjectionMatrix();
    this.post.resize(w, h);
  }
}

/* -------------------------------------------------------------------------- */
/*  Real-time NDJSON Fixture Replayer                                         */
/* -------------------------------------------------------------------------- */

export class FixtureReplayer {
  constructor(url) {
    this.url = url;
    this.ready = false;
    this.paused = false;
    this.loopHoldMs = 1500;
    this.hello = null;
    this.states = [];
    this.events = [];
    this.timings = [];
    this.evidences = [];
    this.playMs = 0;
    this.durationMs = 0;
    this.cursor = 0;
  }

  async load() {
    const res = await fetch(this.url, { cache: 'no-store' });
    if (!res.ok) throw new Error(`HTTP ${res.status} fetching ${this.url}`);
    const text = await res.text();
    const lines = text.split('\n');

    const rawStates = [];
    for (let i = 0; i < lines.length; i++) {
      const line = lines[i].trim();
      if (!line) continue;
      let obj;
      try {
        obj = JSON.parse(line);
      } catch {
        continue;
      }
      if (obj.t === 'hello') this.hello = obj;
      else if (obj.t === 'state') rawStates.push(obj);
      else if (obj.t === 'event') this.events.push(obj);
      else if (obj.t === 'timing') this.timings.push(obj);
      else if (obj.t === 'evidence') this.evidences.push(obj);
    }

    const dedup = [];
    for (const st of rawStates) {
      if (dedup.length > 0 && dedup[dedup.length - 1].sim_ms === st.sim_ms) {
        dedup[dedup.length - 1] = st;
      } else {
        dedup.push(st);
      }
    }

    this.states = dedup;
    this.durationMs = dedup.length > 0 ? dedup[dedup.length - 1].sim_ms : 0;
    this.playMs = dedup.length > 0 ? dedup[0].sim_ms : 0;
    this.cursor = 0;
    this.ready = dedup.length > 0;

    return {
      states: this.states.length,
      durationMs: this.durationMs,
      events: this.events.length,
      scenario: this.states[0]?.scenario || 'unknown',
    };
  }

  restart() {
    this.playMs = this.states.length > 0 ? this.states[0].sim_ms : 0;
    this.cursor = 0;
  }

  seek(simMs) {
    if (!this.ready) return;
    const minT = this.states[0].sim_ms;
    this.playMs = clamp(simMs, minT, this.durationMs);
    let lo = 0;
    let hi = this.states.length - 1;
    while (lo < hi) {
      const mid = (lo + hi + 1) >> 1;
      if (this.states[mid].sim_ms <= this.playMs) lo = mid;
      else hi = mid - 1;
    }
    this.cursor = lo;
  }

  sample(dtMs) {
    if (!this.ready) return null;

    if (!this.paused) {
      this.playMs += dtMs;
      if (this.playMs > this.durationMs + this.loopHoldMs) {
        this.restart();
      }
    }

    const t = Math.min(this.playMs, this.durationMs);
    const states = this.states;
    const lastIdx = states.length - 1;

    while (this.cursor < lastIdx - 1 && states[this.cursor + 1].sim_ms <= t) this.cursor++;
    while (this.cursor > 0 && states[this.cursor].sim_ms > t) this.cursor--;

    const s0 = states[this.cursor];
    const s1 = this.cursor < lastIdx ? states[this.cursor + 1] : s0;
    const span = s1.sim_ms - s0.sim_ms;
    if (span <= 0) return s0;

    return interpolateState(s0, s1, clamp((t - s0.sim_ms) / span, 0, 1));
  }
}

function interpolateVehicle(v0, v1, u) {
  return {
    ...v0,
    s_mm: lerp(v0.s_mm, v1.s_mm, u),
    d_mm: lerp(v0.d_mm, v1.d_mm, u),
    heading_urad: lerp(v0.heading_urad, v1.heading_urad, u),
    speed_mm_s: lerp(v0.speed_mm_s, v1.speed_mm_s, u),
    accel_mm_s2: lerp(v0.accel_mm_s2, v1.accel_mm_s2, u),
    lat_accel_mm_s2: lerp(v0.lat_accel_mm_s2, v1.lat_accel_mm_s2, u),
    yaw_rate_urad_s: lerp(v0.yaw_rate_urad_s, v1.yaw_rate_urad_s, u),
    road_wheel_urad: lerp(v0.road_wheel_urad, v1.road_wheel_urad, u),
    hand_wheel_mrad: lerp(v0.hand_wheel_mrad, v1.hand_wheel_mrad, u),
  };
}

function interpolateState(s0, s1, u) {
  const targets = s0.targets.map((t0) => {
    const t1 = s1.targets.find((cand) => cand.id === t0.id);
    if (!t1) return t0;
    return {
      ...t0,
      s_mm: lerp(t0.s_mm, t1.s_mm, u),
      d_mm: lerp(t0.d_mm, t1.d_mm, u),
      speed_mm_s: lerp(t0.speed_mm_s, t1.speed_mm_s, u),
    };
  });

  return {
    ...s0,
    sim_ms: lerp(s0.sim_ms, s1.sim_ms, u),
    ego: interpolateVehicle(s0.ego, s1.ego, u),
    twin: interpolateVehicle(s0.twin, s1.twin, u),
    targets,
  };
}
