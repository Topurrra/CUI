// Touch drag mapped to smooth wheel.
//
// A finger drag does not move the content 1:1 in jumps: the finger's travel is
// queued and handed out a little each frame (an exponential ease, so a fast
// swipe still arrives within a few frames), and lifting a moving finger starts a
// fling that decays smoothly. The output is in wheel units (what
// cui_input_scroll takes), the same scale as the docs site's touch scroll (one
// unit per 44 px of finger travel).
//
// Pure logic, no DOM and no clock of its own: the page feeds it pointer events
// with timestamps and calls step(dt) from its animation frame ONLY while
// active() is true, so nothing runs at idle.

export class TouchScroll {
  constructor(o = {}) {
    this.slop = o.slop ?? 8;                 // px of travel before the gesture is a scroll or a drag
    this.pxPerUnit = o.pxPerUnit ?? 44;      // finger px per wheel unit
    this.tau = o.tau ?? 0.045;               // s, ease of queued travel
    this.decay = o.decay ?? 0.35;            // s, time constant of the fling
    this.minFling = o.minFling ?? 60;        // px/s under which a lift starts no fling
    this.stopSpeed = o.stopSpeed ?? 8;       // px/s at which a fling ends
    this.maxFling = o.maxFling ?? 6000;      // px/s
    this.reset();
  }

  reset() {
    this.mode = '';          // '', 'scroll' (vertical swipe) or 'drag' (sideways: the app gets the pointer)
    this.down_ = false;
    this.x = 0; this.y = 0; this.sx = 0; this.sy = 0; this.t = 0;
    this.remX = 0; this.remY = 0;            // queued finger travel, px
    this.vx = 0; this.vy = 0;                // px/s
    this.fling = false;
  }

  down(x, y, t) {
    this.reset();
    this.down_ = true;
    this.x = this.sx = x; this.y = this.sy = y; this.t = t;
  }

  // Returns the mode: '' while under the slop, then 'scroll' or 'drag' for the rest of the touch.
  move(x, y, t) {
    if (!this.down_) return '';
    if (!this.mode) {
      const dx = x - this.sx, dy = y - this.sy;
      if (Math.hypot(dx, dy) <= this.slop) return '';
      this.mode = Math.abs(dy) > Math.abs(dx) ? 'scroll' : 'drag';
      // the travel under the slop counts too, so the content does not jump when the slop is passed
      if (this.mode === 'scroll') { this.remX += dx; this.remY += dy; this.x = x; this.y = y; this.t = t; return this.mode; }
    }
    if (this.mode === 'scroll') {
      const dx = x - this.x, dy = y - this.y;
      const dts = Math.max((t - this.t) / 1000, 0.001);
      this.remX += dx; this.remY += dy;
      this.vx = this.vx * 0.7 + (dx / dts) * 0.3;
      this.vy = this.vy * 0.7 + (dy / dts) * 0.3;
      this.x = x; this.y = y; this.t = t;
    }
    return this.mode;
  }

  // Lifting the finger. Returns the mode the touch had.
  up(t) {
    const m = this.mode;
    this.down_ = false;
    if (m === 'scroll') {
      if (t - this.t > 100) { this.vx = 0; this.vy = 0; }   // it rested before it lifted
      const clamp = (v) => Math.max(-this.maxFling, Math.min(this.maxFling, v));
      this.vx = clamp(this.vx); this.vy = clamp(this.vy);
      this.fling = Math.hypot(this.vx, this.vy) >= this.minFling;
      if (!this.fling) { this.vx = 0; this.vy = 0; }
    }
    return m;
  }

  // The touch was taken away (pointercancel): stop at once.
  cancel() { this.down_ = false; this.mode = ''; this.remX = this.remY = this.vx = this.vy = 0; this.fling = false; }

  // True while step() still has something to hand out: the page runs its frame loop only then.
  active() {
    return this.remX !== 0 || this.remY !== 0 || (this.fling && !this.down_);
  }

  // Wheel units for dt seconds, or null when nothing moves.
  step(dt) {
    if (!this.active()) return null;
    let px = 0, py = 0;
    if (this.remX !== 0 || this.remY !== 0) {
      const k = 1 - Math.exp(-dt / this.tau);
      px = this.remX * k; py = this.remY * k;
      this.remX -= px; this.remY -= py;
      if (Math.abs(this.remX) < 0.05) { px += this.remX; this.remX = 0; }
      if (Math.abs(this.remY) < 0.05) { py += this.remY; this.remY = 0; }
    }
    if (this.fling && !this.down_) {
      px += this.vx * dt; py += this.vy * dt;
      const d = Math.exp(-dt / this.decay);
      this.vx *= d; this.vy *= d;
      if (Math.hypot(this.vx, this.vy) < this.stopSpeed) { this.vx = this.vy = 0; this.fling = false; }
    }
    if (px === 0 && py === 0) return null;
    return { dx: px / this.pxPerUnit, dy: py / this.pxPerUnit };
  }
}
