// Tauri/WebView2 prototype bridge: exposes the subset of the Electron preload
// API that the existing renderer uses, so the real UI can load unchanged.
(function () {
  const T = window.__TAURI__;
  const invoke = T.core.invoke;
  const listen = T.event.listen;
  window.usbhub = {
    onEvent(cb) {
      let unlisten = null;
      listen('backend-event', (e) => cb(e.payload)).then((fn) => { unlisten = fn; });
      return () => { if (unlisten) unlisten(); };
    },
    send: (obj) => invoke('frontend_send', { payload: obj }),
    initialStatus: () => invoke('initial_status'),
    getPrefs: () => invoke('get_prefs'),
    setPrefs: (prefs) => invoke('set_prefs', { prefs }),
    getAutoStart: () => invoke('get_auto_start'),
    setAutoStart: (enabled) => invoke('set_auto_start', { enabled }),
    getAppInfo: () => invoke('app_info'),
    startRecording: (explicitPath) => invoke('recording_start', { explicitPath: explicitPath ?? null }),
    stopRecording: () => invoke('recording_stop'),
    recordSample: (state) => invoke('recording_sample', { st: state }),
    openRecordings: () => invoke('open_recordings'),
    showWindow: async () => true,
    quit: () => invoke('quit_app'),
    restartBackend: () => invoke('restart_backend'),
    runtimeMetrics: () => invoke('runtime_metrics'),
    runtimeMusic: () => invoke('runtime_music'),
    runtimePage: () => invoke('runtime_page'),
    debugLyrics: (title, artist, duration) => invoke('debug_lyrics', { title, artist, duration }),
    checkAppUpdate: () => invoke('check_app_update'),
    openExternalUrl: (url) => invoke('open_external_url', { url }),
    selectFirmware: () => invoke('select_firmware'),
    flashFirmware: (path) => invoke('flash_firmware', { path }),
  };
})();
