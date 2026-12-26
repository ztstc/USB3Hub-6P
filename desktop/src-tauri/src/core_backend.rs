// Phase-2 native core: HID link + hello/state bridge + metrics.
// Deliberately independent from the Python sidecar; advanced features
// (OTA, media, recording) stay in the Python prototype for now.
use crate::{log_line, InitialStatus};
use base64::Engine as _;
use serde_json::{json, Value};
use std::collections::HashSet;
use std::ffi::c_void;
use std::io::{Read, Write};
use std::ptr;
use std::process::Command;
use std::slice;
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};
use tauri::{AppHandle, Emitter};
use winreg::enums::HKEY_LOCAL_MACHINE;
use winreg::RegKey;
use windows::Win32::Foundation::CloseHandle;
use windows::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W, TH32CS_SNAPPROCESS,
};

#[link(name = "winhttp")]
extern "system" {
    fn WinHttpOpen(agent: *const u16, access: u32, proxy: *const u16, bypass: *const u16, flags: u32) -> Handle;
    fn WinHttpSetTimeouts(handle: Handle, resolve_timeout: i32, connect_timeout: i32, send_timeout: i32, receive_timeout: i32) -> i32;
    fn WinHttpConnect(session: Handle, server: *const u16, port: u16, reserved: u32) -> Handle;
    fn WinHttpOpenRequest(connect: Handle, verb: *const u16, object: *const u16, version: *const u16, referrer: *const u16, accept: *const *const u16, flags: u32) -> Handle;
    fn WinHttpSendRequest(request: Handle, headers: *const u16, headers_len: u32, optional: *const c_void, optional_len: u32, total_len: u32, context: usize) -> i32;
    fn WinHttpReceiveResponse(request: Handle, reserved: *mut c_void) -> i32;
    fn WinHttpQueryHeaders(request: Handle, info: u32, name: *const u16, buffer: *mut c_void, length: *mut u32, index: *mut u32) -> i32;
    fn WinHttpQueryDataAvailable(request: Handle, available: *mut u32) -> i32;
    fn WinHttpReadData(request: Handle, buffer: *mut c_void, to_read: u32, read: *mut u32) -> i32;
    fn WinHttpCloseHandle(handle: Handle) -> i32;
}

#[link(name = "user32")]
extern "system" {
    fn keybd_event(vk: u8, scan: u8, flags: u32, extra: usize);
}

fn media_key(op: &str) -> bool {
    let vk = match op {
        "media_prev" => 0xB1u8,
        "media_next" => 0xB0u8,
        "media_play" => 0xB3u8,
        "volume_down" => 0xAEu8,
        "volume_up" => 0xAFu8,
        _ => return false,
    };
    unsafe {
        keybd_event(vk, 0, 0, 0);
        thread::sleep(Duration::from_millis(20));
        keybd_event(vk, 0, 2, 0);
    }
    true
}

fn read_allow_remote_shutdown() -> bool {
    let path = match std::env::var("APPDATA") {
        Ok(v) => std::path::PathBuf::from(v).join("usbhub-desktop").join("settings.json"),
        Err(_) => return false,
    };
    std::fs::read_to_string(path).ok()
        .and_then(|s| serde_json::from_str::<Value>(s.trim_start_matches('\u{feff}')).ok())
        .and_then(|v| v.get("allowRemoteShutdown").and_then(|x| x.as_bool()))
        .unwrap_or(false)
}

fn winhttp_get_json(host: &str, path_query: &str, bearer: &str) -> Result<(u32, String), String> {
    unsafe {
        let session = WinHttpOpen(wide("USBHubDesktop/2.0.0").as_ptr(), 0, ptr::null(), ptr::null(), 0);
        if session.is_null() { return Err("WinHttpOpen failed".into()); }
        WinHttpSetTimeouts(session, 5000, 5000, 8000, 10000);
        let connect = WinHttpConnect(session, wide(host).as_ptr(), 443, 0);
        if connect.is_null() { WinHttpCloseHandle(session); return Err("WinHttpConnect failed".into()); }
        // WINHTTP_FLAG_SECURE (0x00800000) + GET.
        let request = WinHttpOpenRequest(connect, wide("GET").as_ptr(), wide(path_query).as_ptr(), ptr::null(), ptr::null(), ptr::null(), 0x00800000);
        if request.is_null() {
            WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
            return Err("WinHttpOpenRequest failed".into());
        }
        let headers = if bearer.is_empty() {
            "Accept: application/json\r\nUser-Agent: USBHubDesktop/2.0.0\r\n".to_string()
        } else {
            format!("Authorization: Bearer {}\r\nAccept: application/json\r\nUser-Agent: USBHubDesktop/2.0.0\r\n", bearer)
        };
        let ok = WinHttpSendRequest(request, wide(&headers).as_ptr(), u32::MAX, ptr::null(), 0, 0, 0) != 0
            && WinHttpReceiveResponse(request, ptr::null_mut()) != 0;
        let mut result = Err("WinHTTP request failed".to_string());
        if ok {
            let mut status: u32 = 0;
            let mut slen = 4u32;
            WinHttpQueryHeaders(request, 19 | 0x20000000, ptr::null(), &mut status as *mut u32 as *mut c_void, &mut slen, ptr::null_mut());
            let mut body = Vec::new();
            loop {
                let mut avail = 0u32;
                if WinHttpQueryDataAvailable(request, &mut avail) == 0 || avail == 0 { break; }
                let mut buf = vec![0u8; avail as usize];
                let mut got = 0u32;
                if WinHttpReadData(request, buf.as_mut_ptr() as *mut c_void, avail, &mut got) == 0 || got == 0 { break; }
                body.extend_from_slice(&buf[..got as usize]);
                if body.len() > 2 * 1024 * 1024 { break; }
            }
            result = Ok((status, String::from_utf8_lossy(&body).into_owned()));
        }
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        result
    }
}

type Handle = *mut c_void;
type Dword = u32;

// MIB_IF_ROW2 / GetIfTable2 from the Windows SDK netioapi.h.
// Using the exact public layout keeps rates vendor-neutral and avoids a
// PowerShell or extra helper process.
#[repr(C)]
struct MibIfRow2 {
    interface_luid: u64,
    interface_index: u32,
    interface_guid: [u8; 16],
    alias: [u16; 257],
    description: [u16; 257],
    physical_address_length: u32,
    physical_address: [u8; 32],
    permanent_physical_address: [u8; 32],
    mtu: u32,
    if_type: u32,
    tunnel_type: u32,
    media_type: u32,
    physical_medium_type: u32,
    access_type: u32,
    direction_type: u32,
    interface_and_oper_status_flags: u8,
    oper_status: u32,
    admin_status: u32,
    media_connect_state: u32,
    network_guid: [u8; 16],
    connection_type: u32,
    transmit_link_speed: u64,
    receive_link_speed: u64,
    in_octets: u64,
    in_ucast_pkts: u64,
    in_nucast_pkts: u64,
    in_discards: u64,
    in_errors: u64,
    in_unknown_protos: u64,
    in_ucast_octets: u64,
    in_multicast_octets: u64,
    in_broadcast_octets: u64,
    out_octets: u64,
    out_ucast_pkts: u64,
    out_nucast_pkts: u64,
    out_discards: u64,
    out_errors: u64,
    out_ucast_octets: u64,
    out_multicast_octets: u64,
    out_broadcast_octets: u64,
    out_q_len: u64,
}

#[link(name = "iphlpapi")]
extern "system" {
    fn GetIfTable2(table: *mut *mut c_void) -> u32;
    fn FreeMibTable(memory: *mut c_void);
}

struct NetSampler {
    prev_in: u64,
    prev_out: u64,
    prev_t: Instant,
}

impl NetSampler {
    fn new() -> Self {
        let (in_b, out_b) = unsafe { read_net_octets() };
        Self { prev_in: in_b, prev_out: out_b, prev_t: Instant::now() }
    }

    fn sample(&mut self) -> (f64, f64) {
        let (in_b, out_b) = unsafe { read_net_octets() };
        let now = Instant::now();
        let dt = now.duration_since(self.prev_t).as_secs_f64().max(0.3);
        let up = (out_b.saturating_sub(self.prev_out)) as f64 / dt / 1048576.0;
        let down = (in_b.saturating_sub(self.prev_in)) as f64 / dt / 1048576.0;
        self.prev_in = in_b;
        self.prev_out = out_b;
        self.prev_t = now;
        ((up * 10.0).round() / 10.0, (down * 10.0).round() / 10.0)
    }
}

unsafe fn read_net_octets() -> (u64, u64) {
    let mut table: *mut c_void = ptr::null_mut();
    if GetIfTable2(&mut table) != 0 || table.is_null() {
        return (0, 0);
    }
    let base = table as *const u8;
    let count = *(base as *const u32) as usize;
    // MIB_IF_TABLE2.Table follows ULONG NumEntries with 8-byte alignment.
    let rows = slice::from_raw_parts(base.add(8) as *const MibIfRow2, count);
    let mut in_total = 0u64;
    let mut out_total = 0u64;
    for r in rows {
        // IF_OPER_STATUS Up = 1; skip loopback (IF_TYPE_SOFTWARE_LOOPBACK = 24)
        if r.oper_status == 1 && r.if_type != 24 && r.tunnel_type == 0 {
            in_total = in_total.saturating_add(r.in_octets);
            out_total = out_total.saturating_add(r.out_octets);
        }
    }
    FreeMibTable(table);
    (in_total, out_total)
}

#[repr(C)]
struct FmtVal {
    status: Dword,
    value: f64,
}
#[repr(C)]
struct FmtItem {
    name: *mut u16,
    fmt: FmtVal,
}

#[link(name = "pdh")]
extern "system" {
    fn PdhOpenQueryW(data: *const u16, user: usize, query: *mut Handle) -> u32;
    fn PdhAddEnglishCounterW(query: Handle, path: *const u16, user: usize, counter: *mut Handle) -> u32;
    fn PdhCollectQueryData(query: Handle) -> u32;
    fn PdhGetFormattedCounterArrayW(counter: Handle, format: u32, size: *mut u32, count: *mut u32, buffer: *mut c_void) -> u32;
}

#[repr(C)]
struct MemoryStatusEx {
    length: u32,
    memory_load: u32,
    total_phys: u64,
    avail_phys: u64,
    total_page: u64,
    avail_page: u64,
    total_virtual: u64,
    avail_virtual: u64,
    avail_extended: u64,
}
#[repr(C)]
struct FileTime {
    low: u32,
    high: u32,
}

#[link(name = "kernel32")]
extern "system" {
    fn GlobalMemoryStatusEx(buf: *mut MemoryStatusEx) -> i32;
    fn GetSystemTimes(idle: *mut FileTime, kernel: *mut FileTime, user: *mut FileTime) -> i32;
    fn LoadLibraryW(name: *const u16) -> Handle;
    fn GetProcAddress(module: Handle, name: *const u8) -> *const c_void;
    fn FreeLibrary(module: Handle) -> i32;
}

fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(Some(0)).collect()
}

fn ft_value(t: FileTime) -> u64 {
    ((t.high as u64) << 32) | t.low as u64
}

struct Nvml {
    module: Handle,
    shutdown: unsafe extern "C" fn() -> i32,
    get_temp: unsafe extern "C" fn(Handle, u32, *mut u32) -> i32,
    handle: Handle,
}

impl Nvml {
    unsafe fn load() -> Option<Self> {
        let module = LoadLibraryW(wide("nvml.dll").as_ptr());
        if module.is_null() {
            return None;
        }
        macro_rules! sym {
            ($name:expr, $ty:ty) => {{
                let p = GetProcAddress(module, concat!($name, "\0").as_ptr());
                if p.is_null() { None } else { Some(std::mem::transmute::<*const c_void, $ty>(p)) }
            }};
        }
        let init: Option<unsafe extern "C" fn() -> i32> = sym!("nvmlInit_v2", unsafe extern "C" fn() -> i32);
        let shutdown: Option<unsafe extern "C" fn() -> i32> = sym!("nvmlShutdown", unsafe extern "C" fn() -> i32);
        let get_handle: Option<unsafe extern "C" fn(u32, *mut Handle) -> i32> =
            sym!("nvmlDeviceGetHandleByIndex_v2", unsafe extern "C" fn(u32, *mut Handle) -> i32);
        let get_temp: Option<unsafe extern "C" fn(Handle, u32, *mut u32) -> i32> =
            sym!("nvmlDeviceGetTemperature", unsafe extern "C" fn(Handle, u32, *mut u32) -> i32);
        let (Some(init), Some(shutdown), Some(get_handle), Some(get_temp)) = (init, shutdown, get_handle, get_temp) else {
            FreeLibrary(module);
            return None;
        };
        if init() != 0 {
            FreeLibrary(module);
            return None;
        }
        let mut handle = ptr::null_mut();
        if get_handle(0, &mut handle) != 0 {
            shutdown();
            FreeLibrary(module);
            return None;
        }
        Some(Self { module, shutdown, get_temp, handle })
    }
    unsafe fn temp(&self) -> u32 {
        let mut t = 0u32;
        if (self.get_temp)(self.handle, 0, &mut t) == 0 { t } else { 0 }
    }
}

impl Drop for Nvml {
    fn drop(&mut self) {
        unsafe {
            (self.shutdown)();
            FreeLibrary(self.module);
        }
    }
}

struct GpuSampler {
    query: Handle,
    util: Handle,
    mem: Handle,
    nvml: Option<Nvml>,
    name: String,
    mem_total: u64,
}

fn registry_gpu_info() -> (String, u64) {
    let mut best_name = String::new();
    let mut best_mem = 0u64;
    if let Ok(base) = RegKey::predef(HKEY_LOCAL_MACHINE).open_subkey(
        r"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}",
    ) {
        for i in 0..64u32 {
            let Ok(key) = base.open_subkey(format!("{:04}", i)) else { continue; };
            let Ok(raw_name) = key.get_value::<String, _>("DriverDesc") else { continue; };
            let low = raw_name.to_lowercase();
            if ["virtual", "remote", "basic display", "basic render"].iter().any(|x| low.contains(x)) {
                continue;
            }
            let mem = key.get_value::<u64, _>("HardwareInformation.qwMemorySize").unwrap_or(0);
            if mem > best_mem || (best_name.is_empty() && mem > 0) {
                best_mem = mem;
                best_name = raw_name;
            }
        }
    }
    let clean = best_name.replace("(TM)", "").replace("(R)", "").replace("(tm)", "").replace("(r)", "");
    let clean: String = clean.split_whitespace().collect::<Vec<_>>().join(" ").chars().take(31).collect();
    (if clean.is_empty() { "GPU".into() } else { clean }, best_mem / (1024 * 1024))
}

fn registry_cpu_model() -> String {
    RegKey::predef(HKEY_LOCAL_MACHINE)
        .open_subkey(r"HARDWARE\DESCRIPTION\System\CentralProcessor\0")
        .and_then(|k| k.get_value::<String, _>("ProcessorNameString"))
        .map(|s| s.trim().to_string())
        .unwrap_or_else(|_| "CPU".into())
}

impl GpuSampler {
    unsafe fn new() -> Self {
        let mut query = ptr::null_mut();
        let mut util = ptr::null_mut();
        let mut mem = ptr::null_mut();
        PdhOpenQueryW(ptr::null(), 0, &mut query);
        PdhAddEnglishCounterW(query, wide("\\GPU Engine(*)\\Utilization Percentage").as_ptr(), 0, &mut util);
        PdhAddEnglishCounterW(query, wide("\\GPU Adapter Memory(*)\\Dedicated Usage").as_ptr(), 0, &mut mem);
        PdhCollectQueryData(query);
        let (name, mem_total) = registry_gpu_info();
        Self { query, util, mem, nvml: None, name, mem_total }
    }
    unsafe fn values(&self, counter: Handle) -> Vec<f64> {
        let mut size = 0u32;
        let mut count = 0u32;
        PdhGetFormattedCounterArrayW(counter, 0x200, &mut size, &mut count, ptr::null_mut());
        if size == 0 || size > 8 * 1024 * 1024 {
            return Vec::new();
        }
        let mut buf = vec![0u8; size as usize];
        if PdhGetFormattedCounterArrayW(counter, 0x200, &mut size, &mut count, buf.as_mut_ptr() as *mut c_void) != 0 || count == 0 {
            return Vec::new();
        }
        slice::from_raw_parts(buf.as_ptr() as *const FmtItem, count as usize)
            .iter()
            .filter(|i| i.fmt.status == 0)
            .map(|i| i.fmt.value)
            .collect()
    }
    unsafe fn snapshot(&mut self, want_temp: bool) -> Value {
        PdhCollectQueryData(self.query);
        let util = self.values(self.util).into_iter().fold(0.0f64, f64::max).min(100.0);
        let mem = self.values(self.mem).into_iter().fold(0.0f64, f64::max) / 1048576.0;
        if want_temp && self.nvml.is_none() {
            self.nvml = Nvml::load();
        }
        let temp = self.nvml.as_ref().map(|n| n.temp()).unwrap_or(0);
        json!([{
            "name": self.name,
            "usage": (util * 10.0).round() / 10.0,
            "temp": temp,
            "mem_total": self.mem_total,
            "mem_used": mem.round() as u64
        }])
    }
}

#[derive(Clone, serde::Serialize)]
struct MusicState {
    title: String,
    artist: String,
    playing: bool,
    position: f64,
    duration: f64,
    lyric: String,
    next: String,
    progress: u32,
    spec: [u8; 24],
}

impl Default for MusicState {
    fn default() -> Self {
        Self { title: String::new(), artist: String::new(), playing: false, position: 0.0,
               duration: 0.0, lyric: String::new(), next: String::new(), progress: 0,
               spec: [0; 24] }
    }
}

pub struct RustCore {
    app_handle: AppHandle,
    dev: Mutex<Option<hidapi::HidDevice>>,
    initial: Arc<Mutex<InitialStatus>>,
    connected: AtomicBool,
    page: AtomicI32,
    seq: AtomicU64,
    last_rx: Mutex<Instant>,
    rx: Mutex<Vec<u8>>,
    deepseek_key: Mutex<String>,
    deepseek_state: Mutex<Value>,
    deepseek_last: Mutex<Option<Instant>>,
    last_metrics: Mutex<Value>,
    hub_state: Mutex<Value>,
    wall_ack: Mutex<Option<(i64, bool)>>,
    wall_cv: Condvar,
    flash_busy: AtomicBool,
    music: Mutex<MusicState>,
    want_quit: AtomicBool,
}

fn build_reports(text: &str) -> Vec<[u8; 65]> {
    text.as_bytes().chunks(62).map(|chunk| {
        let mut rep = [0u8; 65];
        rep[1] = chunk.len() as u8;
        rep[2] = (chunk.len() >> 8) as u8;
        rep[3..3 + chunk.len()].copy_from_slice(chunk);
        rep
    }).collect()
}

fn drain_lines(rx: &mut Vec<u8>) -> Vec<String> {
    let mut out = Vec::new();
    while let Some(pos) = rx.iter().position(|b| *b == b'\n') {
        let line: Vec<u8> = rx.drain(..=pos).collect();
        out.push(String::from_utf8_lossy(&line[..pos]).into_owned());
    }
    out
}

impl RustCore {
    pub fn current_page(&self) -> i32 {
        self.page.load(Ordering::SeqCst)
    }

    pub fn last_metrics(&self) -> Value {
        self.last_metrics.lock().map(|v| v.clone()).unwrap_or_else(|_| json!({}))
    }
    pub fn hub_state(&self) -> Value {
        self.hub_state.lock().map(|v| v.clone()).unwrap_or(Value::Null)
    }
    pub fn media_state(&self) -> Value {
        self.music.lock().map(|m| serde_json::to_value(m.clone()).unwrap_or_else(|_| json!({}))).unwrap_or_else(|_| json!({}))
    }

    pub fn send(self: &Arc<Self>, payload: &Value) -> bool {
        let cmd = payload.get("cmd").and_then(|v| v.as_str()).unwrap_or("");
        let frame = match cmd {
            "cfg" | "ctl" => {
                let mut m = payload.clone();
                if let Some(obj) = m.as_object_mut() {
                    obj.remove("cmd");
                    obj.insert("t".into(), Value::String(cmd.to_string()));
                    obj.entry("id").or_insert_with(|| Value::String(format!("rust-{}", now_ms())));
                }
                m
            }
            "query" => json!({"t":"cfg","id":format!("rust-query-{}", now_ms())}),
            "deepseek_key" => {
                if let Some(k) = payload.get("key").and_then(|v| v.as_str()) {
                    if let Ok(mut guard) = self.deepseek_key.lock() {
                        *guard = k.trim().to_string();
                    }
                    *self.deepseek_last.lock().unwrap() = None;
                }
                return true;
            }
            "music_pages" | "reconnect" => return true,
            "wallpaper" => {
                let data = payload.get("data").and_then(|v| v.as_str()).unwrap_or("").to_string();
                let core = self.clone();
                thread::spawn(move || core.upload_wallpaper(&data));
                return true;
            }
            _ => return false,
        };
        self.write_json(&frame)
    }

    fn emit_backend(&self, value: Value) {
        let _ = self.app_handle.emit("backend-event", value);
    }

    fn wait_wall_ack(&self, expected: i64, timeout: Duration) -> bool {
        let deadline = Instant::now() + timeout;
        let mut guard = self.wall_ack.lock().unwrap();
        loop {
            if let Some((off, ok)) = *guard {
                if off == expected {
                    *guard = None;
                    return ok;
                }
            }
            let now = Instant::now();
            if now >= deadline { return false; }
            let (next, _) = self.wall_cv.wait_timeout(guard, deadline - now).unwrap();
            guard = next;
        }
    }

    fn upload_wallpaper(self: &Arc<Self>, b64: &str) {
        use base64::Engine as _;
        let bytes = match base64::engine::general_purpose::STANDARD.decode(b64) {
            Ok(v) => v,
            Err(_) => { self.emit_backend(json!({"ev":"wallpaper_result","ok":false,"error":"壁纸数据解码失败"})); return; }
        };
        if bytes.len() != 560 * 170 * 2 {
            self.emit_backend(json!({"ev":"wallpaper_result","ok":false,"error":"图片尺寸不正确"}));
            return;
        }
        if !self.connected.load(Ordering::SeqCst) {
            self.emit_backend(json!({"ev":"wallpaper_result","ok":false,"error":"还没有连接到 HUB"}));
            return;
        }
        let total = bytes.len();
        // Default firmware is HID-only. Ask the firmware to reboot into a
        // temporary HID+CDC composite session (same PID 4004), upload over
        // CDC Bulk, then ask it to reboot back to HID-only.
        if find_normal_cdc_port().is_none() {
            log_line("rust-core: wallpaper requesting temporary CDC mode");
            self.write_json(&json!({"t":"ctl","id":"cdc-enter","act":"cdc_mode"}));
            let deadline = Instant::now() + Duration::from_secs(8);
            while Instant::now() < deadline && find_normal_cdc_port().is_none() {
                thread::sleep(Duration::from_millis(200));
            }
            let deadline = Instant::now() + Duration::from_secs(8);
            while Instant::now() < deadline && !self.connected.load(Ordering::SeqCst) {
                thread::sleep(Duration::from_millis(200));
            }
        }
        let mut cdc: Option<Box<dyn serialport::SerialPort>> = None;
        if let Some(port) = find_normal_cdc_port() {
            for _ in 0..10 {
                if let Ok(mut p) = serialport::new(&port, 115200).timeout(Duration::from_millis(50)).open() {
                    let _ = p.write_data_terminal_ready(true);
                    let _ = p.write_request_to_send(true);
                    cdc = Some(p);
                    break;
                }
                thread::sleep(Duration::from_millis(200));
            }
        }
        let via_cdc = cdc.is_some();
        let started = Instant::now();
        *self.wall_ack.lock().unwrap() = None;
        if !wall_send_frame(self, &mut cdc, &json!({"t":"wall_begin","total":total})) || !self.wait_wall_ack(-1, Duration::from_secs(6)) {
            if via_cdc { let _ = self.write_json(&json!({"t":"ctl","id":"cdc-exit","act":"normal"})); }
            self.emit_backend(json!({"ev":"wallpaper_result","ok":false,"error":"准备保存壁纸失败"}));
            return;
        }
        let chunk = 1024usize;
        let mut off = 0usize;
        while off < total {
            let end = (off + chunk).min(total);
            let piece = &bytes[off..end];
            let mut ack_ok = false;
            for _attempt in 0..3 {
                *self.wall_ack.lock().unwrap() = None;
                let data = base64::engine::general_purpose::STANDARD.encode(piece);
                if wall_send_frame(self, &mut cdc, &json!({"t":"wall","off":off,"data":data}))
                    && self.wait_wall_ack(off as i64, Duration::from_secs(5))
                {
                    ack_ok = true;
                    break;
                }
            }
            if !ack_ok {
                if via_cdc { let _ = self.write_json(&json!({"t":"ctl","id":"cdc-exit","act":"normal"})); }
                self.emit_backend(json!({"ev":"wallpaper_result","ok":false,"error":"保存壁纸失败"}));
                return;
            }
            if off == 0 || ((off / chunk) % 32 == 31) {
                self.emit_backend(json!({"ev":"wallpaper_progress","sent":end,"total":total}));
            }
            off = end;
        }
        *self.wall_ack.lock().unwrap() = None;
        if !wall_send_frame(self, &mut cdc, &json!({"t":"wall_end"})) || !self.wait_wall_ack(total as i64, Duration::from_secs(10)) {
            if via_cdc { let _ = self.write_json(&json!({"t":"ctl","id":"cdc-exit","act":"normal"})); }
            self.emit_backend(json!({"ev":"wallpaper_result","ok":false,"error":"保存壁纸失败"}));
            return;
        }
        log_line(&format!("rust-core: wallpaper uploaded via {} in {} ms", if via_cdc { "CDC" } else { "HID" }, started.elapsed().as_millis()));
        if via_cdc {
            let _ = self.write_json(&json!({"t":"ctl","id":"cdc-exit","act":"normal"}));
            log_line("rust-core: wallpaper requested return to HID-only");
        }
        self.emit_backend(json!({"ev":"wallpaper_result","ok":true,"total":total}));
    }

    fn write_json(&self, value: &Value) -> bool {
        let Ok(mut guard) = self.dev.lock() else { return false; };
        let Some(dev) = guard.as_mut() else { return false; };
        let text = format!("{}\n", value);
        for rep in build_reports(&text) {
            if dev.write(&rep).is_err() {
                log_line("rust-core: HID write failed");
                return false;
            }
        }
        true
    }

    fn send_hello(&self) {
        let host = std::env::var("COMPUTERNAME").unwrap_or_else(|_| "WINDOWS".into());
        let ok = self.write_json(&json!({
            "t":"hello","v":1,"proto":2,"host":host.chars().take(31).collect::<String>(),
            "mac":"","ip":"","bcast":"255.255.255.255","agent":"2.0.0",
            "caps":["metrics","cfg","cmd","ctl"]
        }));
        log_line(&format!("rust-core: hello sent ok={}", ok));
    }
}

fn now_ms() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0)
}

fn read_saved_deepseek_key() -> String {
    let path = match std::env::var("APPDATA") {
        Ok(v) => std::path::PathBuf::from(v).join("usbhub-desktop").join("settings.json"),
        Err(_) => return String::new(),
    };
    let Ok(raw) = std::fs::read_to_string(path) else { return String::new(); };
    let Ok(v) = serde_json::from_str::<Value>(raw.trim_start_matches('\u{feff}')) else { return String::new(); };
    v.get("deepseekKey").and_then(|x| x.as_str()).unwrap_or("").trim().to_string()
}

fn fetch_deepseek(key: &str) -> Value {
    match winhttp_get_json("api.deepseek.com", "/user/balance", key) {
        Ok((200, body)) => match serde_json::from_str::<Value>(&body) {
            Ok(v) => {
                let info = v.get("balance_infos").and_then(|x| x.get(0)).cloned().unwrap_or_else(|| json!({}));
                let balance = match info.get("total_balance") {
                    Some(Value::Number(n)) => n.as_f64().unwrap_or(0.0),
                    Some(Value::String(s)) => s.parse::<f64>().unwrap_or(0.0),
                    _ => 0.0,
                };
                let currency = info.get("currency").and_then(|x| x.as_str()).unwrap_or("CNY");
                json!({"configured":true,"ok":true,"balance":balance,"currency":currency.chars().take(7).collect::<String>(),"error":""})
            }
            Err(_) => json!({"configured":true,"ok":false,"balance":0.0,"currency":"CNY","error":"响应解析失败"}),
        },
        Ok((status, _)) => json!({"configured":true,"ok":false,"balance":0.0,"currency":"CNY","error":format!("HTTP {}", status)}),
        Err(e) => json!({"configured":true,"ok":false,"balance":0.0,"currency":"CNY","error":format!("网络错误: {}", e).chars().take(38).collect::<String>()}),
    }
}

fn open_hub() -> Option<hidapi::HidDevice> {
    let api = hidapi::HidApi::new().ok()?;
    for d in api.device_list() {
        if d.vendor_id() == 0x303A
            && d.usage_page() == 0xFF00
            && d.product_string() == Some("USBHub 6-Port")
        {
            if let Ok(dev) = api.open_path(d.path()) {
                return Some(dev);
            }
        }
    }
    None
}

impl RustCore {
    fn set_connected(&self, app: &AppHandle, connected: bool) {
        self.connected.store(connected, Ordering::SeqCst);
        if let Ok(mut ini) = self.initial.lock() {
            ini.connected = connected;
            ini.port = if connected { "USB HID".into() } else { String::new() };
            let ev = json!({"ev":"connection","connected":connected,"port":if connected {"USB HID"} else {""}});
            ini.event = Some(ev.clone());
            let _ = app.emit("backend-event", ev);
        }
    }

    fn handle_device_line(self: &Arc<Self>, app: &AppHandle, line: &str) {
        let Ok(o) = serde_json::from_str::<Value>(line) else { return; };
        let t = o.get("t").and_then(|v| v.as_str()).unwrap_or("");
        if t == "pong" {
            log_line("rust-core: pong received");
            if !self.connected.load(Ordering::SeqCst) {
                self.set_connected(app, true);
                self.send_hello();
            }
            return;
        }
        if !self.connected.load(Ordering::SeqCst) {
            self.set_connected(app, true);
            self.send_hello();
        }
        *self.last_rx.lock().unwrap() = Instant::now();
        match t {
            "state" => {
            let page = o.get("page").and_then(|v| v.as_i64()).unwrap_or(-1) as i32;
            self.page.store(page, Ordering::SeqCst);
            if let Ok(mut hs) = self.hub_state.lock() { *hs = o.clone(); }
            if let Ok(mut ini) = self.initial.lock() { ini.event = Some(json!({"ev":"state","data":o})); }
                let _ = app.emit("backend-event", json!({"ev":"state","data":o}));
            }
            "hello_ack" => {
                log_line("rust-core: hello_ack received");
                if let Ok(mut ini) = self.initial.lock() { ini.hello = Some(o.clone()); }
                let _ = app.emit("backend-event", json!({"ev":"hello","data":o}));
            }
            "cfg_ack" => { let _ = app.emit("backend-event", json!({"ev":"cfg","data":o})); }
            "wall_ack" => {
                let off = o.get("off").and_then(|v| v.as_i64()).unwrap_or(i64::MIN);
                let ok = o.get("ok").and_then(|v| v.as_bool()).unwrap_or(false);
                *self.wall_ack.lock().unwrap() = Some((off, ok));
                self.wall_cv.notify_all();
            }
            "cmd" => {
                let op = o.get("op").and_then(|v| v.as_str()).unwrap_or("");
                let id = o.get("id").cloned().unwrap_or(Value::Null);
                if op == "refresh_balance" {
                    *self.deepseek_last.lock().unwrap() = None;
                    let _ = self.write_json(&json!({"t":"ack","id":id,"ok":true,"err":""}));
                } else if matches!(op, "media_prev" | "media_next" | "media_play" | "volume_up" | "volume_down") {
                    media_key(op);
                    let _ = self.write_json(&json!({"t":"ack","id":id,"ok":true,"err":""}));
                } else if op == "ota_check_host" {
                    /* HUB 自身的 WiFi 往往无法直连 GitHub；电脑在线时由本进程
                     * 取正式 HUB 的 OTA manifest，再通过 USB 回传给 HUB。 */
                    let _ = self.write_json(&json!({"t":"ack","id":id,"ok":true,"err":""}));
                    let core = self.clone();
                    thread::spawn(move || {
                        let path = format!("/{}/main/hub/release/manifest.json", UPDATE_REPO);
                        let msg = match winhttp_get_json("raw.githubusercontent.com", &path, "") {
                            Ok((200, body)) => match serde_json::from_str::<Value>(&body) {
                                Ok(v) => {
                                    let version = v.get("version").and_then(|x| x.as_str()).unwrap_or("");
                                    let url = v.get("url").and_then(|x| x.as_str()).unwrap_or("");
                                    if version.is_empty() || url.is_empty() {
                                        json!({"t":"ota_manifest","error":"manifest fields missing"})
                                    } else {
                                        json!({
                                            "t":"ota_manifest",
                                            "version": version,
                                            "url": url,
                                            "size": v.get("size").and_then(|x| x.as_u64()).unwrap_or(0),
                                            "notes": v.get("notes").and_then(|x| x.as_str()).unwrap_or("").chars().take(24).collect::<String>(),
                                            "project": v.get("project").and_then(|x| x.as_str()).unwrap_or("")
                                        })
                                    }
                                }
                                Err(_) => json!({"t":"ota_manifest","error":"manifest parse failed"}),
                            },
                            Ok((status, _)) => json!({"t":"ota_manifest","error":format!("HTTP {}", status)}),
                            Err(e) => json!({"t":"ota_manifest","error":e}),
                        };
                        let _ = core.write_json(&msg);
                    });
                } else if matches!(op, "shutdown" | "reboot" | "sleep" | "lock") {
                    let delay = o.get("delay_s").and_then(|v| v.as_i64()).unwrap_or(3).clamp(0, 60) as u64;
                    let accepted = op == "shutdown" && read_allow_remote_shutdown();
                    let _ = app.emit("backend-event", json!({"ev":"device_cmd","op":op,"delay_s":delay,"id":id,"accepted":accepted}));
                    let _ = self.write_json(&json!({"t":"ack","id":id,"ok":true,"err":""}));
                    if accepted {
                        thread::spawn(move || {
                            thread::sleep(Duration::from_secs(delay));
                            let _ = Command::new("shutdown.exe").args(["/s", "/t", "0"]).spawn();
                        });
                    }
                } else {
                    let _ = self.write_json(&json!({"t":"ack","id":id,"ok":false,"err":"unsupported_op"}));
                }
            }
            "err" => {
                log_line(&format!("rust-core: device err {}", line.chars().take(160).collect::<String>()));
                let _ = app.emit("backend-event", json!({"ev":"device_error","data":o}));
            }
            _ => {}
        }
    }
}

fn hub_present() -> bool {
    hidapi::HidApi::new().ok().map(|api| {
        api.device_list().any(|d| d.vendor_id() == 0x303A && d.usage_page() == 0xFF00 && d.product_string() == Some("USBHub 6-Port"))
    }).unwrap_or(false)
}

fn find_cdc_port() -> Option<String> {
    let ports = serialport::available_ports().ok()?;
    for p in ports {
        if let serialport::SerialPortType::UsbPort(info) = p.port_type {
            if info.vid == 0x303A && info.pid == 0x4005 {
                return Some(p.port_name);
            }
        }
    }
    None
}

fn find_normal_cdc_port() -> Option<String> {
    let ports = serialport::available_ports().ok()?;
    for p in ports {
        if let serialport::SerialPortType::UsbPort(info) = p.port_type {
            if info.vid == 0x303A && info.pid == 0x4004 {
                return Some(p.port_name);
            }
        }
    }
    None
}

fn wall_send_frame(core: &RustCore, cdc: &mut Option<Box<dyn serialport::SerialPort>>, value: &Value) -> bool {
    if let Some(port) = cdc.as_mut() {
        cdc_send(port, value)
    } else {
        core.write_json(value)
    }
}

static SMTC_ERR_LOGGED: AtomicBool = AtomicBool::new(false);

#[link(name = "user32")]
extern "system" {
    fn EnumWindows(callback: Option<unsafe extern "system" fn(*mut c_void, isize) -> i32>, lparam: isize) -> i32;
    fn GetWindowTextLengthW(hwnd: *mut c_void) -> i32;
    fn GetWindowTextW(hwnd: *mut c_void, buffer: *mut u16, max_count: i32) -> i32;
    fn GetWindowThreadProcessId(hwnd: *mut c_void, pid: *mut u32) -> u32;
    fn IsWindowVisible(hwnd: *mut c_void) -> i32;
}

struct WindowSearch<'a> {
    pids: &'a HashSet<u32>,
    found: Option<String>,
}

unsafe extern "system" fn window_search_cb(hwnd: *mut c_void, lparam: isize) -> i32 {
    let ctx = &mut *(lparam as *mut WindowSearch);
    let mut pid = 0u32;
    GetWindowThreadProcessId(hwnd, &mut pid);
    if ctx.pids.contains(&pid) && IsWindowVisible(hwnd) != 0 {
        let len = GetWindowTextLengthW(hwnd);
        if len > 0 {
            let mut buf = vec![0u16; (len + 1) as usize];
            let n = GetWindowTextW(hwnd, buf.as_mut_ptr(), len + 1);
            if n > 0 {
                let title = String::from_utf16_lossy(&buf[..n as usize]);
                if title.contains(" - ") {
                    ctx.found = Some(title);
                    return 0;
                }
            }
        }
    }
    1
}

fn netease_window_title() -> Option<(String, String)> {
    unsafe {
        let Ok(snapshot) = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) else { return None; };
        let mut entry: PROCESSENTRY32W = std::mem::zeroed();
        entry.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
        let mut pids = HashSet::new();
        if Process32FirstW(snapshot, &mut entry).is_ok() {
            loop {
                let end = entry.szExeFile.iter().position(|c| *c == 0).unwrap_or(entry.szExeFile.len());
                let name = String::from_utf16_lossy(&entry.szExeFile[..end]);
                if name.eq_ignore_ascii_case("cloudmusic.exe") {
                    pids.insert(entry.th32ProcessID);
                }
                if Process32NextW(snapshot, &mut entry).is_err() { break; }
            }
        }
        let _ = CloseHandle(snapshot);
        if pids.is_empty() { return None; }
        let mut search = WindowSearch { pids: &pids, found: None };
        EnumWindows(Some(window_search_cb), &mut search as *mut WindowSearch as isize);
        let title = search.found?;
        let parts: Vec<&str> = title.split(" - ").map(|s| s.trim()).filter(|s| !s.is_empty()).collect();
        if parts.len() < 2 { return None; }
        let artist = parts[parts.len() - 1].chars().take(31).collect::<String>();
        let song = parts[..parts.len() - 1].join(" - ").chars().take(47).collect::<String>();
        Some((song, artist))
    }
}

fn smtc_snapshot() -> Option<(String, String, bool, f64, f64)> {
    match smtc_snapshot_inner() {
        Ok(v) => Some(v),
        Err(e) => {
            if !SMTC_ERR_LOGGED.swap(true, Ordering::SeqCst) {
                log_line(&format!("rust-core: SMTC unavailable/error: {}", e));
            }
            None
        }
    }
}

fn smtc_snapshot_inner() -> windows::core::Result<(String, String, bool, f64, f64)> {
    use windows::Media::Control::{
        GlobalSystemMediaTransportControlsSessionManager,
        GlobalSystemMediaTransportControlsSessionPlaybackStatus,
    };
    let manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync()?.join()?;
    let session = manager.GetCurrentSession()?;
    let props = session.TryGetMediaPropertiesAsync()?.join()?;
    let title = props.Title()?.to_string_lossy();
    let artist = props.Artist()?.to_string_lossy();
    let info = session.GetPlaybackInfo()?;
    let playing = info.PlaybackStatus()?
        == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
    let timeline = session.GetTimelineProperties()?;
    let position = timeline.Position()?.Duration as f64 / 10_000_000.0;
    let duration = timeline.EndTime()?.Duration as f64 / 10_000_000.0;
    Ok((title, artist, playing, position.max(0.0), duration.max(0.0)))
}

fn url_encode(s: &str) -> String {
    let mut out = String::new();
    for b in s.as_bytes() {
        if b.is_ascii_alphanumeric() || matches!(*b, b'-' | b'_' | b'.' | b'~') {
            out.push(*b as char);
        } else {
            out.push_str(&format!("%{:02X}", b));
        }
    }
    out
}

fn parse_lrc(text: &str) -> Vec<(f64, String)> {
    let mut lines = Vec::new();
    for raw in text.lines() {
        let s = raw.trim();
        let Some(end) = s.strip_prefix('[').and_then(|x| x.find(']')) else { continue; };
        let stamp = &s[1..end + 1];
        let Some((mm, rest)) = stamp.split_once(':') else { continue; };
        let Ok(min) = mm.parse::<f64>() else { continue; };
        let Ok(sec) = rest.parse::<f64>() else { continue; };
        let lyric = s[end + 2..].trim();
        if lyric.is_empty() { continue; }
        let text: String = lyric.chars().take(44).collect();
        lines.push((min * 60.0 + sec, text));
    }
    lines.sort_by(|a, b| a.0.partial_cmp(&b.0).unwrap_or(std::cmp::Ordering::Equal));
    lines
}

fn fetch_lyrics(title: &str, artist: &str, duration: f64) -> Vec<(f64, String)> {
    let path = format!("/api/search?track_name={}&artist_name={}", url_encode(title), url_encode(artist));
    let Ok((200, body)) = winhttp_get_json("lrclib.net", &path, "") else { return Vec::new(); };
    let Ok(items) = serde_json::from_str::<Vec<Value>>(&body) else { return Vec::new(); };
    let mut best: Option<String> = None;
    for item in items {
        let Some(synced) = item.get("syncedLyrics").and_then(|v| v.as_str()) else { continue; };
        if synced.trim().is_empty() { continue; }
        if best.is_none() { best = Some(synced.to_string()); }
        let dur = item.get("duration").and_then(|v| v.as_f64()).unwrap_or(0.0);
        if duration > 0.0 && (dur - duration).abs() < 4.0 { best = Some(synced.to_string()); break; }
    }
    best.map(|s| parse_lrc(&s)).unwrap_or_default()
}

pub fn debug_lyrics(title: &str, artist: &str, duration: f64) -> Value {
    let lines = fetch_lyrics(title, artist, duration);
    let rows: Vec<Value> = lines.into_iter().map(|(t, text)| json!([t, text])).collect();
    Value::Array(rows)
}

struct SpectrumSampler {
    client: windows::Win32::Media::Audio::IAudioClient,
    capture: windows::Win32::Media::Audio::IAudioCaptureClient,
    rate: f32,
    channels: usize,
    bits: u16,
    samples: Vec<f32>,
    live: [f32; 24],
    spec: [u8; 24],
}

impl SpectrumSampler {
    unsafe fn new() -> windows::core::Result<Self> {
        use windows::Win32::Media::Audio::{
            IAudioCaptureClient, IAudioClient, IMMDeviceEnumerator, MMDeviceEnumerator,
            AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, eConsole, eRender,
        };
        use windows::Win32::System::Com::{
            CLSCTX_ALL, CoCreateInstance, CoTaskMemFree,
        };
        let enumerator: IMMDeviceEnumerator = CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL)?;
        let device = enumerator.GetDefaultAudioEndpoint(eRender, eConsole)?;
        let client: IAudioClient = device.Activate(CLSCTX_ALL, None)?;
        let fmt_ptr = client.GetMixFormat()?;
        if fmt_ptr.is_null() {
            return Err(windows::core::Error::from(windows::Win32::Foundation::E_FAIL));
        }
        let channels = ptr::addr_of!((*fmt_ptr).nChannels).read_unaligned() as usize;
        let rate = ptr::addr_of!((*fmt_ptr).nSamplesPerSec).read_unaligned();
        let bits = ptr::addr_of!((*fmt_ptr).wBitsPerSample).read_unaligned();
        let init = client.Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK,
            10_000_000,
            0,
            fmt_ptr,
            None,
        );
        CoTaskMemFree(Some(fmt_ptr as *const c_void));
        init?;
        let capture: IAudioCaptureClient = client.GetService()?;
        client.Start()?;
        Ok(Self {
            client,
            capture,
            rate: rate as f32,
            channels: channels.max(1),
            bits,
            samples: Vec::with_capacity(4096),
            live: [0.0; 24],
            spec: [0; 24],
        })
    }

    unsafe fn read_packets(&mut self, deadline: Instant) -> bool {
        let mut updated = false;
        while Instant::now() < deadline {
            let next = match self.capture.GetNextPacketSize() { Ok(v) => v, Err(_) => break };
            if next == 0 { break; }
            let mut data: *mut u8 = ptr::null_mut();
            let mut frames = 0u32;
            let mut flags = 0u32;
            if self.capture.GetBuffer(&mut data, &mut frames, &mut flags, None, None).is_err() { break; }
            if frames > 0 && !data.is_null() && (flags & 2) == 0 {
                if self.bits == 32 {
                    let p = data as *const f32;
                    for f in 0..frames as usize {
                        let mut s = 0.0f32;
                        for c in 0..self.channels {
                            s += *p.add(f * self.channels + c);
                        }
                        self.samples.push(s / self.channels as f32);
                    }
                } else if self.bits == 16 {
                    let p = data as *const i16;
                    for f in 0..frames as usize {
                        let mut s = 0.0f32;
                        for c in 0..self.channels {
                            s += *p.add(f * self.channels + c) as f32 / 32768.0;
                        }
                        self.samples.push(s / self.channels as f32);
                    }
                }
            }
            let _ = self.capture.ReleaseBuffer(frames);
            if self.samples.len() >= 1024 {
                let block: [f32; 1024] = self.samples[..1024].try_into().unwrap();
                self.samples.drain(..1024);
                self.process_block(&block);
                updated = true;
            }
        }
        updated
    }

    fn process_block(&mut self, block: &[f32; 1024]) {
        let n = 1024usize;
        let mut re = [0.0f64; 1024];
        let mut im = [0.0f64; 1024];
        for i in 0..n {
            let w = 0.5 - 0.5 * (2.0 * std::f64::consts::PI * i as f64 / (n as f64 - 1.0)).cos();
            re[i] = block[i] as f64 * w;
        }
        // Bit-reversal permutation.
        let mut j = 0usize;
        for i in 1..n {
            let mut bit = n >> 1;
            while j & bit != 0 { j ^= bit; bit >>= 1; }
            j ^= bit;
            if i < j { re.swap(i, j); im.swap(i, j); }
        }
        let mut len = 2usize;
        while len <= n {
            let ang = -2.0 * std::f64::consts::PI / len as f64;
            let wr = ang.cos();
            let wi = ang.sin();
            for i in (0..n).step_by(len) {
                let mut cr = 1.0f64;
                let mut ci = 0.0f64;
                for k in 0..len / 2 {
                    let ur = re[i + k];
                    let ui = im[i + k];
                    let vr = re[i + k + len / 2] * cr - im[i + k + len / 2] * ci;
                    let vi = re[i + k + len / 2] * ci + im[i + k + len / 2] * cr;
                    re[i + k] = ur + vr;
                    im[i + k] = ui + vi;
                    re[i + k + len / 2] = ur - vr;
                    im[i + k + len / 2] = ui - vi;
                    let ncr = cr * wr - ci * wi;
                    ci = cr * wi + ci * wr;
                    cr = ncr;
                }
            }
            len <<= 1;
        }
        let mut mag = [0.0f64; 513];
        for k in 0..=512 {
            mag[k] = (re[k] * re[k] + im[k] * im[k]).sqrt();
        }
        let ratio = 12000.0f64 / 55.0f64;
        for band in 0..24 {
            let lo = 55.0 * ratio.powf(band as f64 / 24.0);
            let hi = 55.0 * ratio.powf((band + 1) as f64 / 24.0);
            let mut sum = 0.0f64;
            let mut count = 0usize;
            for k in 0..=512 {
                let f = k as f64 * self.rate as f64 / n as f64;
                if f >= lo && f < hi {
                    sum += mag[k] * mag[k];
                    count += 1;
                }
            }
            let val = if count > 0 { (sum / count as f64).sqrt() } else { 0.0 };
            let db = 20.0 * (val + 1e-6).log10();
            let norm = ((db + 20.0) / 55.0).clamp(0.0, 1.0) as f32;
            self.live[band] = norm.max(self.live[band] * 0.72);
            self.spec[band] = (self.live[band] * 100.0) as u8;
        }
    }
}

fn spectrum_loop(core: Arc<RustCore>) {
    use windows::Win32::System::Com::{CoInitializeEx, COINIT_MULTITHREADED};
    unsafe { let _ = CoInitializeEx(None, COINIT_MULTITHREADED); }
    let mut sampler: Option<SpectrumSampler> = None;
    let mut last_error = String::new();
    loop {
        thread::sleep(Duration::from_millis(100));
        if core.want_quit.load(Ordering::SeqCst) { return; }
        let page = core.page.load(Ordering::SeqCst);
        if page != 10 {
            sampler = None;
            continue;
        }
        if sampler.is_none() {
            match unsafe { SpectrumSampler::new() } {
                Ok(mut s) => {
                    log_line(&format!("rust-core: WASAPI loopback started rate={} channels={} bits={}", s.rate, s.channels, s.bits));
                    unsafe { s.read_packets(Instant::now() + Duration::from_millis(5)); }
                    sampler = Some(s);
                }
                Err(e) => {
                    let msg = format!("WASAPI loopback init failed: {}", e);
                    if msg != last_error { log_line(&msg); last_error = msg; }
                    thread::sleep(Duration::from_millis(900));
                    continue;
                }
            }
        }
        if let Some(s) = sampler.as_mut() {
            let updated = unsafe { s.read_packets(Instant::now() + Duration::from_millis(100)) };
            if updated {
                if let Ok(mut m) = core.music.lock() { m.spec = s.spec; }
            }
        }
    }
}

fn media_poll_loop(core: Arc<RustCore>) {
    use windows::Win32::System::Com::{CoInitializeEx, COINIT_MULTITHREADED};
    unsafe {
        let _ = CoInitializeEx(None, COINIT_MULTITHREADED);
    }
    let mut key = String::new();
    let mut lyrics: Vec<(f64, String)> = Vec::new();
    let mut fallback_key = String::new();
    let mut fallback_pos = 0.0f64;
    let mut fallback_tick = Instant::now();
    loop {
        thread::sleep(Duration::from_millis(500));
        if core.want_quit.load(Ordering::SeqCst) { return; }
        let page = core.page.load(Ordering::SeqCst);
        if page != 9 && page != 10 { continue; }
        // NetEase Store build often does not expose an SMTC session. Fall back to
        // its main-window title (same format as the old Python helper).
        let mut media = smtc_snapshot();
        if media.is_none() {
            if let Some((title, artist)) = netease_window_title() {
                let now = Instant::now();
                let k = format!("{}|{}", title, artist);
                if k != fallback_key {
                    fallback_key = k;
                    fallback_pos = 0.0;
                } else {
                    fallback_pos += now.duration_since(fallback_tick).as_secs_f64().min(1.0);
                }
                fallback_tick = now;
                media = Some((title, artist, true, fallback_pos, 0.0));
            } else {
                fallback_key.clear();
            }
        }
        let Some((title, artist, playing, position, duration)) = media else { continue; };
        let title: String = title.chars().take(47).collect();
        let artist: String = artist.chars().take(31).collect();
        let new_key = format!("{}|{}", title, artist);
        if !title.is_empty() && new_key != key {
            key = new_key;
            let t2 = title.clone();
            let a2 = artist.clone();
            lyrics = fetch_lyrics(&t2, &a2, duration);
        }
        let mut lyric = String::new();
        let mut next = String::new();
        if !lyrics.is_empty() && !title.is_empty() {
            let mut idx = 0usize;
            for (i, (t, _)) in lyrics.iter().enumerate() {
                if *t <= position { idx = i; } else { break; }
            }
            lyric = lyrics[idx].1.clone();
            if idx + 1 < lyrics.len() { next = lyrics[idx + 1].1.clone(); }
        }
        if let Ok(mut m) = core.music.lock() {
            m.title = title;
            m.artist = artist;
            m.playing = playing;
            m.position = position;
            m.duration = duration;
            m.lyric = lyric;
            m.next = next;
            m.progress = if duration > 0.0 { ((position * 100.0 / duration).round() as u32).min(100) } else { 0 };
        }
    }
}

fn music_send_loop(core: Arc<RustCore>) {
    loop {
        thread::sleep(Duration::from_millis(200));
        if core.want_quit.load(Ordering::SeqCst) { return; }
        if !core.connected.load(Ordering::SeqCst) || core.flash_busy.load(Ordering::SeqCst) { continue; }
        let page = core.page.load(Ordering::SeqCst);
        if page != 9 && page != 10 { continue; }
        let Ok(m) = core.music.lock() else { continue; };
        if m.title.is_empty() && !m.playing { continue; }
        let spec: Vec<String> = m.spec.iter().map(|v| v.to_string()).collect();
        let payload = json!({
            "t":"music","title":m.title,"artist":m.artist,"lyric":m.lyric,"next":m.next,
            "progress":m.progress,"playing":m.playing,"spec":spec.join(",")
        });
        drop(m);
        core.write_json(&payload);
    }
}

fn cdc_send(port: &mut Box<dyn serialport::SerialPort>, value: &Value) -> bool {
    let line = format!("{}\n", value);
    port.write_all(line.as_bytes()).is_ok() && port.flush().is_ok()
}

fn cdc_wait_ack(port: &mut Box<dyn serialport::SerialPort>, kind: &str, off: i64, timeout: Duration) -> bool {
    let deadline = Instant::now() + timeout;
    let mut buf: Vec<u8> = Vec::new();
    let mut tmp = [0u8; 512];
    while Instant::now() < deadline {
        match port.read(&mut tmp) {
            Ok(n) if n > 0 => {
                buf.extend_from_slice(&tmp[..n]);
                while let Some(pos) = buf.iter().position(|b| *b == b'\n') {
                    let line: Vec<u8> = buf.drain(..=pos).collect();
                    if let Ok(o) = serde_json::from_slice::<Value>(&line[..pos]) {
                        if o.get("t").and_then(|v| v.as_str()) == Some("ota_ack")
                            && o.get("kind").and_then(|v| v.as_str()) == Some(kind)
                            && (off == -1 || o.get("off").and_then(|v| v.as_i64()) == Some(off))
                        {
                            return o.get("ok").and_then(|v| v.as_bool()).unwrap_or(false);
                        }
                    }
                }
            }
            _ => {}
        }
    }
    false
}

impl RustCore {
    pub fn start_flash(self: &Arc<Self>, path: String) -> bool {
        if self.flash_busy.swap(true, Ordering::SeqCst) {
            self.emit_backend(json!({"ev":"flash_result","ok":false,"error":"正在烧录中，请稍候"}));
            return true;
        }
        let core = self.clone();
        thread::spawn(move || {
            let res = core.flash_task(&path);
            core.flash_busy.store(false, Ordering::SeqCst);
            match res {
                Ok(message) => core.emit_backend(json!({"ev":"flash_result","ok":true,"message":message})),
                Err(err) => core.emit_backend(json!({"ev":"flash_result","ok":false,"error":err})),
            }
        });
        true
    }

    fn flash_task(&self, path: &str) -> Result<String, String> {
        let progress = |phase: &str, percent: u32, message: &str| {
            self.emit_backend(json!({"ev":"flash_progress","phase":phase,"percent":percent,"message":message}));
        };
        let data = std::fs::read(path).map_err(|_| "找不到选择的固件文件".to_string())?;
        if data.len() < 1024 || data.len() > 0x600000 {
            return Err("固件文件大小不正确".into());
        }
        if !self.connected.load(Ordering::SeqCst) {
            return Err("HUB 尚未连接".into());
        }
        progress("prepare", 0, "正在让 HUB 进入升级模式…");
        if !self.write_json(&json!({"t":"ctl","id":"ota-mode","act":"ota_mode"})) {
            return Err("无法通知 HUB 进入升级模式".into());
        }
        thread::sleep(Duration::from_millis(900));
        self.set_connected(&self.app_handle, false);
        *self.dev.lock().unwrap() = None;
        let mut port_name: Option<String> = None;
        let deadline = Instant::now() + Duration::from_secs(20);
        while Instant::now() < deadline {
            port_name = find_cdc_port();
            if port_name.is_some() { break; }
            thread::sleep(Duration::from_millis(250));
        }
        let Some(port_name) = port_name else {
            return Err("升级模式未就绪，设备会自动回到正常模式".into());
        };
        let mut ser: Option<Box<dyn serialport::SerialPort>> = None;
        let open_deadline = Instant::now() + Duration::from_secs(12);
        while Instant::now() < open_deadline {
            let candidate = find_cdc_port().unwrap_or_else(|| port_name.clone());
            if let Ok(mut p) = serialport::new(&candidate, 115200).timeout(Duration::from_millis(50)).open() {
                let _ = p.write_data_terminal_ready(true);
                let _ = p.write_request_to_send(true);
                let _ = p.clear(serialport::ClearBuffer::Input);
                ser = Some(p);
                break;
            }
            thread::sleep(Duration::from_millis(250));
        }
        let Some(port) = ser.as_mut() else {
            return Err("无法打开 CDC 升级端口，设备会自动回到正常模式".into());
        };
        let total = data.len();
        progress("prepare", 1, "正在通过 CDC 安全上传固件…");
        if !cdc_send(port, &json!({"t":"ota_begin","total":total})) || !cdc_wait_ack(port, "begin", -1, Duration::from_secs(8)) {
            return Err("HUB 没有接受升级包（安全升级未开始）".into());
        }
        let chunk = 1024usize;
        let mut off = 0usize;
        let mut last_pct = 0i32;
        while off < total {
            let end = (off + chunk).min(total);
            let data_b64 = base64::engine::general_purpose::STANDARD.encode(&data[off..end]);
            let mut ok = false;
            for _attempt in 0..3 {
                if cdc_send(port, &json!({"t":"ota_chunk","off":off,"data":data_b64}))
                    && cdc_wait_ack(port, "chunk", off as i64, Duration::from_secs(4))
                {
                    ok = true;
                    break;
                }
            }
            if !ok {
                return Err("固件上传中断，旧固件仍可正常使用".into());
            }
            let pct = (95 * end / total) as i32;
            if pct != last_pct {
                last_pct = pct;
                progress("uploading", pct as u32, "正在通过 CDC 安全上传固件…");
            }
            off = end;
        }
        progress("verifying", 96, "正在校验镜像并切换启动分区…");
        if !cdc_send(port, &json!({"t":"ota_end"})) || !cdc_wait_ack(port, "end", -1, Duration::from_secs(25)) {
            return Err("镜像校验失败，已保留旧固件".into());
        }
        progress("rebooting", 98, "镜像校验通过，HUB 正在重启并自检…");
        drop(ser);
        thread::sleep(Duration::from_millis(1200));
        let back_deadline = Instant::now() + Duration::from_secs(20);
        let mut back = false;
        while Instant::now() < back_deadline {
            if hub_present() { back = true; break; }
            thread::sleep(Duration::from_millis(250));
        }
        if back {
            progress("done", 100, "升级完成，HUB 已恢复 HID 模式");
        }
        Ok("升级成功，设备已重启；新固件启动自检失败会自动回退旧版".into())
    }
}

pub fn start(app: AppHandle, initial: Arc<Mutex<InitialStatus>>) -> Arc<RustCore> {
    let saved_key = read_saved_deepseek_key();
    let initial_ds = if saved_key.is_empty() {
        json!({"configured":false,"ok":false,"balance":0.0,"currency":"CNY","error":""})
    } else {
        json!({"configured":true,"ok":false,"balance":0.0,"currency":"CNY","error":""})
    };
    let core = Arc::new(RustCore {
        app_handle: app.clone(),
        dev: Mutex::new(None),
        initial: initial.clone(),
        connected: AtomicBool::new(false),
        page: AtomicI32::new(-1),
        seq: AtomicU64::new(0),
        last_rx: Mutex::new(Instant::now()),
        rx: Mutex::new(Vec::new()),
        deepseek_key: Mutex::new(saved_key),
        deepseek_state: Mutex::new(initial_ds),
        deepseek_last: Mutex::new(None),
        last_metrics: Mutex::new(json!({})),
        hub_state: Mutex::new(Value::Null),
        wall_ack: Mutex::new(None),
        wall_cv: Condvar::new(),
        flash_busy: AtomicBool::new(false),
        music: Mutex::new(MusicState::default()),
        want_quit: AtomicBool::new(false),
    });

    // HID reader / reconnection loop.
    {
        let core = core.clone();
        let app = app.clone();
        thread::spawn(move || loop {
            if core.want_quit.load(Ordering::SeqCst) { return; }
            if !core.connected.load(Ordering::SeqCst) {
                match open_hub() {
                    Some(dev) => {
                        *core.dev.lock().unwrap() = Some(dev);
                        core.write_json(&json!({"t":"ping","id":"rust-probe"}));
                    }
                    None => { thread::sleep(Duration::from_millis(500)); continue; }
                }
            }
            let mut buf = [0u8; 64];
            let res = {
                let mut guard = core.dev.lock().unwrap();
                match guard.as_mut() {
                    Some(d) => d.read_timeout(&mut buf, 5),
                    None => Err(hidapi::HidError::HidApiError { message: "no device".into() }),
                }
            };
            match res {
                Ok(n) if n >= 2 => {
                    let len = buf[0] as usize | ((buf[1] as usize) << 8);
                    if len > 0 && len <= 62 && 2 + len <= n {
                        // Multiple 62-byte HID reports form one NDJSON line and a
                        // UTF-8 code point can be split across reports: accumulate
                        // raw bytes and split only on complete newline-delimited lines.
                        let lines = {
                            let mut rx = core.rx.lock().unwrap();
                            rx.extend_from_slice(&buf[2..2 + len]);
                            drain_lines(&mut rx)
                        };
                        for text in lines {
                            let text = text.trim();
                            if !text.starts_with('{') { continue; }
                            match serde_json::from_str::<Value>(text) {
                                Ok(line) => {
                                    if line.get("t").and_then(|v| v.as_str()) == Some("pong")
                                        || core.connected.load(Ordering::SeqCst)
                                    {
                                        core.handle_device_line(&app, text);
                                    }
                                }
                                Err(_) => {
                                    if core.connected.load(Ordering::SeqCst) {
                                        log_line(&format!("rust-core: invalid JSON {}", text.chars().take(120).collect::<String>()));
                                    }
                                }
                            }
                        }
                    }
                }
                Err(_) => {
                    if core.connected.load(Ordering::SeqCst) {
                        core.set_connected(&app, false);
                    }
                    *core.dev.lock().unwrap() = None;
                    thread::sleep(Duration::from_millis(500));
                }
                _ => {}
            }
        });
    }

    // Metrics loop (CPU/RAM + PDH GPU; NVML only while performance page active).
    {
        let core = core.clone();
        thread::spawn(move || {
            let mut prev_cpu = system_times();
            let mut gpu = unsafe { GpuSampler::new() };
            let mut net = NetSampler::new();
            let cpu_model = registry_cpu_model();
            loop {
                thread::sleep(Duration::from_millis(1000));
                if core.want_quit.load(Ordering::SeqCst) { return; }
                if !core.connected.load(Ordering::SeqCst) || core.flash_busy.load(Ordering::SeqCst) { continue; }
                let now_cpu = system_times();
                let d_idle = now_cpu.0.saturating_sub(prev_cpu.0);
                let d_total = (now_cpu.1 + now_cpu.2).saturating_sub(prev_cpu.1 + prev_cpu.2);
                let cpu_usage = if d_total > 0 { (d_total - d_idle) as f64 * 100.0 / d_total as f64 } else { 0.0 };
                prev_cpu = now_cpu;
                let mut mem = MemoryStatusEx {
                    length: std::mem::size_of::<MemoryStatusEx>() as u32,
                    memory_load: 0, total_phys: 0, avail_phys: 0, total_page: 0,
                    avail_page: 0, total_virtual: 0, avail_virtual: 0, avail_extended: 0,
                };
                unsafe { GlobalMemoryStatusEx(&mut mem); }
                let total_gb = mem.total_phys as f64 / 1073741824.0;
                let used_gb = (mem.total_phys - mem.avail_phys) as f64 / 1073741824.0;
                let want_temp = core.page.load(Ordering::SeqCst) == 3;
                let gpu_val = unsafe { gpu.snapshot(want_temp) };
                if !want_temp { gpu.nvml = None; }
                let (net_up, net_down) = net.sample();
                let ds = core.deepseek_state.lock().map(|v| v.clone()).unwrap_or_else(|_| json!({}));
                let seq = core.seq.fetch_add(1, Ordering::SeqCst) + 1;
                let msg = json!({
                    "t":"metrics","seq":seq,"ts":now_ms()/1000,
                    "cpu":{"model":cpu_model.clone(),"usage":(cpu_usage*10.0).round()/10.0},
                    "gpu":gpu_val,
                    "ram":{"total":(total_gb*10.0).round()/10.0,"used":(used_gb*10.0).round()/10.0,"percent":mem.memory_load},
                    "net":{"up":net_up,"down":net_down},
                    "deepseek":ds
                });
                if let Ok(mut last) = core.last_metrics.lock() { *last = msg.clone(); }
                core.write_json(&msg);
            }
        });
    }

    // DeepSeek balance: WinHTTP directly, no Python/urllib. Only fetches when a key is configured.
    {
        let core = core.clone();
        thread::spawn(move || loop {
            if core.want_quit.load(Ordering::SeqCst) { return; }
            let key = core.deepseek_key.lock().map(|v| v.clone()).unwrap_or_default();
            if key.is_empty() {
                if let Ok(mut s) = core.deepseek_state.lock() {
                    *s = json!({"configured":false,"ok":false,"balance":0.0,"currency":"CNY","error":""});
                }
                thread::sleep(Duration::from_millis(700));
                continue;
            }
            let due = core.deepseek_last.lock().map(|v| v.map(|t| t.elapsed() >= Duration::from_secs(60)).unwrap_or(true)).unwrap_or(false);
            if !due {
                thread::sleep(Duration::from_millis(500));
                continue;
            }
            *core.deepseek_last.lock().unwrap() = Some(Instant::now());
            let state = fetch_deepseek(&key);
            log_line(&format!("rust-core: deepseek state={}", state));
            if let Ok(mut s) = core.deepseek_state.lock() { *s = state; }
            thread::sleep(Duration::from_millis(500));
        });
    }
    {
        let core = core.clone();
        thread::spawn(move || media_poll_loop(core));
    }
    {
        let core = core.clone();
        thread::spawn(move || music_send_loop(core));
    }
    {
        let core = core.clone();
        thread::spawn(move || spectrum_loop(core));
    }
    core
}

fn system_times() -> (u64, u64, u64) {
    let mut idle = FileTime { low: 0, high: 0 };
    let mut kernel = FileTime { low: 0, high: 0 };
    let mut user = FileTime { low: 0, high: 0 };
    unsafe { GetSystemTimes(&mut idle, &mut kernel, &mut user); }
    (ft_value(idle), ft_value(kernel), ft_value(user))
}

// ---------------------------------------------------------------------------
// 上位机更新检查（GitHub Releases / 可选 desktop/release/manifest.json）
const UPDATE_REPO: &str = "ztstc/USB3Hub-6P";

fn update_version_parts(value: &str) -> Vec<u64> {
    let mut parts = Vec::new();
    let mut digits = String::new();
    for ch in value.chars() {
        if ch.is_ascii_digit() {
            digits.push(ch);
        } else if !digits.is_empty() {
            parts.push(digits.parse().unwrap_or(0));
            digits.clear();
        }
    }
    if !digits.is_empty() {
        parts.push(digits.parse().unwrap_or(0));
    }
    parts
}

fn update_version_cmp(a: &str, b: &str) -> i32 {
    let pa = update_version_parts(a);
    let pb = update_version_parts(b);
    let n = pa.len().max(pb.len());
    for i in 0..n {
        let x = pa.get(i).copied().unwrap_or(0);
        let y = pb.get(i).copied().unwrap_or(0);
        if x != y {
            return if x > y { 1 } else { -1 };
        }
    }
    0
}

fn update_release_result(body: &str, current: &str) -> Value {
    let Ok(v) = serde_json::from_str::<Value>(body) else {
        return json!({"ok":false,"current":current,"repo":UPDATE_REPO,"error":"GitHub Release 响应解析失败"});
    };
    let tag = v.get("tag_name").and_then(|x| x.as_str()).unwrap_or("").trim().to_string();
    let latest = tag.trim_start_matches(|c| c == 'v' || c == 'V').to_string();
    if latest.is_empty() {
        return json!({"ok":false,"current":current,"repo":UPDATE_REPO,"error":"Release 缺少版本号"});
    }
    let assets = v.get("assets").and_then(|x| x.as_array()).cloned().unwrap_or_default();
    let lower = |a: &Value| a.get("name").and_then(|x| x.as_str()).unwrap_or("").to_lowercase();
    let exe = assets.iter().find(|a| {
        let n = lower(a);
        n.ends_with(".exe") && (n.contains("usbhub") || n.contains("desktop"))
    }).or_else(|| assets.iter().find(|a| lower(a).ends_with(".exe")));
    let asset_url = exe.and_then(|a| a.get("browser_download_url")).and_then(|x| x.as_str()).unwrap_or("");
    let asset_name = exe.and_then(|a| a.get("name")).and_then(|x| x.as_str()).unwrap_or("");
    let html_url = v.get("html_url").and_then(|x| x.as_str()).unwrap_or("");
    let notes = v.get("body").and_then(|x| x.as_str()).unwrap_or("");
    let available = update_version_cmp(&latest, current) > 0;
    json!({
        "ok": true, "available": available, "current": current, "latest": latest,
        "repo": UPDATE_REPO, "source": "release", "tag": tag,
        "name": v.get("name").and_then(|x| x.as_str()).unwrap_or(""),
        "notes": notes.chars().take(4000).collect::<String>(),
        "html_url": html_url,
        "download_url": if asset_url.is_empty() { html_url } else { asset_url },
        "asset_name": asset_name,
        "published_at": v.get("published_at").and_then(|x| x.as_str()).unwrap_or(""),
    })
}

fn update_manifest_result(body: &str, current: &str) -> Value {
    let Ok(v) = serde_json::from_str::<Value>(body) else {
        return json!({"ok":false,"current":current,"repo":UPDATE_REPO,"error":"更新清单解析失败"});
    };
    let latest_raw = v.get("version").and_then(|x| x.as_str()).unwrap_or("").trim();
    let latest = latest_raw.trim_start_matches(|c| c == 'v' || c == 'V').to_string();
    if latest.is_empty() {
        return json!({"ok":false,"current":current,"repo":UPDATE_REPO,"error":"更新清单缺少 version"});
    }
    let url = v.get("url").and_then(|x| x.as_str()).unwrap_or("");
    let available = update_version_cmp(&latest, current) > 0;
    json!({
        "ok": true, "available": available, "current": current, "latest": latest,
        "repo": UPDATE_REPO, "source": "manifest", "tag": latest_raw,
        "name": v.get("name").and_then(|x| x.as_str()).unwrap_or(""),
        "notes": v.get("notes").and_then(|x| x.as_str()).unwrap_or("").chars().take(4000).collect::<String>(),
        "html_url": url, "download_url": url, "asset_name": v.get("file").and_then(|x| x.as_str()).unwrap_or(""),
        "published_at": v.get("published_at").and_then(|x| x.as_str()).unwrap_or(""),
    })
}

fn check_update_manifest(current: &str) -> Option<Value> {
    // 兼容 OTA 仓库风格：没有 GitHub Release 时，用仓库里的
    // desktop/release/manifest.json：{"version":"2.0.2","url":"https://github.com/...exe","notes":"..."}
    match winhttp_get_json("raw.githubusercontent.com", &format!("/{}/main/desktop/release/manifest.json", UPDATE_REPO), "") {
        Ok((200, body)) => Some(update_manifest_result(&body, current)),
        Ok((404, _)) | Ok((0, _)) | Err(_) => None,
        Ok((status, _)) => Some(json!({"ok":false,"current":current,"repo":UPDATE_REPO,"error":format!("更新清单 HTTP {}", status)})),
    }
}

pub fn check_app_update() -> Value {
    let current = env!("CARGO_PKG_VERSION");
    match winhttp_get_json("api.github.com", &format!("/repos/{}/releases/latest", UPDATE_REPO), "") {
        Ok((200, body)) => update_release_result(&body, current),
        Ok((404, _)) => match check_update_manifest(current) {
            Some(v) => v,
            None => json!({
                "ok": true, "available": false, "current": current, "latest": "",
                "repo": UPDATE_REPO, "source": "none", "no_release": true,
                "error": "",
                "message": "GitHub 仓库暂无可检查的上位机 Release 或 desktop/release/manifest.json"
            }),
        },
        // 有些网络屏蔽 api.github.com 或触发限流；此时改走 raw manifest，仍能检查更新。
        Err(e) => match check_update_manifest(current) {
            Some(v) => v,
            None => json!({"ok":false,"current":current,"repo":UPDATE_REPO,"error":format!("网络错误: {}", e)}),
        },
        Ok((status, body)) => {
            if matches!(status, 0 | 403 | 429) {
                if let Some(v) = check_update_manifest(current) { return v; }
            }
            let detail = serde_json::from_str::<Value>(&body).ok()
                .and_then(|v| v.get("message").and_then(|x| x.as_str()).map(|s| s.to_string()))
                .unwrap_or_default();
            json!({"ok":false,"current":current,"repo":UPDATE_REPO,"error":format!("GitHub API HTTP {}{}", status, if detail.is_empty() { String::new() } else { format!(": {}", detail.chars().take(100).collect::<String>()) })})
        }
    }
}

pub fn open_external_url(url: &str) -> bool {
    let allowed = url.starts_with("https://github.com/ztstc/USB3Hub-6P/")
        || url.starts_with("https://raw.githubusercontent.com/ztstc/USB3Hub-6P/");
    if !allowed || url.chars().any(|c| c.is_control() || c == '"' || c == '\'') {
        return false;
    }
    std::process::Command::new("rundll32.exe")
        .args(["url.dll,FileProtocolHandler", url])
        .spawn()
        .is_ok()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hid_reports_round_trip_and_split_utf8() {
        let text = "{\"t\":\"state\",\"wifi\":\"已连接 · 信号好\",\"v\":[5.60,5.61]}\n{\"t\":\"hello_ack\",\"fw\":\"0.9.5\"}\n";
        let reports = build_reports(text);
        assert!(reports.len() >= 2);
        let mut rx = Vec::new();
        for rep in reports {
            let len = rep[1] as usize | ((rep[2] as usize) << 8);
            assert!(len <= 62);
            rx.extend_from_slice(&rep[3..3 + len]);
        }
        let lines = drain_lines(&mut rx);
        assert_eq!(lines.len(), 2);
        assert!(lines[0].contains("已连接 · 信号好"));
        assert!(lines[1].contains("0.9.5"));
        assert!(rx.is_empty());
    }

    #[test]
    fn drain_lines_keeps_partial_tail() {
        let mut rx = b"{\"a\":1}\n{\"b\":".to_vec();
        let lines = drain_lines(&mut rx);
        assert_eq!(lines, vec!["{\"a\":1}"]);
        assert_eq!(rx, b"{\"b\":");
    }

    #[test]
    fn mib_if_row2_layout_matches_windows_sdk() {
        assert_eq!(std::mem::size_of::<MibIfRow2>(), 1352);
        assert_eq!(std::mem::offset_of!(MibIfRow2, in_octets), 1208);
        assert_eq!(std::mem::offset_of!(MibIfRow2, out_octets), 1280);
    }

    #[test]
    fn lrc_timestamps_are_parsed_and_sorted() {
        let lines = parse_lrc("[00:03.50] second\n[00:01.25] 第一句\n[00:05.00]third");
        assert_eq!(lines.len(), 3);
        assert!((lines[0].0 - 1.25).abs() < 0.001);
        assert_eq!(lines[0].1, "第一句");
        assert!((lines[1].0 - 3.5).abs() < 0.001);
        assert!((lines[2].0 - 5.0).abs() < 0.001);
    }

    #[test]
    fn lyric_query_url_encoding() {
        assert_eq!(url_encode("a b&c"), "a%20b%26c");
        assert_eq!(url_encode("周杰伦"), "%E5%91%A8%E6%9D%B0%E4%BC%A6");
    }

    #[test]
    fn update_version_comparison_handles_v_prefix_and_lengths() {
        assert_eq!(update_version_cmp("v2.0.1", "2.0.0"), 1);
        assert_eq!(update_version_cmp("2.0.0", "v2.0.0"), 0);
        assert_eq!(update_version_cmp("2.0", "2.0.0"), 0);
        assert_eq!(update_version_cmp("1.9.9", "2.0.0"), -1);
        assert_eq!(update_version_cmp("2.0.10", "2.0.9"), 1);
    }

    #[test]
    fn update_repo_points_to_public_usb3hub_repo() {
        assert_eq!(UPDATE_REPO, "ztstc/USB3Hub-6P");
        let v = update_manifest_result(r#"{"version":"2.0.2","url":"https://github.com/ztstc/USB3Hub-6P/releases/download/v2.0.2/USBHub-Desktop-2.0.2.exe"}"#, "2.0.2");
        assert_eq!(v["repo"], "ztstc/USB3Hub-6P");
        assert_eq!(v["available"], false);
    }

    #[test]
    fn update_release_prefers_desktop_exe_asset() {
        let body = r#"{"tag_name":"v2.0.1","name":"USBHub Desktop 2.0.1","html_url":"https://github.com/ztstc/USB3Hub-6P/releases/tag/v2.0.1","body":"修复离线卡顿","assets":[{"name":"firmware.bin","browser_download_url":"https://example.invalid/firmware.bin"},{"name":"USBHub-Desktop-2.0.1.exe","browser_download_url":"https://github.com/ztstc/USB3Hub-6P/releases/download/v2.0.1/USBHub-Desktop-2.0.1.exe"}]}"#;
        let v = update_release_result(body, "2.0.0");
        assert_eq!(v["ok"], true);
        assert_eq!(v["available"], true);
        assert_eq!(v["latest"], "2.0.1");
        assert_eq!(v["asset_name"], "USBHub-Desktop-2.0.1.exe");
        assert!(v["download_url"].as_str().unwrap().contains("/download/v2.0.1/"));
        assert_eq!(v["notes"], "修复离线卡顿");
    }

    #[test]
    fn update_manifest_marks_current_as_latest() {
        let body = r#"{"version":"2.0.0","url":"https://github.com/ztstc/USB3Hub-6P/releases/download/v2.0.0/USBHub-Desktop-2.0.0.exe","notes":"当前"}"#;
        let v = update_manifest_result(body, "2.0.0");
        assert_eq!(v["ok"], true);
        assert_eq!(v["available"], false);
        assert_eq!(v["source"], "manifest");
    }
}
