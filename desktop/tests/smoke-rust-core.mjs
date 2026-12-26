// Automated smoke test for the Tauri Rust-core prototype.
// Preconditions: Electron app stopped; HUB connected; exe built with:
//   cargo build --release --features custom-protocol
// Run: node tests/smoke-rust-core.mjs
import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '../..');
const exe = path.join(here, '../src-tauri/target/release/usbhub-tauri-prototype.exe');
const recordFile = path.join(root, 'tmp/tauri_rust_record_test.csv');
const env = { ...process.env, USBHUB_RUST_CORE: '1', WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS: '--remote-debugging-port=9228' };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let ws = null;
let child = null;
let nextId = 0;
const pending = new Map();

async function evalJs(expression, timeoutMs = 8000) {
  const id = ++nextId;
  const result = await new Promise((resolve, reject) => {
    pending.set(id, { resolve, reject });
    ws.send(JSON.stringify({ id, method: 'Runtime.evaluate', params: { expression, awaitPromise: true, returnByValue: true } }));
    setTimeout(() => { if (pending.has(id)) { pending.delete(id); reject(new Error('CDP timeout')); } }, timeoutMs);
  });
  if (result.exceptionDetails) throw new Error('JS exception: ' + JSON.stringify(result.exceptionDetails).slice(0, 500));
  return result.result?.value;
}

function assert(ok, msg) { if (!ok) throw new Error('ASSERT: ' + msg); console.log('ok  ' + msg); }

try {
  child = spawn(exe, [], { env, stdio: 'ignore' });
  let tabs = null;
  for (let i = 0; i < 40; i++) {
    await sleep(400);
    try {
      const r = await fetch('http://127.0.0.1:9228/json');
      tabs = await r.json();
      if (tabs.length) break;
    } catch {}
  }
  assert(tabs && tabs.length > 0, 'WebView2 page target appears');
  ws = new WebSocket(tabs[0].webSocketDebuggerUrl);
  ws.onmessage = (e) => {
    const m = JSON.parse(e.data);
    if (m.id && pending.has(m.id)) { pending.get(m.id).resolve(m.result); pending.delete(m.id); }
  };
  await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
  let ui = { conn: '', fw: '', sum: '—' };
  for (let i = 0; i < 24; i++) {
    await sleep(500);
    ui = JSON.parse(await evalJs("JSON.stringify({conn:document.getElementById('connText').textContent,fw:document.getElementById('fwBadge').textContent,sum:document.getElementById('sumPower').textContent})"));
    if (ui.conn === '设备已连接' && ui.fw.startsWith('设备 0.9.') && ui.sum !== '—') break;
  }
  assert(ui.conn === '设备已连接', 'UI shows device connected');
  assert(ui.fw.startsWith('设备 0.9.'), 'UI receives firmware version');
  assert(ui.sum !== '—', 'UI receives live power state');
  const appInfo = JSON.parse(await evalJs("(async()=>JSON.stringify(await window.usbhub.getAppInfo()))()"));
  assert(appInfo.version === '2.0.2', 'app version is 2.0.2');
  assert((await evalJs("document.getElementById('aboutCompat').textContent")) === '正常', 'firmware/app compatibility shows 正常');
  const metrics = JSON.parse(await evalJs("(async()=>JSON.stringify(await window.usbhub.runtimeMetrics()))()"));
  assert(metrics.seq > 0, 'Rust native metrics sequence is advancing');
  assert(metrics.ram && metrics.ram.total > 0 && metrics.ram.percent > 0, 'Rust native CPU/RAM metrics present');
  assert(metrics.cpu && typeof metrics.cpu.usage === 'number', 'Rust native CPU usage present');
  assert(metrics.net && typeof metrics.net.up === 'number' && typeof metrics.net.down === 'number', 'Rust native network rates present');
  assert(Array.isArray(metrics.gpu) && metrics.gpu.length > 0, 'Rust native PDH GPU metrics present');
  assert(metrics.gpu[0].name && metrics.gpu[0].name !== 'GPU' && metrics.gpu[0].mem_total > 0, 'Rust core reports real GPU name and total VRAM from registry');
  assert(metrics.cpu.model && metrics.cpu.model !== 'CPU', 'Rust core reports real CPU model from registry');
  const lyricRows = JSON.parse(await evalJs("(async()=>JSON.stringify(await window.usbhub.debugLyrics('Shape of You','Ed Sheeran',233)))()", 25000));
  assert(Array.isArray(lyricRows) && lyricRows.length > 0 && Array.isArray(lyricRows[0]) && lyricRows[0].length === 2, 'Rust WinHTTP lyric fetch parses lrclib synced lyrics');

  if (fs.existsSync(recordFile)) fs.unlinkSync(recordFile);
  const rec = JSON.parse(await evalJs(`(async()=>{
    const p=await window.usbhub.startRecording(${JSON.stringify(recordFile)});
    const n=await window.usbhub.recordSample({uptime:1,up:true,anom:0,w:1.2,pw:[0,0,0,0.1,0.2,0.3],v:[5.6,5.6,5.6,5.6,5.6,5.6],i:[0,0,0,0.01,0.02,0.03],rx:[0,0,0,1,2,3],tx:[0,0,0,4,5,6]});
    const s=await window.usbhub.stopRecording();
    return JSON.stringify({p,n,s});
  })()`));
  assert(rec.p === recordFile && rec.s === recordFile && rec.n === 1, 'recording IPC returns path and count');
  assert(fs.existsSync(recordFile), 'CSV file created');
  const lines = fs.readFileSync(recordFile, 'utf8').trim().split(/\r?\n/);
  assert(lines.length === 2, 'CSV has header plus one sample');
  assert(lines[0].split(',').length === 35 && lines[0].startsWith('time,device_uptime_s,usb3_up,anom,total_w,pw_1'), 'CSV header has 35 columns');
  assert(lines[1].includes(',1,1,0,1.2,0,0,0,0.1,0.2,0.3,'), 'CSV row contains expected values');

  const on = JSON.parse(await evalJs("(async()=>JSON.stringify({on:await window.usbhub.setAutoStart(true),q:await window.usbhub.getAutoStart()}))()"));
  assert(on.on === true && on.q.enabled === true, 'auto-start toggle on');
  const regOn = spawnSync('reg.exe', ['query', 'HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run', '/v', 'USBHubDesktopTauriPrototype'], { encoding: 'utf8' });
  assert(regOn.status === 0, 'HKCU Run registry value exists');
  assert(regOn.stdout.includes('--hidden'), 'Run registry command includes --hidden');
  const off = JSON.parse(await evalJs("(async()=>JSON.stringify({off:await window.usbhub.setAutoStart(false),q:await window.usbhub.getAutoStart()}))()"));
  assert(off.off === false && off.q.enabled === false, 'auto-start toggle off');
  const regOff = spawnSync('reg.exe', ['query', 'HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run', '/v', 'USBHubDesktopTauriPrototype'], { encoding: 'utf8' });
  assert(regOff.status !== 0, 'HKCU Run registry value removed');

  const sent = await evalJs("window.usbhub.send({cmd:'ctl',id:'smoke-goto',act:'goto',page:3})");
  assert(sent === true, 'ctl goto accepted by Rust core');
  await evalJs("window.usbhub.send({cmd:'ctl',id:'smoke-goto-music',act:'goto',page:9})");
  await sleep(1200);
  const music = JSON.parse(await evalJs("(async()=>JSON.stringify(await window.usbhub.runtimeMusic()))()"));
  assert(typeof music.title === 'string' && typeof music.artist === 'string' && Array.isArray(music.spec) && music.spec.length === 24, 'native SMTC media state command returns expected shape');
  const wallResult = JSON.parse(await evalJs(`new Promise(resolve=>{
    const off=window.usbhub.onEvent(ev=>{ if(ev.ev==='wallpaper_result'){ off(); resolve(JSON.stringify(ev)); } });
    setTimeout(()=>window.usbhub.send({cmd:'wallpaper',data:'AAAA'}),250);
    setTimeout(()=>resolve(JSON.stringify({ev:'timeout'})),3000);
  })`));
  assert(wallResult.ev === 'wallpaper_result' && wallResult.ok === false && wallResult.error === '图片尺寸不正确', 'invalid wallpaper is rejected without touching HUB');
  const flashResult = JSON.parse(await evalJs(`new Promise(async resolve=>{
    const off=window.usbhub.onEvent(ev=>{ if(ev.ev==='flash_result'){ off(); resolve(JSON.stringify(ev)); } });
    await new Promise(r=>setTimeout(r,250));
    const accepted=await window.usbhub.flashFirmware('C:/Users/zhengtuo/Desktop/HUB/tmp/does-not-exist.bin');
    if(!accepted) resolve(JSON.stringify({ev:'rejected'}));
    setTimeout(()=>resolve(JSON.stringify({ev:'timeout'})),3000);
  })`));
  assert(flashResult.ev === 'flash_result' && flashResult.ok === false && flashResult.error === '找不到选择的固件文件', 'missing firmware file is rejected without entering OTA mode');
  await sleep(1200);
  await evalJs("window.usbhub.send({cmd:'ctl',id:'smoke-goto-return',act:'goto',page:8})");
  let pageNow = -1;
  for (let i = 0; i < 12; i++) { await sleep(400); pageNow = await evalJs("window.usbhub.runtimePage()"); if (pageNow === 8) break; }
  assert(pageNow === 8, 'runtime_page reports current HUB page');
  // Native process automation: add a temporary rule for a uniquely named copy of ping.exe.
  const prefs = JSON.parse(await evalJs("(async()=>JSON.stringify(await window.usbhub.getPrefs()))()"));
  const oldAuto = prefs.automation || [];
  const dummyExe = path.join(root, 'tmp', 'usbhub_auto_smoke.exe');
  fs.copyFileSync('C:\\Windows\\System32\\ping.exe', dummyExe);
  let dummy = null;
  try {
    const newAuto = [...oldAuto, { id: 'smoke-auto', trigger: 'process', process: 'usbhub_auto_smoke.exe', page: 0, delay: 0, enabled: true }];
    await evalJs(`(async()=>await window.usbhub.setPrefs({automation:${JSON.stringify(newAuto)}}))()`);
    await sleep(1800);
    dummy = spawn(dummyExe, ['-n', '6', '127.0.0.1'], { stdio: 'ignore', windowsHide: true });
    let page = -1;
    for (let i = 0; i < 16; i++) {
      await sleep(500);
      page = await evalJs("window.usbhub.runtimePage()");
      if (page === 0) break;
    }
    assert(page === 0, 'native Windows process automation triggers configured page for new process');
  } finally {
    try { dummy?.kill(); } catch {}
    await evalJs(`(async()=>await window.usbhub.setPrefs({automation:${JSON.stringify(oldAuto)}}))()`).catch(() => {});
    await evalJs("window.usbhub.send({cmd:'ctl',id:'smoke-auto-return',act:'goto',page:8})").catch(() => {});
    await sleep(1200);
    try { fs.unlinkSync(dummyExe); } catch {}
  }
  console.log('PASS: Tauri Rust core smoke tests');
  process.exitCode = 0;
} catch (e) {
  console.error('FAIL:', e.message);
  process.exitCode = 1;
} finally {
  try { if (ws) ws.close(); } catch {}
  try { if (child && !child.killed) child.kill(); } catch {}
}
