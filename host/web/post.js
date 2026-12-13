/**
 * MINDWIRE Track C — Visual Pass 2 Post-Processing Pipeline (host/web/post.js)
 *
 * - outputColorSpace: sRGB, ACESFilmicToneMapping, base exposure 0.85 (per-shot 0.75–0.95)
 * - UnrealBloomPass: threshold 1.0, strength 0.45, radius 0.35
 *   (strictly emissive > 1.0 blooms: lamp heads, headlight lenses, tail/hazard lamps)
 * - Vignette ShaderPass -> SMAAPass -> OutputPass
 */

import * as THREE from 'three';
import { EffectComposer } from 'three/addons/postprocessing/EffectComposer.js';
import { RenderPass } from 'three/addons/postprocessing/RenderPass.js';
import { UnrealBloomPass } from 'three/addons/postprocessing/UnrealBloomPass.js';
import { ShaderPass } from 'three/addons/postprocessing/ShaderPass.js';
import { OutputPass } from 'three/addons/postprocessing/OutputPass.js';
import { LOOK_V3 } from './perception.js';

// Perception View grade: 1.2% animated fine grain + 1/255 IGN dither (display-referred, after tone mapping)
const GRAIN_GLSL = /* glsl */ `
  float mwHash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
  float mwIgn(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
`;

/**
 * Single-pass fused ACESFilmic + Vignette + Linear-to-sRGB output shader for ?q=med.
 * Eliminates an extra full-resolution HalfFloat render-target pass (saves ~19 MB/frame bandwidth!).
 */
const FusedOutputVignetteShader = {
  uniforms: {
    tDiffuse: { value: null },
    uOffset: { value: 1.04 },
    uDarkness: { value: LOOK_V3 ? 1.12 : 0.82 },
    uTime: { value: 0 },
    uGrain: { value: LOOK_V3 ? 0.0 : 0.012 },
  },
  vertexShader: /* glsl */ `
    varying vec2 vUv;
    void main() {
      vUv = uv;
      gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0);
    }
  `,
  fragmentShader: /* glsl */ `
    uniform sampler2D tDiffuse;
    uniform float uOffset;
    uniform float uDarkness;
    uniform float uTime;
    uniform float uGrain;
    varying vec2 vUv;
    ${GRAIN_GLSL}
    void main() {
      vec4 texel = texture2D(tDiffuse, vUv);
      vec2 uv = (vUv - vec2(0.5)) * vec2(uOffset);
      float vig = clamp(1.0 - dot(uv, uv) * 0.36 * uDarkness, 0.38, 1.0);
      gl_FragColor = vec4(texel.rgb * vig, texel.a);
      #include <tonemapping_fragment>
      #include <colorspace_fragment>
      if (uGrain > 0.0) {
        float n = mwHash(gl_FragCoord.xy + fract(uTime * 7.31) * 113.0) - 0.5;
        gl_FragColor.rgb += n * uGrain + (mwIgn(gl_FragCoord.xy) - 0.5) / 255.0;
      }
    }
  `,
};

const GrainShader = {
  uniforms: {
    tDiffuse: { value: null },
    uTime: { value: 0 },
    uGrain: { value: 0.012 },
  },
  vertexShader: /* glsl */ `
    varying vec2 vUv;
    void main() {
      vUv = uv;
      gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0);
    }
  `,
  fragmentShader: /* glsl */ `
    uniform sampler2D tDiffuse;
    uniform float uTime;
    uniform float uGrain;
    varying vec2 vUv;
    ${GRAIN_GLSL}
    void main() {
      vec4 texel = texture2D(tDiffuse, vUv);
      float n = mwHash(gl_FragCoord.xy + fract(uTime * 7.31) * 113.0) - 0.5;
      gl_FragColor = vec4(texel.rgb + n * uGrain + (mwIgn(gl_FragCoord.xy) - 0.5) / 255.0, texel.a);
    }
  `,
};

const VignetteShader = {
  uniforms: {
    tDiffuse: { value: null },
    uOffset: { value: 1.04 },
    uDarkness: { value: LOOK_V3 ? 1.12 : 0.82 },
  },
  vertexShader: /* glsl */ `
    varying vec2 vUv;
    void main() {
      vUv = uv;
      gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0);
    }
  `,
  fragmentShader: /* glsl */ `
    uniform sampler2D tDiffuse;
    uniform float uOffset;
    uniform float uDarkness;
    varying vec2 vUv;
    void main() {
      vec4 texel = texture2D(tDiffuse, vUv);
      vec2 uv = (vUv - vec2(0.5)) * vec2(uOffset);
      float vig = clamp(1.0 - dot(uv, uv) * 0.36 * uDarkness, 0.38, 1.0);
      gl_FragColor = vec4(texel.rgb * vig, texel.a);
    }
  `,
};

export function parseQualityTier(search = window.location.search) {
  const params = new URLSearchParams(search);
  const q = (params.get('q') || 'med').toLowerCase();
  if (q === 'low' || q === 'high') return q;
  return 'med';
}

export function getQualityConfig(tier) {
  if (tier === 'high') {
    return {
      tier: 'high',
      maxDpr: LOOK_V3 ? 1.75 : 2.0,
      cubeSize: 128,
      cubeInterval: 3,
      useSmaa: true,
      bloomStrength: 0.45,
      bloomRadius: 0.35,
      bloomThreshold: 1.0,
      rtSamples: 4,
    };
  }
  if (tier === 'low') {
    return {
      tier: 'low',
      maxDpr: 1.0,
      cubeSize: 0,
      cubeInterval: 0,
      useSmaa: false,
      bloomStrength: 0.35,
      bloomRadius: 0.3,
      bloomThreshold: 1.0,
      rtSamples: 0,
    };
  }
  // Default 'med': tuned for crisp native 1.0x resolution + fused Vignette+ACES+sRGB single output pass + 0.35x bloom
  return {
    tier: 'med',
    maxDpr: 1.0,
    renderScale: 1.0,
    cubeSize: 32,
    cubeInterval: 10,
    useSmaa: false,
    fusedOutput: true,
    bloomScale: 0.35,
    bloomStrength: 0.45,
    bloomRadius: 0.35,
    bloomThreshold: 1.0,
    rtSamples: 0,
  };
}

export class PostPipeline {
  constructor(renderer, scene, camera, width, height, qualityTier = 'med') {
    this.renderer = renderer;
    this.scene = scene;
    this.camera = camera;
    this.config = getQualityConfig(qualityTier);

    // sRGB + ACESFilmic @ base exposure 0.85
    this.baseExposure = LOOK_V3 ? 0.85 : 1.0;
    this.renderer.toneMapping = THREE.ACESFilmicToneMapping;
    this.renderer.toneMappingExposure = this.baseExposure;
    this.renderer.outputColorSpace = THREE.SRGBColorSpace;

    const scale = this.config.renderScale || 1.0;
    const dpr = Math.min(window.devicePixelRatio || 1, this.config.maxDpr) * scale;
    this.renderer.setPixelRatio(dpr);
    this.renderer.setSize(width, height, false);
    this.renderer.domElement.style.width = `${width}px`;
    this.renderer.domElement.style.height = `${height}px`;

    const rt = new THREE.WebGLRenderTarget(
      Math.max(1, Math.round(width * dpr)),
      Math.max(1, Math.round(height * dpr)),
      {
        type: THREE.HalfFloatType,
        samples: this.renderer.capabilities.isWebGL2 ? this.config.rtSamples : 0,
      }
    );

    this.composer = new EffectComposer(this.renderer, rt);
    this.composer.setPixelRatio(dpr);
    this.composer.setSize(width, height);

    this.renderPass = new RenderPass(scene, camera);
    this.composer.addPass(this.renderPass);

    const bScale = this.config.bloomScale || 1.0;
    this.bloomPass = new UnrealBloomPass(
      new THREE.Vector2(Math.max(1, Math.round(width * bScale)), Math.max(1, Math.round(height * bScale))),
      this.config.bloomStrength,
      this.config.bloomRadius,
      this.config.bloomThreshold
    );
    this.composer.addPass(this.bloomPass);

    this.smaaPass = null;
    this.fusedOutputPass = null;
    this.vignettePass = null;
    this.outputPass = null;

    if (this.config.fusedOutput) {
      this.fusedOutputPass = new ShaderPass(FusedOutputVignetteShader);
      this.fusedOutputPass.material.toneMapped = true;
      this.composer.addPass(this.fusedOutputPass);
    } else {
      this.vignettePass = new ShaderPass(VignetteShader);
      this.composer.addPass(this.vignettePass);
      this.outputPass = new OutputPass();
      this.composer.addPass(this.outputPass);
      this.grainPass = null;
      if (!LOOK_V3) {
        this.grainPass = new ShaderPass(GrainShader);
        this.composer.addPass(this.grainPass);
      }
      if (this.config.useSmaa) {
        this._attachSmaa(width, height, dpr);
      }
    }
  }

  async _attachSmaa(width, height, dpr) {
    try {
      const mod = await import('three/addons/postprocessing/SMAAPass.js');
      const SMAAPass = mod.SMAAPass;
      if (!SMAAPass) return;
      const smaa = new SMAAPass(Math.max(1, Math.round(width * dpr)), Math.max(1, Math.round(height * dpr)));
      const outIdx = this.composer.passes.indexOf(this.outputPass);
      if (outIdx >= 0) {
        this.composer.passes.splice(outIdx, 0, smaa);
      } else {
        this.composer.addPass(smaa);
      }
      this.smaaPass = smaa;
    } catch {
      // Fallback cleanly without SMAA
    }
  }

  setExposure(exposure) {
    const e = Number.isFinite(exposure) ? exposure : this.baseExposure;
    if (!LOOK_V3) {
      // Perception View: base 1.0; shot exposures (tuned around 0.85) only nudge it
      this.renderer.toneMappingExposure = this.baseExposure * Math.max(0.9, Math.min(1.08, e / 0.85));
      return;
    }
    const clamped = Math.max(0.75, Math.min(0.95, e));
    this.renderer.toneMappingExposure = clamped;
  }

  setCamera(cam) {
    this.camera = cam;
    this.renderPass.camera = cam;
  }

  resize(width, height) {
    const scale = this.config.renderScale || 1.0;
    const dpr = Math.min(window.devicePixelRatio || 1, this.config.maxDpr) * scale;
    this.renderer.setPixelRatio(dpr);
    this.renderer.setSize(width, height, false);
    this.renderer.domElement.style.width = `${width}px`;
    this.renderer.domElement.style.height = `${height}px`;
    this.composer.setPixelRatio(dpr);
    this.composer.setSize(width, height);
    const bScale = this.config.bloomScale || 1.0;
    this.bloomPass.setSize(
      Math.max(1, Math.round(width * bScale)),
      Math.max(1, Math.round(height * bScale))
    );
    if (this.vignettePass?.uniforms?.uResolution) {
      this.vignettePass.uniforms.uResolution.value.set(
        Math.max(1, Math.round(width * dpr)),
        Math.max(1, Math.round(height * dpr))
      );
    }
    if (this.smaaPass && typeof this.smaaPass.setSize === 'function') {
      this.smaaPass.setSize(Math.max(1, Math.round(width * dpr)), Math.max(1, Math.round(height * dpr)));
    }
  }

  render() {
    this._grainT = (this._grainT || 0) + 1 / 60;
    if (this.fusedOutputPass) this.fusedOutputPass.uniforms.uTime.value = this._grainT;
    if (this.grainPass) this.grainPass.uniforms.uTime.value = this._grainT;
    this.composer.render();
  }
}
