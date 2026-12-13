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

/**
 * Single-pass fused ACESFilmic + Vignette + Linear-to-sRGB output shader for ?q=med.
 * Eliminates an extra full-resolution HalfFloat render-target pass (saves ~19 MB/frame bandwidth!).
 */
const FusedOutputVignetteShader = {
  uniforms: {
    tDiffuse: { value: null },
    uOffset: { value: 1.04 },
    uDarkness: { value: 1.12 },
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
      #include <tonemapping_fragment>
      #include <colorspace_fragment>
    }
  `,
};

const VignetteShader = {
  uniforms: {
    tDiffuse: { value: null },
    uOffset: { value: 1.04 },
    uDarkness: { value: 1.12 },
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
      maxDpr: 1.75,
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
    this.baseExposure = 0.85;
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
    const clamped = Math.max(0.75, Math.min(0.95, Number.isFinite(exposure) ? exposure : this.baseExposure));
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
    this.composer.render();
  }
}
