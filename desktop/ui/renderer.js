(() => {
  'use strict';
  const api = window.usbhub;
  const NAMES = ['A1', 'A2', 'A3', 'A4', 'A5', 'C6'];
  const COLORS = ['#5fb8ff', '#42d392', '#ffb76b', '#b494ff', '#ef8fb5', '#f06c6c'];
  const MAX_HISTORY = 120;
  const views = {
    monitor: ['实时监控', '6 个端口的速率、电压和电流'],
    config: ['设备配置', '网络与远程 · HUB 屏幕与行为 · 自动化 · 固件维护'],
    record: ['数据录制', '将 6 个端口的实时数据保存为表格'],
    settings: ['应用设置', '界面主题 · 开机启动 · 凭据 · 应用信息'],
  };

  let connected = false;
  let port = '';
  let fw = '';
  let localMac = '';
  let lastState = null;
  let history = [];
  let recording = false;
  let flashing = false;
  let recordPath = '';
  let recordCount = 0;
  let appInfo = null;
  let prefs = { automation: [], pages: 0x7FF, pageOrder: [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10], defaultPage: 0, allowRemoteShutdown: false, deepseekKey: '', idleStyle: 0, wallTheme: 0, telemetryMs: 1000, theme: 'system' };
  const darkMq = window.matchMedia ? window.matchMedia('(prefers-color-scheme: dark)') : { matches: false, addEventListener: () => {} };
  let currentThemeMode = 'system';
  function applyTheme(mode) {
    mode = ['light', 'dark', 'system'].includes(mode) ? mode : 'system';
    currentThemeMode = mode;
    const dark = mode === 'dark' || (mode === 'system' && !!darkMq.matches);
    document.documentElement.dataset.theme = dark ? 'dark' : 'light';
    document.querySelectorAll('.theme-btn').forEach((b) => b.classList.toggle('active', b.dataset.themeChoice === mode));
    const note = $('themeNote');
    if (note) note.textContent = mode === 'system'
      ? '跟随系统：当前显示为' + (dark ? '深色' : '浅色') + '，Windows 切换模式时自动跟随。'
      : (mode === 'dark' ? '已选择深色主题。' : '已选择浅色主题。');
  }
  darkMq.addEventListener('change', () => { if (currentThemeMode === 'system') applyTheme('system'); });
  let fwProto = 0;
  let minAgent = '';
const PAGE_NAMES = ['待机', '端口', '波形', '性能', '远程开机', '设置', 'DeepSeek 余额', '日历', 'DeepSeek 鲸鱼余额', '音乐歌词', '音乐频谱'];
  const PAGE_IDS = ['pgIdle', 'pgPorts', 'pgWave', 'pgPerf', 'pgWol', 'pgSettings', 'pgDeepseek'];

  const $ = (id) => document.getElementById(id);
  const num = (v) => { const n = Number(v); return Number.isFinite(n) ? n : 0; };
  const arr6 = (a) => { const r = Array.from({ length: 6 }, (_, i) => num(a && a[i])); return r; };
  const esc = (s) => String(s == null ? '' : s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

  function fmtRate(bps) {
    bps = Math.max(0, Number(bps) || 0);
    if (bps < 1024) return Math.round(bps) + ' B/s';
    if (bps < 1024 * 1024) return (bps / 1024).toFixed(1) + ' KB/s';
    if (bps < 1024 * 1024 * 1024) return (bps / 1024 / 1024).toFixed(2) + ' MB/s';
    return (bps / 1024 / 1024 / 1024).toFixed(2) + ' GB/s';
  }
  function fmtUptime(sec) {
    sec = Math.max(0, Math.floor(Number(sec) || 0));
    const d = Math.floor(sec / 86400), h = Math.floor((sec % 86400) / 3600), m = Math.floor((sec % 3600) / 60), s = sec % 60;
    if (d) return `${d}天 ${h}小时`;
    if (h) return `${h}小时 ${m}分`;
    if (m) return `${m}分 ${s}秒`;
    return `${s}秒`;
  }
  function toast(msg, ms = 2600) {
    const t = $('toast'); t.textContent = msg; t.classList.add('show');
    clearTimeout(toast._t); toast._t = setTimeout(() => t.classList.remove('show'), ms);
  }
  function setCfgMsg(text, cls) {
    const d = $('cfgDot'); if (d) d.className = 'status-dot' + (cls ? ' ' + cls : '');
    const m = $('cfgMessage'); if (m) m.textContent = text;
  }

  function buildCards() {
    const root = $('cards'); root.innerHTML = '';
    for (let i = 0; i < 6; i++) {
      const el = document.createElement('article');
      el.className = 'card'; el.id = 'card-' + i; el.style.setProperty('--c', COLORS[i]);
      el.innerHTML = `<div class="card-top"><span class="name">${NAMES[i]}</span><span class="state" id="cstate-${i}">等待数据</span></div>
        <div class="rates"><div class="rate"><span class="arrow">↓</span><span class="rv" id="crx-${i}">—</span></div><div class="rate up"><span class="arrow">↑</span><span class="rv" id="ctx-${i}">—</span></div></div>
        <div class="metrics"><div><span>电压</span><b id="cv-${i}">—</b></div><div><span>电流</span><b id="ci-${i}">—</b></div><div><span>功率</span><b id="cp-${i}">—</b></div></div>`;
      root.appendChild(el);
    }
  }
  function buildLegend() {
    $('legend').innerHTML = NAMES.map((n, i) => `<span><i style="background:${COLORS[i]}"></i>${n}</span>`).join('');
  }

  function drawChart() {
    const canvas = $('chart');
    if (!canvas) return;
    const rect = canvas.getBoundingClientRect();
    const w = Math.max(320, rect.width || 800), h = Math.max(180, rect.height || 260);
    const dpr = window.devicePixelRatio || 1;
    if (canvas.width !== Math.round(w * dpr) || canvas.height !== Math.round(h * dpr)) {
      canvas.width = Math.round(w * dpr); canvas.height = Math.round(h * dpr);
    }
    const ctx = canvas.getContext('2d');
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, w, h);
    const metric = $('metricSelect').value;
    const histKey = metric === 'current' ? 'i' : (metric === 'voltage' ? 'v' : metric);
    const L = 66, R = 14, T = 14, B = 28;
    const pw = w - L - R, ph = h - T - B;
    ctx.font = '10px "Segoe UI", sans-serif';
    if (!history.length) {
      ctx.fillStyle = '#9aa0a8'; ctx.textAlign = 'center';
      ctx.fillText('等待设备状态数据…', w / 2, h / 2);
      return;
    }
    let max = 0;
    for (const s of history) for (let i = 0; i < 6; i++) max = Math.max(max, num(s[histKey][i]));
    if (metric === 'voltage') { max = Math.max(max, 5.5); }
    if (max <= 0) max = (metric === 'voltage' ? 5.5 : metric === 'current' ? 1 : 1024);
    max *= 1.12;
    // grid
    ctx.textAlign = 'right'; ctx.textBaseline = 'middle';
    for (let g = 0; g <= 4; g++) {
      const y = T + ph - (g / 4) * ph;
      ctx.strokeStyle = g === 0 ? '#d7dce2' : '#eceef2';
      ctx.lineWidth = 1; ctx.beginPath(); ctx.moveTo(L, y + 0.5); ctx.lineTo(w - R, y + 0.5); ctx.stroke();
      ctx.fillStyle = '#8c939c';
      ctx.fillText(axisLabel(metric, max * g / 4), L - 9, y);
    }
    const n = history.length;
    const step = Math.max(1, Math.ceil(n / 160));
    for (let ch = 0; ch < 6; ch++) {
      ctx.beginPath(); ctx.lineWidth = 1.8; ctx.strokeStyle = COLORS[ch]; ctx.lineJoin = 'round';
      let started = false;
      for (let k = 0; k < n; k += step) {
        const idx = Math.min(n - 1, k + step - 1);
        const x = L + (n === 1 ? pw / 2 : (k / (n - 1)) * pw);
        const val = num(history[k][histKey] && history[k][histKey][ch]);
        const y = T + ph - Math.min(1.03, val / max) * ph;
        if (!started) { ctx.moveTo(x, y); started = true; } else ctx.lineTo(x, y);
      }
      ctx.stroke();
    }
    ctx.textAlign = 'left'; ctx.fillStyle = '#9aa0a8'; ctx.textBaseline = 'bottom';
    ctx.fillText(`最近 ${n} 条记录`, L, h - 7);
    ctx.textAlign = 'right'; ctx.fillText('时间 →', w - R, h - 7);
  }
  function axisLabel(metric, v) {
    if (metric === 'voltage') return v.toFixed(1) + ' V';
    if (metric === 'current') return v < 10 ? v.toFixed(2) + ' A' : v.toFixed(1) + ' A';
    return fmtRate(v);
  }

  function updateMonitor() {
    const s = lastState;
    if (!s) return;
    $('wifiBadge').textContent = 'WiFi ' + (s.wifi || '—');
    // 监控页隐藏时不刷新 6 路卡片和 canvas，避免设置页等长页面滚动时
    // 每帧/每次状态更新都触发布局重排。切回监控页时 showView 会补一次刷新。
    if (!document.getElementById('view-monitor').classList.contains('active')) return;
    $('sumPower').textContent = num(s.w).toFixed(2) + ' W';
    $('sumUp').textContent = s.up ? 'USB 3 / 5G' : 'USB 2';
    $('sumWifi').textContent = s.wifi || '—';
    $('sumUptime').textContent = fmtUptime(s.uptime);
    $('sumLast').textContent = new Date().toLocaleTimeString('zh-CN', { hour12: false });
    const anom = Number(s.anom) || 0;
    for (let i = 0; i < 6; i++) {
      $('crx-' + i).textContent = fmtRate(s.rx[i]);
      $('ctx-' + i).textContent = fmtRate(s.tx[i]);
      $('cv-' + i).textContent = num(s.v[i]).toFixed(2) + ' V';
      $('ci-' + i).textContent = num(s.i[i]).toFixed(3) + ' A';
      $('cp-' + i).textContent = num(s.pw[i]).toFixed(2) + ' W';
      const st = $('cstate-' + i);
      const bad = (anom >> i) & 1;
      const spd = num(s.spd[i]);
      const cur = num(s.i[i]);
      const dataActive = num(s.rx[i]) > 0 || num(s.tx[i]) > 0;
      const active = spd > 0 || cur > 0.05 || dataActive;
      // Same wording as the HUB screen: speed / power-only / idle.
      const speedLabel = ['空闲', '1.5M', '12M', '480M', '5G'];
      let label = '空闲';
      if (bad) label = '疑似限流';
      else if (spd > 0) label = speedLabel[spd] || '未知';
      else if (cur > 0.05) label = '仅供电';
      else if (dataActive) label = '工作中';   // fallback for old firmware without spd[]
      st.textContent = label;
      st.className = 'state' + (bad ? ' warn' : (active ? ' on' : ''));
      $('card-' + i).classList.toggle('on', active);
    }
    const rows = [];
    for (let i = 0; i < 6; i++) {
      rows.push(`<tr><td>${NAMES[i]}</td><td>${fmtRate(s.rx[i])}</td><td>${fmtRate(s.tx[i])}</td><td>${num(s.v[i]).toFixed(2)} V</td><td>${num(s.i[i]).toFixed(3)} A</td><td>${num(s.pw[i]).toFixed(2)} W</td></tr>`);
    }
    $('lastTable').innerHTML = rows.join('');
    drawChart();
  }

  function normalizeState(o) {
    return {
      t: 'state', up: !!o.up, w: num(o.w),
      pw: arr6(o.pw), v: arr6(o.v), i: arr6(o.i),
      rx: arr6(o.rx), tx: arr6(o.tx), spd: arr6(o.spd),
      anom: num(o.anom), wifi: o.wifi || '', uptime: num(o.uptime),
    };
  }

  function handleEvent(ev) {
    if (!ev || !ev.ev) return;
    // A renderer reload can leave an old preload listener pointing at the
    // destroyed DOM; ignore events until the new page has its controls.
    if (!document.getElementById('connDot') || !document.getElementById('sumPower')) return;
    switch (ev.ev) {
      case 'connection':
        connected = !!ev.connected; port = ev.port || '';
        if (!$('connDot')) return;
        $('connDot').className = 'dot ' + (connected ? 'on' : 'off');
        $('connText').textContent = connected ? '设备已连接' : '等待设备';
        $('portText').textContent = connected ? `${port} · 已连接` : (ev.reason === 'manual-reconnect' ? '正在重新连接…' : '正在查找设备');
        // portBadge 在早期布局改版中已移除；不能因为 null.textContent 抛异常，
        // 否则连接回放会在 hello 重放前中断，FW 徽标永远停在「等待设备」。
        if ($('portBadge')) $('portBadge').textContent = connected ? port : '未连接';
        if (!connected) {
          fw = ''; fwProto = 0; minAgent = '';
          $('fwBadge').textContent = '等待设备';
          $('fwBadge').className = 'pill';
          updateVersionInfo();
          if (ev.reason === 'manual-reconnect') setCfgMsg('正在重新连接设备…', 'warn');
        }
        break;
      case 'local':
        localMac = ev.mac || '';
        if (!$('macInput').value && localMac) $('macInput').placeholder = localMac;
        break;
      case 'hello': {
        const d = ev.data || {};
        fw = d.fw || '';
        fwProto = num(d.proto) || 1;
        minAgent = d.min_agent || '';
        $('fwBadge').textContent = fw ? '设备 ' + fw : '已连接';
        $('fwBadge').className = 'pill good';
        updateVersionInfo();
        setCfgMsg('已连接 HUB，可以读取或修改设置', 'ok');
        if (d.cfg) updateCfg(d.cfg);
        syncPowerRulesToDevice();
        syncTelemetryRate();
        break;
      }
      case 'state': {
        const s = normalizeState(ev.data || {});
        lastState = s;
        history.push({ t: Date.now(), v: s.v, i: s.i, rx: s.rx, tx: s.tx });
        if (history.length > MAX_HISTORY) history.shift();
        updateMonitor();
        if (recording && api.recordSample) {
          api.recordSample(ev.data || {}).then((n) => {
            if (typeof n === 'number') { recordCount = n; updateRecordUi(); }
          }).catch(() => {});
        }
        break;
      }
      case 'cfg':
        handleCfgAck(ev.data || {});
        break;
      case 'cfg_sent':
        if (!ev.ok) toast('还没有连接到 HUB，设置未保存');
        break;
      case 'device_cmd':
        if (ev.op === 'shutdown') {
          toast(ev.accepted ? 'HUB 请求关机，3 秒后执行' : '收到 HUB 关机请求，但未启用“允许 HUB 控制本机关机”');
        }
        break;
      case 'automation':
        if (ev.page !== undefined) {
          const tr = ev.trigger === 'startup' ? '电脑开机' : ev.trigger === 'shutdown' ? '电脑关机'
            : ev.trigger === 'process_stop' ? '程序停止运行' : ev.trigger === 'usb_in' ? 'USB设备插入' : '程序运行';
          toast(`自动化：${tr} → ${PAGE_NAMES[ev.page] || '页面'}`);
        }
        break;
      case 'automation_blocked':
        toast(`自动化未执行：目标页面「${PAGE_NAMES[ev.page] || ev.page}」已隐藏，请重新选择可见页面`);
        break;
      case 'wallpaper_progress': {
        const note = $('wallpaperNote');
        if (note && ev.total) note.textContent = `正在上传壁纸 ${Math.round((ev.sent / ev.total) * 100)}%…`;
        break;
      }
      case 'wallpaper_result':
        wallUploading = false;
        if (ev.ok) {
          closeWallpaperEditor();
          prefs.idleStyle = 2;
          if ($('idleStyle')) $('idleStyle').value = '2';
          savePrefs({ idleStyle: 2 });
          if ($('wallpaperNote')) $('wallpaperNote').textContent = '壁纸已上传并保存，待机页已切换为自定义壁纸';
          toast('自定义壁纸已保存');
        } else {
          if ($('applyWallpaper')) $('applyWallpaper').disabled = false;
          if ($('cancelWallpaper')) $('cancelWallpaper').disabled = false;
          if ($('wallpaperNote')) $('wallpaperNote').textContent = '上传失败：' + (ev.error || '未知错误');
          toast('壁纸上传失败：' + (ev.error || '未知错误'));
        }
        break;
      case 'flash_progress': {
        const note = $('firmwareNote');
        if (note) note.textContent = `${ev.message || '正在烧录…'}${ev.percent !== undefined ? ' ' + ev.percent + '%' : ''}`;
        break;
      }
      case 'flash_result':
        flashing = false;
        if ($('pickFirmware')) $('pickFirmware').disabled = false;
        if ($('firmwareNote')) $('firmwareNote').textContent = ev.ok ? (ev.message || '烧录完成') : ('烧录失败：' + (ev.error || '未知错误'));
        toast(ev.ok ? (ev.message || '烧录完成') : ('烧录失败：' + (ev.error || '未知错误')));
        break;
      case 'device_error':
      case 'error':
        toast(ev.message || (ev.data && (ev.data.code || ev.data.msg)) || '操作失败，请重试');
        break;
      case 'backend_error':
        setCfgMsg('程序异常：' + (ev.message || '未知错误'), 'bad');
        break;
    }
  }

  function updateCfg(cfg) {
    if (!cfg) return;
    if ('mac' in cfg) $('curMac').textContent = cfg.mac || '未设置';
    if ('wid' in cfg || 'has_weather' in cfg) {
      const wid = cfg.wid || '未配置';
      const key = cfg.wkey || '未配置';
      const hw = cfg.has_weather === undefined ? '' : (cfg.has_weather ? ' · 已配置' : ' · 未配置');
      $('curWeather').textContent = `${wid} / ${key}${hw}`;
    }
    if ('ssid' in cfg) {
      const ss = cfg.ssid || '未设置';
      const hp = cfg.has_pass === undefined ? '' : (cfg.has_pass ? ' · 有密码' : ' · 无密码');
      setCfgMsg(`设备当前 WiFi：${ss}${hp}`, 'ok');
    }
    if ('page_mask' in cfg) {
    prefs.pages = (num(cfg.page_mask) || 0x7FF) | (1 << 5);
      renderPageOrder();
    }
    if ('page_order' in cfg) {
      const arr = String(cfg.page_order || '').split(',').map((x) => Number(x));
      if (validPageOrder(arr)) { prefs.pageOrder = arr; renderPageOrder(); }
    }
    if ('default_page' in cfg) {
      const dp = Number(cfg.default_page);
      if (Number.isInteger(dp) && dp >= 0 && dp < PAGE_NAMES.length) {
        prefs.defaultPage = dp;
        renderDefaultPageOptions();
      }
    }
    if ('remote_shutdown' in cfg) {
      prefs.allowRemoteShutdown = !!cfg.remote_shutdown;
      if ($('allowRemoteShutdown')) $('allowRemoteShutdown').checked = prefs.allowRemoteShutdown;
      updateRemoteShutdownNote();
    }
  }

  function cmpVersion(a, b) {
    const pa = String(a || '0').split(/[^0-9]+/).filter(Boolean).map(Number);
    const pb = String(b || '0').split(/[^0-9]+/).filter(Boolean).map(Number);
    const n = Math.max(pa.length, pb.length);
    for (let i = 0; i < n; i++) {
      const d = (pa[i] || 0) - (pb[i] || 0);
      if (d) return d > 0 ? 1 : -1;
    }
    return 0;
  }

  function updateVersionInfo() {
    if ($('aboutFw')) $('aboutFw').textContent = fw || '—';
    const el = $('aboutCompat');
    if (!el) return;
    if (!fw) {
      el.textContent = '等待设备';
      el.style.color = '#9299a2';
      return;
    }
    const appVer = (appInfo && appInfo.version) || '2.0.0';
    const needAgent = minAgent || '2.0.0';
    const ok = fwProto >= 2 && cmpVersion(appVer, needAgent) >= 0;
    el.textContent = ok ? '正常' : '需要更新电脑端或设备';
    el.style.color = ok ? '#008f60' : '#d93a36';
  }

  function validPageOrder(order) {
    if (!Array.isArray(order) || order.length !== 11) return false;
    const seen = new Set();
    for (const v of order) {
      if (!Number.isInteger(v) || v < 0 || v > 10 || seen.has(v)) return false;
      seen.add(v);
    }
    return true;
  }
  function normalizedPageOrder(order) {
    if (Array.isArray(order) && order.length === 7) {
      const old = order.map(Number);
      if (old.every((n) => Number.isInteger(n) && n >= 0 && n <= 6) && new Set(old).size === 7)
        return old.concat([7, 8, 9, 10]);
    }
    if (Array.isArray(order) && order.length === 9) {
      const old = order.map(Number);
      if (old.every((n) => Number.isInteger(n) && n >= 0 && n <= 8) && new Set(old).size === 9)
        return old.concat([9, 10]);
    }
    if (Array.isArray(order) && order.length === 10) {
      const old = order.map(Number);
      if (old.every((n) => Number.isInteger(n) && n >= 0 && n <= 9) && new Set(old).size === 10)
        return old.concat([10]);
    }
    return validPageOrder(order) ? order.map(Number) : [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10];
  }
  function renderPageOrder() {
    const list = $('pageOrderList');
    if (!list) return;
    prefs.pageOrder = normalizedPageOrder(prefs.pageOrder);
    list.innerHTML = prefs.pageOrder.map((p, idx) => `<div class="page-order-row" draggable="true" data-page="${p}" data-index="${idx}">
      <span class="drag-handle" title="拖动排序">⋮⋮</span>
      <label class="check"><input type="checkbox" data-page-toggle="${p}" ${(p === 5 || (prefs.pages & (1 << p))) ? 'checked' : ''} ${p === 5 ? 'disabled title="设置页为固定页面，不能隐藏"' : ''}> ${PAGE_NAMES[p]}${p === 5 ? ' <span style="color:#9aa3ad;font-size:11px">（固定显示）</span>' : ''}</label>
      <span class="page-index">${idx + 1}</span>
      <span class="updown"><button data-up="${idx}" title="上移">↑</button><button data-down="${idx}" title="下移">↓</button></span>
    </div>`).join('');
    bindPageOrderDrag();
    renderDefaultPageOptions();
  }
  function renderDefaultPageOptions() {
    const sel = $('defaultPage');
    if (!sel) return;
    prefs.pageOrder = normalizedPageOrder(prefs.pageOrder);
    const vis = prefs.pageOrder.filter((p) => pageVisible(p));
    if (!vis.length) vis.push(5);
    if (!vis.includes(Number(prefs.defaultPage))) prefs.defaultPage = vis[0];
    sel.innerHTML = vis.map((p) => `<option value="${p}" ${p === Number(prefs.defaultPage) ? 'selected' : ''}>${PAGE_NAMES[p]}</option>`).join('');
    sel.value = String(prefs.defaultPage);
  }
  function getPageMask() {
    let mask = 1 << 5;   /* 设置页固定显示 */
    for (const cb of document.querySelectorAll('#pageOrderList input[data-page-toggle]')) {
      if (cb.checked) mask |= (1 << Number(cb.dataset.pageToggle));
    }
    return mask & 0x7FF;
  }
  function getPageOrderFromUi() {
    return Array.from(document.querySelectorAll('#pageOrderList .page-order-row')).map((r) => Number(r.dataset.page));
  }
  async function savePageSettings(silent) {
    const mask = getPageMask();
    if (!mask) {
      renderPageOrder();
      const note = $('pagesNote');
      if (note) note.textContent = '至少保留一个 HUB 页面；已恢复上一次的页面显示设置。';
      toast('至少保留一个 HUB 页面');
      return false;
    }
    const order = getPageOrderFromUi();
    if (!validPageOrder(order)) return false;
    const blocked = (prefs.automation || []).filter((r) => {
      if (!r || !r.enabled) return false;
      const p = Math.max(0, Math.min(10, Number(r.page) || 0));
      return !(mask & (1 << p));
    });
    if (blocked.length) {
      const names = [...new Set(blocked.map((r) => PAGE_NAMES[Number(r.page)] || ('页面 ' + r.page)))].join('、');
      const msg = `页面「${names}」正被 ${blocked.length} 条启用的自动化任务使用，请先修改目标页面或停用这些任务`;
      renderPageOrder();
      const note = $('pagesNote');
      if (note) note.textContent = msg;
      toast(msg);
      return false;
    }
    let defaultPage = Number($('defaultPage')?.value);
    if (!Number.isInteger(defaultPage) || !(mask & (1 << defaultPage))) {
      defaultPage = order.find((p) => mask & (1 << p));
      if (defaultPage === undefined) defaultPage = 5;
    }
    prefs.pages = mask; prefs.pageOrder = order; prefs.defaultPage = defaultPage;
    renderDefaultPageOptions();
    await savePrefs({ pages: mask, pageOrder: order, defaultPage });
    await api.send({ cmd: 'cfg', id: 'pages-' + Date.now(), page_mask: mask, page_order: order.join(','), default_page: defaultPage });
    const note = $('pagesNote');
    if (note) note.textContent = '拖动左侧手柄调整 HUB 翻页顺序；勾选控制是否显示（设置页固定显示）；开机后显示上方选定的默认页面。修改后会自动保存到 HUB。';
    renderAutomation();
    if (!silent) { setCfgMsg('页面顺序和显示设置已保存到 HUB', 'warn'); toast('页面顺序和显示设置已保存到 HUB'); }
    return true;
  }
  let wallEdit = null;
  let wallDrag = null;
  let wallUploading = false;

  function closeWallpaperEditor() {
    if (wallEdit && wallEdit.url) URL.revokeObjectURL(wallEdit.url);
    wallEdit = null;
    wallDrag = null;
    const ed = $('wallpaperEditor');
    if (ed) ed.style.display = 'none';
    const ap = $('applyWallpaper');
    if (ap) ap.disabled = false;
    const cc = $('cancelWallpaper');
    if (cc) cc.disabled = false;
  }

  function drawWallpaperPreview() {
    if (!wallEdit) return;
    const cv = $('wallpaperPreview');
    if (!cv) return;
    const ctx = cv.getContext('2d', { willReadFrequently: true });
    const img = wallEdit.img;
    const scale = wallEdit.base * wallEdit.zoom;
    const dw = img.naturalWidth * scale, dh = img.naturalHeight * scale;
    let dx = (560 - dw) / 2 + wallEdit.panX;
    let dy = (170 - dh) / 2 + wallEdit.panY;
    dx = Math.min(0, Math.max(560 - dw, dx));
    dy = Math.min(0, Math.max(170 - dh, dy));
    wallEdit.panX = dx - (560 - dw) / 2;
    wallEdit.panY = dy - (170 - dh) / 2;
    ctx.fillStyle = '#000';
    ctx.fillRect(0, 0, 560, 170);
    ctx.drawImage(img, dx, dy, dw, dh);
    const zl = $('wallpaperZoomLabel');
    if (zl) zl.textContent = Math.round(wallEdit.zoom * 100) + '%';
  }

  async function openWallpaperEditor(file) {
    const note = $('wallpaperNote');
    closeWallpaperEditor();
    const url = URL.createObjectURL(file);
    try {
      const img = await new Promise((resolve, reject) => {
        const i = new Image();
        i.onload = () => resolve(i);
        i.onerror = () => reject(new Error('无法读取该图片'));
        i.src = url;
      });
      wallEdit = {
        img, url, zoom: 1, panX: 0, panY: 0,
        base: Math.max(560 / img.naturalWidth, 170 / img.naturalHeight),
      };
      if ($('wallpaperZoom')) $('wallpaperZoom').value = '1';
      if ($('wallpaperEditor')) $('wallpaperEditor').style.display = 'block';
      drawWallpaperPreview();
      if (note) note.textContent = '预览已生成：拖动图片选位置，拖动滑块缩放，确认后再上传。';
    } catch (e) {
      URL.revokeObjectURL(url);
      if (note) note.textContent = '读取失败：' + e.message;
      toast('壁纸读取失败：' + e.message);
    }
  }

  async function commitWallpaper() {
    if (!wallEdit || wallUploading) return;
    const note = $('wallpaperNote');
    wallUploading = true;
    if ($('applyWallpaper')) $('applyWallpaper').disabled = true;
    if ($('cancelWallpaper')) $('cancelWallpaper').disabled = true;
    try {
      if (note) note.textContent = '正在处理图片…';
      const cv = $('wallpaperPreview');
      const ctx = cv.getContext('2d', { willReadFrequently: true });
      const data = ctx.getImageData(0, 0, 560, 170).data;
      const out = new Uint8Array(560 * 170 * 2);
      for (let i = 0, j = 0; i < data.length; i += 4, j += 2) {
        const r = data[i], g = data[i + 1], b = data[i + 2];
        const v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
        out[j] = v & 255; out[j + 1] = v >> 8;
      }
      let bin = '';
      for (let i = 0; i < out.length; i += 8192)
        bin += String.fromCharCode.apply(null, out.subarray(i, i + 8192));
      if (note) note.textContent = '正在上传壁纸…';
      const ok = await api.send({ cmd: 'wallpaper', data: btoa(bin) });
      if (ok === false) {
        wallUploading = false;
        if ($('applyWallpaper')) $('applyWallpaper').disabled = false;
        if ($('cancelWallpaper')) $('cancelWallpaper').disabled = false;
        if (note) note.textContent = '还没有连接到 HUB，壁纸没有上传';
      }
    } catch (e) {
      wallUploading = false;
      if ($('applyWallpaper')) $('applyWallpaper').disabled = false;
      if ($('cancelWallpaper')) $('cancelWallpaper').disabled = false;
      if (note) note.textContent = '图片处理失败：' + e.message;
      toast('图片处理失败：' + e.message);
    }
  }

  let pageDragIndex = -1;
  function bindPageOrderDrag() {
    const list = $('pageOrderList');
    if (!list || list.dataset.bound) return;
    list.dataset.bound = '1';
    list.addEventListener('dragstart', (e) => {
      const row = e.target.closest('.page-order-row');
      if (!row) return;
      pageDragIndex = Number(row.dataset.index);
      e.dataTransfer.effectAllowed = 'move';
      e.dataTransfer.setData('text/plain', String(pageDragIndex));
      row.classList.add('dragging');
    });
    list.addEventListener('dragend', () => {
      pageDragIndex = -1;
      list.querySelectorAll('.page-order-row').forEach((r) => r.classList.remove('dragging', 'drag-over'));
    });
    list.addEventListener('dragover', (e) => {
      if (pageDragIndex < 0) return;
      e.preventDefault();
      const row = e.target.closest('.page-order-row');
      list.querySelectorAll('.page-order-row').forEach((r) => r.classList.toggle('drag-over', r === row));
    });
    list.addEventListener('drop', async (e) => {
      if (pageDragIndex < 0) return;
      e.preventDefault();
      const target = e.target.closest('.page-order-row');
      if (!target) return;
      const to = Number(target.dataset.index);
      const order = getPageOrderFromUi();
      if (to < 0 || to >= order.length) return;
      const [moved] = order.splice(pageDragIndex, 1);
      order.splice(to, 0, moved);
      prefs.pageOrder = order;
      renderPageOrder();
      await savePageSettings(true);
      toast('页面顺序已更新');
    });
    list.addEventListener('click', async (e) => {
      const up = e.target.closest('[data-up]');
      const down = e.target.closest('[data-down]');
      if (!up && !down) return;
      const order = getPageOrderFromUi();
      const i = up ? Number(up.dataset.up) : Number(down.dataset.down);
      const j = up ? i - 1 : i + 1;
      if (i < 0 || j < 0 || i >= order.length || j >= order.length) return;
      [order[i], order[j]] = [order[j], order[i]];
      prefs.pageOrder = order;
      renderPageOrder();
      await savePageSettings(true);
    });
    list.addEventListener('change', async (e) => {
      if (!e.target.matches('input[data-page-toggle]')) return;
      const ok = await savePageSettings(true);
      if (ok) toast('页面显示设置已更新');
    });
  }
  function updateRemoteShutdownNote() {
    if ($('remoteShutdownNote')) $('remoteShutdownNote').textContent = prefs.allowRemoteShutdown
      ? '已开启：电脑在线时会保留远程开机页；长按电源按钮 3 秒，松开后约 3 秒电脑关机。'
      : '已关闭：电脑在线时远程开机页仍会按原规则隐藏，HUB 发来的关机请求不会执行。';
  }

  function pageVisible(p) {
    const n = Number(p);
    if (n === 5) return true;   /* 设置页固定显示 */
    return Number.isInteger(n) && n >= 0 && n < PAGE_NAMES.length && !!(prefs.pages & (1 << n));
  }

  function autoPageOptions(sel) {
    const cur = Number(sel);
    const opts = PAGE_NAMES.map((n, i) => ({ n, i })).filter(({ i }) => pageVisible(i));
    let html = opts.map(({ n, i }) => `<option value="${i}" ${cur === i ? 'selected' : ''}>${n}</option>`).join('');
    if (Number.isInteger(cur) && cur >= 0 && cur < PAGE_NAMES.length && !pageVisible(cur)) {
      html = `<option value="${cur}" selected>⚠ ${PAGE_NAMES[cur]}（已隐藏，请重选）</option>` + html;
    }
    return html;
  }

  function renderAutomation() {
    const list = $('autoList');
    if (!list) return;
    if (!Array.isArray(prefs.automation) || !prefs.automation.length) {
      list.innerHTML = '<div class="auto-empty">还没有自动化任务，点击右上角“添加任务”。</div>';
      return;
    }
    list.innerHTML = '<div class="auto-head"><span>触发条件</span><span>程序名 / 设备条件</span><span>切换到页面</span><span>延时(秒)</span><span>启用</span><span></span></div>' +
      prefs.automation.map((r, i) => {
        const hidden = !pageVisible(r.page);
        const isUsb = r.trigger === 'usb_in';
        const needProc = r.trigger === 'process' || r.trigger === 'process_stop';
        const mode = ['data', 'power', 'any'].includes(r.usbMode) ? r.usbMode : 'any';
        const condInput = isUsb
          ? `<select data-k="usbMode">
              <option value="data" ${mode === 'data' ? 'selected' : ''}>数据设备插入</option>
              <option value="power" ${mode === 'power' ? 'selected' : ''}>仅供电设备插入</option>
              <option value="any" ${mode === 'any' ? 'selected' : ''}>数据或供电设备插入</option>
            </select>`
          : `<input data-k="process" type="text" maxlength="80" placeholder="例如 chrome.exe" value="${esc(r.process || '')}" ${needProc ? '' : 'disabled'}>`;
        return `<div class="auto-row${hidden ? ' auto-row-invalid' : ''}" data-idx="${i}">
        <select data-k="trigger">
          <option value="startup" ${r.trigger === 'startup' ? 'selected' : ''}>电脑开机</option>
          <option value="shutdown" ${r.trigger === 'shutdown' ? 'selected' : ''}>电脑关机</option>
          <option value="process" ${r.trigger === 'process' ? 'selected' : ''}>程序运行</option>
          <option value="process_stop" ${r.trigger === 'process_stop' ? 'selected' : ''}>程序停止运行</option>
          <option value="usb_in" ${isUsb ? 'selected' : ''}>HUB有USB设备插入</option>
        </select>
        ${condInput}
        <select data-k="page">${autoPageOptions(r.page)}</select>
        <input data-k="delay" type="number" min="0" max="300" step="1" value="${Math.max(0, Math.min(300, num(r.delay)))}">
        <label class="check"><input data-k="enabled" type="checkbox" ${r.enabled ? 'checked' : ''}> 启用</label>
        <button class="del" data-k="del" title="删除">删</button>
        ${hidden ? `<div class="auto-warning" style="grid-column:1/-1;color:#d93a36;font-size:12px;padding-top:2px">目标页面「${PAGE_NAMES[r.page] || '已隐藏'}」已被取消勾选；请选择可见页面，启用状态下不会保存。</div>` : ''}
      </div>`;
      }).join('');
  }

  function collectAutomation() {
    const rows = Array.from(document.querySelectorAll('#autoList .auto-row'));
    return rows.map((row, i) => {
      const old = (prefs.automation && prefs.automation[i]) || {};
      return {
        id: old.id || ('a' + Date.now() + i),
        trigger: row.querySelector('[data-k=trigger]').value,
        process: row.querySelector('[data-k=process]') ? row.querySelector('[data-k=process]').value.trim() : (old.process || ''),
        usbMode: row.querySelector('[data-k=usbMode]') ? row.querySelector('[data-k=usbMode]').value : (old.usbMode || 'any'),
        page: Number(row.querySelector('[data-k=page]').value) || 0,
        delay: Math.max(0, Math.min(300, Number(row.querySelector('[data-k=delay]').value) || 0)),
        enabled: row.querySelector('[data-k=enabled]').checked,
      };
    });
  }

  function syncPowerRulesToDevice() {
    const find = (trigger) => (prefs.automation || []).find((r) =>
      r && r.enabled && r.trigger === trigger && pageVisible(r.page));
    const shutdown = find('shutdown');
    const startup = find('startup');
    const pageOf = (r) => r ? Math.max(0, Math.min(10, Number(r.page) || 0)) : -1;
    const delayOf = (r) => r ? Math.max(0, Math.min(300, Number(r.delay) || 0)) : 0;
    api.send({
      cmd: 'cfg', id: 'powerrule-' + Date.now(),
      shutdown_page: pageOf(shutdown), shutdown_delay: delayOf(shutdown),
      startup_page: pageOf(startup), startup_delay: delayOf(startup),
      idle_style: Math.max(0, Math.min(2, Number(prefs.idleStyle) || 0)),
      wall_theme: Math.max(0, Math.min(1, Number(prefs.wallTheme) || 0)),
    });
  }

  function telemetryMsValue() {
    const v = Number(prefs.telemetryMs);
    return [200, 500, 1000, 2000].includes(v) ? v : 1000;
  }
  function syncTelemetryRate() {
    api.send({ cmd: 'cfg', id: 'telemetry-' + Date.now(), state_ms: telemetryMsValue() });
  }

  async function savePrefs(patch) {
    const res = await api.setPrefs(patch);
    if (patch && patch.automation !== undefined) {
      // Keep local automation edits while a debounce timer is pending; a
      // delayed response must not overwrite newer typing.
      if (!automationSaveTimer) syncPowerRulesToDevice();
      return prefs;
    }
    prefs = res;
    return prefs;
  }

  let automationSaveTimer = null;
  function cancelAutomationSave() {
    if (automationSaveTimer) clearTimeout(automationSaveTimer);
    automationSaveTimer = null;
  }
  function scheduleAutomationSave(delayMs = 2000) {
    prefs.automation = collectAutomation();
    cancelAutomationSave();
    automationSaveTimer = setTimeout(async () => {
      automationSaveTimer = null;
      prefs.automation = collectAutomation();
      const bad = prefs.automation.filter((r) => r && r.enabled && !pageVisible(Number(r.page)));
      if (bad.length) {
        const names = [...new Set(bad.map((r) => PAGE_NAMES[Number(r.page)] || ('页面 ' + r.page)))].join('、');
        toast(`目标页面「${names}」已被隐藏，请选择已勾选的可见页面；启用的任务不会保存`);
        return;
      }
      await savePrefs({ automation: prefs.automation });
      toast('自动化任务已保存');
    }, delayMs);
  }
  async function saveAutomation() {
    prefs.automation = collectAutomation();
    await savePrefs({ automation: prefs.automation });
    toast('自动化任务已保存');
  }
  function handleCfgAck(d) {
    const ok = d.ok !== false;
    const err = d.err || d.code || '';
    if (ok) {
      if (d.wid !== undefined || d.wkey !== undefined) $('weatherKey').value = '';
      toast(d.id && String(d.id).includes('query') ? '已读取设备当前配置' : '配置已保存');
      setCfgMsg('配置已生效', 'ok');
      updateCfg(d);
      $('cfgDot').className = 'status-dot ok';
    } else {
      const msgs = {
        pass_too_short: 'WiFi 密码至少需要 8 位', ssid_too_long: 'WiFi 名称太长', mac_invalid: 'MAC 地址格式不正确',
        weather_need_pair: '天气用户 ID 和 API Key 需要同时填写', weather_id_invalid: '天气用户 ID 格式不正确',
        weather_key_invalid: '天气 API Key 格式不正确', not_connected: '当前未连接 WiFi',
        page_order_invalid: '页面顺序不正确，请重新保存页面设置', idle_style_invalid: '待机样式不正确',
        wall_theme_invalid: '壁纸主题不正确', startup_page_invalid: '开机自动切换的页面不正确',
        shutdown_page_invalid: '关机自动切换的页面不正确', shutdown_delay_invalid: '关机延时设置不正确',
      };
      const text = msgs[err] || err || '设备拒绝配置';
      toast('配置失败：' + text); setCfgMsg('配置失败：' + text, 'bad');
      if (d.id && String(d.id).includes('query')) $('queryConfig').textContent = '读取设备当前配置';
    }
  }

  function showView(name) {
    if (!views[name]) return;
    document.querySelectorAll('.view').forEach((v) => v.classList.toggle('active', v.id === 'view-' + name));
    document.querySelectorAll('.nav-btn').forEach((b) => b.classList.toggle('active', b.dataset.view === name));
    $('viewTitle').textContent = views[name][0]; $('viewSub').textContent = views[name][1];
    if (name === 'monitor') requestAnimationFrame(() => {
      if (lastState) updateMonitor(); else drawChart();
    });
  }

  function updateRecordUi() {
    $('recordTitle').textContent = recording ? '正在录制数据' : '数据录制未开始';
    $('recordSub').textContent = recording ? '正在记录 6 个端口的速率、电压、电流和功率' : '记录 6 个端口的速率、电压、电流和功率';
    $('recordBtn').textContent = recording ? '停止录制' : '开始录制';
    $('recordBtn').classList.toggle('danger', recording);
    $('recordIcon') && 0;
    document.querySelector('.record-icon').classList.toggle('on', recording);
    $('recordStats').textContent = recording ? `${recordCount} 条记录 · ${recordPath}` : (recordPath ? `上次保存：${recordPath} · 共 ${recordCount} 条记录` : '等待开始');
  }

  async function init() {
    buildCards(); buildLegend();
    $('metricSelect').addEventListener('change', drawChart);
    window.addEventListener('resize', () => { if ($('view-monitor').classList.contains('active')) drawChart(); });
    $('nav').addEventListener('click', (e) => { const b = e.target.closest('.nav-btn'); if (b) showView(b.dataset.view); });

    $('applyWifi').addEventListener('click', async () => {
      const ssid = $('wifiSsid').value.trim();
      if (!ssid) { toast('请先填写 WiFi 名称'); return; }
      const msg = { cmd: 'cfg', id: 'wifi-' + Date.now(), ssid };
      if ($('wifiOpen').checked) msg.pass = '';
      else if ($('wifiPass').value.length) msg.pass = $('wifiPass').value;
      await api.send(msg);
      $('wifiPass').value = '';
      setCfgMsg('WiFi 设置已发送，等待 HUB 确认…', 'warn');
    });
    $('applyMac').addEventListener('click', async () => {
      const mac = $('macInput').value.trim();
      if (!mac) { toast('请填写电脑网卡 MAC 地址'); return; }
      await api.send({ cmd: 'cfg', id: 'mac-' + Date.now(), mac });
      setCfgMsg('电脑地址已发送，等待 HUB 确认…', 'warn');
    });
    $('useLocalMac').addEventListener('click', () => {
      if (localMac) { $('macInput').value = localMac; toast('已填入本机 MAC 地址'); }
      else toast('未获取到本机 MAC 地址');
    });
    $('applyWeather').addEventListener('click', async () => {
      const wid = $('weatherId').value.trim(), wkey = $('weatherKey').value.trim();
      if (!wid || !wkey) { toast('天气用户 ID 和 API Key 需要同时填写'); return; }
      await api.send({ cmd: 'cfg', id: 'weather-' + Date.now(), wid, wkey });
      setCfgMsg('天气凭据已发送，等待设备确认…', 'warn');
    });
    $('clearWeather').addEventListener('click', async () => {
      if (!confirm('确定清除设备的天气 API 凭据吗？')) return;
      await api.send({ cmd: 'cfg', id: 'weather-clear-' + Date.now(), wclear: true });
      $('weatherKey').value = '';
      setCfgMsg('清除天气配置命令已发送…', 'warn');
    });
    $('queryConfig').addEventListener('click', async () => {
      setCfgMsg('正在读取设备当前配置…', 'warn');
      await api.send({ cmd: 'query' });
    });

    $('recordBtn').addEventListener('click', async () => {
      if (!recording) {
        const p = await api.startRecording();
        if (!p) return;
        recording = true; recordPath = p; recordCount = 0; updateRecordUi(); toast('开始录制');
      } else {
        recording = false; const p = await api.stopRecording(); recordPath = p || recordPath; updateRecordUi(); toast('录制已保存');
      }
    });
    $('openRecords').addEventListener('click', () => api.openRecordings());
    $('restartBtn').addEventListener('click', async () => { await api.restartBackend(); toast('正在重新连接…'); });
    $('pickFirmware').addEventListener('click', async () => {
      if (flashing) return;
      const p = await api.selectFirmware();
      if (!p) return;
      $('firmwareFile').textContent = p.split(/[\\/]/).pop();
      $('firmwareNote').textContent = '准备烧录…';
      flashing = true;
      $('pickFirmware').disabled = true;
      const ok = await api.flashFirmware(p);
      if (!ok) {
        flashing = false;
        $('pickFirmware').disabled = false;
        $('firmwareNote').textContent = '烧录请求没有发出';
      }
    });

    // automation / page visibility / deepseek prefs
    prefs = await api.getPrefs();
    prefs.pageOrder = normalizedPageOrder(prefs.pageOrder);
    renderPageOrder();
    $('allowRemoteShutdown').checked = !!prefs.allowRemoteShutdown;
    $('chartRate').value = String(telemetryMsValue());
    $('chartRate').addEventListener('change', async () => {
      prefs.telemetryMs = Number($('chartRate').value) || 1000;
      await savePrefs({ telemetryMs: prefs.telemetryMs });
      syncTelemetryRate();
      toast(`波形刷新率已设为 ${1000 / prefs.telemetryMs} Hz`);
    });
    applyTheme(prefs.theme || 'system');
    document.querySelectorAll('.theme-btn').forEach((b) => b.addEventListener('click', async () => {
      const mode = b.dataset.themeChoice;
      applyTheme(mode);
      prefs.theme = mode;
      await savePrefs({ theme: mode });
      toast('界面主题已切换');
    }));
    updateRemoteShutdownNote();
    $('deepseekKey').value = prefs.deepseekKey || '';
    $('idleStyle').value = String(Math.max(0, Math.min(2, Number(prefs.idleStyle) || 0)));
    $('wallTheme').value = String(Math.max(0, Math.min(1, Number(prefs.wallTheme) || 0)));
    const updateWallThemeVisibility = () => {
      const f = $('wallThemeField');
      if (f) f.style.display = (Number($('idleStyle').value) === 2) ? '' : 'none';
    };
    updateWallThemeVisibility();
    $('idleStyle').addEventListener('change', updateWallThemeVisibility);
    renderAutomation();

    $('savePages').addEventListener('click', async () => { await savePageSettings(false); });
    $('defaultPage').addEventListener('change', async () => {
      const dp = Number($('defaultPage').value);
      if (!pageVisible(dp)) { renderDefaultPageOptions(); return; }
      prefs.defaultPage = dp;
      await savePrefs({ defaultPage: dp });
      await api.send({ cmd: 'cfg', id: 'defpage-' + Date.now(), default_page: dp });
      toast(`开机默认页面已设为「${PAGE_NAMES[dp]}」`);
    });
    $('saveIdleStyle').addEventListener('click', async () => {
      prefs.idleStyle = Math.max(0, Math.min(2, Number($('idleStyle').value) || 0));
      await savePrefs({ idleStyle: prefs.idleStyle });
      await api.send({ cmd: 'cfg', id: 'idle-style-' + Date.now(), idle_style: prefs.idleStyle, wall_theme: Math.max(0, Math.min(1, Number(prefs.wallTheme) || 0)) });
      updateWallThemeVisibility();
      $('wallpaperNote').textContent = prefs.idleStyle === 2 ? '已切换为自定义壁纸时钟；若尚未上传壁纸，请上传后查看' : '待机页风格已发送到 HUB';
      toast('待机页风格已应用');
    });
    $('wallTheme').addEventListener('change', async () => {
      prefs.wallTheme = Math.max(0, Math.min(1, Number($('wallTheme').value) || 0));
      await savePrefs({ wallTheme: prefs.wallTheme });
      await api.send({ cmd: 'cfg', id: 'wall-theme-' + Date.now(), wall_theme: prefs.wallTheme });
      toast(prefs.wallTheme === 1 ? '已切换为深色主题（浅色衬底 + 深色文字）' : '已切换为浅色主题（深色衬底 + 白色文字）');
    });
    $('pickWallpaper').addEventListener('click', () => $('wallpaperFile').click());
    $('wallpaperFile').addEventListener('change', async (e) => {
      const f = e.target.files && e.target.files[0];
      e.target.value = '';
      if (f) await openWallpaperEditor(f);
    });
    $('wallpaperZoom').addEventListener('input', () => {
      if (!wallEdit) return;
      wallEdit.zoom = Math.max(1, Math.min(4, Number($('wallpaperZoom').value) || 1));
      drawWallpaperPreview();
    });
    $('wallpaperPreview').addEventListener('pointerdown', (e) => {
      if (!wallEdit) return;
      wallDrag = { x: e.clientX, y: e.clientY, panX: wallEdit.panX, panY: wallEdit.panY };
      try { $('wallpaperPreview').setPointerCapture(e.pointerId); } catch (_) {}
      $('wallpaperPreview').style.cursor = 'grabbing';
      e.preventDefault();
    });
    $('wallpaperPreview').addEventListener('pointermove', (e) => {
      if (!wallEdit || !wallDrag) return;
      const rect = $('wallpaperPreview').getBoundingClientRect();
      const ratio = 560 / Math.max(1, rect.width);
      wallEdit.panX = wallDrag.panX + (e.clientX - wallDrag.x) * ratio;
      wallEdit.panY = wallDrag.panY + (e.clientY - wallDrag.y) * ratio;
      drawWallpaperPreview();
      e.preventDefault();
    });
    const endWallDrag = (e) => {
      if (!wallDrag) return;
      wallDrag = null;
      $('wallpaperPreview').style.cursor = 'grab';
      try { $('wallpaperPreview').releasePointerCapture(e.pointerId); } catch (_) {}
    };
    $('wallpaperPreview').addEventListener('pointerup', endWallDrag);
    $('wallpaperPreview').addEventListener('pointercancel', endWallDrag);
    $('wallpaperPreview').addEventListener('wheel', (e) => {
      if (!wallEdit) return;
      e.preventDefault();
      const z = Math.max(1, Math.min(4, wallEdit.zoom * (e.deltaY < 0 ? 1.1 : 0.9)));
      wallEdit.zoom = z;
      $('wallpaperZoom').value = String(z);
      drawWallpaperPreview();
    }, { passive: false });
    $('applyWallpaper').addEventListener('click', async () => { await commitWallpaper(); });
    $('cancelWallpaper').addEventListener('click', () => {
      if (wallUploading) return;
      closeWallpaperEditor();
      $('wallpaperNote').textContent = '已取消本次壁纸选择';
    });
    $('allowRemoteShutdown').addEventListener('change', async () => {
      prefs.allowRemoteShutdown = $('allowRemoteShutdown').checked;
      updateRemoteShutdownNote();
      await savePrefs({ allowRemoteShutdown: prefs.allowRemoteShutdown });
      await api.send({ cmd: 'cfg', id: 'rshut-' + Date.now(), remote_shutdown: prefs.allowRemoteShutdown });
      toast(prefs.allowRemoteShutdown ? '已允许 HUB 远程关机' : '已关闭 HUB 远程关机');
    });
    $('addAutomation').addEventListener('click', async () => {
      cancelAutomationSave();
      prefs.automation = Array.isArray(prefs.automation) ? prefs.automation : [];
      const firstVisible = PAGE_NAMES.findIndex((_, i) => pageVisible(i));
      const defaultPage = pageVisible(3) ? 3 : Math.max(0, firstVisible);
      prefs.automation.push({ id: 'a' + Date.now(), trigger: 'process', process: '', page: defaultPage, delay: 2, enabled: true });
      renderAutomation();
      await savePrefs({ automation: prefs.automation });
    });
    $('autoList').addEventListener('change', async (e) => {
      if (e.target && (e.target.dataset.k === 'delay' || e.target.dataset.k === 'process')) {
        scheduleAutomationSave();
        return;
      }
      cancelAutomationSave();
      prefs.automation = collectAutomation();
      const bad = prefs.automation.filter((r) =>
        r && r.enabled && !pageVisible(Number(r.page)));
      if (bad.length) {
        const names = [...new Set(bad.map((r) => PAGE_NAMES[Number(r.page)] || ('页面 ' + r.page)))].join('、');
        toast(`目标页面「${names}」已被隐藏，请选择已勾选的可见页面；启用的任务不会保存`);
        renderAutomation();
        return;
      }
      if (e.target && e.target.dataset.k === 'trigger') renderAutomation();
      await savePrefs({ automation: prefs.automation });
      toast('自动化任务已保存');
    });
    $('autoList').addEventListener('input', (e) => {
      if (e.target && (e.target.dataset.k === 'delay' || e.target.dataset.k === 'process')) {
        scheduleAutomationSave();
      }
    });
    $('autoList').addEventListener('click', async (e) => {
      const btn = e.target.closest('[data-k=del]');
      if (!btn) return;
      cancelAutomationSave();
      prefs.automation = collectAutomation();
      const row = btn.closest('.auto-row');
      const idx = row ? Number(row.dataset.idx) : -1;
      if (idx >= 0) prefs.automation.splice(idx, 1);
      renderAutomation();
      await savePrefs({ automation: prefs.automation });
      toast('自动化任务已删除');
    });
    $('saveDeepseek').addEventListener('click', async () => {
      prefs.deepseekKey = $('deepseekKey').value.trim();
      await savePrefs({ deepseekKey: prefs.deepseekKey });
      $('deepseekNote').textContent = prefs.deepseekKey ? '已保存，正在查询 DeepSeek 余额…' : '未配置 API Key';
      toast(prefs.deepseekKey ? 'DeepSeek Key 已保存' : '已清除 DeepSeek Key');
    });
    $('clearDeepseek').addEventListener('click', async () => {
      $('deepseekKey').value = '';
      prefs.deepseekKey = '';
      await savePrefs({ deepseekKey: '' });
      $('deepseekNote').textContent = '未配置 API Key';
      toast('已清除 DeepSeek Key');
    });

    // auto-start / settings
    const ast = await api.getAutoStart();
    $('autoStart').checked = !!ast.enabled;
    $('autoStartNote').textContent = ast.enabled ? '已开启：登录后自动在后台运行，不显示主窗口，仅保留托盘图标。' : '未开启：点击上方开关即可设置开机后台启动。';
    $('autoStart').addEventListener('change', async () => {
      const enabled = await api.setAutoStart($('autoStart').checked);
      $('autoStart').checked = !!enabled;
      $('autoStartNote').textContent = enabled ? '已开启：登录后自动在后台运行，不显示主窗口，仅保留托盘图标。' : '未开启：点击上方开关即可设置开机后台启动。';
      toast(enabled ? '已开启开机启动（后台 + 托盘）' : '已关闭开机启动');
    });
    appInfo = await api.getAppInfo();
    $('aboutVersion').textContent = 'v' + (appInfo.version || '2.0.0');
    $('aboutUserData').textContent = appInfo.userData || '—';
    $('appVersion').textContent = 'USBHub Desktop v' + (appInfo.version || '2.0.0');
    $('updateCurrent').textContent = 'v' + (appInfo.version || '2.0.0');
    let updateTargetUrl = '';
    const setUpdateStatus = (text, kind) => {
      const el = $('updateStatus');
      el.textContent = text;
      el.classList.toggle('good', kind === 'good');
      el.classList.toggle('warn', kind === 'warn');
      el.classList.toggle('error', kind === 'error');
    };
    $('checkUpdate').addEventListener('click', async () => {
      if (!api.checkAppUpdate) { setUpdateStatus('当前后端不支持检查更新', 'error'); return; }
      const btn = $('checkUpdate');
      btn.disabled = true;
      $('updateDetails').hidden = true;
      $('openUpdate').hidden = true;
      updateTargetUrl = '';
      setUpdateStatus('正在检查 GitHub…', '');
      try {
        const r = await api.checkAppUpdate();
        if (!r || !r.ok) {
          setUpdateStatus('检查失败：' + ((r && r.error) || '未知错误'), 'error');
          return;
        }
        const repo = r.repo || 'ztstc/usbhub-ota';
        if (r.available) {
          setUpdateStatus('发现新版本 v' + r.latest + '（当前 v' + r.current + '）', 'good');
          $('updateMeta').textContent = '来源：GitHub Release · ' + repo + (r.published_at ? ' · ' + r.published_at.slice(0, 10) : '');
          $('updateNotes').textContent = r.notes || '该版本没有填写更新说明。';
          updateTargetUrl = r.download_url || r.html_url || '';
          $('updateDetails').hidden = false;
          if (updateTargetUrl) $('openUpdate').hidden = false;
        } else if (r.no_release) {
          setUpdateStatus('已连接 GitHub，但仓库暂无可检查的上位机发布', 'warn');
          $('updateMeta').textContent = repo;
          $('updateNotes').textContent = r.message || '发布 Release 后再试。';
          $('updateDetails').hidden = false;
        } else {
          setUpdateStatus('已是最新版本（v' + r.current + '）', 'good');
          $('updateMeta').textContent = '仓库：' + repo + ' · 最新版本：v' + r.latest;
          $('updateNotes').textContent = r.notes || '当前已是最新版本。';
          $('updateDetails').hidden = false;
        }
      } catch (e) {
        setUpdateStatus('检查失败：' + (e && e.message || e), 'error');
      } finally {
        btn.disabled = false;
      }
    });
    $('openUpdate').addEventListener('click', async () => {
      if (!updateTargetUrl) return;
      const ok = await api.openExternalUrl(updateTargetUrl);
      if (!ok) toast('无法打开链接：' + updateTargetUrl);
    });
    updateVersionInfo();

    api.onEvent(handleEvent);
    const initial = await api.initialStatus();
    if (initial && initial.connected !== undefined) {
      handleEvent({ ev: 'connection', connected: !!initial.connected, port: initial.port || '' });
    }
    if (initial && initial.hello) handleEvent({ ev: 'hello', data: initial.hello });
    if (initial && initial.event) handleEvent(initial.event);
    setInterval(() => {
      if (lastState) $('sumLast').textContent = new Date().toLocaleTimeString('zh-CN', { hour12: false });
    }, 1000);
    showView('monitor');
  }
  init().catch((e) => { toast('初始化失败：' + e.message); console.error(e); });
})();
