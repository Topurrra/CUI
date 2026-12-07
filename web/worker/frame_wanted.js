// "Frame wanted": nothing draws unless something asked for it.
//
// A frame is wanted after input, after the app calls wake(), while an animation
// runs (cui_needs_redraw) and when CUI's next wakeup falls due (caret blink,
// tooltip delay: cui_next_wakeup, one timeout, never a poll). The scheduler
// asks the page for ONE animation-frame tick per wanted frame, so while the page
// is hidden no tick comes and nothing is drawn, and at idle there is no
// requestAnimationFrame, no interval and no timer at all.
//
// Pure logic with injected callbacks: runs in a worker, a page and Node tests.

export class FrameWanted {
  // requestTick(): ask the page for one tick (the page answers by calling onTick).
  // setTimer / clearTimer: setTimeout and clearTimeout, replaceable in tests.
  constructor({ requestTick, setTimer = (f, ms) => setTimeout(f, ms), clearTimer = (h) => clearTimeout(h) }) {
    this.requestTick = requestTick;
    this.setTimer = setTimer;
    this.clearTimer = clearTimer;
    this.visible = true;
    this.dirty = false;      // something changed since the last frame
    this.pending = false;    // a tick has been asked for and has not come yet
    this.timer = null;
    this.wakeFrom = 0;       // time of the frame that left a wakeup pending, 0 when none
    this.last = 0;           // time of the previous frame of a running animation, 0 when idle
    this.stats = { requested: 0, frames: 0, timers: 0 };
  }

  // Input arrived, the app called wake, a size or theme changed: one frame is wanted.
  poke() {
    this.dirty = true;
    this.ask();
  }

  ask() {
    if (!this.visible || this.pending) return;
    this.pending = true;
    this.stats.requested++;
    this.requestTick();
  }

  // A hidden page draws nothing; showing it draws once if something is waiting.
  setVisible(v) {
    this.visible = !!v;
    if (!this.visible) {
      this.pending = false;                   // a tick in flight is dropped (the page sends none while hidden)
      if (this.timer !== null) { this.clearTimer(this.timer); this.timer = null; }
      this.last = 0;
      this.wakeFrom = 0;
      this.dirty = true;                      // whatever happened meanwhile is drawn on return
    } else if (this.dirty) this.ask();
  }

  // The page's tick. frame(dt) builds and draws one frame and returns
  // { animating: bool, wakeup: seconds until the next wanted frame, or < 0 for "only on input" }.
  // Returns true when a frame was drawn.
  onTick(now, frame) {
    this.pending = false;
    if (!this.visible || !this.dirty) return false;
    if (this.timer !== null) { this.clearTimer(this.timer); this.timer = null; }
    this.dirty = false;
    // After idle the first frame has a nominal dt, except when a wakeup was pending: CUI's timers (scroll
    // bar fade, tooltip delay) count in frame time, so the real time that passed is handed over, or a 0.8 s
    // timer would need 48 wakeups to run out.
    let dt = this.last ? Math.min((now - this.last) / 1000, 0.25) : 1 / 60;
    if (this.wakeFrom) dt = Math.min(Math.max((now - this.wakeFrom) / 1000, dt), 5);
    this.wakeFrom = 0;
    this.last = now;
    const r = frame(dt) || {};
    this.stats.frames++;
    if (r.animating) {
      this.dirty = true;
      this.ask();
    } else {
      this.last = 0;                           // the next input starts a fresh dt
      if (r.wakeup >= 0 && Number.isFinite(r.wakeup)) {
        this.stats.timers++;
        this.wakeFrom = now;
        this.timer = this.setTimer(() => { this.timer = null; this.poke(); }, Math.max(0, r.wakeup * 1000));
      }
    }
    return true;
  }

  // True when nothing is scheduled at all (the idle state the tests check).
  idle() { return !this.pending && !this.dirty && this.timer === null; }

  dispose() {
    if (this.timer !== null) { this.clearTimer(this.timer); this.timer = null; }
    this.pending = false; this.dirty = false;
  }
}
