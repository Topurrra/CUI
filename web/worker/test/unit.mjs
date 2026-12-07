// Pure-logic tests for worker mode: node web/worker/test/unit.mjs
import { FrameWanted } from '../frame_wanted.js';
import { TouchScroll } from '../touch_scroll.js';
import assert from 'node:assert/strict';

let n = 0;
const t = (name, f) => { f(); n++; console.log('ok', name); };

// a fake clock for timers
function rig() {
  const r = { ticks: 0, timers: [], cleared: 0 };
  r.fw = new FrameWanted({
    requestTick: () => r.ticks++,
    setTimer: (f, ms) => { const h = { f, ms }; r.timers.push(h); return h; },
    clearTimer: (h) => { r.cleared++; r.timers = r.timers.filter((x) => x !== h); },
  });
  return r;
}

t('idle: nothing is requested, scheduled or timed', () => {
  const r = rig();
  assert.equal(r.fw.idle(), true);
  assert.equal(r.ticks, 0);
  assert.equal(r.timers.length, 0);
});

t('input asks for exactly one tick, however many events arrive', () => {
  const r = rig();
  for (let i = 0; i < 50; i++) r.fw.poke();
  assert.equal(r.ticks, 1);
  let frames = 0;
  assert.equal(r.fw.onTick(100, () => { frames++; return { animating: false, wakeup: -1 }; }), true);
  assert.equal(frames, 1);
  assert.equal(r.fw.idle(), true);
  assert.equal(r.timers.length, 0);
});

t('a tick with nothing wanted draws nothing', () => {
  const r = rig();
  let frames = 0;
  r.fw.poke();
  r.fw.onTick(1, () => { frames++; return {}; });
  r.fw.onTick(2, () => { frames++; return {}; });   // a stale tick
  assert.equal(frames, 1);
});

t('an animation keeps asking, then stops; dt follows the tick times', () => {
  const r = rig();
  const dts = [];
  r.fw.poke();
  let left = 3;
  const frame = (dt) => { dts.push(dt); return { animating: --left > 0, wakeup: -1 }; };
  r.fw.onTick(1000, frame); r.fw.onTick(1016, frame); r.fw.onTick(1032, frame);
  assert.equal(r.ticks, 3);                 // the first poke and two animation re-asks
  assert.ok(Math.abs(dts[0] - 1 / 60) < 1e-9 && Math.abs(dts[1] - 0.016) < 1e-9);
  assert.equal(r.fw.idle(), true);
  r.fw.poke();
  r.fw.onTick(5000, (dt) => { dts.push(dt); return {}; });
  assert.ok(Math.abs(dts[3] - 1 / 60) < 1e-9, 'a fresh dt after idle, not 4 s');
});

t('a due wakeup is one timeout, and it asks one tick', () => {
  const r = rig();
  r.fw.poke();
  r.fw.onTick(1, () => ({ animating: false, wakeup: 0.5 }));
  assert.equal(r.timers.length, 1);
  assert.equal(r.timers[0].ms, 500);
  assert.equal(r.fw.idle(), false);
  r.timers.shift().f();                     // the timeout fires (and is gone, as a real one is)
  assert.equal(r.ticks, 2);
  r.fw.onTick(2, () => ({ animating: false, wakeup: -1 }));
  assert.equal(r.timers.length, 0);
});

t('a frame after a pending wakeup gets the real time that passed (CUI timers count in frame time)', () => {
  const r = rig();
  const dts = [];
  r.fw.poke();
  r.fw.onTick(1000, () => ({ animating: false, wakeup: 0.8 }));
  r.timers.shift().f();
  r.fw.onTick(1800, (dt) => { dts.push(dt); return {}; });
  assert.ok(Math.abs(dts[0] - 0.8) < 1e-9, `dt ${dts[0]}`);
});

t('input clears the pending wakeup timer', () => {
  const r = rig();
  r.fw.poke();
  r.fw.onTick(1, () => ({ animating: false, wakeup: 1 }));
  r.fw.poke();
  r.fw.onTick(2, () => ({ animating: false, wakeup: -1 }));
  assert.equal(r.timers.length, 0);
  assert.equal(r.cleared, 1);
});

t('hidden: no tick is asked, no timer lives; shown: one frame for what happened', () => {
  const r = rig();
  r.fw.poke();
  r.fw.onTick(1, () => ({ animating: false, wakeup: 1 }));
  r.fw.setVisible(false);
  assert.equal(r.timers.length, 0);
  const before = r.ticks;
  r.fw.poke(); r.fw.poke();
  assert.equal(r.ticks, before);
  assert.equal(r.fw.onTick(2, () => { throw new Error('drew while hidden'); }), false);
  r.fw.setVisible(true);
  assert.equal(r.ticks, before + 1);
});

t('touch: under the slop nothing happens; a vertical swipe is a scroll', () => {
  const s = new TouchScroll();
  s.down(100, 100, 0);
  assert.equal(s.move(103, 104, 10), '');
  assert.equal(s.active(), false);
  assert.equal(s.move(102, 130, 20), 'scroll');
  assert.equal(s.active(), true);
});

t('touch: a sideways swipe is a drag and never scrolls', () => {
  const s = new TouchScroll();
  s.down(0, 0, 0);
  assert.equal(s.move(30, 4, 16), 'drag');
  s.move(60, 6, 32);
  assert.equal(s.active(), false);
  assert.equal(s.up(40), 'drag');
  assert.equal(s.step(0.016), null);
});

t('touch: the travel is eased out and sums to the finger travel', () => {
  const s = new TouchScroll();
  s.down(0, 0, 0);
  s.move(0, 100, 50);                       // 100 px down, in one move
  s.up(400);                                // rested before lifting: no fling
  let sum = 0, steps = 0, first = null;
  for (let r; (r = s.step(1 / 60)) !== null || s.active(); steps++) { if (r) { first ??= r.dy; sum += r.dy; } if (steps > 500) break; }
  assert.ok(Math.abs(sum - 100 / 44) < 1e-6, `sum ${sum}`);
  assert.ok(steps > 3 && steps < 40, `steps ${steps}`);
  assert.ok(first < 100 / 44, 'the first step is a part of it, not a jump');
  assert.equal(s.active(), false);
});

t('touch: lifting a moving finger flings, decays and stops by itself', () => {
  const s = new TouchScroll();
  s.down(0, 0, 0);
  for (let i = 1; i <= 10; i++) s.move(0, i * 20, i * 16);   // 1250 px/s
  s.up(10 * 16 + 5);
  let total = 0, steps = 0;
  while (s.active() && steps < 2000) { const r = s.step(1 / 60); if (r) total += r.dy; steps++; }
  assert.ok(steps < 300, `ended after ${steps} steps`);
  assert.ok(total * 44 > 200 + 150, `fling went on past the drag: ${total * 44} px`);
  assert.equal(s.active(), false);
});

t('touch: a new touch stops a fling; cancel stops everything', () => {
  const s = new TouchScroll();
  s.down(0, 0, 0);
  for (let i = 1; i <= 6; i++) s.move(0, i * 30, i * 16);
  s.up(100);
  assert.equal(s.active(), true);
  s.down(5, 5, 200);
  assert.equal(s.active(), false);
  s.move(5, 60, 220); s.cancel();
  assert.equal(s.active(), false);
});

console.log(n, 'tests passed');
