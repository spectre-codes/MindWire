/**
 * MINDWIRE Track C — "Perception View" world (host/web/perception.js)
 *
 * Road and vehicles stay physical; everything beyond the road is drawn the way the car's sensors
 * see it: a static LiDAR-style point cloud (rolling terrain + tree-shaped clusters), a slow sweep
 * ring from the ego, and a smooth dithered navy sky. Purely visual: no telemetry is invented here.
 * The previous world stays reachable at ?look=v3.
 */

import * as THREE from 'three';

export const LOOK_V3 = new URLSearchParams(window.location.search).get('look') === 'v3';

export const PV = {
  navy: 0x060c17,
  fog: 0x0a1322,
  slate: 0x5f8fa3,
  cyan: 0x18c4e8,
  amber: 0xffa31a,
  red: 0xff2a3a,
};

const SWEEP_PERIOD_S = 1.2;
const SWEEP_RANGE_M = 135.0;

/* ---------------------------------------------------------------------------------------------- */
/*  Point cloud                                                                                   */
/* ---------------------------------------------------------------------------------------------- */

function mulberry32(seed) {
  let a = seed >>> 0;
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

/**
 * Static point cloud for one 200 m chunk (chunk-local coords, z in [-chunkLen, 0]).
 * ~55% ground returns on the rolling terrain, ~45% on tree-shaped clusters (cones + ellipsoids)
 * 15–120 m from the road edge.
 */
export function createPointCloudGeometry({ seed, count, leftEdgeX, rightEdgeX, chunkLen, evalTerrainY, nearBoost = true }) {
  const rand = mulberry32(seed);
  // x1.5 ground density within 40 m of the road (off at q=low): ~46% of ground returns fall there
  const baseCount = count;
  if (nearBoost) count = Math.floor(count + baseCount * 0.55 * 0.46 * 0.5);
  const pos = new Float32Array(count * 3);
  const attr = new Float32Array(count * 2); // x: intensity, y: height factor
  let n = 0;
  const groundN = Math.floor(baseCount * 0.55);
  const nearExtra = count - baseCount;

  const push = (x, y, z, inten, hf) => {
    if (n >= count) return;
    pos[n * 3] = x;
    pos[n * 3 + 1] = y;
    pos[n * 3 + 2] = z;
    attr[n * 2] = inten;
    attr[n * 2 + 1] = hf;
    n++;
  };

  // Ground: denser near the road, thinning outward (like real returns)
  for (let i = 0; i < groundN; i++) {
    const side = rand() < 0.5 ? -1 : 1;
    const edge = side < 0 ? leftEdgeX : rightEdgeX;
    const dist = 1.2 + 120 * Math.pow(rand(), 1.45);
    // Scan-line quantisation along z gives a subtle LiDAR striation
    const zl = -(Math.floor(rand() * chunkLen * 4) / 4 + rand() * 0.05);
    const y = evalTerrainY(side, dist, zl) + 0.06;
    push(edge + side * dist, y, zl, 0.55 + rand() * 0.45, 0.0);
  }

  for (let i = 0; i < nearExtra; i++) {
    const side = rand() < 0.5 ? -1 : 1;
    const edge = side < 0 ? leftEdgeX : rightEdgeX;
    const dist = 1.2 + 38.8 * Math.pow(rand(), 1.15);
    const zl = -(Math.floor(rand() * chunkLen * 4) / 4 + rand() * 0.05);
    push(edge + side * dist, evalTerrainY(side, dist, zl) + 0.06, zl, 0.55 + rand() * 0.45, 0.0);
  }

  // Trees: clustered stands with gaps
  const treePts = baseCount - groundN;
  const treeList = [];
  let budget = treePts;
  while (budget > 0) {
    const side = rand() < 0.5 ? -1 : 1;
    const edge = side < 0 ? leftEdgeX : rightEdgeX;
    const cDist = 15 + 105 * Math.pow(rand(), 1.2);
    const cz = -rand() * chunkLen;
    const members = 2 + Math.floor(rand() * 6);
    for (let m = 0; m < members && budget > 0; m++) {
      const dist = Math.max(15, Math.min(120, cDist + (rand() - 0.5) * 14));
      const zl = Math.max(-chunkLen + 2, Math.min(-2, cz + (rand() - 0.5) * 16));
      const conifer = rand() < 0.55;
      const h = conifer ? 7 + rand() * 9 : 6 + rand() * 6;
      const r = conifer ? 1.6 + rand() * 1.6 : 2.4 + rand() * 2.2;
      const pts = Math.min(budget, Math.floor(160 + h * r * 9));
      treeList.push({ x: edge + side * dist, z: zl, base: evalTerrainY(side, dist, zl), conifer, h, r, pts });
      budget -= pts;
    }
  }
  for (const t of treeList) {
    for (let k = 0; k < t.pts; k++) {
      const a = rand() * Math.PI * 2;
      let x, y, z, hf;
      if (t.conifer) {
        // Cone surface (sqrt for uniform area), short trunk
        const u = Math.sqrt(rand());
        const hh = t.h * (1 - u) + 1.2;
        const rr = t.r * u * (0.85 + rand() * 0.2);
        x = t.x + Math.cos(a) * rr;
        z = t.z + Math.sin(a) * rr;
        y = t.base + hh;
        hf = (hh / (t.h + 1.2));
      } else if (rand() < 0.08) {
        // Trunk
        x = t.x + (rand() - 0.5) * 0.3;
        z = t.z + (rand() - 0.5) * 0.3;
        y = t.base + rand() * t.h * 0.4;
        hf = 0.15;
      } else {
        // Ellipsoid crown
        const cy = Math.max(-1, Math.min(1, rand() * 2 - 1));
        const sy = Math.sqrt(1 - cy * cy);
        const rr = t.r * (0.88 + rand() * 0.14);
        x = t.x + Math.cos(a) * sy * rr;
        z = t.z + Math.sin(a) * sy * rr;
        y = t.base + t.h * 0.62 + cy * t.h * 0.38;
        hf = 0.45 + 0.55 * (cy * 0.5 + 0.5);
      }
      push(x, y, z, 0.7 + rand() * 0.45, hf);
    }
  }

  const geom = new THREE.BufferGeometry();
  geom.setAttribute('position', new THREE.BufferAttribute(pos.subarray(0, n * 3), 3));
  geom.setAttribute('aInfo', new THREE.BufferAttribute(attr.subarray(0, n * 2), 2));
  geom.boundingSphere = new THREE.Sphere(new THREE.Vector3(0, 4, -chunkLen * 0.5), 190);
  return geom;
}

export function createPointCloudMaterial(pixelRatio = 1) {
  return new THREE.ShaderMaterial({
    uniforms: {
      uTime: { value: 0 },
      uEgo: { value: new THREE.Vector3() },
      uPx: { value: pixelRatio },
      uFogColor: { value: new THREE.Color(PV.fog) },
      uFogDensity: { value: 0.0088 },
      uBase: { value: new THREE.Color(0x3d6273) },
      uTop: { value: new THREE.Color(PV.slate) },
      uSweep: { value: new THREE.Color(0x8fd8ea) },
      uRingColor: { value: new THREE.Color(PV.cyan) },
      uRingPhase: { value: 0 },
      uRingAmp: { value: 0 },
    },
    vertexShader: /* glsl */ `
      attribute vec2 aInfo;
      uniform float uTime;
      uniform vec3 uEgo;
      uniform float uPx;
      uniform float uRingPhase;
      varying float vInten;
      varying float vHf;
      varying float vDist;
      varying float vSweep;
      varying float vRing;
      void main() {
        vec4 wp = modelMatrix * vec4(position, 1.0);
        vec4 mv = viewMatrix * wp;
        gl_Position = projectionMatrix * mv;
        float camDist = -mv.z;
        vDist = length(mv.xyz);
        gl_PointSize = clamp(95.0 / max(camDist, 1.0), 1.5, 2.5) * uPx;
        vInten = aInfo.x;
        vHf = aInfo.y;
        // LiDAR sweep: ring expanding from the ego every ${SWEEP_PERIOD_S.toFixed(1)} s, with a decaying wake
        float d = length(wp.xz - uEgo.xz);
        float ph = fract(uTime / ${SWEEP_PERIOD_S.toFixed(2)});
        float r = ph * ${SWEEP_RANGE_M.toFixed(1)};
        float front = exp(-pow((d - r) / 2.2, 2.0));
        float wake = (d < r) ? exp(-(r - d) / 9.0) * 0.35 : 0.0;
        vSweep = (front + wake) * (1.0 - ph * 0.65);
        // eCall ring (driven only while telemetry reports ecall_sent)
        float rr = uRingPhase * 110.0;
        vRing = exp(-pow((d - rr) / 3.0, 2.0)) * (1.0 - uRingPhase);
      }
    `,
    fragmentShader: /* glsl */ `
      uniform vec3 uFogColor;
      uniform float uFogDensity;
      uniform vec3 uBase;
      uniform vec3 uTop;
      uniform vec3 uSweep;
      uniform vec3 uRingColor;
      uniform float uRingAmp;
      varying float vInten;
      varying float vHf;
      varying float vDist;
      varying float vSweep;
      varying float vRing;
      void main() {
        vec2 c = gl_PointCoord - 0.5;
        if (dot(c, c) > 0.25) discard;
        vec3 col = mix(uBase, uTop, clamp(vHf * 1.15, 0.0, 1.0)) * vInten * 0.62;
        col *= mix(1.25, 0.85, smoothstep(10.0, 120.0, vDist)); // near returns slightly brighter
        col += uSweep * vSweep * 0.42;
        col += uRingColor * vRing * uRingAmp * 1.1;
        float fogF = 1.0 - exp(-pow(uFogDensity * vDist, 2.0));
        gl_FragColor = vec4(mix(col, uFogColor, clamp(fogF, 0.0, 1.0)), 1.0);
      }
    `,
    fog: false,
    depthWrite: true,
    transparent: false,
  });
}

/* ---------------------------------------------------------------------------------------------- */
/*  Sky: smooth dithered navy gradient, faint warm horizon glow, ~300 tiny stars, no moon          */
/* ---------------------------------------------------------------------------------------------- */

export function createPerceptionSky(starCount = 300) {
  const group = new THREE.Group();
  group.name = 'perception_sky';
  const dome = new THREE.Mesh(
    new THREE.SphereGeometry(440, 48, 24),
    new THREE.ShaderMaterial({
      side: THREE.BackSide,
      depthWrite: false,
      fog: false,
      uniforms: {
        // faint navy-to-black gradient above the horizon
        uZenith: { value: new THREE.Color(0x010204) },
        uMid: { value: new THREE.Color(0x060d1c) },
        uHorizon: { value: new THREE.Color(PV.fog) },
        uWarm: { value: new THREE.Color(0x2a1d1a) },
      },
      vertexShader: /* glsl */ `
        varying vec3 vDir;
        void main() {
          vDir = normalize(position);
          vec4 p = projectionMatrix * modelViewMatrix * vec4(position, 1.0);
          gl_Position = p.xyww;
        }
      `,
      fragmentShader: /* glsl */ `
        uniform vec3 uZenith; uniform vec3 uMid; uniform vec3 uHorizon; uniform vec3 uWarm;
        varying vec3 vDir;
        float ign(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
        void main() {
          vec3 d = normalize(vDir);
          float e = clamp(d.y, -0.2, 1.0);
          vec3 col = mix(uHorizon, uMid, smoothstep(0.0, 0.18, e));
          col = mix(col, uZenith, smoothstep(0.18, 0.75, e));
          // faint warm glow low on the horizon, strongest ahead (-Z)
          float ahead = 0.55 + 0.45 * max(0.0, -d.z);
          col += uWarm * exp(-max(e, 0.0) * 14.0) * ahead * 0.55;
          col += (ign(gl_FragCoord.xy) - 0.5) / 255.0 * 1.5;
          gl_FragColor = vec4(col, 1.0);
        }
      `,
    })
  );
  dome.frustumCulled = false;
  dome.renderOrder = -10;
  group.add(dome);

  const rand = mulberry32(90210);
  const sp = new Float32Array(starCount * 3);
  const sc = new Float32Array(starCount * 3);
  for (let i = 0; i < starCount; i++) {
    const az = rand() * Math.PI * 2;
    const el = 0.12 + Math.pow(rand(), 0.7) * 1.35;
    const r = 420;
    sp[i * 3] = Math.cos(el) * Math.cos(az) * r;
    sp[i * 3 + 1] = Math.sin(el) * r;
    sp[i * 3 + 2] = Math.cos(el) * Math.sin(az) * r;
    const b = 0.25 + rand() * 0.45;
    sc[i * 3] = b * 0.85;
    sc[i * 3 + 1] = b * 0.92;
    sc[i * 3 + 2] = b;
  }
  const sg = new THREE.BufferGeometry();
  sg.setAttribute('position', new THREE.BufferAttribute(sp, 3));
  sg.setAttribute('color', new THREE.BufferAttribute(sc, 3));
  const stars = new THREE.Points(
    sg,
    new THREE.PointsMaterial({ size: 1, sizeAttenuation: false, vertexColors: true, fog: false, depthWrite: false })
  );
  stars.frustumCulled = false;
  stars.renderOrder = -9;
  group.add(stars);
  return group;
}

/* ---------------------------------------------------------------------------------------------- */
/*  Hero paint: camera-tracked key, cyan-white rim and two slow sliding specular strips            */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Injects a soft key light (above-behind the camera), a cyan-white Fresnel rim (light from behind
 * the car) and two slow "env card" specular strips into a MeshPhysicalMaterial. Returns the uniforms;
 * set uMwTime each frame. Scoped to the hero paint only, so the road is not flooded.
 */
export function applyHeroPaintShader(material, { key = 0.204, rim = 0.385, strip = 0.85, sky = 0.0, cacheKey = 'mw_hero_paint_v2' } = {}) {
  // key -40% (0.34 -> 0.204) and rim -30% (0.55 -> 0.385) vs the first pass: deep metallic, not pale
  const uniforms = {
    uMwTime: { value: 0 },
    uMwKey: { value: key },
    uMwRim: { value: rim },
    uMwStrip: { value: strip },
    uMwSky: { value: sky },
  };
  material.onBeforeCompile = (shader) => {
    Object.assign(shader.uniforms, uniforms);
    shader.fragmentShader = shader.fragmentShader
      .replace(
        'void main() {',
        'uniform float uMwTime;\nuniform float uMwKey;\nuniform float uMwRim;\nuniform float uMwStrip;\nuniform float uMwSky;\nvoid main() {'
      )
      .replace(
        '#include <tonemapping_fragment>',
        /* glsl */ `
        {
          vec3 mwV = normalize(vViewPosition);
          vec3 mwN = normalize(normal);
          // key: above-behind camera (view space +Y,+Z), soft wrap diffuse
          vec3 mwL = normalize(vec3(0.15, 0.75, 0.65));
          float mwKey = clamp((dot(mwN, mwL) + 0.35) / 1.35, 0.0, 1.0);
          gl_FragColor.rgb += diffuseColor.rgb * mwKey * uMwKey;
          // rim: cyan-white light behind the car
          float mwF = pow(1.0 - clamp(dot(mwN, mwV), 0.0, 1.0), 3.0);
          gl_FragColor.rgb += vec3(0.62, 0.9, 1.0) * mwF * uMwRim;
          // two slow sliding specular strips (reflections of overhead cards)
          vec3 mwR = reflect(-mwV, mwN);
          vec3 mwRw = (vec4(mwR, 0.0) * viewMatrix).xyz;
          float mwUp = smoothstep(0.25, 0.75, mwRw.y);
          float mwS1 = exp(-pow((mwRw.z - 0.75 * sin(uMwTime * 0.31)) / 0.045, 2.0));
          float mwS2 = exp(-pow((mwRw.z + 0.6 * sin(uMwTime * 0.23 + 1.7)) / 0.03, 2.0));
          gl_FragColor.rgb += vec3(0.82, 0.95, 1.0) * (mwS1 + 0.6 * mwS2) * mwUp * uMwStrip;
          // glass: faint slate sky reflection so the cabin never reads as a flat black void
          gl_FragColor.rgb += vec3(0.16, 0.26, 0.36) * smoothstep(-0.15, 0.85, mwRw.y) * (0.35 + 0.65 * mwF) * uMwSky;
        }
        #include <tonemapping_fragment>`
      );
  };
  material.customProgramCacheKey = () => cacheKey;
  material.needsUpdate = true;
  return uniforms;
}

/* ---------------------------------------------------------------------------------------------- */
/*  Light portal gantry every 45 m (speed sensation). Merged boxes, one draw call per part.        */
/* ---------------------------------------------------------------------------------------------- */

function mergeBoxGeoms(boxes) {
  const parts = boxes.map(([w, h, d, x, y, z]) => {
    const g = new THREE.BoxGeometry(w, h, d).toNonIndexed();
    g.translate(x, y, z);
    return g;
  });
  let total = 0;
  for (const g of parts) total += g.attributes.position.count;
  const pos = new Float32Array(total * 3);
  const nor = new Float32Array(total * 3);
  let o = 0;
  for (const g of parts) {
    pos.set(g.attributes.position.array, o * 3);
    nor.set(g.attributes.normal.array, o * 3);
    o += g.attributes.position.count;
    g.dispose();
  }
  const out = new THREE.BufferGeometry();
  out.setAttribute('position', new THREE.BufferAttribute(pos, 3));
  out.setAttribute('normal', new THREE.BufferAttribute(nor, 3));
  return out;
}

export function createPortalGantryGeometries(leftX, rightX, height = 6.4) {
  const span = rightX - leftX;
  const cx = (leftX + rightX) * 0.5;
  const steel = mergeBoxGeoms([
    [0.22, height, 0.22, leftX, height * 0.5, 0],
    [0.22, height, 0.22, rightX, height * 0.5, 0],
    [span + 0.22, 0.28, 0.32, cx, height, 0],
  ]);
  // thin cool-white LED line under the beam (below bloom threshold: a crisp line, not a glow ball)
  const led = mergeBoxGeoms([[span - 0.6, 0.035, 0.06, cx, height - 0.16, 0.0]]);
  return { steel, led };
}


/* ---------------------------------------------------------------------------------------------- */
/*  Sparse point-cloud hills 300 m+ out (follows the ego like the sky: a static far backdrop)      */
/* ---------------------------------------------------------------------------------------------- */

export function createPointCloudHills(baseMaterial, count = 9000) {
  const rand = mulberry32(4242);
  const pos = new Float32Array(count * 3);
  const info = new Float32Array(count * 2);
  const ridge = (a) =>
    10 + 9 * Math.sin(a * 3.0 + 0.7) + 6 * Math.sin(a * 7.0 + 2.1) + 3.5 * Math.sin(a * 13.0 + 0.3);
  for (let i = 0; i < count; i++) {
    const a = rand() * Math.PI * 2;
    const r = 300 + rand() * 120;
    const top = Math.max(2, ridge(a) * (0.75 + 0.25 * Math.sin(r * 0.05)));
    const u = Math.pow(rand(), 0.45); // concentrate near the ridge line
    pos[i * 3] = Math.cos(a) * r;
    pos[i * 3 + 1] = top * u - 1.5;
    pos[i * 3 + 2] = Math.sin(a) * r;
    info[i * 2] = 0.45 + rand() * 0.35;
    info[i * 2 + 1] = u * 0.6;
  }
  const g = new THREE.BufferGeometry();
  g.setAttribute('position', new THREE.BufferAttribute(pos, 3));
  g.setAttribute('aInfo', new THREE.BufferAttribute(info, 2));
  const mat = baseMaterial.clone();
  mat.uniforms.uFogDensity.value = 0.0024;
  mat.uniforms.uEgo = baseMaterial.uniforms.uEgo;
  mat.uniforms.uTime = baseMaterial.uniforms.uTime;
  mat.uniforms.uRingAmp = { value: 0 };
  const pts = new THREE.Points(g, mat);
  pts.name = 'lidar_far_hills';
  pts.frustumCulled = false;
  return pts;
}
