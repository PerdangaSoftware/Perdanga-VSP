# Architecture

## Technology Stack

- **Core Backend:** C++20 (MSVC), Windows API (Win32), OLE / Shell APIs, Direct3D 11, DWM.
- **Playback & Demuxing:** `libmpv` (C API, Direct3D 11, FFmpeg-based decoders).
- **UI Engine:** Ultralight 2.0 WebCore (WebKit-based embeddable HTML/CSS renderer).
- **Frontend Assets:** HTML5, CSS3, ES6+ JavaScript compiled into binary `ui.pak`.
- **Build System:** CMake 3.20+ with NMake Makefiles.
- **Packaging:** Inno Setup 6 (LZMA2/max compression).

---

## 📂 Project Structure

```text
Perdanga VSP/
├── CMakeLists.txt          # Root CMake build configuration
├── build.bat               # Automated build & package script
│
├── installer/              # Inno Setup Installer & Wizard Assets
│   ├── installer.iss       # Installation script & Windows file associations
│   ├── VspLogo*.bmp        # Installer header artwork (1x / 2x DPI)
│   └── WizardImage*.bmp    # Installer sidebar artwork (1x / 2x DPI)
│
├── scripts/                # Build & Packaging Utilities
│   └── pack_ui.ps1         # Compiles ui/ assets into binary resources/ui.pak
│
├── src/                    # C++ Native Core
│   ├── main.cpp            # Win32 host, Ultralight WebCore glue, PakFileSystem, OLE drag & drop
│   ├── mpv_player.h        # libmpv thread-safe wrapper interface
│   ├── mpv_player.cpp      # libmpv engine setup, D3D11 options, IPC event pump, background thumbnailer
│   ├── utils.h             # Unicode converters, path resolution, playlist parser
│   └── resource.rc         # Windows icon & version info resource script
│
├── ui/                     # Web Frontend Source Files (Packed into ui.pak during build)
│   ├── index.html          # Application layout and modals
│   ├── styles.css          # Glassmorphism styling and animation
│   ├── renderer.js         # UI lifecycle, main menu animation, and player controller
│   ├── state.js            # Shared frontend state and DOM element registry
│   ├── thumbnails.js       # In-memory BMP storyboard renderer, LRU cache, and prefetch scheduler
│   ├── timeline.js         # Timeline seekbar controller & chapter marks
│   ├── playlist.js         # Media playlist controller & queue
│   ├── tracks.js           # Subtitle & audio track manager
│   ├── settings.js         # Preference panels, theme & accent color manager
│   ├── hotkeys.js          # Global keyboard shortcut listeners
│   ├── bridge.js           # Bidirectional IPC bridge (Ultralight <-> C++)
│   ├── osd.js              # On-screen display notifications
│   ├── utils.js            # Frontend utility functions
│   └── ico/                # Application & media icons
│
├── ultralight/             # Ultralight 2.0 SDK
│   ├── include/            # C++ headers (AppCore, Ultralight, WebCore)
│   ├── lib/                # Import libraries (AppCore.lib, Ultralight.lib, WebCore.lib)
│   ├── bin/                # Dynamic runtime libraries (.dll)
│   └── resources/          # WebCore data files (cacert.pem, icudt67l.dat)
│
└── libmpv/                 # libmpv SDK
    ├── include/mpv/        # C header files (client.h, etc.)
    ├── lib/                # Import library (mpv.lib)
    └── mpv.dll             # Dynamic runtime library
```

---

## How the Player Works

### 1. Window Architecture: Two Layered Windows

The player uses a "native video window below, transparent Web UI overlay above" design without compositing video frames into the DOM:

1. **Bottom Window (`g_hVideoWnd`, `PerdangaVSP_VideoWindow`)** — a native Win32 window (`WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX`, default size `1024x576`). `libmpv` renders video directly into its `HWND` via the `wid` option.
2. **Top Window (`g_hUiWnd`, `ultralight::Window`)** — a borderless transparent Ultralight window (`WindowFlags::Borderless | WindowFlags::Transparent | WindowFlags::Hidden`, `ViewConfig::is_transparent = true`), owned by `g_hVideoWnd` via `GWLP_HWNDPARENT`.
3. **Geometry Synchronization** — `VideoWndProc` handles `WM_MOVE`, `WM_SIZE`, `WM_ACTIVATE`, and `WM_SYSCOMMAND` to keep `g_hUiWnd` aligned with `g_hVideoWnd` (`SynchronizeUiWindowPos`). Custom titlebar dragging uses `BeginDeferWindowPos` / `DeferWindowPos` to move both windows atomically without visual lag; dragging a maximized window restores it proportionally under the cursor.
4. **Unified Message Loop** — instead of a blocking `g_app->Run()`, `wWinMain` drives `PeekMessageW` -> `UpdateWindowDrag()` -> `g_app->RunOnce(...)` (`1 ms` timeout while dragging, `4 ms` otherwise), keeping Win32 input, window dragging, and WebCore rendering responsive together.

---

### 2. UI Packaging and `PakFileSystem`

1. At build time, `scripts/pack_ui.ps1` packs all files under `ui/` (excluding `.gitkeep`, `.bak`, `.tmp`, `.md`) into a single binary archive `build/resources/ui.pak`:
   - 4-byte magic `0x314B4150` (`PAK1`);
   - `uint32` entry count;
   - index table `[uint16 pathLen, UTF-8 path ("ui/..."), uint32 offset, uint32 size]`;
   - concatenated raw file payloads.
2. On startup, `PlayerApp` loads `resources/ui.pak` into memory (`m_data`), indexes all entries in `m_entries`, registers `PakFileSystem` as Ultralight's `FileSystem` (with fallback to the platform filesystem), and loads `file:///ui/index.html`.
3. `PakFileSystem` also serves virtual URLs matching `file:///__thumb/<id>.bmp`: when a request starts with `__thumb/` and ends with `.bmp`, it returns the corresponding in-memory BMP buffer from `g_thumbStore` with MIME type `image/bmp`.

---

### 3. Startup Lifecycle

1. `wWinMain` initializes COM/OLE (`OleInitialize`), enables `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2`, captures any command-line media path (`g_pendingInitialArg`), and creates the hidden `g_hVideoWnd` with DWM frame extension (`DwmExtendFrameIntoClientArea`) and window icons.
2. `MpvPlayer` (creating both `m_mpv` and `m_thumbMpv`) and `PlayerApp` (hidden UI window) are initialized.
3. Once the Web frontend finishes loading, it sends `app-ready`. `HandleWebMessage` shows `g_uiWindow` and `g_hVideoWnd`, synchronizes window positions, and dispatches `g_pendingInitialArg` via `DispatchInitialFile` if present.
4. A 500 ms fallback timer in `OnDOMReady` ensures windows are still shown even if `app-ready` is delayed or missed.

---

### 4. Bidirectional IPC Bridge (`bridge.js` <-> C++)

- **JS -> C++:** `ultralight::js::API` exposes `window.app.postMessage(str)` to the page. `ui/bridge.js` wraps it into `window.electronAPI` (window management, native file/color dialogs, cursor visibility) and `window.mpvAPI` (`mpv` commands, properties, seeking, thumbnail requests). Request-response calls (`process-files`, `get-screenshot-path`, `open-color-dialog`) use `callRpc` with incremental `id` and a `15000 ms` timeout.
- **C++ -> JS:** `PostWebMessage` posts a task to Ultralight's UI thread (`g_app->PostTask`) and evaluates `window.__dispatchNativeMessage(...)`, routing events to registered listeners (`mpv-event`, `load-playlist`, `fullscreen-state`, `window-maximize-state`, `rpc-response`, `escape-pressed`).
- **Fast Path for Thumbnails:** `PostThumbnailFrame` bypasses JSON serialization and base64 encoding. C++ stores the BMP bytes in `g_thumbStore` (capped at 64 entries) and invokes `window.__onThumbnailRaw(mediaGen, reqId, thumbId, ...)` directly through `js::Context`, so JS only receives a numeric `thumbId` and loads `file:///__thumb/${thumbId}.bmp`.

---

### 5. Main Playback Engine (`MpvPlayer::m_mpv`)

1. **Render & Decoder Profile (`ApplyHighFidelityRenderProfiles`):**
   - Video output: `vo=gpu`, `gpu-api=d3d11`, `gpu-context=d3d11`, `d3d11-flip=yes`, `d3d11-sync-interval=1`, `d3d11-exclusive-fs=no`.
   - Decoding: `hwdec=auto`, `vd-lavc-fast=yes`, `vd-lavc-dr=yes`, `framedrop=vo`, `hr-seek-framedrop=yes`.
   - Scaling & color pipeline: `scale=spline36` / `cscale=spline36` (`antiring=0.7`), `dscale=mitchell` (`correct-downscaling`, `linear-downscaling`), `sigmoid-upscaling=yes`, `fbo-format=rgba16f`, `tone-mapping=bt.2446a`, `deband=yes`.
   - Sync & seeking: `video-sync=display-resample`, `interpolation=yes`, `tscale=oversample`, `hr-seek=yes`.
   - Demuxing & shader cache: `demuxer-max-bytes=33554432` (32 MiB), `demuxer-max-back-bytes=8388608` (8 MiB), `demuxer-readahead-secs=20`, `demuxer-lavf-buffersize=524288` (512 KiB), and shader cache stored under `%LocalAppData%\Perdanga VSP\shader-cache`.
2. **Event Thread (`EventLoop`):** blocks on `mpv_wait_event(m_mpv, -1)` and forwards observed property changes (`time-pos`, `duration`, `pause`, `track-list`, `chapter-list`, `volume`, `speed`, `eof-reached`, `sub-delay`, `container-fps`, `fps`, `estimated-vf-fps`, `dwidth`, `dheight`) along with `file-loaded` and `end-file` as JSON events. `time-pos` updates are throttled (`>= 33 ms` or `>= 0.05 s` delta).
3. **Stale Event Protection (`mediaGen`):** every `LoadFile` increments an atomic `m_mediaGen` counter and emits `media-gen` to the UI so events and thumbnails from an earlier media file are discarded.

---

### 6. Zero-Disk Timeline Thumbnail Pipeline (`MpvPlayer::m_thumbMpv`)

Timeline hover previews are decoded by a **second isolated `libmpv` instance (`m_thumbMpv`)** running on a dedicated `ThumbnailLoop` worker thread:

1. **Isolated Configuration:** `vo=null`, audio/subtitles/scripts disabled, software decoding (`hwdec=no`, 4 threads, `vd-lavc-skiploopfilter=all`), `vf=scale=w=320:h=180:force_original_aspect_ratio=decrease`, and `hr-seek=no` (fast keyframe seeking by default).
2. **3-Tier Priority Scheduling in `ThumbnailLoop`:**
   - **Load:** cancels prior work when a new file is opened, loads it into `m_thumbMpv`, and captures the initial frame.
   - **Hover (`m_hasHoverReq`):** preempts background work and raises thread priority to `THREAD_PRIORITY_NORMAL`; uses `absolute+keyframes` seek while scrubbing or `absolute+exact` when settled.
   - **Prefetch (`m_hasPrefetchReq`):** decodes upcoming slots along the cursor's scrub direction (`+1, +2, +3, -1` in `ui/thumbnails.js`); deferred for `1500 ms` after a main-player seek (`m_lastMainSeekTick`) to avoid I/O and CPU contention.
   - **Background Warmup (`bgSlots`):** for files up to 1.5 GiB (`1610612736` bytes) while not hovering, warms 10 to 120 slots at `THREAD_PRIORITY_BELOW_NORMAL` in binary-subdivision order (`BuildProgressiveSlots`: endpoints first, then interval midpoints).
3. **In-Memory BMP Capture:** `CaptureRawThumbnail` executes `screenshot-raw video`, converts raw pixels (`bgr0`/`bgra`/`rgba`/`argb`/`abgr`) into an in-memory 24-bit BMP, and pushes it to `g_thumbStore`.
4. **Frontend Two-Tier LRU Cache (`ui/thumbnails.js`):**
   - Stores decoded `Image` objects across `storyboardCache` (up to 130 slots) and `exactCache` (up to 160 exact frames) within a combined `56 MiB` (`MAX_CACHE_BYTES`) budget.
   - Hover requests are throttled (`42 ms`), painting the nearest cached frame to `<canvas>` immediately, and if the cursor rests for `180 ms` with a `> 0.25 s` mismatch, an `exact` frame request refines the preview.

---

### 7. File Loading, Playlists, and Drag & Drop

1. Media enters the player via CLI startup arguments, Win32 file dialogs (`GetOpenFileNameW` for media, audio, or subtitles), HTML5 `drop`, or native OLE `FileDropTarget::Drop` registered on both `g_hVideoWnd` and `g_hUiWnd`.
2. `Utils::BuildPlaylistData` (`src/utils.h`) normalizes paths, recursively walks dropped directories, separates video, audio-only (`.mp3`, `.flac`, `.mka`, etc.), and subtitle files (`.srt`, `.vtt`, `.ass`, `.ssa`), and applies natural sorting (`StrCmpLogicalW`).
3. When a single media file is opened, it automatically scans the parent directory for sibling files of the same class (video or audio-only) to build a playlist and set `playlistIndex`.
4. Dropping an audio-only file (`isAudioOnlyDrop`) or subtitle file while a video is already loaded attaches it as an external track (`audio-add` / `sub-add`) without interrupting playback.
