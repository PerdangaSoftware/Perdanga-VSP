<div align="center">

<img src="https://github.com/PerdangaSoftware/Perdanga-VSP/blob/main/screenshots/Perdanga_VSP.png?raw=true" width="800" alt="Perdanga VSP Header"/> 

# Perdanga VSP 

**Perdanga VSP - a media player built with libmpv and D3D11 hardware rendering.**

</div>

<p align="center">
  <img src="https://github.com/PerdangaSoftware/Perdanga-VSP/blob/main/screenshots/Subtitles.png?raw=true" width="800" alt="Main Interface"/>
</p>

<p align="center">
  <b>Media Playlist & Timeline Preview</b><br>
  <img src="https://github.com/PerdangaSoftware/Perdanga-VSP/blob/main/screenshots/Media_Playlist.png?raw=true" width="800" alt="Playlist Menu"/>
</p>

| Video Frame Preview | Audio & Subtitles |
| :---: | :---: |
| <img src="https://github.com/PerdangaSoftware/Perdanga-VSP/blob/main/screenshots/Video_Frame.png?raw=true" width="400" alt="Video Frame"> | <img src="https://github.com/PerdangaSoftware/Perdanga-VSP/blob/main/screenshots/Right_Click_Menu.png?raw=true" width="400" alt="Audio and Subs"> |

---

## Features

- **Direct3D 11 Native Output:** Video rendered directly into the native Win32 window via `libmpv` with hardware VSync synchronization (`d3d11-sync-interval=1`) and `video-sync=display-resample`.
- **Ultralight 2.0 WebCore Engine:** Lightweight, high-performance HTML5/CSS3 user interface powered by pure in-process WebKit (~186 MB installed, ~52 MB setup), spawning zero background Chromium helper processes.
- **Packaged In-Memory UI (`ui.pak`):** All HTML, CSS, JavaScript, and icon resources are compiled into a single binary archive and loaded directly via a custom virtual file system, eliminating loose text files in the installation directory.
- **Zero-Disk In-Memory Frame Preview:** Hovering or dragging along the timeline renders frames directly from RAM (`screenshot-raw` → in-memory BMP via virtual `PakFileSystem` → GPU `ctx.drawImage`) with millisecond timestamps, frame numbers, chapter titles, 3-tier priority scheduling, directional lookahead prefetching, adaptive background warmup, and a true-LRU cache.
- **Heavy 4K / Remux Playback Engine:** Optimized demuxing buffers and decoding pipelines handle 35–50GB+ high-bitrate HEVC and Dolby Vision remuxes smoothly with clean YouTube-style drag scrubbing and zero open-GOP pixelation.
- **Minimalist Transparent Glass UI:** Clean dark interface with subtle blur effects, curated accent color palette (Nordic Teal default) with native Windows color picker integration, and smooth non-modal window dragging.
- **Full Subtitle & Audio Engine:** Switch embedded audio and subtitle tracks on the fly, adjust delay (`-0.1s / +0.1s`), customize vertical positioning, and load external `.srt`/`.vtt`/`.ass`/`.mka` files via file dialog or drag-and-drop.

---

## Supported Formats

- **Video Containers:** MP4, MKV, WebM, AVI, MOV, TS, M2TS, FLV, WMV, VOB, and more.
- **Video Codecs:** AV1, HEVC/H.265, H.264/AVC, VP9, VP8, MPEG-2, VC-1, ProRes, etc.
- **Audio Formats:** MP3, FLAC, WAV, AAC, OGG, Opus, M4A, AC3, E-AC3, DTS, ALAC.
- **Subtitles:** ASS/SSA, SRT, WebVTT, PGS, VobSub.

---

## ⌨️ Hotkeys & Controls

| Shortcut | Action |
| :--- | :--- |
| `Space` | Play / Pause |
| `Double Click` | Toggle Fullscreen |
| `<` / `>` (`,`, `.`) | Adjust Playback Speed (-/+ 0.05x) |
| `Left` / `Right` | Smooth Seek -/+ 5 Seconds (Accelerates on hold) |
| `Arrow Up` / `Down`, `+` / `-`, `0` / `9` | Adjust Volume -/+ 5% (up to 150%) |
| `M` | Mute / Unmute Volume |
| `Shift` + `Left` / `Right` | Skip to Previous / Next Chapter |
| `PgUp` / `PgDn` | Previous / Next File in Playlist |
| `L` | Toggle Playlist Menu |
| `C` | Toggle Chapters Menu |
| `S` | Take Instant Screenshot (Saved to `Pictures/Perdanga VSP`) |
| `Ctrl` + `+` / `-` | Subtitle Size Scaling |
| `Shift` + `+` / `-` | Subtitle Vertical Position |
| `G` / `H` | Subtitle Sync Timing (-/+ 0.1s) |
| `Mouse Wheel` | Adjust Volume (video/icon), Playback Speed, or Cycle Tracks |
| `Right Click` | Quick Track & Subtitle Selection Menu |
| `Escape` | Exit Fullscreen or Close Active Modal / Panel |

---

### Prerequisites

1. **Windows 10 / 11 (64-bit)**
2. **Visual Studio 2022 / 2026** (or Build Tools) with the **"Desktop development with C++"** workload.
3. **CMake 3.20 or newer**.
4. **Inno Setup 6** (Required for building the installer).

---

### Step-by-Step Build Guide

#### 1. Development SDKs Setup

Ensure the `libmpv` and `ultralight` folders are present in the project root with the required headers and libraries:

```text
libmpv/
├── include/mpv/client.h
├── lib/mpv.lib
└── mpv.dll

ultralight/
├── include/ (AppCore/, Ultralight/, JavaScriptCore/)
├── lib/ (AppCore.lib, Ultralight.lib, UltralightCore.lib, WebCore.lib)
├── bin/ (*.dll)
└── resources/ (cacert.pem, icudt67l.dat)
```

#### 2. 📦 Compile the Application and Installer
1. Open **x64 Native Tools Command Prompt for VS**.
2. Navigate to the project root directory:
   ```cmd
   cd "C:\Path\To\Perdanga VSP"
   ```
3. Run the automated build script:
   ```cmd
   build.bat
   ```
*The compiled executable will be located at `build\PerdangaVSP.exe`, and the complete installer will be generated at `dist\PerdangaVSP_Setup.exe`.*

---

<br>

<div align="center">
  <img src="https://raw.githubusercontent.com/PerdangaSoftware/Perdanga-VSP/refs/heads/main/ui/ico/GreenOrange.ico" width="120" alt="Perdanga VSP Logo"/>
   <br><br>
  <h2>Perdanga Forever!</h2>
</div>
