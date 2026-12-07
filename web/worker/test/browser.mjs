// Headless-browser test of worker mode: node web/worker/test/browser.mjs [shotsDir]
// Needs web/build/worker/demo.wasm (web/worker/build.sh) and Edge or Chrome on Windows (the idle CPU is read from
// the browser's own processes). Starts a static server on 127.0.0.1 and a headless browser with a scratch
// profile (no window, no sound) for each run, lets test/harness.html drive the demo with synthetic events,
// prints the numbers, and stops everything it started. (No DevTools protocol: some machines disallow it by
// policy, and the harness needs none.)
import http from 'node:http';
import { spawn, spawnSync } from 'node:child_process';
import { readFileSync, existsSync, mkdtempSync, rmSync, mkdirSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, extname, normalize } from 'node:path';
import { fileURLToPath } from 'node:url';

const WEB = fileURLToPath(new URL('../../', import.meta.url));
const shots = process.argv[2];
if (shots) mkdirSync(shots, { recursive: true });
const exe = [process.env.CUI_BROWSER, 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', 'C:/Program Files/Microsoft/Edge/Application/msedge.exe',
  'C:/Program Files/Google/Chrome/Application/chrome.exe'].find((p) => p && existsSync(p));
if (!exe) { console.error('no Edge or Chrome found: set CUI_BROWSER'); process.exit(2); }
const exeName = exe.split(/[\\/]/).pop();

const MIME = { '.html': 'text/html', '.js': 'text/javascript', '.wasm': 'application/wasm', '.css': 'text/css' };
let current = null;   // the run in progress: { profile, resolveDone, shotPrefix }
const body = (req) => new Promise((r) => { const c = []; req.on('data', (d) => c.push(d)); req.on('end', () => r(Buffer.concat(c))); });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// CPU seconds used so far by every process of the browser that was started with this profile folder
function cpuSeconds(profile) {
  const ps = `$p='${profile.replace(/\\/g, '/')}'; (Get-CimInstance Win32_Process -Filter "Name='${exeName}'" | Where-Object { $_.CommandLine -and $_.CommandLine.Replace('\\','/').Contains($p) } | ForEach-Object { $_.UserModeTime + $_.KernelModeTime } | Measure-Object -Sum).Sum / 1e7`;
  const r = spawnSync('powershell', ['-NoProfile', '-NonInteractive', '-Command', ps], { encoding: 'utf8' });
  return parseFloat(r.stdout.trim()) || 0;
}

const server = http.createServer(async (req, res) => {
  const u = new URL(req.url, 'http://x');
  const json = (o) => { res.writeHead(200, { 'content-type': 'application/json' }); res.end(JSON.stringify(o)); };
  if (req.method === 'POST') {
    const b = await body(req);
    if (u.pathname === '/done') { current.resolveDone(JSON.parse(b.toString() || '{}')); return json({}); }
    if (u.pathname === '/log') { console.log('page:', b.toString()); return json({}); }
    if (u.pathname === '/shot') { if (shots) writeFileSync(join(shots, `${current.shotPrefix}-${u.searchParams.get('name')}.png`), b); return json({}); }
    if (u.pathname === '/idle-begin') {   // 4 s of idle, measured from outside the browser
      const c0 = cpuSeconds(current.profile), t0 = Date.now();
      await sleep(4000);
      const c1 = cpuSeconds(current.profile), secs = (Date.now() - t0) / 1000;
      return json({ seconds: +secs.toFixed(1), browserCpuPercentOfOneCore: +(((c1 - c0) / secs) * 100).toFixed(2) });
    }
    res.writeHead(404); return res.end();
  }
  const p = normalize(join(WEB, decodeURIComponent(u.pathname)));
  if (!p.startsWith(normalize(WEB)) || !existsSync(p) || !/\.\w+$/.test(p)) { res.writeHead(404); return res.end(); }
  res.writeHead(200, { 'content-type': MIME[extname(p)] || 'application/octet-stream', 'cache-control': 'no-store' });
  res.end(readFileSync(p));
});
await new Promise((r) => server.listen(0, '127.0.0.1', r));
const origin = `http://127.0.0.1:${server.address().port}`;

async function run(query, shotPrefix) {
  const profile = mkdtempSync(join(tmpdir(), 'cui-worker-'));
  const done = new Promise((r) => { current = { profile, resolveDone: r, shotPrefix }; });
  const proc = spawn(exe, ['--headless=new', `--user-data-dir=${profile}`, '--no-first-run', '--no-default-browser-check', '--mute-audio',
    '--disable-extensions', '--disable-background-networking', '--disable-component-update', '--use-angle=swiftshader', '--enable-unsafe-swiftshader',
    '--window-size=420,520', `${origin}/worker/test/harness.html?${query}`], { stdio: 'ignore' });
  let r;
  try {
    r = await Promise.race([done, sleep(90000).then(() => ({ failed: 'timeout' }))]);
  } finally {
    try { proc.kill(); } catch {}
    if (process.platform === 'win32') spawnSync('taskkill', ['/F', '/T', '/PID', String(proc.pid)], { stdio: 'ignore' });
    await sleep(700);
    try { rmSync(profile, { recursive: true, force: true }); } catch {}
  }
  return r;
}

const checks = [];
const check = (name, ok, detail = '') => { checks.push([name, !!ok]); console.log(ok ? 'ok  ' : 'FAIL', name, detail); };
const all = {};
try {
  all.control_blank = await run('mode=blank', 'blank');
  for (const renderer of ['gl', 'sw']) for (const scheme of ['dark', 'light']) {
    const tag = `${renderer}-${scheme}`;
    const r = all[tag] = await run(`renderer=${renderer}&scheme=${scheme}`, tag);
    if (r.failed) { check(`${tag}: ran`, false, r.failed); continue; }
    check(`${tag}: the renderer asked for is the one used`, r.renderer === renderer, r.renderer);
    check(`${tag}: idle draws nothing, asks for no tick, keeps no timer`, r.idle.frames === 0 && r.idle.ticksRequested === 0 && r.idle.ticksSent === 0 && r.idle.timers === 0 && r.idle.schedulerIdle);
    check(`${tag}: pointer input draws, at most one frame per event`, r.mouse.frames > 0 && r.mouse.frames <= 140, `${r.mouse.frames} frames for 120 events (a few more: the hover animation)`);
    check(`${tag}: hover and click change the picture`, r.hashHover !== r.hashIdle && r.hashClick !== r.hashHover);
    check(`${tag}: idle again after the click`, r.clickThenIdleFrames === 0, `${r.clickThenIdleFrames} frames in 1.5 s`);
    check(`${tag}: a touch swipe scrolls, eased over more frames than finger moves`, r.hashAfterSwipe !== r.hashBeforeSwipe && r.swipe.wheelMessages > r.swipe.moves, JSON.stringify(r.swipe));
    check(`${tag}: nothing draws after the fling ends`, r.swipe.framesAfterSettled === 0 && r.swipe.schedulerIdle);
    check(`${tag}: a wheel notch draws`, r.wheelFrames > 0 && r.hashAfterWheel !== r.hashAfterSwipe, `${r.wheelFrames} frames`);
  }
} finally {
  server.close();
}
console.log(JSON.stringify(all, null, 1));
const bad = checks.filter((c) => !c[1]);
console.log(bad.length ? `${bad.length} FAILED` : `browser tests passed (${checks.length} checks)`);
process.exit(bad.length ? 1 : 0);
