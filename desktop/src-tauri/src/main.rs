#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod core_backend;

use serde::Serialize;
use serde_json::{json, Value};
use std::collections::{HashMap, HashSet};
use std::fs::{File, OpenOptions};
use std::io::{BufRead, BufReader, Write};
use std::path::PathBuf;
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};
use tauri::menu::{Menu, MenuItem};
use tauri::tray::{MouseButton, MouseButtonState, TrayIconBuilder, TrayIconEvent};
use tauri::{AppHandle, Emitter, Manager, RunEvent, State, WebviewUrl, WebviewWindowBuilder};
use winreg::enums::HKEY_CURRENT_USER;
use winreg::RegKey;
use windows::Win32::Foundation::CloseHandle;
use windows::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W, TH32CS_SNAPPROCESS,
};

static QUITTING: AtomicBool = AtomicBool::new(false);

fn log_line(msg: &str) {
    if let Ok(appdata) = std::env::var("APPDATA") {
        let dir = PathBuf::from(&appdata).join("usbhub-desktop");
        let _ = std::fs::create_dir_all(&dir);
        if let Ok(mut f) = OpenOptions::new().create(true).append(true).open(dir.join("tauri-prototype.log")) {
            let _ = writeln!(f, "{}", msg);
        }
    }
}

#[derive(Clone, Serialize)]
pub(crate) struct InitialStatus {
    pub(crate) event: Option<Value>,
    pub(crate) hello: Option<Value>,
    pub(crate) connected: bool,
    pub(crate) port: String,
}

impl Default for InitialStatus {
    fn default() -> Self {
        Self { event: None, hello: None, connected: false, port: String::new() }
    }
}

struct BackendState {
    stdin: Mutex<Option<ChildStdin>>,
    child: Mutex<Option<Child>>,
    initial: Arc<Mutex<InitialStatus>>,
    core: Option<Arc<core_backend::RustCore>>,
}

const AUTOSTART_VALUE: &str = "USBHubDesktopTauriPrototype";

#[derive(Default)]
struct RecordingFile {
    file: Option<File>,
    path: String,
    count: u64,
}

#[derive(Default)]
struct RecordingState {
    inner: Mutex<RecordingFile>,
}

fn documents_dir() -> PathBuf {
    PathBuf::from(std::env::var("USERPROFILE").unwrap_or_default()).join("Documents")
}

fn csv_value(v: Option<&Value>) -> String {
    match v {
        Some(Value::String(s)) => {
            if s.contains(',') || s.contains('"') || s.contains('\n') || s.contains('\r') {
                format!("\"{}\"", s.replace('"', "\"\""))
            } else {
                s.clone()
            }
        }
        Some(Value::Number(n)) => n.to_string(),
        Some(Value::Bool(b)) => if *b { "1".into() } else { "0".into() },
        _ => String::new(),
    }
}

fn recording_row(st: &Value) -> String {
    let mut cols = vec![
        chrono::Utc::now().to_rfc3339_opts(chrono::SecondsFormat::Millis, true),
        csv_value(st.get("uptime")),
        if st.get("up").and_then(|v| v.as_bool()).unwrap_or(false) { "1".into() } else { "0".into() },
        csv_value(st.get("anom")),
        csv_value(st.get("w")),
    ];
    for k in ["pw", "v", "i", "rx", "tx"] {
        let arr = st.get(k).and_then(|v| v.as_array());
        for j in 0..6 {
            cols.push(csv_value(arr.and_then(|a| a.get(j))));
        }
    }
    cols.join(",")
}

fn recording_header() -> String {
    let mut h: Vec<String> = vec!["time".into(), "device_uptime_s".into(), "usb3_up".into(), "anom".into(), "total_w".into()];
    for k in ["pw", "v", "i", "rx", "tx"] {
        for j in 1..=6 {
            h.push(format!("{}_{}", k, j));
        }
    }
    h.join(",")
}

#[tauri::command]
fn recording_start(state: State<'_, RecordingState>, explicit_path: Option<String>) -> String {
    let mut guard = state.inner.lock().unwrap();
    guard.file = None;
    let path = match explicit_path {
        Some(p) if !p.trim().is_empty() => PathBuf::from(p),
        _ => documents_dir().join(format!("USBHub-{}.csv", chrono::Local::now().format("%Y%m%d-%H%M%S"))),
    };
    if let Some(dir) = path.parent() { let _ = std::fs::create_dir_all(dir); }
    match File::create(&path) {
        Ok(mut f) => {
            let _ = writeln!(f, "{}", recording_header());
            guard.file = Some(f);
            guard.path = path.to_string_lossy().into_owned();
            guard.count = 0;
            guard.path.clone()
        }
        Err(_) => String::new(),
    }
}

#[tauri::command]
fn recording_sample(state: State<'_, RecordingState>, st: Value) -> u64 {
    let mut guard = state.inner.lock().unwrap();
    if let Some(f) = guard.file.as_mut() {
        if writeln!(f, "{}", recording_row(&st)).is_err() { return guard.count; }
        guard.count += 1;
    }
    guard.count
}

#[tauri::command]
fn recording_stop(state: State<'_, RecordingState>) -> String {
    let mut guard = state.inner.lock().unwrap();
    guard.file = None;
    guard.path.clone()
}

#[tauri::command]
fn open_recordings() -> bool {
    Command::new("explorer.exe").arg(documents_dir()).spawn().is_ok()
}

fn autostart_key() -> std::io::Result<RegKey> {
    let hkcu = RegKey::predef(HKEY_CURRENT_USER);
    hkcu.create_subkey(r"Software\Microsoft\Windows\CurrentVersion\Run").map(|(k, _)| k)
}

fn autostart_enabled() -> bool {
    autostart_key().and_then(|k| k.get_value::<String, _>(AUTOSTART_VALUE)).is_ok()
}

fn snapshot_process_names() -> Vec<String> {
    unsafe {
        let Ok(snapshot) = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) else { return Vec::new(); };
        let mut entry: PROCESSENTRY32W = std::mem::zeroed();
        entry.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
        let mut names = Vec::new();
        if Process32FirstW(snapshot, &mut entry).is_ok() {
            loop {
                let end = entry.szExeFile.iter().position(|c| *c == 0).unwrap_or(entry.szExeFile.len());
                names.push(String::from_utf16_lossy(&entry.szExeFile[..end]).to_lowercase());
                if Process32NextW(snapshot, &mut entry).is_err() { break; }
            }
        }
        let _ = CloseHandle(snapshot);
        names
    }
}

#[derive(Clone)]
struct PendingAutomation {
    key: String,
    page: i64,
    due: Instant,
}

#[derive(Clone)]
struct AutoRule {
    key: String,
    trigger: String,
    target: String,
    usb_mode: String,
    page: i64,
    delay: u64,
}

fn hub_usb_present(state: &Value, mode: &str) -> bool {
    if state.is_null() { return false; }
    let arr = |k: &str| state.get(k).and_then(|v| v.as_array()).cloned().unwrap_or_default();
    let spd = arr("spd");
    let cur = arr("i");
    let mut data = false;
    let mut power = false;
    for i in 0..6 {
        let speed = spd.get(i).and_then(|v| v.as_f64()).unwrap_or(0.0);
        let current = cur.get(i).and_then(|v| v.as_f64()).unwrap_or(0.0);
        if speed > 0.0 { data = true; }
        else if current > 0.05 { power = true; }
    }
    match mode {
        "data" => data,
        "power" => power,
        _ => data || power,
    }
}

fn start_process_automation(app: AppHandle) {
    thread::spawn(move || {
        let mut active: HashMap<String, bool> = HashMap::new();
        let mut pending: Vec<PendingAutomation> = Vec::new();
        let mut baseline_ready = false;
        loop {
            thread::sleep(Duration::from_millis(500));
            let prefs = load_prefs();
            let mut rules: Vec<AutoRule> = Vec::new();
            if let Some(arr) = prefs.get("automation").and_then(|v| v.as_array()) {
                for r in arr {
                    if !r.get("enabled").and_then(|v| v.as_bool()).unwrap_or(false) { continue; }
                    let trigger = r.get("trigger").and_then(|v| v.as_str()).unwrap_or("");
                    if !matches!(trigger, "process" | "process_stop" | "usb_in") { continue; }
                    let target = r.get("process").and_then(|v| v.as_str()).unwrap_or("").trim().to_lowercase();
                    if trigger != "usb_in" && target.is_empty() { continue; }
                    let usb_mode = r.get("usbMode").and_then(|v| v.as_str()).unwrap_or("any").to_string();
                    let key = r.get("id").and_then(|v| v.as_str()).map(|s| s.to_string())
                        .unwrap_or_else(|| format!("{}:{}:{}", trigger, target, usb_mode));
                    let page = r.get("page").and_then(|v| v.as_i64()).unwrap_or(0).clamp(0, 10);
                    let delay = r.get("delay").and_then(|v| v.as_i64()).unwrap_or(0).clamp(0, 300) as u64;
                    rules.push(AutoRule { key, trigger: trigger.to_string(), target, usb_mode, page, delay });
                }
            }
            if rules.is_empty() {
                active.clear();
                pending.clear();
                baseline_ready = false;
                continue;
            }
            let live_keys: HashSet<String> = rules.iter().map(|r| r.key.clone()).collect();
            active.retain(|k, _| live_keys.contains(k));
            pending.retain(|p| live_keys.contains(&p.key));
            let need_process = rules.iter().any(|r| r.trigger == "process" || r.trigger == "process_stop");
            let names = if need_process { snapshot_process_names() } else { Vec::new() };
            let hub_state = app.try_state::<BackendState>()
                .and_then(|st| st.core.as_ref().map(|c| c.hub_state()))
                .unwrap_or(Value::Null);
            let baseline = !baseline_ready;
            baseline_ready = true;
            for rule in &rules {
                let present = if rule.trigger == "usb_in" {
                    hub_usb_present(&hub_state, &rule.usb_mode)
                } else {
                    names.iter().any(|n| n == &rule.target || n.contains(&rule.target))
                };
                let was = *active.get(&rule.key).unwrap_or(&false);
                active.insert(rule.key.clone(), present);
                let fire = if rule.trigger == "process_stop" { !present && was }
                           else { present && !was };
                if fire && !baseline {
                    pending.retain(|p| p.key != rule.key);
                    pending.push(PendingAutomation {
                        key: rule.key.clone(),
                        page: rule.page,
                        due: Instant::now() + Duration::from_secs(rule.delay),
                    });
                    let _ = app.emit("backend-event", json!({
                        "ev":"automation","trigger":rule.trigger,"page":rule.page,"reason":rule.trigger
                    }));
                    log_line(&format!("automation scheduled trigger={} target={} mode={} page={} delay={}",
                                      rule.trigger, rule.target, rule.usb_mode, rule.page, rule.delay));
                }
            }
            let now = Instant::now();
            let mut due_now = Vec::new();
            pending.retain(|p| {
                if p.due <= now { due_now.push(p.clone()); false } else { true }
            });
            for p in due_now {
                let mask = load_prefs().get("pages").and_then(|v| v.as_u64()).unwrap_or(0x7FF);
                if p.page < 0 || p.page > 10 || (mask & (1u64 << p.page)) == 0 {
                    let _ = app.emit("backend-event", json!({"ev":"automation_blocked","page":p.page}));
                    log_line(&format!("automation blocked hidden page={}", p.page));
                    continue;
                }
                if let Some(state) = app.try_state::<BackendState>() {
                    let frame = json!({"cmd":"ctl","id":format!("auto-rust-{}", chrono::Utc::now().timestamp_millis()),"act":"goto","page":p.page});
                    let ok = if let Some(core) = &state.core {
                        core.send(&frame)
                    } else {
                        send_to_backend(&state, &frame)
                    };
                    log_line(&format!("automation process trigger page={} sent={}", p.page, ok));
                }
            }
        }
    });
}

fn settings_path() -> PathBuf {
    PathBuf::from(std::env::var("APPDATA").unwrap_or_default())
        .join("usbhub-desktop")
        .join("settings.json")
}

fn default_prefs() -> Value {
    json!({
        "autoStart": false,
        "port": "",
        "automation": [],
        "pages": 0x7FF,
        "pageOrder": [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10],
        "defaultPage": 0,
        "allowRemoteShutdown": false,
        "deepseekKey": "",
        "idleStyle": 0,
        "telemetryMs": 1000,
        "wallTheme": 0
    })
}

fn load_prefs() -> Value {
    let mut v = default_prefs();
    if let Ok(raw) = std::fs::read_to_string(settings_path()) {
        if let Ok(disk) = serde_json::from_str::<Value>(raw.trim_start_matches('\u{feff}')) {
            if let (Some(dst), Some(src)) = (v.as_object_mut(), disk.as_object()) {
                for (k, val) in src {
                    dst.insert(k.clone(), val.clone());
                }
            }
        }
    }
    v
}

fn save_prefs(v: &Value) -> bool {
    let path = settings_path();
    if let Some(dir) = path.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    std::fs::write(path, serde_json::to_string_pretty(v).unwrap_or_default()).is_ok()
}

fn send_to_backend(state: &BackendState, payload: &Value) -> bool {
    let Ok(mut guard) = state.stdin.lock() else { return false; };
    let Some(pipe) = guard.as_mut() else { return false; };
    let line = format!("{}\n", payload);
    if pipe.write_all(line.as_bytes()).is_ok() && pipe.flush().is_ok() {
        true
    } else {
        false
    }
}

fn backend_path() -> PathBuf {
    if let Ok(p) = std::env::var("USBHUB_BACKEND_PATH") {
        return PathBuf::from(p);
    }
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("..")
        .join("..")
        .join("electron")
        .join("backend_dist")
        .join("usbhub_backend.exe")
}

fn spawn_backend(app: &AppHandle) -> Result<(), String> {
    let path = backend_path();
    let mut cmd = Command::new(&path);
    cmd.stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null());
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(0x08000000); // CREATE_NO_WINDOW
    }
    let mut child = cmd.spawn().map_err(|e| format!("spawn {}: {}", path.display(), e))?;
    let stdin = child.stdin.take();
    let Some(stdout) = child.stdout.take() else {
        return Err("backend stdout unavailable".into());
    };
    let initial = Arc::new(Mutex::new(InitialStatus::default()));
    let state = BackendState {
        stdin: Mutex::new(stdin),
        child: Mutex::new(Some(child)),
        initial: initial.clone(),
        core: None,
    };
    app.manage(state);
    let handle = app.clone();
    thread::spawn(move || {
        let reader = BufReader::new(stdout);
        for line in reader.lines() {
            let Ok(line) = line else { break; };
            let Ok(value) = serde_json::from_str::<Value>(&line) else { continue; };
            if let Ok(mut ini) = initial.lock() {
                let ev = value.get("ev").and_then(|v| v.as_str()).unwrap_or("");
                if ev == "hello" {
                    ini.hello = value.get("data").cloned();
                } else if ev == "connection" {
                    ini.connected = value.get("connected").and_then(|v| v.as_bool()).unwrap_or(false);
                    ini.port = value.get("port").and_then(|v| v.as_str()).unwrap_or("").to_string();
                    if !ini.connected {
                        ini.port.clear();
                    }
                }
                ini.event = Some(value.clone());
            }
            let _ = handle.emit("backend-event", value);
        }
        log_line("backend stdout closed");
    });
    Ok(())
}

fn make_main_window(app: &AppHandle) -> tauri::Result<()> {
    WebviewWindowBuilder::new(app, "main", WebviewUrl::App("index.html".into()))
        .title("USBHub Desktop")
        .inner_size(1320.0, 850.0)
        .min_inner_size(1080.0, 700.0)
        .build()?;
    Ok(())
}

fn show_main(app: &AppHandle) {
    if let Some(win) = app.get_webview_window("main") {
        let _ = win.unminimize();
        let _ = win.show();
        let _ = win.set_focus();
    } else if let Err(e) = make_main_window(app) {
        log_line(&format!("recreate window failed: {}", e));
    }
}

fn setup_tray(app: &tauri::App) -> tauri::Result<()> {
    let show_item = MenuItem::with_id(app, "show", "显示 USBHub Desktop", true, None::<&str>)?;
    let quit_item = MenuItem::with_id(app, "quit", "退出", true, None::<&str>)?;
    let menu = Menu::with_items(app, &[&show_item, &quit_item])?;
    let _tray = TrayIconBuilder::new()
        .icon(app.default_window_icon().cloned().expect("window icon"))
        .tooltip("USBHub Desktop")
        .menu(&menu)
        .show_menu_on_left_click(false)
        .on_menu_event(|app, event| match event.id.as_ref() {
            "show" => show_main(app),
            "quit" => {
                QUITTING.store(true, Ordering::SeqCst);
                app.exit(0);
            }
            _ => {}
        })
        .on_tray_icon_event(|tray, event| {
            if let TrayIconEvent::Click {
                button: MouseButton::Left,
                button_state: MouseButtonState::Up,
                ..
            } = event
            {
                show_main(tray.app_handle());
            }
        })
        .build(app)?;
    std::mem::forget(_tray); // match Electron tray lifetime for the prototype
    Ok(())
}

#[tauri::command]
fn frontend_send(state: State<'_, BackendState>, payload: Value) -> bool {
    if let Some(core) = &state.core {
        return core.send(&payload);
    }
    send_to_backend(&state, &payload)
}

#[tauri::command]
fn initial_status(state: State<'_, BackendState>) -> InitialStatus {
    state.initial.lock().map(|v| v.clone()).unwrap_or_default()
}

#[tauri::command]
fn get_prefs() -> Value {
    load_prefs()
}

#[tauri::command]
fn set_prefs(state: State<'_, BackendState>, prefs: Value) -> Value {
    let old = load_prefs();
    let mut cur = old.clone();
    if let (Some(dst), Some(src)) = (cur.as_object_mut(), prefs.as_object()) {
        for (k, v) in src {
            dst.insert(k.clone(), v.clone());
        }
    }
    save_prefs(&cur);
    if prefs.get("pages").is_some() {
        if let Some(mask) = cur.get("pages").and_then(|v| v.as_u64()) {
            send_to_backend(&state, &json!({"cmd":"music_pages","mask":mask}));
        }
    }
    if let Some(key) = prefs.get("deepseekKey") {
        send_to_backend(&state, &json!({"cmd":"deepseek_key","key":key}));
    }
    cur
}

#[tauri::command]
fn get_auto_start() -> Value {
    json!({"enabled": autostart_enabled(), "packaged": false})
}

#[tauri::command]
fn set_auto_start(enabled: bool) -> bool {
    let Ok(key) = autostart_key() else { return autostart_enabled(); };
    if enabled {
        let exe = std::env::current_exe().map(|p| p.to_string_lossy().into_owned()).unwrap_or_default();
        let cmd = format!("\"{}\" --hidden", exe);
        if key.set_value(AUTOSTART_VALUE, &cmd).is_err() { return autostart_enabled(); }
    } else {
        let _ = key.delete_value(AUTOSTART_VALUE);
    }
    autostart_enabled()
}

#[tauri::command]
fn app_info() -> Value {
    let documents = std::env::var("USERPROFILE").map(|p| format!("{}\\Documents", p)).unwrap_or_default();
    json!({
        "version": env!("CARGO_PKG_VERSION"),
        "packaged": false,
        "userData": settings_path().parent().map(|p| p.to_string_lossy().to_string()).unwrap_or_default(),
        "recordings": documents
    })
}

#[tauri::command]
fn restart_backend(state: State<'_, BackendState>) -> bool {
    if state.core.is_some() {
        return true;
    }
    send_to_backend(&state, &json!({"cmd":"reconnect"}))
}

#[tauri::command]
fn runtime_metrics(state: State<'_, BackendState>) -> Value {
    state.core.as_ref().map(|c| c.last_metrics()).unwrap_or_else(|| json!({}))
}

#[tauri::command]
fn runtime_music(state: State<'_, BackendState>) -> Value {
    state.core.as_ref().map(|c| c.media_state()).unwrap_or_else(|| json!({}))
}

#[tauri::command]
fn runtime_page(state: State<'_, BackendState>) -> i32 {
    state.core.as_ref().map(|c| c.current_page()).unwrap_or(-1)
}

#[tauri::command]
fn debug_lyrics(title: String, artist: String, duration: f64) -> Value {
    core_backend::debug_lyrics(&title, &artist, duration)
}

#[tauri::command]
async fn check_app_update() -> Value {
    tauri::async_runtime::spawn_blocking(core_backend::check_app_update)
        .await
        .unwrap_or_else(|e| json!({"ok":false,"error":format!("检查更新任务失败: {}", e)}))
}

#[tauri::command]
fn open_external_url(url: String) -> bool {
    core_backend::open_external_url(&url)
}

#[tauri::command]
fn select_firmware() -> String {
    rfd::FileDialog::new()
        .add_filter("固件文件", &["bin"])
        .set_title("选择 HUB 固件")
        .pick_file()
        .map(|p| p.to_string_lossy().into_owned())
        .unwrap_or_default()
}

#[tauri::command]
fn flash_firmware(state: State<'_, BackendState>, path: String) -> bool {
    if path.trim().is_empty() { return false; }
    if let Some(core) = &state.core {
        return core.start_flash(path);
    }
    send_to_backend(&state, &json!({"cmd":"flash_firmware","path":path}))
}

#[tauri::command]
fn quit_app(app: AppHandle) {
    QUITTING.store(true, Ordering::SeqCst);
    app.exit(0);
}

fn main() {
    let builder = tauri::Builder::default()
        .plugin(tauri_plugin_single_instance::init(|app, _argv, _cwd| {
            show_main(app);
        }))
        .setup(|app| {
            // Rust core is the default now. The Python sidecar remains available
            // as an explicit fallback during migration: USBHUB_PYTHON_BACKEND=1.
            let rust_core = if std::env::var("USBHUB_PYTHON_BACKEND").map(|v| v == "1").unwrap_or(false) {
                false
            } else {
                std::env::var("USBHUB_RUST_CORE").map(|v| v == "1").unwrap_or(true)
            };
            if rust_core {
                let initial = Arc::new(Mutex::new(InitialStatus::default()));
                let core = core_backend::start(app.handle().clone(), initial.clone());
                app.manage(BackendState {
                    stdin: Mutex::new(None),
                    child: Mutex::new(None),
                    initial,
                    core: Some(core),
                });
                log_line("Rust native core selected");
            } else if let Err(e) = spawn_backend(app.handle()) {
                log_line(&format!("spawn backend failed: {}", e));
            }
            setup_tray(app)?;
            app.manage(RecordingState::default());
            if !std::env::args().any(|a| a == "--hidden") {
                if let Err(e) = make_main_window(app.handle()) {
                    log_line(&format!("create initial window failed: {}", e));
                }
            }
            start_process_automation(app.handle().clone());
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            frontend_send,
            initial_status,
            get_prefs,
            set_prefs,
            get_auto_start,
            set_auto_start,
            app_info,
            restart_backend,
            quit_app,
            runtime_metrics,
            runtime_music,
            runtime_page,
            debug_lyrics,
            check_app_update,
            open_external_url,
            select_firmware,
            flash_firmware,
            recording_start,
            recording_sample,
            recording_stop,
            open_recordings
        ]);

    let app = builder
        .build(tauri::generate_context!())
        .expect("error while building USBHub Tauri prototype");

    app.run(|app_handle, event| match event {
        RunEvent::ExitRequested { api, .. } => {
            if !QUITTING.load(Ordering::SeqCst) {
                api.prevent_exit();
            }
        }
        RunEvent::Exit => {
            if let Some(state) = app_handle.try_state::<BackendState>() {
                if let Ok(mut guard) = state.child.lock() {
                    if let Some(mut child) = guard.take() {
                        let _ = child.kill();
                    }
                }
            }
        }
        _ => {}
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recording_csv_header_layout() {
        let h = recording_header();
        let cols: Vec<&str> = h.split(',').collect();
        assert_eq!(cols.len(), 35);
        assert_eq!(cols[0], "time");
        assert_eq!(cols[5], "pw_1");
        assert_eq!(cols[10], "pw_6");
        assert_eq!(cols[34], "tx_6");
    }

    #[test]
    fn recording_csv_row_values_and_quoting() {
        let st = json!({
            "uptime": 123, "up": true, "anom": 0, "w": 0.5,
            "pw": [0.0,0.0,0.0,0.09,0.12,0.25],
            "v": [5.6,5.6,5.61,5.6,5.6,5.59],
            "i": [0,0,0,0.016,0.022,0.044],
            "rx": [0,0,0,350,96480,1000000],
            "tx": [0,0,0,0,0,289440]
        });
        let row = recording_row(&st);
        let cols: Vec<&str> = row.split(',').collect();
        assert_eq!(cols.len(), 35);
        assert_eq!(cols[1], "123");
        assert_eq!(cols[2], "1");
        assert_eq!(cols[4], "0.5");
        assert_eq!(cols[5], "0.0");
        assert_eq!(cols[10], "0.25");
        assert_eq!(cols[34], "289440");
        assert_eq!(csv_value(Some(&json!("a,b\"c"))), "\"a,b\"\"c\"");
    }
}

#[cfg(test)]
mod automation_tests {
    use super::hub_usb_present;
    use serde_json::json;

    #[test]
    fn usb_data_power_and_any_modes() {
        let state = json!({
            "spd": [3, 0, 0, 0, 0, 0],
            "i": [0.01, 0.35, 0.0, 0.0, 0.0, 0.0]
        });
        assert!(hub_usb_present(&state, "data"));
        assert!(hub_usb_present(&state, "power"));
        assert!(hub_usb_present(&state, "any"));
        let only_data = json!({"spd": [3,0,0,0,0,0], "i": [0.01,0.0,0.0,0.0,0.0,0.0]});
        assert!(hub_usb_present(&only_data, "data"));
        assert!(!hub_usb_present(&only_data, "power"));
        assert!(hub_usb_present(&only_data, "any"));
        let only_power = json!({"spd": [0,0,0,0,0,0], "i": [0.0,0.3,0.0,0.0,0.0,0.0]});
        assert!(!hub_usb_present(&only_power, "data"));
        assert!(hub_usb_present(&only_power, "power"));
        assert!(hub_usb_present(&only_power, "any"));
        let none = json!({"spd": [0,0,0,0,0,0], "i": [0.0,0.01,0.0,0.0,0.0,0.0]});
        assert!(!hub_usb_present(&none, "data"));
        assert!(!hub_usb_present(&none, "power"));
        assert!(!hub_usb_present(&none, "any"));
        assert!(!hub_usb_present(&serde_json::Value::Null, "any"));
    }
}
