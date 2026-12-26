#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""一次性补丁：HTML 原型 V12（图片按钮 + WiFi 配网流程）。精确替换，逐处断言命中。"""
import io, os, sys

P = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "docs", "ui-prototype.html")
html = io.open(P, encoding="utf-8").read()

REP = []

def sub(old, new, tag):
    REP.append((old, new, tag))


# ---------- #16 图片按钮：CSS ----------
sub("""  .wake{position:relative;width:62px;height:62px;cursor:pointer;touch-action:none;-webkit-tap-highlight-color:transparent}
  .wake .glyph{position:absolute;inset:0;display:flex;align-items:center;justify-content:center}""",
"""  .wake{position:relative;width:88px;height:88px;cursor:pointer;touch-action:none;-webkit-tap-highlight-color:transparent}
  .wakeimg{position:absolute;left:50%;top:50%;width:72px;height:72px;transform:translate(-50%,-50%);
           pointer-events:none;transition:transform .1s,filter .12s}
  .wakering{position:absolute;inset:0;pointer-events:none}
  .wake.pressing .wakeimg,.wakebig.pressing .wakeimg{transform:translate(-50%,-50%) scale(.94);filter:brightness(1.25)}""",
"CSS wake")

sub("""  .wakebig{position:relative;width:96px;height:96px;cursor:pointer;flex:0 0 auto;touch-action:none;-webkit-tap-highlight-color:transparent}
  .wakebig .glyph{position:absolute;inset:0;display:flex;align-items:center;justify-content:center}""",
"""  .wakebig{position:relative;width:88px;height:88px;cursor:pointer;flex:0 0 auto;touch-action:none;-webkit-tap-highlight-color:transparent}""",
"CSS wakebig")

sub("""  .wake.pressing .glyph,.wakebig.pressing .glyph{transform:scale(.93)}
  .wake .glyph,.wakebig .glyph{transition:transform .1s}""",
"""  /* 图片按钮的按下态由 .wakeimg 规则统一处理 */""",
"CSS 旧 glyph")

# ---------- #15 WiFi 配网：新增 CSS ----------
sub("""  .ok{color:#7fe0b0}""",
"""  .ok{color:#7fe0b0}

  /* WiFi 配网：设备屏三视图 + 手机配网页（模拟） */
  .wf-view{display:none}
  .wf-view.on{display:block}
  .wf-h{font-size:11px;color:var(--t3);margin:2px 0 4px}
  .wf-row{display:flex;align-items:center;gap:8px;height:26px;border-bottom:1px solid #1a1e25;cursor:pointer;font-size:12px}
  .wf-row:hover{background:#191c22}
  .wf-row.sel{background:#1b2733}
  .wf-row b{flex:1;color:var(--t1);font-weight:500}
  .wf-row .lock{font-size:10px;color:#7d848e;border:1px solid #333941;border-radius:3px;padding:0 3px}
  .wf-sig{display:inline-flex;align-items:flex-end;gap:1px;height:10px}
  .wf-sig i{display:block;width:3px;height:4px;background:#333941}
  .wf-sig i:nth-child(2){height:6px}.wf-sig i:nth-child(3){height:8px}.wf-sig i:nth-child(4){height:10px}
  .wf-sig i.on{background:#8bbdf0}
  .wf-qr{width:78px;height:78px;background:#fff;border-radius:6px;padding:5px;flex:0 0 auto}
  .wf-phone{border:1px solid #3a414a;border-radius:10px;background:#12151a;padding:6px 10px;font-size:11px}
  .wf-phone select,.wf-phone input{width:100%;background:#0d1014;border:1px solid #333941;border-radius:5px;
          color:var(--t1);font-size:12px;padding:4px 6px;margin:2px 0;box-sizing:border-box}""",
"CSS WiFi")

# ---------- #16 待机页按钮 ----------
sub("""              <div class="wake" id="idle-wake">
                <svg width="62" height="62" viewBox="0 0 62 62">
                  <circle cx="31" cy="31" r="28" fill="none" stroke="#242a31" stroke-width="3"/>
                  <circle id="ring-idle" cx="31" cy="31" r="28" fill="none" stroke="#F2B33D" stroke-width="3"
                          stroke-linecap="round" stroke-dasharray="175.9" stroke-dashoffset="175.9"
                          transform="rotate(-90 31 31)"/>
                </svg>
                <div class="glyph"><svg width="22" height="22" viewBox="0 0 24 24" fill="none">
                  <path d="M12 3v9" stroke="#F2B33D" stroke-width="2" stroke-linecap="round"/>
                  <path d="M6.4 6.4a8 8 0 1 0 11.2 0" stroke="#F2B33D" stroke-width="2" stroke-linecap="round"/>
                </svg></div>
              </div>""",
"""              <div class="wake" id="idle-wake">
                <img class="wakeimg" id="img-idle" alt="长按开机">
                <svg class="wakering" width="88" height="88" viewBox="0 0 88 88">
                  <circle cx="44" cy="44" r="41" fill="none" stroke="#242a31" stroke-width="3"/>
                  <circle id="ring-idle" cx="44" cy="44" r="41" fill="none" stroke="#F2B33D" stroke-width="3.5"
                          stroke-linecap="round" transform="rotate(-90 44 44)"/>
                </svg>
              </div>""",
"HTML 待机按钮")

# ---------- #16 WOL 页按钮 ----------
sub("""            <div class="wakebig" id="wake-big">
              <svg width="96" height="96" viewBox="0 0 96 96">
                <circle cx="48" cy="48" r="42" fill="#11161a" stroke="#242a31" stroke-width="1"/>
                <circle id="ring-big" cx="48" cy="48" r="37" fill="none" stroke="#3ECF8E" stroke-width="3.5"
                        stroke-linecap="round" stroke-dasharray="232.5" stroke-dashoffset="232.5"
                        transform="rotate(-90 48 48)"/>
              </svg>
              <div class="glyph"><svg width="32" height="32" viewBox="0 0 24 24" fill="none">
                <path d="M12 3v9" stroke="#7fe0b0" stroke-width="2" stroke-linecap="round"/>
                <path d="M6.4 6.4a8 8 0 1 0 11.2 0" stroke="#7fe0b0" stroke-width="2" stroke-linecap="round"/>
              </svg></div>
            </div>""",
"""            <div class="wakebig" id="wake-big">
              <img class="wakeimg" id="img-big" alt="长按 1.5 秒开机">
              <svg class="wakering" width="88" height="88" viewBox="0 0 88 88">
                <circle cx="44" cy="44" r="41" fill="none" stroke="#242a31" stroke-width="3"/>
                <circle id="ring-big" cx="44" cy="44" r="41" fill="none" stroke="#3ECF8E" stroke-width="3.5"
                        stroke-linecap="round" transform="rotate(-90 44 44)"/>
              </svg>
            </div>""",
"HTML WOL 按钮")

# ---------- #15 WiFi 子页整体替换 ----------
sub("""      <div class="sub" id="sub-wifi">
        <div class="sub-h"><div class="back" data-back></div><div class="sub-t">WiFi</div></div>
        <div class="sub-b">
          <div class="row2"><span>当前网络</span>
            <b style="display:flex;align-items:center;gap:6px"><span id="wifi-bars"></span><span id="wifi-ssid">Home-5G</span></b></div>
          <div class="row2"><span>IP</span><b>192.168.1.42</b></div>
          <div class="row2" style="border:none"><span>状态</span><b id="wifi-state" class="ok">已连接 · -58 dBm</b></div>
          <div style="margin-top:10px">
            <span class="btn primary" id="btn-prov">重新配网</span>
            <span class="btn warn">忘记网络</span>
          </div>
        </div>
      </div>""",
"""      <div class="sub" id="sub-wifi">
        <div class="sub-h"><div class="back" data-back></div><div class="sub-t">WiFi</div>
          <span style="margin-left:auto;font-size:11px;color:var(--t3)" id="wifi-conn-state">已连接</span></div>
        <div class="sub-b">

          <!-- 视图 1：当前网络（设备屏幕） -->
          <div class="wf-view on" data-v="status">
            <div class="row2"><span>当前网络</span>
              <b style="display:flex;align-items:center;gap:6px"><span id="wifi-bars"></span><span id="wifi-ssid">Home-5G</span></b></div>
            <div class="row2"><span>IP</span><b id="wifi-ip">192.168.1.42</b></div>
            <div class="row2" style="border:none"><span>状态</span><b id="wifi-state" class="ok">已连接 · -58 dBm</b></div>
            <div style="margin-top:8px">
              <span class="btn primary" id="w-btn-scan">扫描网络</span>
              <span class="btn" id="w-btn-prov">手机配网</span>
              <span class="btn warn">忘记网络</span>
            </div>
            <div style="margin-top:6px;font-size:11px;color:var(--t3)">选 SSID 在设备屏完成；密码在手机配网页输入（170px 屏放不下 44px 触摸键盘）</div>
          </div>

          <!-- 视图 2：扫描结果 / 选择 SSID（设备屏幕，对应 netwifi_scan） -->
          <div class="wf-view" data-v="scan">
            <div class="wf-h">可用网络 · 点击选择</div>
            <div id="wf-list"></div>
            <div style="margin-top:6px"><span class="btn" id="w-scan-back">返回</span>
              <span class="btn primary" id="w-scan-next">下一步：手机输密码</span></div>
          </div>

          <!-- 视图 3：SoftAP 配网引导（设备屏幕） -->
          <div class="wf-view" data-v="prov" style="align-items:center">
            <div style="display:flex;gap:12px;align-items:center">
              <div class="wf-qr" id="wf-qr"></div>
              <div style="flex:1;font-size:12px;line-height:1.65">
                <div style="color:var(--t1);font-size:13px">手机配网</div>
                <div>1. 连接热点 <b style="color:#9ccbf0">USBHub-3F2A</b></div>
                <div>2. 打开 <b style="color:#9ccbf0">192.168.4.1</b></div>
                <div>3. 选择 SSID 并输入密码</div>
                <div style="margin-top:4px;color:var(--t3)" id="wf-prov-st">等待手机接入…</div>
              </div>
            </div>
            <div style="margin-top:6px"><span class="btn" id="w-prov-back">返回</span>
              <span class="btn primary" id="w-prov-open">打开手机配网页 ›</span></div>
          </div>

          <!-- 视图 4：手机配网页（模拟，非设备屏幕） -->
          <div class="wf-view" data-v="phone">
            <div style="font-size:11px;color:var(--t3);margin-bottom:3px">↓ 手机浏览器页面（非 560×170 设备屏幕）</div>
            <div class="wf-phone">
              <div style="color:var(--t1);font-size:12px">USBHub 配网 · 192.168.4.1</div>
              <div style="color:var(--t3)">选择网络</div>
              <select id="wf-ssid"></select>
              <div style="color:var(--t3)">密码</div>
              <input type="password" id="wf-pass" placeholder="至少 8 位">
              <div style="display:flex;gap:8px;align-items:center;margin-top:2px">
                <label style="color:var(--t3);font-size:11px"><input type="checkbox" id="wf-show" style="vertical-align:middle"> 显示</label>
                <span style="flex:1"></span>
                <span class="btn" id="w-phone-back">返回</span>
                <span class="btn primary" id="wf-submit">连接</span>
              </div>
            </div>
          </div>

          <!-- 视图 5：连接结果（设备屏幕） -->
          <div class="wf-view" data-v="result">
            <div style="text-align:center;padding-top:20px">
              <div id="wf-res-t" style="font-size:16px;color:var(--t1)">正在连接…</div>
              <div id="wf-res-d" style="font-size:12px;color:var(--t3);margin-top:8px">正在发起关联</div>
              <div style="margin-top:14px"><span class="btn" id="w-res-back">返回 WiFi</span></div>
            </div>
          </div>

        </div>
      </div>""",
"HTML WiFi 子页")

# ---------- #16 JS：图片初始化 ----------
sub("""  /* ---------- 长按环形进度（核心交互） ---------- */
  function holdRing(el,ringEl,ms,onDone){""",
"""  /* 图片按钮：三态资源由 make_wake_img.py 内嵌在 <script id="wake-assets"> */
  document.getElementById('img-idle').src=WAKE_IMG.normal;
  document.getElementById('img-big').src=WAKE_IMG.normal;

  /* ---------- 长按环形进度（核心交互） ---------- */
  function holdRing(el,ringEl,ms,onDone){
    const imgEl=el.querySelector('.wakeimg');""",
"JS 图片初始化")

sub("""      if(!fired){
        const held=performance.now()-t0;
        ringEl.setAttribute('stroke-dashoffset',full);
        if(held>0 && held<ms*0.45) pulse();
      }
      t0=0;""",
"""      if(!fired){
        const held=performance.now()-t0;
        ringEl.setAttribute('stroke-dashoffset',full);
        if(imgEl) imgEl.src=WAKE_IMG.normal;
        if(held>0 && held<ms*0.45) pulse();
      }
      t0=0;""",
"JS 松手回退")

sub("""      el.classList.add('pressing');
      fired=false; t0=performance.now();""",
"""      el.classList.add('pressing');
      if(imgEl) imgEl.src=WAKE_IMG.press;
      fired=false; t0=performance.now();""",
"JS 按下切图")

sub("""        if(p>=1){
          fired=true; el.classList.remove('pressing'); onDone();""",
"""        if(p>=1){
          fired=true; el.classList.remove('pressing');
          if(imgEl) imgEl.src=WAKE_IMG.on;
          onDone();""",
"JS 长按完成切图")

sub("""      idleRing.setAttribute('stroke','#3ECF8E');
      document.querySelectorAll('#idle-wake path').forEach(function(p){p.setAttribute('stroke','#3ECF8E')});""",
"""      idleRing.setAttribute('stroke','#3ECF8E');
      document.getElementById('img-idle').src=WAKE_IMG.on;""",
"JS WOL 成功")

# ---------- #15 JS：配网流程（替换旧的假配网） ----------
sub("""  document.getElementById('btn-prov').onclick=function(){
    const s=document.getElementById('wifi-state');
    s.className='';s.textContent='配网中 · USBHub-A1B2';
    setTimeout(function(){s.className='ok';s.textContent='已连接 · Home-5G';},3500);
  };""",
"""  /* ---------- WiFi 配网：选 SSID（设备屏） + 输密码（手机网页） ---------- */
  const WF_APS=[
    {s:'Home-5G',     r:-42, lock:1},
    {s:'Office-2.4G', r:-61, lock:1},
    {s:'CMCC-Guest',  r:-73, lock:0}
  ];
  let wfSel=0;
  const wfViews=document.querySelectorAll('#sub-wifi .wf-view');
  function wfView(v){wfViews.forEach(function(e){e.classList.toggle('on',e.dataset.v===v)})}
  function wfRenderList(){
    document.getElementById('wf-list').innerHTML=WF_APS.map(function(a,i){
      const lv=a.r>-55?4:a.r>-68?3:a.r>-78?2:1;
      let sig='';for(let k=1;k<=4;k++)sig+='<i class="'+(k<=lv?'on':'')+'"></i>';
      return '<div class="wf-row'+(i===wfSel?' sel':'')+'" data-i="'+i+'">'
        +'<b>'+a.s+'</b><span class="lock">'+(a.lock?'WPA2':'开放')+'</span>'
        +'<span class="wf-sig">'+sig+'</span>'
        +'<span style="color:var(--t3);font-size:11px">'+a.r+' dBm</span></div>';
    }).join('');
    document.querySelectorAll('#wf-list .wf-row').forEach(function(el){
      el.onclick=function(){wfSel=+el.dataset.i;wfRenderList()};
    });
    document.getElementById('wf-ssid').innerHTML=WF_APS.map(function(a,i){
      return '<option value="'+i+'"'+(i===wfSel?' selected':'')+'>'+a.s+'</option>';
    }).join('');
  }
  function wfResult(ok,msg){
    wfView('result');
    const t=document.getElementById('wf-res-t');
    t.textContent=ok?'连接成功':'连接失败';
    t.style.color=ok?'#7fe0b0':'#ffb4a6';
    document.getElementById('wf-res-d').textContent=
      msg||(WF_APS[wfSel].s+' · 已获取 IP，凭据写入 NVS');
    if(ok){
      document.getElementById('wifi-ssid').textContent=WF_APS[wfSel].s;
      document.getElementById('cell-wifi').textContent=WF_APS[wfSel].s;
      const st=document.getElementById('wifi-state');
      st.className='ok';st.textContent='已连接 · '+WF_APS[wfSel].r+' dBm';
      document.getElementById('wifi-conn-state').textContent='已连接';
      document.getElementById('wf-prov-st').textContent='已收到配置，正在连接…';
    }
  }
  document.getElementById('w-btn-scan').onclick=function(){wfRenderList();wfView('scan')};
  document.getElementById('w-btn-prov').onclick=function(){wfView('prov')};
  document.getElementById('w-scan-back').onclick=function(){wfView('status')};
  document.getElementById('w-scan-next').onclick=function(){wfRenderList();wfView('phone')};
  document.getElementById('w-prov-back').onclick=function(){wfView('status')};
  document.getElementById('w-prov-open').onclick=function(){wfRenderList();wfView('phone')};
  document.getElementById('w-phone-back').onclick=function(){wfView('prov')};
  document.getElementById('w-res-back').onclick=function(){wfView('status')};
  document.getElementById('wf-show').onchange=function(){
    document.getElementById('wf-pass').type=this.checked?'text':'password';
  };
  document.getElementById('wf-submit').onclick=function(){
    const pass=document.getElementById('wf-pass').value;
    if(pass.length<8){wfResult(false,'密码至少 8 位');return;}
    wfView('result');
    document.getElementById('wf-res-t').textContent='正在连接…';
    document.getElementById('wf-res-t').style.color='#ECEEF1';
    document.getElementById('wf-res-d').textContent='正在向 '+WF_APS[wfSel].s+' 发起关联（netwifi_apply_config）';
    setTimeout(function(){wfResult(true,'')},1600);
  };
  /* 伪二维码示意（仅用于版式，不是可扫码的真实二维码） */
  (function(){
    let c=[];
    for(let y=0;y<21;y++)for(let x=0;x<21;x++){
      const corner=(x<7&&y<7)||(x>13&&y<7)||(x<7&&y>13);
      let on;
      if(corner){
        const lx=x>13?x-14:x, ly=y>13?y-14:y;
        on=(lx===0||lx===6||ly===0||ly===6)||(lx>=2&&lx<=4&&ly>=2&&ly<=4);
      } else on=((x*7+y*13+(x*y)%5)%3===0);
      if(on)c.push('<rect x="'+(x*3)+'" y="'+(y*3)+'" width="3" height="3" fill="#0b0e12"/>');
    }
    document.getElementById('wf-qr').innerHTML='<svg width="68" height="68" viewBox="0 0 63 63">'+c.join('')+'</svg>';
  })();
  wfRenderList();""",
"JS 配网流程")

# ---------- 深链 ----------
sub("""    const mu=h.match(/update=([a-z]+)/);
    if(mu){ setPage(5); showSub('update'); setUpd(mu[1]); }""",
"""    const mu=h.match(/update=([a-z]+)/);
    if(mu){ setPage(5); showSub('update'); setUpd(mu[1]); }
    /* WiFi 配网状态深链：#wifiv=status|scan|prov|phone|result */
    const mw=h.match(/wifiv=([a-z]+)/);
    if(mw){ setPage(5); showSub('wifi'); wfRenderList(); wfView(mw[1]); }""",
"深链")

for old, new, tag in REP:
    n = html.count(old)
    if n != 1:
        print("FAIL [%s] 命中 %d 次" % (tag, n))
        sys.exit(1)
    html = html.replace(old, new, 1)
    print("  ok  %s" % tag)

io.open(P, "w", encoding="utf-8", newline="").write(html)
print("HTML 补丁完成，共 %d 处" % len(REP))
