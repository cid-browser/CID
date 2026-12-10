// Brave vs CID: page load time, memory and CPU, on Windows and Linux.
//
// Each run starts the browser with a fresh profile and its windows kept off the screen:
// on Windows off the monitors (launch-offscreen.ps1), on Linux in a virtual KWin session
// of the benchmark's own (Wayland, GPU-accelerated). Only the processes a run starts are
// measured and closed, by process tree, so browsers already open (including another
// Brave) are never touched.
// CID runs with data folders of its own (CID_PROFILE): the CID in use, and its data,
// are never touched.
//
// Environment:
//   MODE    all   (default) every URL at start, wait for all of them
//           first every URL at start (like a restored session), wait for the visible one
//           seq   one after another in new foreground tabs, like someone browsing
//   ROUNDS  rounds of every run (default 2; the order alternates between rounds)
//   RUNS    JSON list: "brave", "cid" or objects such as
//           {"name": "cid-x", "exe": "...", "flags": "--chromium-flag", "env": {...},
//            "conf": "[section]\nkey=value\n", "filters": "folder"}. CID without Chrome
//           extensions (lighter): {"name": "cid-light", "conf": "[browser]\nchromeStyle=false\n"}
//   URLS    space-separated URLs (default: eight common sites)
//   CID_EXE CID to test (default in this repository: dist/bin/cid.exe on Windows,
//           build/linux/bin/cid on Linux)
//   BRAVE_EXE Brave to test (default: the per-user install on Windows; on Linux
//           brave-browser, brave-origin or brave in /usr/bin)
//   THREADS if set, CPU per thread name is written to .work/threads-<run>.txt
//   OPEN_FROM=previous  in seq mode, open each page from the previous one, not the first
//
// Usage: MODE=seq ROUNDS=3 RUNS='["brave","cid"]' node tools/bench/bench.js
const { execFileSync, spawn } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const WIN = process.platform === 'win32';
const HERE = __dirname;
const WORK = path.join(HERE, '.work');
const XDG_CONFIG = process.env.XDG_CONFIG_HOME || path.join(os.homedir(), '.config');
const XDG_DATA = process.env.XDG_DATA_HOME || path.join(os.homedir(), '.local', 'share');
const BRAVE = process.env.BRAVE_EXE || (WIN
  ? path.join(process.env.LOCALAPPDATA, 'BraveSoftware/Brave-Browser/Application/brave.exe')
  : ['brave-browser', 'brave-origin', 'brave'].map(n => '/usr/bin/' + n).find(f => fs.existsSync(f)));
const CID = process.env.CID_EXE || (WIN
  ? path.join(HERE, '..', '..', 'dist', 'bin', 'cid.exe')
  : path.join(HERE, '..', '..', 'build', 'linux', 'bin', 'cid'));
// Linux: only the processes of the browser's executable are measured. Brave starts from
// a shell script, with a couple of helper processes, that isn't counted.
const BRAVE_NAME = WIN ? 'brave.exe' : 'brave';
const exeName = run => kindOf(run) === 'brave' ? BRAVE_NAME : path.basename(run.exe || CID).toLowerCase();
const BRAVE_PROFILE = path.join(WORK, 'brave-profile');
const CID_PROFILE = 'bench';
// CID's folders: settings (cid.conf), and data (ad block lists, Chromium's profile…).
const CID_LOCAL = WIN ? path.join(process.env.LOCALAPPDATA, 'CID-' + CID_PROFILE) : path.join(XDG_CONFIG, 'CID-' + CID_PROFILE);
const CID_ROAMING = WIN ? path.join(process.env.APPDATA, 'CID-' + CID_PROFILE) : path.join(XDG_DATA, 'CID-' + CID_PROFILE);
const USER_FILTERS = WIN ? path.join(process.env.APPDATA, 'CID', 'filters') : path.join(XDG_DATA, 'CID', 'filters');
const FILTERS = path.join(WORK, 'filters'); // copy of the ad block lists CID already has
const URLS = process.env.URLS ? process.env.URLS.split(' ') : [
  'https://es.wikipedia.org/wiki/Navegador_web',
  'https://github.com/',
  'https://www.bbc.com/',
  'https://elpais.com/',
  'https://www.amazon.es/',
  'https://www.youtube.com/',
  'https://stackoverflow.com/questions',
  'https://www.marca.com/',
];
const MODE = process.env.MODE || 'all';
const ROUNDS = Number(process.env.ROUNDS || 2);
const LOAD_TIMEOUT = 60000;
const SETTLE_MS = 15000; // after loading, before measuring: late ads, trackers, freezing
const RUNS = JSON.parse(process.env.RUNS || '["brave","cid"]').map(r => typeof r === 'string' ? { name: r } : r);
const LOG = path.join(WORK, 'log.txt');

const kindOf = run => run.name === 'brave' ? 'brave' : 'cid';
const sleep = ms => new Promise(r => setTimeout(r, ms));
const log = (...a) => { console.log(...a); fs.appendFileSync(LOG, a.join(' ') + '\n'); };
const ps = (args, env) => execFileSync('powershell', ['-NoProfile', '-ExecutionPolicy', 'Bypass', ...args],
  { encoding: 'utf8', cwd: HERE, env: env || process.env });
const hostOf = u => { try { return new URL(u).hostname.replace(/^www\./, ''); } catch { return ''; } };

// All processes: pid, parent, exe, Chromium process type, private bytes, working set, CPU
// seconds. On Linux the memory is read later, only for the processes measured (memory()).
function processes() {
  if (!WIN) return processesLinux();
  const out = ps(['-Command', `Get-CimInstance Win32_Process | ForEach-Object { ` +
    `$t = if ($_.CommandLine -match '--type=([a-z-]+)') { $Matches[1] } else { 'browser' }; ` +
    `if ($_.CommandLine -match 'utility-sub-type=([A-Za-z_.]+)') { $t = $t + ':' + ($Matches[1] -split '\\.')[0] }; ` +
    `[string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0}|{1}|{2}|{3}|{4}|{5}|{6}', $_.ProcessId, ` +
    `$_.ParentProcessId, $_.Name, $t, $_.PrivatePageCount, $_.WorkingSetSize, ($_.UserModeTime + $_.KernelModeTime) / 1e7) }`]);
  return out.trim().split(/\r?\n/).filter(Boolean).map(l => {
    const [pid, ppid, name, type, priv, ws, cpu] = l.split('|');
    return { pid: +pid, ppid: +ppid, name: name.toLowerCase(), type, priv: +priv, ws: +ws, cpu: +cpu };
  });
}

const CLK_TCK = 100; // USER_HZ, the unit of CPU times in /proc/<pid>/stat

function processesLinux() {
  const all = [];
  for (const d of fs.readdirSync('/proc')) {
    if (!/^\d+$/.test(d)) continue;
    try {
      const stat = fs.readFileSync(`/proc/${d}/stat`, 'utf8');
      const f = stat.slice(stat.lastIndexOf(')') + 2).split(' '); // f[0] is field 3, state
      const cmd = fs.readFileSync(`/proc/${d}/cmdline`, 'utf8').replace(/\0/g, ' ');
      let type = (cmd.match(/--type=([a-z-]+)/) || [, 'browser'])[1];
      const sub = cmd.match(/utility-sub-type=([A-Za-z_.]+)/);
      if (sub) type += ':' + sub[1].split('.')[0];
      let name;
      try { name = path.basename(fs.readlinkSync(`/proc/${d}/exe`)); } catch { name = fs.readFileSync(`/proc/${d}/comm`, 'utf8').trim(); }
      all.push({ pid: +d, ppid: +f[1], name: name.toLowerCase(), type, cpu: (+f[11] + +f[12]) / CLK_TCK });
    } catch {} // exited meanwhile
  }
  return all;
}

// Linux: private (resident, not shared), RSS and PSS (shared pages split among the
// processes that share them, so the sum is the memory the tree really uses), in bytes.
function memory(p) {
  if (WIN) return;
  p.priv = p.ws = p.pss = 0;
  try {
    const t = fs.readFileSync(`/proc/${p.pid}/smaps_rollup`, 'utf8');
    const kb = k => 1024 * Number((t.match(new RegExp('^' + k + ':\\s+(\\d+)', 'm')) || [, 0])[1]);
    p.priv = kb('Private_Clean') + kb('Private_Dirty');
    p.ws = kb('Rss');
    p.pss = kb('Pss');
  } catch {}
}

// The process and everything it started (that is still running).
function tree(rootPid, all = processes()) {
  const ids = new Set([rootPid]);
  for (let grew = true; grew;) {
    grew = false;
    for (const p of all)
      if (!ids.has(p.pid) && ids.has(p.ppid)) { ids.add(p.pid); grew = true; }
  }
  return all.filter(p => ids.has(p.pid));
}

function stats(rootPid, exeName) {
  const by = {};
  const total = { count: 0, privMB: 0, wsMB: 0, pssMB: 0, cpuS: 0 };
  const procs = tree(rootPid).filter(p => WIN || p.name === exeName);
  for (const p of procs) {
    memory(p);
    const e = by[p.type] || (by[p.type] = { count: 0, privMB: 0, wsMB: 0, pssMB: 0, cpuS: 0 });
    for (const o of [e, total]) {
      o.count++; o.privMB += p.priv / 1048576; o.wsMB += p.ws / 1048576; o.pssMB += (p.pss || 0) / 1048576; o.cpuS += p.cpu;
    }
  }
  return { total, by, pids: procs.map(p => p.pid) };
}

function killTree(rootPid) {
  if (!rootPid) return;
  for (const p of tree(rootPid).reverse()) {
    try {
      if (WIN) execFileSync('taskkill', ['/F', '/PID', String(p.pid)], { stdio: 'ignore' });
      else process.kill(p.pid, 'SIGKILL');
    } catch {}
  }
}

// Linux: a virtual KWin session (Wayland, 1920×1080, nothing on the screen) for the runs'
// windows, with a config folder of its own so the user's KWin settings are not touched.
// Its window rule keeps every main window at 0,0 and 1920×1080, as on Windows.
// CID runs on X11 (Chromium can embed its pages in CID's window only there): the session
// starts an Xwayland of its own for it, and Brave stays on Wayland.
// The session, and every browser in it, also get a D-Bus session bus of their own, so
// nothing reaches the desktop: no notifications, no media player in Plasma's media
// controls (MPRIS), no keyring prompts.
const WAYLAND_SOCKET = 'cid-bench-' + process.pid;
const SESSION_INFO = path.join(WORK, 'session-' + process.pid + '.txt');
let kwin = null, dbus = null;
const session = {}; // DISPLAY, XAUTHORITY and DBUS_SESSION_BUS_ADDRESS for the browsers

async function startDisplay() {
  dbus = spawn('dbus-daemon', ['--session', '--nofork', '--nopidfile', '--print-address=1'],
    { stdio: ['ignore', 'pipe', 'ignore'], detached: true });
  session.DBUS_SESSION_BUS_ADDRESS = await new Promise((resolve, reject) => {
    let out = '';
    dbus.stdout.on('data', d => { out += d; if (out.includes('\n')) resolve(out.trim()); });
    dbus.once('error', reject);
    dbus.once('exit', code => reject(new Error('dbus-daemon exited ' + code)));
  });

  const config = path.join(WORK, 'kwin-config');
  fs.mkdirSync(config, { recursive: true });
  fs.writeFileSync(path.join(config, 'kwinrulesrc'), '[General]\ncount=1\nrules=1\n\n[1]\n' +
    'Description=bench\ntypes=1\nposition=0,0\npositionrule=2\nsize=1920,1080\nsizerule=2\n' +
    'maximizehoriz=false\nmaximizehorizrule=2\nmaximizevert=false\nmaximizevertrule=2\n');
  // KWin starts this once Xwayland is up, with its DISPLAY: that's how we learn it.
  const probe = path.join(WORK, 'session-probe.sh');
  fs.writeFileSync(probe, `#!/bin/sh\nprintf '%s\\n%s\\n' "$DISPLAY" "$XAUTHORITY" > '${SESSION_INFO}.tmp' && ` +
    `mv '${SESSION_INFO}.tmp' '${SESSION_INFO}'\n`, { mode: 0o755 });
  fs.rmSync(SESSION_INFO, { force: true });
  const env = { ...process.env, XDG_CONFIG_HOME: config, DBUS_SESSION_BUS_ADDRESS: session.DBUS_SESSION_BUS_ADDRESS };
  delete env.DISPLAY; delete env.WAYLAND_DISPLAY; delete env.WAYLAND_SOCKET; delete env.XAUTHORITY;
  kwin = spawn('kwin_wayland', ['--virtual', '--socket', WAYLAND_SOCKET, '--width', '1920', '--height', '1080',
    '--no-lockscreen', '--xwayland', probe], { env, stdio: 'ignore', detached: true });
  for (let i = 0; i < 200 && !fs.existsSync(SESSION_INFO); ++i) await sleep(100);
  if (!fs.existsSync(SESSION_INFO)) throw new Error('the virtual KWin session (with Xwayland) did not start');
  const [display, xauth] = fs.readFileSync(SESSION_INFO, 'utf8').split('\n');
  fs.rmSync(SESSION_INFO, { force: true });
  if (!display) throw new Error('the virtual KWin session has no Xwayland');
  session.DISPLAY = display;
  if (xauth) session.XAUTHORITY = xauth;
  await sleep(1000);
}

function stopDisplay() {
  for (const p of [kwin, dbus]) if (p) try { process.kill(-p.pid, 'SIGTERM'); } catch {}
  kwin = dbus = null;
}

// Starts it without focus, with its windows off the screen; resolves to its pid.
function launch(exe, args, env) {
  if (!WIN) {
    env = { ...(env || process.env), WAYLAND_DISPLAY: WAYLAND_SOCKET, ...session };
    if (!session.XAUTHORITY) delete env.XAUTHORITY; // the desktop's, not for this Xwayland
    delete env.SESSION_MANAGER; // the desktop's session manager (Qt on X11 registers with it)
    const child = spawn(exe, args, { env, stdio: 'ignore', detached: true });
    child.unref();
    return new Promise((resolve, reject) => {
      child.once('spawn', () => resolve(child.pid));
      child.once('error', reject);
    });
  }
  const quote = a => /[\s"]/.test(a) ? '"' + a.replace(/"/g, '\\"') + '"' : a;
  const cmd = [exe, ...args].map(quote).join(' ');
  const watcher = spawn('powershell', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', 'launch-offscreen.ps1',
    '-CommandLineB64', Buffer.from(cmd, 'utf16le').toString('base64')],
    { cwd: HERE, env: env || process.env, stdio: ['ignore', 'pipe', 'ignore'] });
  return new Promise((resolve, reject) => {
    let out = '';
    watcher.stdout.on('data', d => { out += d; const m = out.match(/^(\d+)\r?\n/); if (m) resolve(Number(m[1])); });
    watcher.on('exit', code => reject(new Error('launcher exited ' + code + ': ' + out)));
  });
}

async function pages(port) {
  const r = await fetch(`http://127.0.0.1:${port}/json/list`);
  return (await r.json()).filter(t => t.type === 'page');
}

function evaluate(wsUrl, expression) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(wsUrl);
    const t = setTimeout(() => { try { ws.close(); } catch {} reject(new Error('timeout')); }, 5000);
    ws.onopen = () => ws.send(JSON.stringify({ id: 1, method: 'Runtime.evaluate',
      params: { expression, returnByValue: true, awaitPromise: true, userGesture: true } }));
    ws.onmessage = m => {
      const d = JSON.parse(m.data);
      if (d.id === 1) { clearTimeout(t); ws.close(); resolve(d.result && d.result.result && d.result.result.value); }
    };
    ws.onerror = e => { clearTimeout(t); reject(e); };
  });
}

const PROBE = `JSON.stringify((() => { const n = performance.getEntriesByType('navigation')[0];
  return { load: n ? n.loadEventEnd : 0 }; })())`;
// Frames per second the visible page gets: it must be rendering, or the comparison is unfair.
// The loop stops after the second, or it would keep the page drawing (and the CPU busy).
const FPS = `new Promise(r => { let n = 0, on = true; const f = () => { n++; if (on) requestAnimationFrame(f); }; requestAnimationFrame(f); setTimeout(() => { on = false; r(n); }, 1000); })`;

// Clicks "Continue with Origin for free" (the last button, inside shadow roots).
const ORIGIN_CONTINUE = `(function find(root) {
  let last = null;
  for (const n of root.querySelectorAll('*')) {
    if (n.tagName === 'LEO-BUTTON' || n.tagName === 'BUTTON') last = n;
    if (n.shadowRoot) last = find(n.shadowRoot) || last;
  }
  return last;
})(document)?.click()`;

let currentPid = 0;
// No sound from either browser (YouTube and other sites start videos by themselves).
const MUTE = '--mute-audio';

// CPU used meanwhile by Brave instances that were already open (they compete for the machine).
const otherBrave = () => new Map(processes().filter(p => p.name === BRAVE_NAME).map(p => [p.pid, p.cpu]));

async function runOnce(run) {
  const othersBefore = otherBrave();
  const kind = kindOf(run);
  const port = { brave: 9222, cid: 9223 }[kind];
  const first = MODE === 'seq' ? URLS.slice(0, 1) : URLS;
  if (kind === 'brave') {
    // A fresh profile each run, like CID; the browser-wide components (Shields
    // lists) stay. Off the screen Brave would think its window is covered and stop
    // rendering it, hence CalculateNativeWinOcclusion.
    fs.rmSync(path.join(BRAVE_PROFILE, 'Default'), { recursive: true, force: true });
    // On Linux: Wayland like CID, and no keyring prompts.
    const platformFlags = WIN ? ['--disable-features=CalculateNativeWinOcclusion'] : ['--ozone-platform=wayland', '--password-store=basic'];
    currentPid = await launch(BRAVE, [`--user-data-dir=${BRAVE_PROFILE}`, `--remote-debugging-port=${port}`, MUTE, '--no-first-run',
      '--no-default-browser-check', '--disable-session-crashed-bubble', '--hide-crash-restore-bubble',
      ...platformFlags, ...first]);
  } else {
    fs.rmSync(CID_LOCAL, { recursive: true, force: true });
    fs.rmSync(CID_ROAMING, { recursive: true, force: true });
    fs.mkdirSync(CID_ROAMING, { recursive: true });
    fs.cpSync(run.filters || FILTERS, path.join(CID_ROAMING, 'filters'), { recursive: true });
    fs.mkdirSync(CID_LOCAL, { recursive: true });
    fs.writeFileSync(path.join(CID_LOCAL, 'cid.conf'), '[General]\ndefaultBrowserAsked=true\n' + (run.conf || ''));
    const env = { ...process.env, ...(run.env || {}), CID_REMOTE_DEBUGGING: String(port), CID_PROFILE };
    env.CID_CHROMIUM_FLAGS = [MUTE, run.flags].filter(Boolean).join(' ');
    currentPid = await launch(run.exe || CID, first, env);
  }
  const t0 = Date.now();

  const loaded = {};
  const wallMs = {};
  const waitFor = async (wanted, since) => {
    while (Date.now() - since < LOAD_TIMEOUT) {
      await sleep(150);
      let targets;
      try { targets = await pages(port); } catch { continue; }
      // Brave Origin's welcome page, instead of the URLs, until it's accepted once (in
      // Local State, which stays between runs).
      for (const t of targets.filter(t => t.url.startsWith('chrome://brave-origin-startup')))
        await evaluate(t.webSocketDebuggerUrl, ORIGIN_CONTINUE).catch(() => {});
      for (const u of wanted) {
        if (loaded[u]) continue;
        const t = targets.find(t => hostOf(t.url) === hostOf(u) && t.webSocketDebuggerUrl);
        if (!t) continue;
        try {
          const v = JSON.parse(await evaluate(t.webSocketDebuggerUrl, PROBE));
          if (v.load > 0) { loaded[u] = v; wallMs[u] = Date.now() - since; }
        } catch {}
      }
      if (wanted.every(u => loaded[u])) return true;
    }
    return false;
  };
  let doneMs = 0;
  if (MODE === 'seq') {
    let ok = await waitFor([URLS[0]], t0);
    for (let i = 1; ok && i < URLS.length; ++i) {
      // The first page (a stable one) opens them all, or with OPEN_FROM=previous the
      // visible one (browsers that freeze background tabs at once).
      const opener = process.env.OPEN_FROM === 'previous' ? URLS[i - 1] : URLS[0];
      const from = (await pages(port)).find(t => hostOf(t.url) === hostOf(opener));
      const start = Date.now();
      await evaluate(from.webSocketDebuggerUrl, `void window.open(${JSON.stringify(URLS[i])}, '_blank', 'noopener')`).catch(() => {});
      ok = await waitFor([URLS[i]], start);
    }
    if (ok) doneMs = Object.values(wallMs).reduce((a, b) => a + b, 0);
  } else if (await waitFor(MODE === 'first' ? URLS.slice(0, 1) : URLS, t0)) {
    doneMs = Date.now() - t0;
  }
  let fps = -1;
  try {
    const visible = MODE === 'seq' ? URLS[URLS.length - 1] : URLS[0];
    const t = (await pages(port)).find(t => hostOf(t.url) === hostOf(visible));
    fps = await evaluate(t.webSocketDebuggerUrl, FPS);
  } catch {}
  await sleep(SETTLE_MS);
  const settled = stats(currentPid, exeName(run));
  const othersAfter = otherBrave();
  let othersCpu = 0;
  for (const [pid, cpu] of othersBefore) if (othersAfter.has(pid)) othersCpu += othersAfter.get(pid) - cpu;
  const elapsedS = (Date.now() - t0) / 1000;
  if (process.env.THREADS)
    fs.writeFileSync(path.join(WORK, 'threads-' + run.name + '.txt'),
      WIN ? ps(['-File', 'threads.ps1', '-PidList', settled.pids.join(',')]) : threadsLinux(settled.pids));
  killTree(currentPid);
  currentPid = 0;
  await sleep(2000);
  return { run: run.name, othersCpu, elapsedS, wallMs, fps, doneMs: doneMs || null, loaded: Object.keys(loaded).length, settled };
}

// CPU seconds per thread name, grouped by process type: the 25 busiest (threads.ps1 on Windows).
function threadsLinux(pids) {
  const types = new Map(processesLinux().map(p => [p.pid, p.type]));
  const rows = {};
  for (const pid of pids) {
    let tids = [];
    try { tids = fs.readdirSync(`/proc/${pid}/task`); } catch { continue; }
    for (const tid of tids) {
      try {
        const stat = fs.readFileSync(`/proc/${pid}/task/${tid}/stat`, 'utf8');
        const f = stat.slice(stat.lastIndexOf(')') + 2).split(' ');
        const name = fs.readFileSync(`/proc/${pid}/task/${tid}/comm`, 'utf8').trim().replace(/\d+$/, '').replace(/\/$/, '') || '(unnamed)';
        const key = `${types.get(pid)} :: ${name}`;
        rows[key] = (rows[key] || 0) + (+f[11] + +f[12]) / CLK_TCK;
      } catch {}
    }
  }
  return Object.entries(rows).sort((a, b) => b[1] - a[1]).slice(0, 25)
    .map(([k, v]) => `${v.toFixed(1).padStart(7)}s  ${k}`).join('\n') + '\n';
}

function report(r, round) {
  const s = r.settled;
  log(`round ${round} ${r.run}: ${MODE} loaded in ${r.doneMs} ms (${r.loaded}/${URLS.length}); ${s.total.count} procs, ` +
      `${s.total.privMB.toFixed(0)} MB private, ${s.total.wsMB.toFixed(0)} MB WS, ` +
      (WIN ? '' : `${s.total.pssMB.toFixed(0)} MB PSS, `) + `${s.total.cpuS.toFixed(1)} s CPU; ` +
      `visible tab ${r.fps} fps; other Brave meanwhile: ${r.othersCpu.toFixed(1)} s CPU in ${r.elapsedS.toFixed(0)} s`);
  log('   by type: ' + Object.entries(s.by).sort((a, b) => b[1].privMB - a[1].privMB)
    .map(([t, e]) => `${t}x${e.count}=${(WIN ? e.privMB : e.pssMB).toFixed(0)}MB/${e.cpuS.toFixed(1)}s`).join(' '));
  if (MODE === 'seq')
    log('   ms per page: ' + URLS.map(u => hostOf(u).split('.')[0] + '=' + (r.wallMs[u] || '-')).join(' '));
}

function restore() {
  if (currentPid) killTree(currentPid);
  stopDisplay();
  for (const d of [CID_LOCAL, CID_ROAMING])
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 20, retryDelay: 250 });
}

async function main() {
  fs.mkdirSync(WORK, { recursive: true });
  const usesCid = RUNS.some(r => kindOf(r) === 'cid');
  if (usesCid) {
    if (!fs.existsSync(FILTERS) && RUNS.some(r => kindOf(r) === 'cid' && !r.filters)) {
      if (!fs.existsSync(USER_FILTERS))
        throw new Error('no ad block lists to copy: run CID once, or give "filters" in RUNS');
      fs.cpSync(USER_FILTERS, FILTERS, { recursive: true });
    }
  }
  for (const sig of ['SIGINT', 'SIGTERM', 'SIGHUP', 'SIGBREAK'])
    process.on(sig, () => { try { restore(); log('interrupted: test data removed'); } finally { process.exit(130); } });
  if (!BRAVE && RUNS.some(r => kindOf(r) === 'brave')) throw new Error('Brave not found: set BRAVE_EXE');
  const all = [];
  try {
    if (!WIN) await startDisplay();
    log(`=== ${new Date().toISOString()} mode ${MODE}, runs: ${RUNS.map(r => r.name).join(', ')}`);
    const warm = new Set();
    for (const run of RUNS) {
      if (!warm.has(kindOf(run))) { warm.add(kindOf(run)); await runOnce(run); } // warm-up (OS file cache), discarded
    }
    for (let round = 1; round <= ROUNDS; ++round) {
      for (const run of round % 2 ? RUNS : [...RUNS].reverse()) {
        const res = await runOnce(run);
        all.push(res);
        report(res, round);
      }
    }
    for (const run of RUNS) {
      const rs = all.filter(r => r.run === run.name);
      const avg = f => rs.reduce((s, r) => s + f(r), 0) / rs.length;
      log(`AVG ${run.name}: ${(avg(r => r.doneMs || LOAD_TIMEOUT) / 1000).toFixed(1)} s, ` +
          `${avg(r => r.settled.total.privMB).toFixed(0)} MB private, ${avg(r => r.settled.total.wsMB).toFixed(0)} MB WS, ` +
          (WIN ? '' : `${avg(r => r.settled.total.pssMB).toFixed(0)} MB PSS, `) +
          `${avg(r => r.settled.total.cpuS).toFixed(1)} s CPU` +
          (rs.some(r => !r.doneMs) ? ` (${rs.filter(r => !r.doneMs).length} runs did not finish)` : ''));
    }
  } finally {
    stopDisplay();
    if (usesCid) {
      restore();
      log('CID test data removed');
    }
    fs.writeFileSync(path.join(WORK, 'results.json'), JSON.stringify(all, null, 1));
  }
}

main().catch(e => { log('ERROR ' + (e.stack || e)); process.exitCode = 1; });
