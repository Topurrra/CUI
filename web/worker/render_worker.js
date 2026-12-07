// CUI in a dedicated worker: the wasm module, the cui_ctx and the renderer all
// live here and draw into an OffscreenCanvas the page handed over. The page's
// main thread only forwards input (client.js) and answers "give me a tick".
//
//   page -> worker  init {canvas, wasm, content, w, h, scale, dark, accent, renderer}
//                   resize {w, h, scale}   pointer {kind, x, y, b}   wheel {x, y, dx, dy}
//                   key {code, key, down, mods}   text {s}   focus {on}   theme {dark}
//                   clipboard {s}   cancel_press   visible {on}   wake   tick {t}   stats
//   worker -> page  ready {...}   request_tick   cursor {cursor}   text_rect {rect}
//                   clipboard {s}   frame {n}   stats {...}   error {message}
//
// A frame is built and drawn only on `tick`, and a tick is requested only when
// frame_wanted.js says one is wanted: after input, wake, a resize, or while an
// animation or a due wakeup needs it. Idle: no message, no timer, no draw.

import { loadModule } from '../site/js/runtime.js';
import { GLRenderer } from '../site/js/gl.js';
import { FrameWanted } from './frame_wanted.js';
import { KEYS, MODKEYS, CURSORS } from './keys.js';

let mod = null, x = null, inst = 0, canvas = null, gl = null, ctx2d = null, fw = null;
let W = 0, H = 0, scale = 1, cursor = 'default', rectKey = '', sendFrameEvents = false;
const GPU_OWNER = 1;
const samples = [];   // per frame: [total ms, build ms, paint ms]
const stats = { frames: 0, renderer: '' };

function sizeCanvas() {
  const pw = Math.round(W * scale), ph = Math.round(H * scale);
  if (canvas.width !== pw || canvas.height !== ph) { canvas.width = pw; canvas.height = ph; }
}

function frame(dt) {
  const t0 = performance.now();
  x.inst_frame(inst, dt, gl ? 0 : 1);
  const t1 = performance.now();
  if (gl) gl.draw(mod, inst);
  else {
    const px = mod.pixels(inst);
    if (canvas.width !== px.w || canvas.height !== px.h) { canvas.width = px.w; canvas.height = px.h; }
    ctx2d.putImageData(new ImageData(px.data, px.w, px.h), 0, 0);
  }
  const t2 = performance.now();
  samples.push([t2 - t0, x.inst_build_ms(inst), gl ? t2 - t1 : x.inst_paint_ms(inst)]);
  if (samples.length > 240) samples.shift();
  stats.frames++;
  const cur = CURSORS[x.inst_cursor(inst)] || 'default';
  if (cur !== cursor) { cursor = cur; postMessage({ type: 'cursor', cursor }); }
  const p = x.inst_text_rect(inst);
  const rect = p ? Array.from(new Float32Array(mod.memory().buffer, p, 4)) : null;
  const key = rect ? rect.join(',') : '';
  if (key !== rectKey) { rectKey = key; postMessage({ type: 'text_rect', rect }); }
  if (sendFrameEvents) postMessage({ type: 'frame', n: stats.frames });
  const r = { animating: !!x.inst_needs_redraw(inst), wakeup: x.inst_next_wakeup(inst) };
  stats.lastAnimating = r.animating; stats.lastWakeup = r.wakeup;
  return r;
}

const median = (a) => { const s = a.slice().sort((p, q) => p - q); return s.length ? s[s.length >> 1] : 0; };
function report() {
  const cols = [0, 1, 2].map((i) => samples.map((s) => s[i]));
  const tot = cols[0].slice().sort((p, q) => p - q);
  return { ...stats, ...fw.stats, samples: samples.length, idle: fw.idle(),
           frameMs: median(cols[0]), buildMs: median(cols[1]), paintMs: median(cols[2]),
           p95Ms: tot.length ? tot[Math.min(tot.length - 1, Math.floor(tot.length * 0.95))] : 0,
           maxMs: tot.length ? tot[tot.length - 1] : 0 };
}

async function init(m) {
  canvas = m.canvas;
  W = m.w; H = m.h; scale = m.scale || 1;
  sendFrameEvents = !!m.frameEvents;
  mod = await loadModule(m.wasm, { clipboardSet: (s) => postMessage({ type: 'clipboard', s }) });
  x = mod.exports;
  let wantGL = m.renderer !== 'sw';
  sizeCanvas();
  if (wantGL) {
    try {
      gl = new GLRenderer(canvas, { onLost: () => postMessage({ type: 'error', message: 'webgl context lost' }) });
      mod.registerOwner(GPU_OWNER, gl);
    } catch (e) { gl = null; wantGL = false; }   // no WebGL2 here: the software renderer draws instead
  }
  if (!gl) ctx2d = canvas.getContext('2d');
  stats.renderer = gl ? 'gl' : 'sw';
  inst = x.inst_new(m.content || 0, W, H, scale, m.dark ? 1 : 0, m.accent ?? -1, gl ? GPU_OWNER : 0);
  fw = new FrameWanted({ requestTick: () => postMessage({ type: 'request_tick' }) });
  fw.poke();   // the first frame
  postMessage({ type: 'ready', renderer: stats.renderer, name: mod.contents[m.content || 0]?.name || '' });
}

function pointer(m) {
  x.inst_mouse_move(inst, m.x, m.y);
  if (m.kind === 'down') x.inst_mouse_button(inst, m.b, 1);
  else if (m.kind === 'up') x.inst_mouse_button(inst, m.b, 0);
  else if (m.kind === 'leave') x.inst_mouse_leave(inst);
  fw.poke();
}

function key(m) {
  const k = KEYS[m.code];
  if (m.down) {
    if (k) x.inst_key(inst, k, 1, m.mods | 0);
    else if (MODKEYS.has(m.key)) x.inst_key(inst, 0, 1, m.mods | 0);
    if (typeof m.key === 'string' && [...m.key].length === 1 && !(m.mods & 10)) mod.text(inst, m.key);   // not with Ctrl or Meta
  } else if (k) x.inst_key(inst, k, 0, m.mods | 0);
  else if (MODKEYS.has(m.key)) x.inst_key(inst, 0, 0, m.mods | 0);
  fw.poke();
}

function handle(m) {
  switch (m.type) {
    case 'init': return init(m);
    case 'resize': {
      W = m.w; H = m.h; scale = m.scale || scale;
      x.inst_resize(inst, W, H, scale);
      sizeCanvas();
      fw.poke();
      return;
    }
    case 'pointer': return pointer(m);
    case 'wheel': x.inst_mouse_move(inst, m.x, m.y); x.inst_scroll(inst, m.dx, m.dy); fw.poke(); return;
    case 'key': return key(m);
    case 'text': mod.text(inst, m.s); fw.poke(); return;
    case 'focus': x.inst_focus(inst, m.on ? 1 : 0); fw.poke(); return;
    case 'theme': x.inst_set_theme(inst, m.dark ? 1 : 0); fw.poke(); return;
    case 'clipboard': mod.setClipboardCache(m.s); return;
    case 'cancel_press':
      x.inst_mouse_move(inst, -10000, -10000);
      for (let b = 0; b < 3; b++) x.inst_mouse_button(inst, b, 0);
      fw.poke();
      return;
    case 'visible': fw.setVisible(m.on); return;
    case 'wake': fw.poke(); return;   // what jc_wake does for a module on this thread
    case 'tick': fw.onTick(m.t, frame); return;
    case 'snapshot':   // the current picture as a PNG (tests and screenshots): drawn again in this same task, so the GPU buffer is intact
      if (gl) gl.draw(mod, inst);
      return canvas.convertToBlob({ type: 'image/png' }).then((b) => b.arrayBuffer()).then((buf) => postMessage({ type: 'snapshot', id: m.id, png: buf }, [buf]));
    case 'stats': postMessage({ type: 'stats', id: m.id, ...report() }); return;
  }
}

let chain = Promise.resolve();   // messages run in order, also while init is still loading the module
self.onmessage = (e) => {
  chain = chain.then(() => handle(e.data)).catch((err) => postMessage({ type: 'error', message: String((err && err.stack) || err) }));
};
