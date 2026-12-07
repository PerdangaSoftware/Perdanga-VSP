# AGENTS.md — Perdanga VSP (`vsp-big`)

Guidance for coding agents working in this repository. Keep changes small, verify with a build, and match existing C++/JS style.

## What this is

Perdanga VSP is a Windows desktop media player (C++17, Win32 + Ultralight 2.0 UI + libmpv).  
The UI is HTML/CSS/JS under `ui/`; native backend is under `src/`; they communicate via a small JSON message bridge.

## Build / run

- Preferred build (MSVC + CMake + NMake):  
  `cmd /c "set PATH=C:\Program Files\CMake\bin;%PATH% && build.bat"`
- `build.bat` does: kill running exe, configure (`cmake -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release`), build, copy Ultralight resources/DLLs, pack UI (`scripts\pack_ui.ps1`), copy libmpv runtime DLL, build installer if Inno Setup is installed.
- Output: `build\PerdangaVSP.exe` (run from `build\` so `resources/` and DLLs resolve).
- There is no automated test suite. Verification is: clean build + targeted manual smoke test.

## Repo map (read this before editing)

- `src/main.cpp` — app/window lifecycle, Win32 message loop, Ultralight host, native dialogs, JSON message dispatch (`HandleWebMessage`), async playlist scan worker pool, `PostWebMessage` (schedules JS via `g_app->PostTask` + `EvaluateScript`).
- `src/mpv_player.cpp/.h` — main mpv instance (D3D11, embedded HWND) and separate thumbnail mpv instance (`vo=null`, screenshot-to-file JPEG). Owns event loop thread and thumbnail worker thread.
- `src/playlist.cpp/.h` — folder scan / media discovery (`BuildPlaylistFromPaths`), natural sort, metadata probes.
- `src/utils.cpp/.h` — UTF-8/UTF-16, JSON escaping/helpers, path helpers.
- `ui/bridge.js` — JS<->native bridge (`window.mpvAPI`), RPC/event dispatch; native messages arrive via `window.__dispatchNativeMessage`.
- `ui/renderer.js` — bootstrap/wiring, mpv property/event handling, app state transitions.
- `ui/thumbnails.js` — timeline hover preview (slot cache, request throttle/debounce, canvas render).
- `ui/timeline.js` — timeline hover/scrub/seek UI.
- `ui/controls.js`, `ui/playlist.js`, `ui/settings.js`, `ui/state.js`, `ui/osd.js`, `ui/utils.js` — UI modules (loaded as plain scripts).
- `CMakeLists.txt`, `build.bat`, `installer.iss` — build/package. Version must stay in sync: `CMakeLists.txt` project version, `installer.iss` `MyAppVersion`, `resource.rc`, `ui/index.html`.
- `THUMBNAIL_LAG_PLAN.md` — local analysis/plan for timeline preview lag (diagnosis + phased fixes).

## Native/UI contract

- UI -> native: JSON `{type: ...}` posted through `window.__ultralight.postMessage` / `chrome.webview.postMessage` shim (`ui/bridge.js`).
- Native -> UI: JSON dispatched to `window.__dispatchNativeMessage` (`src/main.cpp::PostWebMessage`). Always post UI work on Ultralight thread (`g_app->PostTask`).
- mpv events are forwarded as `{type:"mpv-event", data:{...}}`; thumbnail frames as `{type:"thumbnail-ready", reqId, time, requestedTime, data:"data:image/jpeg;base64,..."}`.
- When adding a message type: update both sides (`HandleWebMessage`/native sender and `bridge.js`/consumer), keep payloads backward-tolerant.

## Important gotchas

- **libmpv DLL naming:** real runtime is `libmpv/libmpv-2.dll` (gitignored). CMake copies it to `build/mpv-2.dll`; the app links against `libmpv/lib/mpv.lib` which resolves to `mpv-2.dll`. Do not reintroduce a hardcoded single-name assumption in build/installer; support both `mpv-2.dll` and legacy `mpv.dll` where relevant.
- **Ultralight threading:** never touch `g_panel->view()` off the UI thread; use `PostWebMessage` / `g_app->PostTask`.
- **Thumbnail worker:** main playback mpv and thumbnail mpv are separate handles. Thumbnail worker is single-threaded with latest-wins request state (`m_latestReqId`, `m_thumbGeneration`). Avoid blocking the UI thread; prefer fixing generation/queue logic over adding sleeps.
- **ISO playback:** `.iso` is treated as media; `LoadFile()` sets `bluray-device`/`dvd-device` and falls back `raw path -> bd:// -> dvd://` on end-file error (`RetryIsoLoadAfterError`). mpv may also auto-redirect ISO to `bluray://`.
- **JSON/strings:** native JSON is hand-rolled. Escape strings with `Utils::EscapeJson`; parse carefully (see existing helpers). Windows paths are UTF-16 internally; convert via `Utils` helpers.
- **Line endings:** repo is Windows/CRLF (`core.autocrlf=true`). Use `git -c core.whitespace=cr-at-eol diff --check` to avoid false whitespace noise.
- **Do not touch unrelated clone:** never modify `E:\Documents\projects\Roman\vsp` (separate working copy mentioned by user).

## Thumbnail preview pipeline (current)

- JS hover (`ui/timeline.js`) -> `App.Thumbnails.request(hoverTime)` (`ui/thumbnails.js`) -> `mpvAPI.requestThumbnail(time, exact, reqId)`.
- Native `request-thumbnail` queues work for `MpvPlayer::ThumbnailLoop()`.
- Worker seeks thumbnail mpv, screenshots to temp JPEG, base64-encodes, emits `thumbnail-ready`.
- JS caches frames in memory (`storyboardCache` by slot, `exactCache` by rounded time) and draws to `<canvas>`.
- Known lag sources and planned fixes are documented in `THUMBNAIL_LAG_PLAN.md`; read it before changing thumbnail behavior.

## Change discipline

- Prefer root-cause fixes; do not add speculative fallback layers.
- For C++ changes: build with `build.bat`. For UI-only changes: still build when practical to catch packaging/resource issues.
- Smoke-test media open, seek, pause/play, timeline hover preview, playlist scan, and fullscreen after player changes.
- Keep `README.md`/installer/build notes in sync when user-visible behavior or packaging changes.
- Do not commit unless the user asks. Do not push.
