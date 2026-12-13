/**
 * MINDWIRE Track C — Pass 5: Offline MediaPipe FaceLandmarker (10-12 Hz IR-styled PiP).
 *
 * Uses strictly pre-bundled offline files:
 *   - ./vendor/mediapipe/vision_bundle.mjs
 *   - ./vendor/mediapipe/wasm
 *   - ./vendor/mediapipe/face_landmarker.task
 *
 * Starts OFF by default. getFlags() returns null whenever camera is OFF so callers
 * omit eyes_open and face completely (never default false).
 */

const MEDIAPIPE_BUNDLE_URL = './vendor/mediapipe/vision_bundle.mjs';
const MEDIAPIPE_WASM_DIR = './vendor/mediapipe/wasm';
const MEDIAPIPE_MODEL_URL = './vendor/mediapipe/face_landmarker.task';

const DETECT_INTERVAL_MS = 90; // ~11.1 Hz (within 10-12 Hz spec)
const BLINK_CLOSED_THRESHOLD = 0.54;
const EAR_OPEN_THRESHOLD = 0.16;

// Standard MediaPipe 468-point eye contour indices
const LEFT_EYE_IDXS = [33, 133, 159, 145, 160, 144, 158, 153];
const RIGHT_EYE_IDXS = [362, 263, 386, 374, 385, 380, 387, 373];

function dist2D(a, b) {
  return Math.hypot(a.x - b.x, a.y - b.y);
}

function computeEyeAspectRatio(lm, outerIdx, innerIdx, upperIdx, lowerIdx) {
  const outer = lm[outerIdx];
  const inner = lm[innerIdx];
  const upper = lm[upperIdx];
  const lower = lm[lowerIdx];
  if (!outer || !inner || !upper || !lower) return 0.3;
  const horiz = Math.max(dist2D(outer, inner), 1e-4);
  return dist2D(upper, lower) / horiz;
}

function evaluateEyesOpen(result) {
  const landmarks = result && result.faceLandmarks && result.faceLandmarks[0];
  if (!landmarks || landmarks.length === 0) {
    return { face: false, eyesOpen: false, landmarks: null };
  }

  let eyesOpen = true;
  const blend = result.faceBlendshapes && result.faceBlendshapes[0] && result.faceBlendshapes[0].categories;
  if (Array.isArray(blend) && blend.length > 0) {
    let blinkL = null;
    let blinkR = null;
    for (let i = 0; i < blend.length; i++) {
      const cat = blend[i];
      if (cat.categoryName === 'eyeBlinkLeft') blinkL = cat.score;
      else if (cat.categoryName === 'eyeBlinkRight') blinkR = cat.score;
    }
    if (blinkL !== null && blinkR !== null) {
      eyesOpen = !(blinkL > BLINK_CLOSED_THRESHOLD && blinkR > BLINK_CLOSED_THRESHOLD);
      return { face: true, eyesOpen, landmarks };
    }
  }

  // Fallback to landmark Eye Aspect Ratio (EAR)
  const earL = computeEyeAspectRatio(landmarks, 33, 133, 159, 145);
  const earR = computeEyeAspectRatio(landmarks, 362, 263, 386, 374);
  eyesOpen = (earL + earR) * 0.5 > EAR_OPEN_THRESHOLD;
  return { face: true, eyesOpen, landmarks };
}

function drawCornerBrackets(ctx, x, y, w, h, cornerLen, color) {
  const c = Math.min(cornerLen, w * 0.45, h * 0.45);
  ctx.strokeStyle = color;
  ctx.lineWidth = 2;
  ctx.lineCap = 'square';
  ctx.beginPath();
  // Top-left
  ctx.moveTo(x, y + c);
  ctx.lineTo(x, y);
  ctx.lineTo(x + c, y);
  // Top-right
  ctx.moveTo(x + w - c, y);
  ctx.lineTo(x + w, y);
  ctx.lineTo(x + w, y + c);
  // Bottom-right
  ctx.moveTo(x + w, y + h - c);
  ctx.lineTo(x + w, y + h);
  ctx.lineTo(x + w - c, y + h);
  // Bottom-left
  ctx.moveTo(x + c, y + h);
  ctx.lineTo(x, y + h);
  ctx.lineTo(x, y + h - c);
  ctx.stroke();
}

export class MediaPipeEyeTracker {
  constructor(options = {}) {
    this.hud = options.hud || null;
    const slot = this.hud && typeof this.hud.getCameraSlot === 'function' ? this.hud.getCameraSlot() : {};
    this.video = options.video || slot.video || null;
    this.canvas = options.canvas || slot.canvas || null;
    this.toggleBtn = options.toggleBtn || slot.toggleBtn || null;

    this.running = false;
    this.busy = false;
    this.stream = null;
    this.landmarker = null;
    this._latestFlags = null; // null whenever OFF -> omit eyes_open & face
    this._rafId = null;
    this._lastDetectMs = 0;
    this._lastVideoTime = -1;
    this._closedStreak = 0;

    this._onToggleClick = this._handleToggleClick.bind(this);
    if (this.toggleBtn) {
      this.toggleBtn.addEventListener('click', this._onToggleClick);
    }
    this._syncButton();
    if (this.hud) {
      this.hud.setCameraState({ active: false });
    }
  }

  /**
   * Returns { active: true, eyes_open, face } ONLY while camera is running and producing detections;
   * returns null when OFF so wheel messages omit eyes_open and face completely.
   */
  getFlags() {
    if (!this.running || !this._latestFlags) return null;
    return this._latestFlags;
  }

  async _handleToggleClick(ev) {
    ev.preventDefault();
    if (this.busy) return;
    if (this.running) {
      this.stop();
    } else {
      await this.start();
    }
  }

  async _ensureLandmarker() {
    if (this.landmarker) return this.landmarker;
    const mod = await import(MEDIAPIPE_BUNDLE_URL);
    const FilesetResolver = mod.FilesetResolver || (mod.default && mod.default.FilesetResolver);
    const FaceLandmarker = mod.FaceLandmarker || (mod.default && mod.default.FaceLandmarker);
    if (!FilesetResolver || !FaceLandmarker) {
      throw new Error('MediaPipe vision bundle missing FilesetResolver/FaceLandmarker');
    }

    const vision = await FilesetResolver.forVisionTasks(MEDIAPIPE_WASM_DIR);

    const makeOptions = (delegate) => ({
      baseOptions: {
        modelAssetPath: MEDIAPIPE_MODEL_URL,
        delegate,
      },
      runningMode: 'VIDEO',
      numFaces: 1,
      outputFaceBlendshapes: true,
      outputFacialTransformationMatrixes: false,
    });

    try {
      this.landmarker = await FaceLandmarker.createFromOptions(vision, makeOptions('GPU'));
    } catch {
      this.landmarker = await FaceLandmarker.createFromOptions(vision, makeOptions('CPU'));
    }
    return this.landmarker;
  }

  async start() {
    if (this.running || this.busy) return;
    if (!navigator.mediaDevices || typeof navigator.mediaDevices.getUserMedia !== 'function') {
      if (this.hud) this.hud.setCameraState({ active: false, label: 'CAM UNAVAILABLE' });
      this._syncButton();
      return;
    }

    this.busy = true;
    this._latestFlags = null;
    this._syncButton('LOADING...');
    if (this.hud) {
      this.hud.setCameraState({ active: false, label: 'STARTING CAM...' });
    }

    try {
      const stream = await navigator.mediaDevices.getUserMedia({
        video: {
          width: { ideal: 320 },
          height: { ideal: 240 },
          facingMode: 'user',
        },
        audio: false,
      });

      if (!this.busy) {
        for (const track of stream.getTracks()) track.stop();
        return;
      }

      this.stream = stream;
      if (this.video) {
        this.video.srcObject = stream;
        await this.video.play();
      }

      await this._ensureLandmarker();

      if (!this.busy) {
        this.stop();
        return;
      }

      this.running = true;
      this.busy = false;
      this._lastDetectMs = 0;
      this._lastVideoTime = -1;
      this._closedStreak = 0;
      this._syncButton();
      if (this.hud) {
        this.hud.setCameraState({ active: true, label: 'CAM LIVE' });
      }

      this._scheduleLoop();
    } catch (err) {
      console.error('[MINDWIRE] MediaPipe camera start failed:', err);
      this.busy = false;
      this.stop();
      const denied = err && (err.name === 'NotAllowedError' || err.name === 'PermissionDeniedError');
      if (this.hud) {
        this.hud.setCameraState({
          active: false,
          label: denied ? 'CAM DENIED' : 'CAM ERROR',
        });
      }
    }
  }

  stop() {
    this.running = false;
    this.busy = false;
    this._latestFlags = null;
    this._closedStreak = 0;

    if (this._rafId !== null) {
      cancelAnimationFrame(this._rafId);
      this._rafId = null;
    }
    if (this.stream) {
      for (const track of this.stream.getTracks()) {
        try {
          track.stop();
        } catch {
          // ignore
        }
      }
      this.stream = null;
    }
    if (this.video) {
      try {
        this.video.pause();
      } catch {
        // ignore
      }
      this.video.srcObject = null;
    }
    if (this.canvas) {
      const ctx = this.canvas.getContext('2d');
      if (ctx) ctx.clearRect(0, 0, this.canvas.width, this.canvas.height);
    }
    if (this.hud) {
      this.hud.setCameraState({ active: false });
    }
    this._syncButton();
  }

  _scheduleLoop() {
    if (!this.running) return;
    this._rafId = requestAnimationFrame((now) => this._tick(now));
  }

  _tick(now) {
    if (!this.running) return;
    this._scheduleLoop();

    if (now - this._lastDetectMs < DETECT_INTERVAL_MS) return;
    if (!this.video || this.video.readyState < 2 || !this.landmarker) return;
    if (this.video.currentTime === this._lastVideoTime) return;

    this._lastDetectMs = now;
    this._lastVideoTime = this.video.currentTime;

    let result;
    try {
      result = this.landmarker.detectForVideo(this.video, now);
    } catch {
      return;
    }

    const raw = evaluateEyesOpen(result);
    let eyesOpen = raw.eyesOpen;
    if (raw.face && !raw.eyesOpen) {
      this._closedStreak += 1;
      // Ignore single-frame natural blinks (<100 ms); mark closed after 2 consecutive frames (~180 ms)
      if (this._closedStreak < 2) {
        eyesOpen = true;
      }
    } else {
      this._closedStreak = 0;
    }

    this._latestFlags = {
      active: true,
      face: raw.face,
      eyes_open: raw.face ? eyesOpen : false,
    };

    this._renderInfraredPip(raw.landmarks, raw.face, this._latestFlags.eyes_open);

    if (this.hud) {
      this.hud.setCameraState({
        active: true,
        face: this._latestFlags.face,
        eyesOpen: this._latestFlags.eyes_open,
      });
    }
  }

  _renderInfraredPip(landmarks, hasFace, eyesOpen) {
    const canvas = this.canvas;
    const video = this.video;
    if (!canvas || !video) return;
    const ctx = canvas.getContext('2d');
    if (!ctx) return;

    const cw = canvas.width;
    const ch = canvas.height;
    const vw = video.videoWidth || 320;
    const vh = video.videoHeight || 240;

    // Center-square crop from webcam feed
    const cropSize = Math.min(vw, vh);
    const sx = (vw - cropSize) * 0.5;
    const sy = (vh - cropSize) * 0.5;

    ctx.save();
    ctx.clearRect(0, 0, cw, ch);

    // Mirrored dark infrared monochrome image
    ctx.translate(cw, 0);
    ctx.scale(-1, 1);
    ctx.filter = 'grayscale(100%) contrast(1.28) brightness(0.74)';
    ctx.drawImage(video, sx, sy, cropSize, cropSize, 0, 0, cw, ch);
    ctx.filter = 'none';
    ctx.restore();

    // Subtle cool night-IR tint wash + faint horizontal scanlines
    ctx.fillStyle = 'rgba(8, 22, 30, 0.24)';
    ctx.fillRect(0, 0, cw, ch);
    ctx.fillStyle = 'rgba(0, 0, 0, 0.14)';
    for (let y = 0; y < ch; y += 4) {
      ctx.fillRect(0, y, cw, 1);
    }

    // Soft IR vignette
    const vig = ctx.createRadialGradient(cw * 0.5, ch * 0.5, cw * 0.28, cw * 0.5, ch * 0.5, cw * 0.65);
    vig.addColorStop(0, 'rgba(0, 0, 0, 0)');
    vig.addColorStop(1, 'rgba(3, 8, 14, 0.55)');
    ctx.fillStyle = vig;
    ctx.fillRect(0, 0, cw, ch);

    // Map normalized video landmark (0..1) into mirrored square PiP coordinates
    const mapPt = (pt) => {
      const px = pt.x * vw;
      const py = pt.y * vh;
      const nx = (px - sx) / cropSize;
      const ny = (py - sy) / cropSize;
      return {
        x: (1 - nx) * cw,
        y: ny * ch,
      };
    };

    if (hasFace && landmarks) {
      const bracketColor = eyesOpen ? '#3ddc84' : '#f5a623';
      let unionMinX = Infinity;
      let unionMinY = Infinity;
      let unionMaxX = -Infinity;
      let unionMaxY = -Infinity;

      for (const eyeIdxs of [LEFT_EYE_IDXS, RIGHT_EYE_IDXS]) {
        let minX = Infinity;
        let minY = Infinity;
        let maxX = -Infinity;
        let maxY = -Infinity;
        for (const idx of eyeIdxs) {
          const lm = landmarks[idx];
          if (!lm) continue;
          const p = mapPt(lm);
          if (p.x < minX) minX = p.x;
          if (p.y < minY) minY = p.y;
          if (p.x > maxX) maxX = p.x;
          if (p.y > maxY) maxY = p.y;
        }
        if (Number.isFinite(minX)) {
          const padX = Math.max(7, (maxX - minX) * 0.28);
          const padY = Math.max(8, (maxY - minY) * 0.9);
          const bx = Math.max(4, minX - padX);
          const by = Math.max(4, minY - padY);
          const bw = Math.min(cw - 8, maxX - minX + padX * 2);
          const bh = Math.min(ch - 8, maxY - minY + padY * 2);
          drawCornerBrackets(ctx, bx, by, bw, bh, 9, bracketColor);

          if (bx < unionMinX) unionMinX = bx;
          if (by < unionMinY) unionMinY = by;
          if (bx + bw > unionMaxX) unionMaxX = bx + bw;
          if (by + bh > unionMaxY) unionMaxY = by + bh;
        }
      }

      // Outer subtle eye-region tracking frame linking both eyes
      if (Number.isFinite(unionMinX)) {
        ctx.strokeStyle = eyesOpen ? 'rgba(61, 220, 132, 0.35)' : 'rgba(245, 166, 35, 0.4)';
        ctx.lineWidth = 1;
        ctx.strokeRect(
          Math.max(4, unionMinX - 6),
          Math.max(4, unionMinY - 4),
          Math.min(cw - 8, unionMaxX - unionMinX + 12),
          Math.min(ch - 8, unionMaxY - unionMinY + 8)
        );
      }
    } else {
      // Subtle amber search reticle when no face is detected
      drawCornerBrackets(ctx, cw * 0.22, ch * 0.22, cw * 0.56, ch * 0.56, 14, 'rgba(245, 166, 35, 0.72)');
    }

    // Compact IR HUD tag in top-left corner of PiP
    ctx.fillStyle = 'rgba(5, 10, 16, 0.72)';
    ctx.fillRect(6, 6, 36, 16);
    ctx.font = '700 10px ui-monospace, Menlo, Consolas, monospace';
    ctx.fillStyle = hasFace && eyesOpen ? '#3ddc84' : '#f5a623';
    ctx.textAlign = 'left';
    ctx.textBaseline = 'middle';
    ctx.fillText('IR', 11, 14);
  }

  _syncButton(overrideLabel = null) {
    if (!this.toggleBtn) return;
    this.toggleBtn.disabled = this.busy;
    this.toggleBtn.classList.toggle('active', this.running);
    this.toggleBtn.setAttribute('aria-pressed', String(this.running));
    if (overrideLabel) {
      this.toggleBtn.textContent = overrideLabel;
    } else {
      this.toggleBtn.textContent = this.running ? 'CAM ON' : 'CAM OFF';
    }
  }

  destroy() {
    this.stop();
    if (this.toggleBtn) {
      this.toggleBtn.removeEventListener('click', this._onToggleClick);
    }
  }
}
