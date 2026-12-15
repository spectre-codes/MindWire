/**
 * MINDWIRE Track C — Mouse-X Steering Input (60 Hz over /ws).
 *
 * Default mode: absolute mouse steering over canvas (src: "mouse").
 * Legacy pointer-lock mode: ?mouse=lock.
 *
 * Sign convention (ISO 8855):
 *   - Cursor LEFT  => positive wheel_mrad (steer left)
 *   - Cursor RIGHT => negative wheel_mrad (steer right)
 *   - No keyboard key may ever steer.
 */

const SEND_HZ = 60;
const SEND_INTERVAL_MS = 1000 / SEND_HZ;

// Absolute mouse steering constants (default mode)
const MAX_MRAD = 150;
const DEADZONE = 0.01;
const CURVE_EXP = 1.0;
const LOWPASS_TAU_MS = 40;
const RATE_LIMIT_MRAD_S = 2000;
const MAX_DT_S = 0.1;
// Over any HUD control or the CTL drawer the wheel HOLDS its last value (still sent at 60 Hz);
// it never jumps to the cursor position. Steering resumes from the held value when the cursor
// leaves the control.
const HOLD_SELECTOR =
  'button, input, select, textarea, a, label, [role="tab"], #hud-drawer, .hud-drawer, [data-steer-hold]';

// Legacy pointer-lock constants (?mouse=lock)
const LOCK_WHEEL_MIN_MRAD = -1200;
const LOCK_WHEEL_MAX_MRAD = 1200;
const GAIN_MRAD_PER_PX = 1.5;
const MAX_MOVEMENT_PX = 150;
const IGNORE_INITIAL_MOVES = 2;

function clampFloat(val, lo, hi) {
  return val < lo ? lo : val > hi ? hi : val;
}

function clampInt(val, lo, hi) {
  const r = Math.round(val);
  const c = r < lo ? lo : r > hi ? hi : r;
  return c === 0 ? 0 : c;
}

export class MouseSteeringInput {
  constructor(options = {}) {
    this.targetEl = options.targetEl || document.body;
    this.toggleBtn = options.toggleBtn || null;
    this.mode = options.mode === 'lock' ? 'lock' : 'absolute';
    this.enabled = options.enabled !== false;
    this.sensitivity =
      typeof options.sensitivity === 'number' && options.sensitivity > 0
        ? options.sensitivity
        : GAIN_MRAD_PER_PX;
    this.getCameraFlags = typeof options.getCameraFlags === 'function' ? options.getCameraFlags : null;
    this.onWheelFrame = typeof options.onWheelFrame === 'function' ? options.onWheelFrame : null;
    this.onStateChange = typeof options.onStateChange === 'function' ? options.onStateChange : null;

    this.active = false;
    this.wheelMradFloat = 0;
    this._targetMrad = 0;
    this._filteredMrad = 0;
    this.wheelMrad = 0;
    this.seq = 0;

    this._cursorX = null;
    this._cursorInCanvas = false;
    this._windowFocused = typeof document.hasFocus === 'function' ? document.hasFocus() : true;
    this._ignoreMoveCount = 0;
    this._timerId = null;
    this._nextSendAtMs = 0;
    this._lastTickMs = 0;

    this._onToggleClick = this._handleToggleClick.bind(this);
    this._onPointerLockChange = this._handlePointerLockChange.bind(this);
    this._onPointerLockError = this._handlePointerLockError.bind(this);
    this._onMouseMove = this._handleMouseMove.bind(this);
    this._onPointerDown = this._handlePointerDown.bind(this);
    this._onMouseLeave = this._handleMouseLeave.bind(this);
    this._onWindowMouseOut = this._handleWindowMouseOut.bind(this);
    this._onWindowFocus = this._handleWindowFocus.bind(this);
    this._onWindowBlur = this._handleWindowBlur.bind(this);
    this._onVisibilityChange = this._handleVisibilityChange.bind(this);
    this._onWindowResize = this._handleWindowResize.bind(this);
    this._onDocumentClick = this._handleDocumentClick.bind(this);
    this._onKeyDown = this._handleKeyDown.bind(this);

    document.addEventListener('mousemove', this._onMouseMove);
    document.addEventListener('click', this._onDocumentClick);
    window.addEventListener('blur', this._onWindowBlur);
    document.addEventListener('visibilitychange', this._onVisibilityChange);

    if (this.mode === 'lock') {
      if (this.toggleBtn) {
        this.toggleBtn.addEventListener('click', this._onToggleClick);
      }
      document.addEventListener('pointerlockchange', this._onPointerLockChange);
      document.addEventListener('pointerlockerror', this._onPointerLockError);
      window.addEventListener('keydown', this._onKeyDown);
    } else {
      document.addEventListener('pointerdown', this._onPointerDown);
      document.documentElement.addEventListener('mouseleave', this._onMouseLeave);
      window.addEventListener('mouseout', this._onWindowMouseOut);
      window.addEventListener('focus', this._onWindowFocus);
      window.addEventListener('resize', this._onWindowResize);
    }

    this._syncButton();
  }

  isPaused() {
    return this.enabled && this.mode === 'absolute' && !this.active;
  }

  setEnabled(enabled) {
    this.enabled = Boolean(enabled);
    if (!this.enabled) {
      if (this.mode === 'lock' && this.active) {
        this.unlock();
      } else if (this.active) {
        this._deactivate('steering disabled');
      } else if (this.onStateChange) {
        this.onStateChange({ active: false, wheelMrad: null, paused: this.isPaused() });
      }
    } else if (this.mode === 'absolute') {
      this._syncActive();
    }
    this._syncButton();
  }

  lock() {
    if (this.mode !== 'lock' || !this.enabled || !this.targetEl || typeof this.targetEl.requestPointerLock !== 'function') {
      return;
    }
    try {
      const maybePromise = this.targetEl.requestPointerLock();
      if (maybePromise && typeof maybePromise.catch === 'function') {
        maybePromise.catch(() => this._syncButton());
      }
    } catch {
      this._syncButton();
    }
  }

  unlock() {
    if (document.pointerLockElement === this.targetEl && typeof document.exitPointerLock === 'function') {
      document.exitPointerLock();
    } else if (this.active) {
      this._deactivate('unlock');
    }
  }

  resetFilter() {
    this._targetMrad = 0;
    this._filteredMrad = 0;
    this.wheelMradFloat = 0;
    this.wheelMrad = 0;
    this._lastTickMs = performance.now();
    if (this.onStateChange) {
      this.onStateChange({
        active: this.active,
        wheelMrad: this.active ? 0 : null,
        paused: this.isPaused(),
      });
    }
  }

  recenter() {
    this.resetFilter();
  }

  activate(ev = null) {
    if (!this.enabled) return;
    this.resetFilter();
    if (this.mode === 'lock') {
      if (!this.active) {
        this.lock();
      }
      return;
    }
    const rect = this._getCanvasRect();
    const hasCoords =
      ev &&
      typeof ev.clientX === 'number' &&
      typeof ev.clientY === 'number' &&
      Number.isFinite(ev.clientX) &&
      Number.isFinite(ev.clientY) &&
      (ev.clientX !== 0 || ev.clientY !== 0);
    if (this._overControl(ev)) {
      // Started from a button (NEW TEST): hold 0 until the cursor leaves the control.
      this._cursorX = null;
      this._targetMrad = 0;
      this._holding = true;
    } else {
      this._holding = false;
      this._cursorX = hasCoords ? ev.clientX : rect.left + rect.width / 2;
      this._targetMrad = this._computeTargetMrad(this._cursorX, rect);
    }
    this._windowFocused = true;
    this._cursorInCanvas = true;
    this._syncActive();
  }

  _getCanvasRect() {
    const el =
      (this.targetEl && typeof this.targetEl.querySelector === 'function' && this.targetEl.querySelector('canvas')) ||
      this.targetEl;
    if (!el || typeof el.getBoundingClientRect !== 'function') {
      const w = window.innerWidth || 0;
      const h = window.innerHeight || 0;
      return { left: 0, top: 0, right: w, bottom: h, width: w, height: h };
    }
    return el.getBoundingClientRect();
  }

  _isPointInRect(clientX, clientY, rect) {
    return (
      rect.width > 0 &&
      rect.height > 0 &&
      clientX >= rect.left &&
      clientX <= rect.right &&
      clientY >= rect.top &&
      clientY <= rect.bottom
    );
  }

  _computeTargetMrad(cursorX, rect = this._getCanvasRect()) {
    if (!rect || rect.width <= 0 || typeof cursorX !== 'number' || !Number.isFinite(cursorX)) {
      return 0;
    }
    const canvasCentreX = rect.left + rect.width / 2;
    const x = clampFloat((cursorX - canvasCentreX) / (rect.width / 2), -1, 1);
    const absX = Math.abs(x);
    if (absX <= DEADZONE) {
      return 0;
    }
    const scaled = (absX - DEADZONE) / (1 - DEADZONE);
    const curve = Math.sign(x) * Math.pow(scaled, CURVE_EXP);
    const target = -curve * MAX_MRAD;
    return target === 0 ? 0 : target;
  }

  _stepFilter(dtSec) {
    if (dtSec <= 0) {
      this.wheelMrad = clampInt(this._filteredMrad, -MAX_MRAD, MAX_MRAD);
      return;
    }
    const tauSec = LOWPASS_TAU_MS / 1000;
    const alpha = 1 - Math.exp(-dtSec / tauSec);
    const lpNext = this._filteredMrad + alpha * (this._targetMrad - this._filteredMrad);
    const maxDelta = RATE_LIMIT_MRAD_S * dtSec;
    const delta = clampFloat(lpNext - this._filteredMrad, -maxDelta, maxDelta);
    this._filteredMrad = clampFloat(this._filteredMrad + delta, -MAX_MRAD, MAX_MRAD);
    this.wheelMrad = clampInt(this._filteredMrad, -MAX_MRAD, MAX_MRAD);
  }

  _syncActive() {
    if (this.mode !== 'absolute') return;
    // Never pause while the window has focus: cursor position (in or out of the window) does not matter.
    const shouldBeActive = this.enabled && this._windowFocused;
    if (shouldBeActive && !this.active) {
      this._activate();
    } else if (!shouldBeActive && this.active) {
      this._deactivate(this.enabled ? 'window lost focus' : 'steering disabled');
    }
  }

  _handleToggleClick(ev) {
    ev.preventDefault();
    if (!this.enabled || this.mode !== 'lock') return;
    if (this.active) {
      this.unlock();
    } else {
      this.lock();
    }
  }

  _handlePointerLockChange() {
    const locked = document.pointerLockElement === this.targetEl;
    if (locked && this.enabled) {
      this._activate();
    } else if (this.active) {
      this._deactivate('pointer lock released');
    } else {
      this._syncButton();
    }
  }

  _handlePointerLockError() {
    this._deactivate('pointer lock error');
  }

  _handleWindowFocus() {
    this._windowFocused = true;
    this._syncActive();
  }

  _handleWindowBlur() {
    this._windowFocused = false;
    if (this.active) {
      this._deactivate('window blur');
    }
  }

  _handleVisibilityChange() {
    if (document.hidden) {
      this._windowFocused = false;
      if (this.active) {
        this._deactivate('tab hidden');
      }
    }
  }

  _handleMouseLeave() {
    if (this.mode !== 'absolute') return;
    this._cursorInCanvas = false;
    this._syncActive();
  }

  _handleWindowMouseOut(ev) {
    if (this.mode !== 'absolute') return;
    if (!ev.relatedTarget) {
      this._cursorInCanvas = false;
      this._syncActive();
    }
  }

  _handleWindowResize() {
    if (this.mode === 'absolute' && this._cursorX !== null && !this._holding) {
      this._targetMrad = this._computeTargetMrad(this._cursorX);
    }
  }

  _overControl(ev) {
    const t = ev && ev.target;
    return !!(t && typeof t.closest === 'function' && t.closest(HOLD_SELECTOR));
  }

  _hold() {
    // Freeze the target at the current filtered value: the loop keeps sending it at 60 Hz.
    this._holding = true;
    this._targetMrad = this._filteredMrad;
    this._syncActive();
  }

  _handlePointerDown(ev) {
    if (this.mode !== 'absolute') return;
    if (this._overControl(ev)) {
      this._hold();
      return;
    }
    this._holding = false;
    // Cursor anywhere else in the window steers; x is clamped to the canvas.
    this._cursorInCanvas = true;
    this._cursorX = ev.clientX;
    this._targetMrad = this._computeTargetMrad(ev.clientX);
    this._syncActive();
  }

  _activate() {
    if (this.active) return;
    this.active = true;
    if (this.mode === 'lock') {
      this.wheelMradFloat = 0;
      this.wheelMrad = 0;
      this._ignoreMoveCount = IGNORE_INITIAL_MOVES;
    } else {
      this.wheelMrad = clampInt(this._filteredMrad, -MAX_MRAD, MAX_MRAD);
    }
    this._syncButton();
    this._startLoop();
    if (this.onStateChange) {
      this.onStateChange({ active: true, wheelMrad: this.wheelMrad, paused: false });
    }
  }

  _deactivate(reason = 'unspecified') {
    if (!this.active) {
      this._syncButton();
      return;
    }
    console.log(`[input] steering paused: ${reason}`);
    this.active = false;
    this._stopLoop();
    this._syncButton();
    if (this.onStateChange) {
      this.onStateChange({ active: false, wheelMrad: null, paused: this.isPaused() });
    }
  }

  _handleMouseMove(ev) {
    if (this.mode === 'absolute') {
      // Only window blur or leaving the browser window pauses. Over a HUD control or the CTL
      // drawer the wheel holds its last value (A2): no jump to the cursor position.
      if (this._overControl(ev)) {
        if (!this._holding) this._hold();
        return;
      }
      this._holding = false;
      this._cursorInCanvas = true;
      this._cursorX = ev.clientX;
      this._targetMrad = this._computeTargetMrad(ev.clientX);
      this._syncActive();
      return;
    }

    if (!this.active) return;
    const dx = ev.movementX;
    if (typeof dx !== 'number' || !Number.isFinite(dx) || dx === 0) return;

    // Ignore first 2 mousemove events after pointer-lock activation and any spike > 150 px
    if (this._ignoreMoveCount > 0) {
      this._ignoreMoveCount -= 1;
      return;
    }
    if (Math.abs(dx) > MAX_MOVEMENT_PX) {
      return;
    }

    // ISO 8855: moving right (dx > 0) => negative wheel_mrad; moving left (dx < 0) => positive wheel_mrad
    const nextFloat = this.wheelMradFloat - dx * this.sensitivity;
    this.wheelMradFloat = clampFloat(nextFloat, LOCK_WHEEL_MIN_MRAD, LOCK_WHEEL_MAX_MRAD);
    this.wheelMrad = clampInt(this.wheelMradFloat, LOCK_WHEEL_MIN_MRAD, LOCK_WHEEL_MAX_MRAD);
  }

  _handleDocumentClick(ev) {
    if (ev.target && typeof ev.target.closest === 'function' && ev.target.closest('#hud-ctl-scenario button')) {
      this.resetFilter();
    }
  }

  _handleKeyDown(ev) {
    if (this.mode !== 'lock' || !this.active) return;
    // Legacy ?mouse=lock only: Space re-centres wheel. No keyboard key may ever steer.
    if (ev.code === 'Space') {
      ev.preventDefault();
      this.recenter();
    }
  }

  _startLoop() {
    this._stopLoop();
    const now = performance.now();
    this._nextSendAtMs = now;
    this._lastTickMs = now;
    this._emitTick();
  }

  _stopLoop() {
    if (this._timerId !== null) {
      clearTimeout(this._timerId);
      this._timerId = null;
    }
  }

  _emitTick() {
    if (!this.active) return;

    const now = performance.now();
    if (this.mode === 'absolute') {
      const dtSec = clampFloat((now - this._lastTickMs) / 1000, 0, MAX_DT_S);
      this._lastTickMs = now;
      this._stepFilter(dtSec);
    }

    const minMrad = this.mode === 'lock' ? LOCK_WHEEL_MIN_MRAD : -MAX_MRAD;
    const maxMrad = this.mode === 'lock' ? LOCK_WHEEL_MAX_MRAD : MAX_MRAD;
    const wheelInt = clampInt(this.wheelMrad, minMrad, maxMrad);
    this.seq += 1;
    const msg = {
      t: 'wheel',
      v: 1,
      seq: Math.round(this.seq),
      t_host_ms: Math.max(0, Math.round(Date.now())),
      wheel_mrad: wheelInt,
      src: 'mouse',
    };

    // Include eyes_open & face ONLY while MediaPipe camera is actively running; omit completely when off
    if (this.getCameraFlags) {
      const cam = this.getCameraFlags();
      if (
        cam &&
        cam.active === true &&
        typeof cam.eyes_open === 'boolean' &&
        typeof cam.face === 'boolean'
      ) {
        msg.eyes_open = cam.eyes_open;
        msg.face = cam.face;
      }
    }

    if (this.onWheelFrame) {
      this.onWheelFrame(msg);
    }

    if (!this.active) return;

    const after = performance.now();
    this._nextSendAtMs += SEND_INTERVAL_MS;
    if (this._nextSendAtMs < after - SEND_INTERVAL_MS * 2) {
      this._nextSendAtMs = after + SEND_INTERVAL_MS;
    }
    const delay = Math.max(1, Math.round(this._nextSendAtMs - after));
    this._timerId = setTimeout(() => this._emitTick(), delay);
  }

  _syncButton() {
    if (!this.toggleBtn) return;
    this.toggleBtn.hidden = this.mode !== 'lock';
    if (this.mode !== 'lock') return;

    this.toggleBtn.disabled = !this.enabled;
    this.toggleBtn.classList.toggle('active', this.active);
    this.toggleBtn.setAttribute('aria-pressed', String(this.active));

    if (!this.enabled) {
      this.toggleBtn.textContent = 'Mouse Steer (Live Mode Only)';
      this.toggleBtn.title = 'Open / (live mode) to steer with mouse';
    } else if (this.active) {
      this.toggleBtn.textContent = 'STEERING · Space=Center · Esc=Exit';
      this.toggleBtn.title = 'Pointer lock active: move mouse left/right to steer, Space to re-centre, Esc to exit';
    } else {
      this.toggleBtn.textContent = 'Click to Steer (Mouse)';
      this.toggleBtn.title = 'Engage pointer lock for 60 Hz Mouse-X steering (Space re-centres, Esc unlocks)';
    }
  }

  destroy() {
    this._stopLoop();
    document.removeEventListener('mousemove', this._onMouseMove);
    document.removeEventListener('click', this._onDocumentClick);
    window.removeEventListener('blur', this._onWindowBlur);
    document.removeEventListener('visibilitychange', this._onVisibilityChange);

    if (this.mode === 'lock') {
      if (this.toggleBtn) {
        this.toggleBtn.removeEventListener('click', this._onToggleClick);
      }
      document.removeEventListener('pointerlockchange', this._onPointerLockChange);
      document.removeEventListener('pointerlockerror', this._onPointerLockError);
      window.removeEventListener('keydown', this._onKeyDown);
    } else {
      document.removeEventListener('pointerdown', this._onPointerDown);
      document.documentElement.removeEventListener('mouseleave', this._onMouseLeave);
      window.removeEventListener('mouseout', this._onWindowMouseOut);
      window.removeEventListener('focus', this._onWindowFocus);
      window.removeEventListener('resize', this._onWindowResize);
    }
  }
}
