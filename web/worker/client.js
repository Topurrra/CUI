// The page side of worker mode: hands a canvas to render_worker.js as an
// OffscreenCanvas, forwards input to it, and answers its "tick please" with ONE
// requestAnimationFrame. Nothing here runs at idle: no rAF loop, no interval, no
// timer; a hidden page sends no ticks at all.
//
//   const app = startWorkerCanvas(canvas, { wasm: url, content: 0, renderer: 'gl' | 'sw' });
//   await app.ready;  app.wake();  await app.stats();  app.dispose();
//
// Touch: a vertical swipe is smooth wheel (touch_scroll.js: eased, with a fling),
// a sideways one reaches the app as a pointer drag (sliders, carousels). The
// canvas must have touch-action: none; this sets it.

import { TouchScroll } from './touch_scroll.js';

const mods = (e) => (e.shiftKey ? 1 : 0) | (e.ctrlKey ? 2 : 0) | (e.altKey ? 4 : 0) | (e.metaKey ? 8 : 0);
const btn = (e) => (e.button === 2 ? 1 : e.button === 1 ? 2 : 0);   // cui_mouse_button

// opts: wasm (absolute URL or WebAssembly.Module), content, renderer, dark, accent,
//       onCursor(cursor), onClipboard(text), onTextRect(rect|null), onFrame(n), onError(message),
//       workerUrl (default: render_worker.js beside this file),
//       keepFocus(pointerEvent) (optional: true leaves the focus where it is instead of moving it to the canvas, e.g. an
//       IME anchor that holds the on-screen keyboard open; without it every press focuses the canvas, as before)
export function startWorkerCanvas(canvas, opts) {
  const worker = new Worker(opts.workerUrl || new URL('./render_worker.js', import.meta.url), { type: 'module' });
  const touch = new TouchScroll(opts.touch);
  const counters = { ticksRequested: 0, ticksSent: 0, wheelSent: 0 };
  let swiping = false, raf = 0, tickWanted = false, lastRaf = 0, touchX = 0, touchY = 0, disposed = false;
  const offs = [];
  const on = (t, f, o, el = canvas) => { el.addEventListener(t, f, o); offs.push(() => el.removeEventListener(t, f, o)); };
  const post = (m, tr) => worker.postMessage(m, tr);

  const dpr = () => window.devicePixelRatio || 1;
  const size = () => ({ w: Math.max(1, Math.round(canvas.clientWidth)), h: Math.max(1, Math.round(canvas.clientHeight)) });
  const pos = (e) => { const r = canvas.getBoundingClientRect(); return [e.clientX - r.left, e.clientY - r.top]; };

  // ---- the one animation-frame callback --------------------------------------
  function sched() { if (!raf && !disposed && !document.hidden) raf = requestAnimationFrame(onRaf); }
  function onRaf(t) {
    raf = 0;
    if (touch.active()) {
      const dt = lastRaf ? Math.min((t - lastRaf) / 1000, 0.05) : 1 / 60;
      lastRaf = t;
      const s = touch.step(dt);
      if (s) { counters.wheelSent++; post({ type: 'wheel', x: touchX, y: touchY, dx: s.dx, dy: s.dy }); }
    } else lastRaf = 0;
    if (swiping && !touch.active() && !touch.down_) { swiping = false; post({ type: 'pointer', kind: 'leave', x: touchX, y: touchY, b: 0 }); }   // the swipe is over: no hover is left behind
    if (tickWanted) { tickWanted = false; counters.ticksSent++; post({ type: 'tick', t }); }
    if (touch.active()) sched();   // the fling and the eased travel run only while there is some left
  }

  let readyResolve, readyReject;
  const ready = new Promise((res, rej) => { readyResolve = res; readyReject = rej; });
  let nextStatsId = 1;
  const waiting = new Map();
  worker.onmessage = (e) => {
    const m = e.data;
    switch (m.type) {
      case 'request_tick': counters.ticksRequested++; tickWanted = true; sched(); break;
      case 'ready': readyResolve(m); break;
      case 'cursor': canvas.style.cursor = m.cursor; opts.onCursor?.(m.cursor); break;
      case 'text_rect': opts.onTextRect?.(m.rect); break;
      case 'clipboard': opts.onClipboard?.(m.s); break;
      case 'frame': opts.onFrame?.(m.n); break;
      case 'snapshot': { const r = waiting.get('s' + m.id); if (r) { waiting.delete('s' + m.id); r(new Blob([m.png], { type: 'image/png' })); } break; }
      case 'stats': { const r = waiting.get(m.id); if (r) { waiting.delete(m.id); r({ ...m, ...counters }); } break; }
      case 'error': opts.onError?.(m.message); readyReject(new Error(m.message)); break;
    }
  };
  worker.onerror = (e) => { opts.onError?.(e.message); readyReject(new Error(e.message)); };

  // ---- start: the canvas goes to the worker ----------------------------------
  canvas.style.touchAction = 'none';
  const off = canvas.transferControlToOffscreen();
  const { w, h } = size();
  post({ type: 'init', canvas: off, wasm: opts.wasm, content: opts.content || 0, w, h, scale: dpr(),
         dark: opts.dark ?? matchMedia('(prefers-color-scheme: dark)').matches, accent: opts.accent ?? -1,
         renderer: opts.renderer || 'gl', frameEvents: !!opts.onFrame }, [off]);
  post({ type: 'visible', on: !document.hidden });

  // ---- input -------------------------------------------------------------------
  let buttons = 0;
  const resize = () => { const s = size(); post({ type: 'resize', w: s.w, h: s.h, scale: dpr() }); };
  const ro = new ResizeObserver(resize);
  ro.observe(canvas);
  offs.push(() => ro.disconnect());
  // a change of device pixel ratio (zoom, another screen) is not a resize of the element
  let mq = null;
  const watchDpr = () => {
    mq?.removeEventListener('change', onDpr);
    mq = matchMedia(`(resolution: ${dpr()}dppx)`);
    mq.addEventListener('change', onDpr);
  };
  const onDpr = () => { resize(); watchDpr(); };
  watchDpr();
  offs.push(() => mq?.removeEventListener('change', onDpr));
  const scheme = matchMedia('(prefers-color-scheme: dark)');
  if (opts.dark === undefined) {
    const onScheme = () => post({ type: 'theme', dark: scheme.matches });
    scheme.addEventListener('change', onScheme);
    offs.push(() => scheme.removeEventListener('change', onScheme));
  }
  on('visibilitychange', () => {
    post({ type: 'visible', on: !document.hidden });
    if (document.hidden) { tickWanted = false; if (raf) { cancelAnimationFrame(raf); raf = 0; } }
    else if (touch.active()) sched();
  }, undefined, document);

  on('pointerdown', (e) => {
    if (e.pointerType === 'mouse' && e.button > 2) return;
    if (!opts.keepFocus?.(e)) canvas.focus({ preventScroll: true });
    try { canvas.setPointerCapture(e.pointerId); } catch (err) { /* synthetic pointers have no capture */ }
    const [px, py] = pos(e);
    if (e.pointerType === 'touch') { touch.down(e.clientX, e.clientY, e.timeStamp); touchX = px; touchY = py; }
    buttons |= 1 << btn(e);
    post({ type: 'pointer', kind: 'down', x: px, y: py, b: btn(e) });
    e.preventDefault();
  });
  on('pointermove', (e) => {
    const ev = e.getCoalescedEvents ? e.getCoalescedEvents() : [e];
    const last = ev[ev.length - 1] || e;
    const [px, py] = pos(last);
    if (e.pointerType === 'touch') {
      const was = touch.mode;
      const mode = touch.move(last.clientX, last.clientY, e.timeStamp);
      touchX = px; touchY = py;
      if (mode === 'scroll') {
        if (!was) { buttons = 0; swiping = true; post({ type: 'cancel_press' }); }   // the press that began the swipe is not a click
        sched();   // the eased travel is handed out from the animation frame
        return;
      }
    }
    post({ type: 'pointer', kind: 'move', x: px, y: py, b: 0 });
  });
  const up = (e) => {
    const [px, py] = pos(e);
    if (e.pointerType === 'touch') {
      const mode = touch.up(e.timeStamp);
      if (mode === 'scroll') { touchX = px; touchY = py; sched(); return; }   // the leave follows when the fling has ended
    }
    const b = btn(e);
    if (!(buttons & (1 << b))) return;
    buttons &= ~(1 << b);
    post({ type: 'pointer', kind: 'up', x: px, y: py, b });
  };
  on('pointerup', up);
  on('pointercancel', (e) => {
    if (e.pointerType === 'touch') { touch.cancel(); buttons = 0; post({ type: 'cancel_press' }); return; }
    up(e);
  });
  on('pointerleave', (e) => { if (!buttons && e.pointerType !== 'touch') post({ type: 'pointer', kind: 'leave', x: 0, y: 0, b: 0 }); });
  on('contextmenu', (e) => e.preventDefault());
  on('wheel', (e) => {
    const k = e.deltaMode === 1 ? 1 : e.deltaMode === 2 ? 10 : 1 / 100;
    let dx = -e.deltaX * k, dy = -e.deltaY * k;
    if (e.shiftKey && !e.deltaX) { dx = dy; dy = 0; }
    const [px, py] = pos(e);
    post({ type: 'wheel', x: px, y: py, dx, dy });
    e.preventDefault();
  }, { passive: false });
  on('focus', () => post({ type: 'focus', on: true }));
  on('blur', () => post({ type: 'focus', on: false }));
  on('keydown', (e) => {
    if (e.isComposing || e.keyCode === 229) return;
    post({ type: 'key', code: e.code, key: e.key, down: true, mods: mods(e) });
    if (e.key.length === 1 || e.code.length > 1) e.preventDefault();
  });
  on('keyup', (e) => { if (!e.isComposing) post({ type: 'key', code: e.code, key: e.key, down: false, mods: mods(e) }); });
  if (!canvas.hasAttribute('tabindex')) canvas.tabIndex = 0;

  return {
    worker, ready, counters,
    post,
    wake() { post({ type: 'wake' }); },                       // a module's jc_wake: draw one frame
    text(s) { post({ type: 'text', s }); },                   // IME or paste text
    setClipboard(s) { post({ type: 'clipboard', s }); },      // keeps the app's paste buffer current
    setTheme(dark) { post({ type: 'theme', dark }); },
    stats() {
      const id = nextStatsId++;
      return new Promise((res) => { waiting.set(id, res); post({ type: 'stats', id }); });
    },
    snapshot() {                                              // the current picture as a PNG Blob (tests, screenshots)
      const id = nextStatsId++;
      return new Promise((res) => { waiting.set('s' + id, res); post({ type: 'snapshot', id }); });
    },
    dispose() {
      disposed = true;
      if (raf) cancelAnimationFrame(raf);
      for (const f of offs) f();
      worker.terminate();
    },
  };
}
