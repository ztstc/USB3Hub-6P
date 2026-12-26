// Minimal Rust memory probe for the next backend phase.
// It links PDH and loads NVML dynamically, mirroring the native monitoring
// core but NOT a production backend (no HID/serial/OTA/config yet).
use std::ffi::c_void;
use std::ptr;
use std::slice;
use std::thread;
use std::time::Duration;

type Handle = *mut c_void;
type Dword = u32;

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
    fn PdhGetFormattedCounterArrayW(
        counter: Handle,
        format: u32,
        size: *mut u32,
        count: *mut u32,
        buffer: *mut c_void,
    ) -> u32;
}

#[link(name = "kernel32")]
extern "system" {
    fn LoadLibraryW(name: *const u16) -> Handle;
    fn GetProcAddress(module: Handle, name: *const u8) -> *const c_void;
    fn FreeLibrary(module: Handle) -> i32;
}

fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(Some(0)).collect()
}

unsafe fn read_counter(counter: Handle) -> Vec<f64> {
    let mut size = 0u32;
    let mut count = 0u32;
    PdhGetFormattedCounterArrayW(counter, 0x200, &mut size, &mut count, ptr::null_mut());
    if size == 0 || size > 8 * 1024 * 1024 {
        return Vec::new();
    }
    let mut buf = vec![0u8; size as usize];
    let rc = PdhGetFormattedCounterArrayW(
        counter, 0x200, &mut size, &mut count, buf.as_mut_ptr() as *mut c_void,
    );
    if rc != 0 || count == 0 {
        return Vec::new();
    }
    let items = slice::from_raw_parts(buf.as_ptr() as *const FmtItem, count as usize);
    items.iter().filter(|i| i.fmt.status == 0).map(|i| i.fmt.value).collect()
}

unsafe fn nvml_temp() -> u32 {
    let module = LoadLibraryW(wide("nvml.dll").as_ptr());
    if module.is_null() {
        return 0;
    }
    macro_rules! sym {
        ($name:expr, $ty:ty) => {{
            let p = GetProcAddress(module, concat!($name, "\0").as_ptr());
            if p.is_null() { None } else { Some(std::mem::transmute::<*const c_void, $ty>(p)) }
        }};
    }
    let init: Option<unsafe extern "C" fn() -> i32> = sym!("nvmlInit_v2", unsafe extern "C" fn() -> i32);
    let get_count: Option<unsafe extern "C" fn(*mut u32) -> i32> =
        sym!("nvmlDeviceGetCount_v2", unsafe extern "C" fn(*mut u32) -> i32);
    let get_handle: Option<unsafe extern "C" fn(u32, *mut Handle) -> i32> =
        sym!("nvmlDeviceGetHandleByIndex_v2", unsafe extern "C" fn(u32, *mut Handle) -> i32);
    let get_temp: Option<unsafe extern "C" fn(Handle, u32, *mut u32) -> i32> =
        sym!("nvmlDeviceGetTemperature", unsafe extern "C" fn(Handle, u32, *mut u32) -> i32);
    let shutdown: Option<unsafe extern "C" fn() -> i32> = sym!("nvmlShutdown", unsafe extern "C" fn() -> i32);
    let mut result = 0;
    if let (Some(init), Some(get_count), Some(get_handle), Some(get_temp), Some(shutdown)) =
        (init, get_count, get_handle, get_temp, shutdown)
    {
        if init() == 0 {
            let mut count = 0;
            if get_count(&mut count) == 0 && count > 0 {
                let mut handle = ptr::null_mut();
                if get_handle(0, &mut handle) == 0 {
                    let mut t = 0u32;
                    if get_temp(handle, 0, &mut t) == 0 {
                        result = t;
                    }
                }
            }
            shutdown();
        }
    }
    FreeLibrary(module);
    result
}

unsafe fn run_loop() -> ! {
    let mut query = ptr::null_mut();
    let mut cu = ptr::null_mut();
    let mut cm = ptr::null_mut();
    PdhOpenQueryW(ptr::null(), 0, &mut query);
    PdhAddEnglishCounterW(query, wide("\\GPU Engine(*)\\Utilization Percentage").as_ptr(), 0, &mut cu);
    PdhAddEnglishCounterW(query, wide("\\GPU Adapter Memory(*)\\Dedicated Usage").as_ptr(), 0, &mut cm);
    PdhCollectQueryData(query);
    loop {
        thread::sleep(Duration::from_millis(1000));
        PdhCollectQueryData(query);
        let u = read_counter(cu);
        let m = read_counter(cm);
        let usage = u.iter().copied().fold(0.0f64, f64::max).min(100.0);
        let used_mb = m.iter().copied().fold(0.0f64, f64::max) / 1048576.0;
        let temp = if std::env::var_os("PROBE_NO_NVML").is_some() { 0 } else { nvml_temp() };
        let _ = (usage, used_mb, temp);
    }
}

fn main() {
    unsafe {
        run_loop();
    }
}
