#include "mpv_player.h"
#include "utils.h"
#include <iostream>
#include <fstream>
#include <sstream>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <algorithm>
#include <chrono>

namespace {
    static const char b64_table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    void Base64EncodeAppend(const unsigned char* data, size_t len, std::string& out) {
        size_t start = out.size();
        size_t encodedLen = ((len + 2) / 3) * 4;
        out.resize(start + encodedLen);
        char* p = &out[start];
        for (size_t i = 0; i < len; i += 3) {
            uint32_t octet_a = data[i];
            uint32_t octet_b = (i + 1) < len ? data[i + 1] : 0;
            uint32_t octet_c = (i + 2) < len ? data[i + 2] : 0;
            uint32_t triple = (octet_a << 16) | (octet_b << 8) | octet_c;
            *p++ = b64_table[(triple >> 18) & 0x3F];
            *p++ = b64_table[(triple >> 12) & 0x3F];
            *p++ = (i + 1) < len ? b64_table[(triple >> 6) & 0x3F] : '=';
            *p++ = (i + 2) < len ? b64_table[triple & 0x3F] : '=';
        }
    }

    std::string Base64Encode(const unsigned char* data, size_t len) {
        std::string out;
        Base64EncodeAppend(data, len, out);
        return out;
    }

    bool IsIsoPath(const std::string& path) {
        return path.size() >= 4 && _stricmp(path.c_str() + path.size() - 4, ".iso") == 0;
    }

    // ---------------------------------------------------------------------
    // On-disk thumbnail cache
    // ---------------------------------------------------------------------
    constexpr uint64_t THUMB_CACHE_MAX_BYTES = 300ull * 1024 * 1024;
    constexpr uint64_t THUMB_CACHE_MAX_AGE_SEC = 30ull * 24 * 3600;
    constexpr size_t THUMB_CACHE_MAX_FILE_BYTES = 500000;
    // A black screenshot of the not-yet-decoded video is ~1.5 KB; real frames
    // of even a dark scene stay above 2 KB at this capture size/quality.
    constexpr DWORD THUMB_PLACEHOLDER_MAX_BYTES = 2000;

    uint64_t Fnv1a(const void* data, size_t len, uint64_t hash = 1469598103934665603ull) {
        const unsigned char* bytes = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < len; ++i) {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
        return hash;
    }

    std::wstring ThumbCacheRoot() {
        PWSTR localAppData = NULL;
        std::wstring root;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, NULL, &localAppData))) {
            // The version segment invalidates every cached frame when the
            // capture format (size/quality) changes.
            // v2: lookup validates JPEG signature (not size) so dark frames are
            // cacheable; bump to drop any old black-placeholder entries.
            root = (std::filesystem::path(localAppData) / L"Perdanga VSP" / L"thumb-cache" / L"v2_320x180_q55").wstring();
            CoTaskMemFree(localAppData);
        }
        return root;
    }

    std::wstring ThumbCacheBucketName(double time, bool exact) {
        // Exact frames are keyed at 100 ms; preview/storyboard frames at one
        // second. mpv reports a slightly different duration on every load
        // (tens of ms), which shifts slot centres over time - a coarser key
        // still finds the frame from a previous session instead of recapturing
        // the whole timeline.
        const double scale = exact ? 10.0 : 1.0;
        const long long bucket = static_cast<long long>(std::llround((std::max)(0.0, time) * scale));
        return std::to_wstring(bucket) + (exact ? L"_e_" : L"_k_");
    }

    // Cache directory for one media file, keyed by path + size + mtime. Returns
    // an empty string when the file cannot be stat'ed (network path gone etc.).
    std::wstring BuildThumbCacheDir(const std::string& filePath) {
        const std::wstring root = ThumbCacheRoot();
        if (root.empty()) return std::wstring();

        const std::wstring pathW = Utils::Utf8ToUtf16(filePath);
        WIN32_FILE_ATTRIBUTE_DATA attrs{};
        if (!GetFileAttributesExW(pathW.c_str(), GetFileExInfoStandard, &attrs)) return std::wstring();

        const uint64_t size = (static_cast<uint64_t>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow;
        const uint64_t mtime = (static_cast<uint64_t>(attrs.ftLastWriteTime.dwHighDateTime) << 32) | attrs.ftLastWriteTime.dwLowDateTime;

        uint64_t hash = Fnv1a(filePath.data(), filePath.size());
        hash = Fnv1a(&size, sizeof(size), hash);
        hash = Fnv1a(&mtime, sizeof(mtime), hash);

        wchar_t name[32];
        swprintf_s(name, L"%016llx", hash);
        std::filesystem::path dir = std::filesystem::path(root) / name;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec) return std::wstring();
        return dir.wstring();
    }

    bool ThumbCacheLookup(const std::wstring& dir, double time, bool exact,
                          std::vector<unsigned char>& out, double& actualTime) {
        if (dir.empty()) return false;

        const std::wstring prefix = ThumbCacheBucketName(time, exact);
        WIN32_FIND_DATAW findData{};
        const std::wstring pattern = dir + L"\\" + prefix + L"*.jpg";
        HANDLE hFind = FindFirstFileW(pattern.c_str(), &findData);
        if (hFind == INVALID_HANDLE_VALUE) return false;
        const std::wstring fileName = findData.cFileName;
        FindClose(hFind);

        // <bucket>_<mode>_<actualMs>.jpg
        const size_t lastSep = fileName.rfind(L'_');
        const size_t dot = fileName.rfind(L'.');
        if (lastSep == std::wstring::npos || dot == std::wstring::npos || dot <= lastSep + 1) return false;
        actualTime = static_cast<double>(_wtoi64(fileName.substr(lastSep + 1, dot - lastSep - 1).c_str())) / 1000.0;

        const std::wstring fullPath = dir + L"\\" + fileName;
        HANDLE hFile = CreateFileW(fullPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (hFile == INVALID_HANDLE_VALUE) return false;

        LARGE_INTEGER size{};
        if (!GetFileSizeEx(hFile, &size) || size.QuadPart < 4 || size.QuadPart > static_cast<LONGLONG>(THUMB_CACHE_MAX_FILE_BYTES)) {
            CloseHandle(hFile);
            return false;
        }
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD bytesRead = 0;
        const BOOL ok = ReadFile(hFile, out.data(), static_cast<DWORD>(out.size()), &bytesRead, NULL);
        CloseHandle(hFile);
        // Size is not a validity test here: a dark scene legitimately compresses
        // to a couple of KB. Check the JPEG signature instead.
        if (!ok || bytesRead != out.size() || out[0] != 0xFF || out[1] != 0xD8) {
            out.clear();
            return false;
        }
        return true;
    }

    void ThumbCacheStore(const std::wstring& dir, double time, bool exact, double actualTime,
                         const unsigned char* data, size_t len) {
        if (dir.empty() || !data || len == 0) return;

        const long long actualMs = static_cast<long long>(std::llround((std::max)(0.0, actualTime) * 1000.0));
        const std::wstring fileName = ThumbCacheBucketName(time, exact) + std::to_wstring(actualMs) + L".jpg";
        const std::wstring finalPath = dir + L"\\" + fileName;
        const std::wstring tmpPath = finalPath + L".tmp";

        HANDLE hFile = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
        if (hFile == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        const BOOL ok = WriteFile(hFile, data, static_cast<DWORD>(len), &written, NULL);
        CloseHandle(hFile);
        if (!ok || written != len) {
            DeleteFileW(tmpPath.c_str());
            return;
        }
        MoveFileExW(tmpPath.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }

    void ThumbCacheTrim(const std::wstring& root, uint64_t maxBytes, uint64_t maxAgeSec) {
        if (root.empty()) return;

        std::error_code ec;
        if (!std::filesystem::exists(root, ec)) return;

        struct Entry {
            std::filesystem::path path;
            uint64_t size = 0;
            std::filesystem::file_time_type mtime{};
        };
        std::vector<Entry> entries;
        uint64_t total = 0;
        const auto now = std::filesystem::file_time_type::clock::now();
        const auto maxAge = std::chrono::seconds(static_cast<long long>(maxAgeSec));

        for (auto it = std::filesystem::recursive_directory_iterator(
                 root, std::filesystem::directory_options::skip_permission_denied, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code fileEc;
            if (!it->is_regular_file(fileEc)) continue;
            const uint64_t size = static_cast<uint64_t>(it->file_size(fileEc));
            const auto mtime = it->last_write_time(fileEc);
            if (fileEc) continue;
            if (now - mtime > maxAge) {
                std::error_code delEc;
                std::filesystem::remove(it->path(), delEc);
                continue;
            }
            entries.push_back({ it->path(), size, mtime });
            total += size;
        }

        if (total <= maxBytes || entries.empty()) return;
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            return a.mtime < b.mtime;
        });
        for (const auto& entry : entries) {
            if (total <= maxBytes) break;
            std::error_code delEc;
            if (std::filesystem::remove(entry.path, delEc)) total -= entry.size;
        }
    }
}

MpvPlayer::MpvPlayer() {}

MpvPlayer::~MpvPlayer() {
    Destroy();
}

void MpvPlayer::ApplyHighFidelityRenderProfiles() {
    if (!m_mpv) return;

    mpv_set_option_string(m_mpv, "vo", "gpu");
    mpv_set_option_string(m_mpv, "gpu-api", "d3d11");
    mpv_set_option_string(m_mpv, "gpu-context", "d3d11");
    mpv_set_option_string(m_mpv, "d3d11-flip", "yes");
    mpv_set_option_string(m_mpv, "d3d11-sync-interval", "1");
    mpv_set_option_string(m_mpv, "d3d11-exclusive-fs", "no");

    mpv_set_option_string(m_mpv, "hwdec", "auto");
    mpv_set_option_string(m_mpv, "vd-lavc-threads", "0");
    mpv_set_option_string(m_mpv, "vd-lavc-fast", "yes");
    mpv_set_option_string(m_mpv, "vd-lavc-dr", "yes");

    mpv_set_option_string(m_mpv, "framedrop", "vo");
    mpv_set_option_string(m_mpv, "hr-seek-framedrop", "yes");

    mpv_set_option_string(m_mpv, "scale", "spline36");
    mpv_set_option_string(m_mpv, "scale-antiring", "0.7");
    mpv_set_option_string(m_mpv, "cscale", "spline36");
    mpv_set_option_string(m_mpv, "cscale-antiring", "0.7");
    mpv_set_option_string(m_mpv, "dscale", "mitchell");
    mpv_set_option_string(m_mpv, "correct-downscaling", "yes");
    mpv_set_option_string(m_mpv, "linear-downscaling", "yes");
    mpv_set_option_string(m_mpv, "sigmoid-upscaling", "yes");

    mpv_set_option_string(m_mpv, "fbo-format", "rgba16f");
    mpv_set_option_string(m_mpv, "target-colorspace-hint", "no");
    mpv_set_option_string(m_mpv, "tone-mapping", "bt.2446a");

    mpv_set_option_string(m_mpv, "deband", "yes");
    mpv_set_option_string(m_mpv, "deband-iterations", "2");
    mpv_set_option_string(m_mpv, "deband-threshold", "48");
    mpv_set_option_string(m_mpv, "deband-range", "16");
    mpv_set_option_string(m_mpv, "deband-grain", "32");

    mpv_set_option_string(m_mpv, "video-sync", "display-resample");
    mpv_set_option_string(m_mpv, "interpolation", "yes");
    mpv_set_option_string(m_mpv, "tscale", "oversample");
    mpv_set_option_string(m_mpv, "hr-seek", "yes");
    mpv_set_option_string(m_mpv, "hr-seek-framedrop", "yes");

    mpv_set_option_string(m_mpv, "sub-font", "Segoe UI");
    mpv_set_option_string(m_mpv, "sub-font-size", "44");
    mpv_set_option_string(m_mpv, "sub-border-size", "2.4");
    mpv_set_option_string(m_mpv, "sub-shadow-offset", "1.0");
    mpv_set_option_string(m_mpv, "sub-auto", "fuzzy");

    PWSTR localAppData = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, NULL, &localAppData))) {
        std::filesystem::path cacheDir = std::filesystem::path(localAppData) / L"Perdanga VSP" / L"shader-cache";
        CoTaskMemFree(localAppData);
        std::error_code ec;
        std::filesystem::create_directories(cacheDir, ec);
        std::string cacheDirUtf8 = Utils::Utf16ToUtf8(cacheDir.wstring());
        mpv_set_option_string(m_mpv, "gpu-shader-cache-dir", cacheDirUtf8.c_str());
    }

    mpv_set_option_string(m_mpv, "cache", "yes");
    // Large-file tuning: 32 MiB forward was only ~2 s at 4K remux bitrates.
    // These are upper bounds, not preallocations (mpv grows the queues on demand).
    mpv_set_option_string(m_mpv, "demuxer-max-bytes", "536870912");   // 512 MiB
    mpv_set_option_string(m_mpv, "demuxer-max-back-bytes", "134217728"); // 128 MiB
    mpv_set_option_string(m_mpv, "demuxer-readahead-secs", "60");
    mpv_set_option_string(m_mpv, "demuxer-lavf-buffersize", "2097152"); // 2 MiB
    mpv_set_option_string(m_mpv, "audio-buffer", "0.2");
    mpv_set_option_string(m_mpv, "audio-pitch-correction", "yes");
    mpv_set_option_string(m_mpv, "volume-max", "150");

    mpv_set_option_string(m_mpv, "keepaspect", "yes");
    mpv_set_option_string(m_mpv, "keepaspect-window", "no");
    mpv_set_option_string(m_mpv, "panscan", "0.0");
    mpv_set_option_string(m_mpv, "title", "Perdanga VSP");
    mpv_set_option_string(m_mpv, "keep-open", "yes");
    mpv_set_option_string(m_mpv, "idle", "yes");
    mpv_set_option_string(m_mpv, "osc", "no");
    mpv_set_option_string(m_mpv, "osd-bar", "no");
}

bool MpvPlayer::Initialize(HWND videoHwnd) {
    if (m_mpv) return true;

    m_mpv = mpv_create();
    if (!m_mpv) return false;

    int64_t wid = (int64_t)(intptr_t)videoHwnd;
    mpv_set_option(m_mpv, "wid", MPV_FORMAT_INT64, &wid);

    ApplyHighFidelityRenderProfiles();

    if (mpv_initialize(m_mpv) < 0) {
        mpv_destroy(m_mpv);
        m_mpv = nullptr;
        return false;
    }

    // Use typed formats so the property handlers actually see DOUBLE/FLAG/INT64
    // values. track-list/chapter-list stay NODE because they are serialized to JSON.
    ObserveProperty("time-pos", MPV_FORMAT_DOUBLE);
    ObserveProperty("duration", MPV_FORMAT_DOUBLE);
    ObserveProperty("pause", MPV_FORMAT_FLAG);
    ObserveProperty("track-list", MPV_FORMAT_NODE);
    ObserveProperty("chapter-list", MPV_FORMAT_NODE);
    ObserveProperty("volume", MPV_FORMAT_DOUBLE);
    ObserveProperty("speed", MPV_FORMAT_DOUBLE);
    ObserveProperty("eof-reached", MPV_FORMAT_FLAG);
    ObserveProperty("sub-delay", MPV_FORMAT_DOUBLE);
    ObserveProperty("container-fps", MPV_FORMAT_DOUBLE);
    ObserveProperty("fps", MPV_FORMAT_DOUBLE);
    ObserveProperty("estimated-vf-fps", MPV_FORMAT_DOUBLE);
    ObserveProperty("dwidth", MPV_FORMAT_INT64);
    ObserveProperty("dheight", MPV_FORMAT_INT64);

    m_thumbMpv = mpv_create();
    if (m_thumbMpv) {
        mpv_set_option_string(m_thumbMpv, "vo", "null");
        mpv_set_option_string(m_thumbMpv, "audio", "no");
        mpv_set_option_string(m_thumbMpv, "sub", "no");
        mpv_set_option_string(m_thumbMpv, "aid", "no");
        mpv_set_option_string(m_thumbMpv, "sid", "no");
        mpv_set_option_string(m_thumbMpv, "secondary-sid", "no");
        mpv_set_option_string(m_thumbMpv, "pause", "yes");
        mpv_set_option_string(m_thumbMpv, "idle", "yes");
        mpv_set_option_string(m_thumbMpv, "vf", "scale=w=320:h=180:force_original_aspect_ratio=decrease");
        mpv_set_option_string(m_thumbMpv, "hwdec", "no");
        mpv_set_option_string(m_thumbMpv, "sws-scaler", "fast-bilinear");
        mpv_set_option_string(m_thumbMpv, "sws-fast", "yes");
        mpv_set_option_string(m_thumbMpv, "scale", "bilinear");
        mpv_set_option_string(m_thumbMpv, "cscale", "bilinear");
        mpv_set_option_string(m_thumbMpv, "dscale", "bilinear");
        mpv_set_option_string(m_thumbMpv, "deband", "no");
        mpv_set_option_string(m_thumbMpv, "interpolation", "no");
        mpv_set_option_string(m_thumbMpv, "video-sync", "audio");
        mpv_set_option_string(m_thumbMpv, "demuxer-max-bytes", "268435456"); // 256 MiB
        mpv_set_option_string(m_thumbMpv, "demuxer-max-back-bytes", "16777216");
        mpv_set_option_string(m_thumbMpv, "demuxer-readahead-secs", "5");
        mpv_set_option_string(m_thumbMpv, "demuxer-lavf-buffersize", "2097152");
        mpv_set_option_string(m_thumbMpv, "demuxer-mkv-probe-start-time", "no");
        mpv_set_option_string(m_thumbMpv, "vd-lavc-threads", "6");
        mpv_set_option_string(m_thumbMpv, "vd-lavc-fast", "yes");
        mpv_set_option_string(m_thumbMpv, "vd-lavc-skiploopfilter", "all");
        mpv_set_option_string(m_thumbMpv, "vd-lavc-dr", "yes");
        mpv_set_option_string(m_thumbMpv, "framedrop", "yes");
        mpv_set_option_string(m_thumbMpv, "hr-seek", "no");
        mpv_set_option_string(m_thumbMpv, "hr-seek-framedrop", "yes");
        mpv_set_option_string(m_thumbMpv, "screenshot-format", "jpeg");
        mpv_set_option_string(m_thumbMpv, "screenshot-jpeg-quality", "55");
        mpv_set_option_string(m_thumbMpv, "screenshot-high-bit-depth", "no");
        mpv_set_option_string(m_thumbMpv, "osc", "no");
        mpv_set_option_string(m_thumbMpv, "osd-bar", "no");

        if (mpv_initialize(m_thumbMpv) < 0) {
            mpv_destroy(m_thumbMpv);
            m_thumbMpv = nullptr;
        }
    }

    std::error_code ec;
    std::filesystem::path tempBase = std::filesystem::temp_directory_path(ec);
    if (ec) {
        tempBase = std::filesystem::path(L".");
        ec.clear();
    }
    std::filesystem::path tempDir = tempBase / (L"PerdangaVSP_Thumbs_" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(tempDir, ec);
    m_tempThumbDirW = tempDir.wstring();
    m_tempThumbPathW = (tempDir / "thumb_worker.jpg").wstring();
    m_tempThumbPath = Utils::Utf16ToUtf8(m_tempThumbPathW);

    m_running.store(true, std::memory_order_release);
    m_eventThread = std::thread(&MpvPlayer::EventLoop, this);
    m_thumbThread = std::thread(&MpvPlayer::ThumbnailLoop, this);
    SetThreadPriority(m_thumbThread.native_handle(), THREAD_PRIORITY_NORMAL);
    return true;
}

void MpvPlayer::Destroy() {
    m_running.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_thumbMutex);
        m_thumbCv.notify_all();
    }
    if (m_mpv) mpv_wakeup(m_mpv);
    if (m_thumbMpv) mpv_wakeup(m_thumbMpv);

    if (m_eventThread.joinable()) m_eventThread.join();
    if (m_thumbThread.joinable()) m_thumbThread.join();

    if (m_thumbMpv) {
        mpv_destroy(m_thumbMpv);
        m_thumbMpv = nullptr;
    }
    if (m_thumbHwnd) {
        DestroyWindow(m_thumbHwnd);
        m_thumbHwnd = NULL;
    }
    if (m_mpv) {
        mpv_destroy(m_mpv);
        m_mpv = nullptr;
    }

    std::error_code ec;
    std::filesystem::remove_all(m_tempThumbDirW, ec);
}

void MpvPlayer::SetEventCallback(EventCallback cb) {
    std::lock_guard<std::mutex> lock(m_cbMutex);
    m_eventCallback = std::move(cb);
}

void MpvPlayer::LoadFile(const std::string& filePath) {
    if (!m_mpv) return;

    const bool isIso = IsIsoPath(filePath);
    {
        std::lock_guard<std::mutex> lock(m_isoMutex);
        m_isoPath = isIso ? filePath : std::string();
        m_isoAttempt = isIso ? 0 : -1;
        m_isoFileLoaded = false;
    }
    if (isIso) {
        // libbluray/libdvdread accept an ISO image path as the disc device, so a
        // plain loadfile may fail; RetryIsoLoadAfterError() falls back to bd://
        // and then dvd://.
        mpv_set_property_string(m_mpv, "bluray-device", filePath.c_str());
        mpv_set_property_string(m_mpv, "dvd-device", filePath.c_str());
    }

    const char* cmd[] = { "loadfile", filePath.c_str(), "replace", NULL };
    mpv_command_async(m_mpv, 0, cmd);

    if (m_thumbMpv) {
        // File identity for the on-disk cache (path + size + mtime); built
        // outside the mutex because it hits the filesystem.
        std::wstring cacheDir = BuildThumbCacheDir(filePath);

        std::lock_guard<std::mutex> lock(m_thumbMutex);
        m_thumbQueue.clear();
        m_thumbCacheDirW = std::move(cacheDir);
        // Invalidate any frame the worker is still producing for the old file.
        m_thumbGeneration.fetch_add(1, std::memory_order_relaxed);
        const char* tcmd[] = { "loadfile", filePath.c_str(), "replace", NULL };
        mpv_command_async(m_thumbMpv, 0, tcmd);
        mpv_set_property_string(m_thumbMpv, "pause", "yes");
    }
}

bool MpvPlayer::RetryIsoLoadAfterError() {
    std::lock_guard<std::mutex> lock(m_isoMutex);
    if (m_isoPath.empty() || m_isoFileLoaded || m_isoAttempt < 0) return false;
    if (m_isoAttempt >= 2) {
        m_isoAttempt = -1;
        return false;
    }

    ++m_isoAttempt;
    const char* target = (m_isoAttempt == 1) ? "bd://" : "dvd://";
    const char* cmd[] = { "loadfile", target, "replace", NULL };
    mpv_command_async(m_mpv, 0, cmd);
    return true;
}

void MpvPlayer::RequestThumbnail(double time, bool exact, uint64_t reqId, int priority) {
    priority = (std::max)(0, (std::min)(2, priority));
    {
        std::lock_guard<std::mutex> lock(m_thumbMutex);
        if (priority == 0) {
            // Hover requests supersede each other: only the newest one matters.
            m_thumbQueue.erase(std::remove_if(m_thumbQueue.begin(), m_thumbQueue.end(),
                [](const ThumbRequest& request) { return request.priority == 0; }),
                m_thumbQueue.end());
            if (reqId > 0) {
                m_latestHighReqId.store(reqId, std::memory_order_relaxed);
            }
        } else {
            // Drop duplicate low-priority work for the same position.
            for (auto it = m_thumbQueue.begin(); it != m_thumbQueue.end(); ) {
                if (it->priority == priority && it->exact == exact && std::abs(it->time - time) < 0.1) {
                    it = m_thumbQueue.erase(it);
                } else {
                    ++it;
                }
            }
        }

        if (m_thumbQueue.size() >= 32) {
            m_thumbQueue.erase(m_thumbQueue.begin());
        }
        m_thumbQueue.push_back(ThumbRequest{ time, exact, reqId, priority });
    }
    m_thumbCv.notify_one();
}

bool MpvPlayer::GetVideoDimensions(int& width, int& height) const {
    width = m_videoWidth.load(std::memory_order_relaxed);
    height = m_videoHeight.load(std::memory_order_relaxed);
    if (width > 0 && height > 0) return true;
    if (m_mpv) {
        int64_t w = 0, h = 0;
        if (mpv_get_property(m_mpv, "dwidth", MPV_FORMAT_INT64, &w) >= 0 &&
            mpv_get_property(m_mpv, "dheight", MPV_FORMAT_INT64, &h) >= 0 &&
            w > 0 && h > 0) {
            width = static_cast<int>(w);
            height = static_cast<int>(h);
            return true;
        }
    }
    return false;
}

void MpvPlayer::ThumbnailLoop() {
    // Trim the disk cache once, before any frame work starts.
    ThumbCacheTrim(ThumbCacheRoot(), THUMB_CACHE_MAX_BYTES, THUMB_CACHE_MAX_AGE_SEC);

    while (m_running.load(std::memory_order_acquire)) {
        ThumbRequest request;
        uint64_t generation = 0;
        std::wstring cacheDir;
        {
            std::unique_lock<std::mutex> lock(m_thumbMutex);
            m_thumbCv.wait(lock, [this]() {
                return !m_running.load(std::memory_order_acquire) || !m_thumbQueue.empty();
            });
            if (!m_running.load(std::memory_order_acquire)) break;

            // Highest priority wins (0 = hover, 1 = prefetch, 2 = storyboard);
            // within a priority the newest request wins.
            size_t best = 0;
            for (size_t i = 1; i < m_thumbQueue.size(); ++i) {
                const ThumbRequest& candidate = m_thumbQueue[i];
                const ThumbRequest& current = m_thumbQueue[best];
                if (candidate.priority < current.priority ||
                    (candidate.priority == current.priority && candidate.reqId > current.reqId)) {
                    best = i;
                }
            }
            request = m_thumbQueue[best];
            m_thumbQueue.erase(m_thumbQueue.begin() + static_cast<std::ptrdiff_t>(best));
            generation = m_thumbGeneration.load(std::memory_order_relaxed);
            cacheDir = m_thumbCacheDirW;
        }

        if (!m_thumbMpv || request.time < 0) continue;

        const double targetTime = request.time;
        const bool isExact = request.exact;
        const uint64_t targetReqId = request.reqId;

        std::ostringstream ss;
        ss.precision(3);
        ss << std::fixed << targetTime;
        const std::string timeStr = ss.str();
        const char* seekMode = isExact ? "absolute+exact" : "absolute+keyframes";
        const char* seekCmd[] = { "seek", timeStr.c_str(), seekMode, NULL };
        const char* ssCmd[] = { "screenshot-to-file", m_tempThumbPath.c_str(), "video", NULL };

        // A request must not be published once a newer hover arrived (which
        // supersedes even a queued prefetch) or the file changed underneath us.
        auto isStale = [&]() {
            const uint64_t latestHigh = m_latestHighReqId.load(std::memory_order_relaxed);
            return m_thumbGeneration.load(std::memory_order_relaxed) != generation ||
                   (targetReqId > 0 && latestHigh > targetReqId) ||
                   !m_running.load(std::memory_order_acquire);
        };

        auto emitFrame = [&](const unsigned char* data, size_t len, double actualTime) {
            std::ostringstream actualSs;
            actualSs.precision(3);
            actualSs << std::fixed << actualTime;

            std::string jsonStr;
            jsonStr.reserve(len * 2 + 160);
            jsonStr += "{\"type\":\"thumbnail-ready\",\"reqId\":";
            jsonStr += std::to_string(targetReqId);
            jsonStr += ",\"time\":";
            jsonStr += actualSs.str();
            jsonStr += ",\"requestedTime\":";
            jsonStr += timeStr;
            jsonStr += ",\"data\":\"data:image/jpeg;base64,";
            Base64EncodeAppend(data, len, jsonStr);
            jsonStr += "\"}";

            std::lock_guard<std::mutex> lock(m_cbMutex);
            if (m_eventCallback) {
                m_eventCallback(jsonStr);
            }
        };

        // 1) Memory of the previous sessions: serve from disk without seeking.
        {
            double cachedActual = 0.0;
            std::vector<unsigned char> cachedBytes;
            if (!isStale() && ThumbCacheLookup(cacheDir, targetTime, isExact, cachedBytes, cachedActual)) {
                if (isStale()) continue;
                emitFrame(cachedBytes.data(), cachedBytes.size(), cachedActual);
                continue;
            }
        }

        bool frameReady = false;
        for (int attempt = 0; attempt < 3 && !frameReady; ++attempt) {
            if (isStale()) break;

            // Drop events left over from the previous request: an extra
            // PLAYBACK_RESTART would otherwise be mistaken for this seek's and
            // make the frame look like it landed at the old position.
            while (true) {
                mpv_event* stale = mpv_wait_event(m_thumbMpv, 0);
                if (!stale || stale->event_id == MPV_EVENT_NONE) break;
            }

            int seekRc = mpv_command(m_thumbMpv, seekCmd);
            if (seekRc < 0) {
                // A seek racing the thumbnail instance's loadfile fails with
                // MPV_ERROR_COMMAND (-12); wait for the load and retry once.
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                continue;
            }

            // The deadline starts after the command returns: for exact seeks
            // mpv_command can itself block until the seek is processed.
            const ULONGLONG seekStart = GetTickCount64();
            const ULONGLONG deadline = seekStart + (isExact ? 3000 : 1500);
            bool seekOk = false;
            while (GetTickCount64() < deadline) {
                if (isStale()) break;
                mpv_event* ev = mpv_wait_event(m_thumbMpv, 0.01);
                if (!m_running.load(std::memory_order_acquire)) break;
                if (ev && ev->event_id == MPV_EVENT_PLAYBACK_RESTART) {
                    seekOk = true;
                    break;
                }
            }

            if (!seekOk) break;
            if (isStale()) break;

            double actualTime = targetTime;
            mpv_get_property(m_thumbMpv, "time-pos", MPV_FORMAT_DOUBLE, &actualTime);

            // A seek issued while the thumbnail instance is still loading the
            // file can be answered by the load's own PLAYBACK_RESTART: the
            // property then still reads the start of the file. Wait for the
            // load to settle and seek again instead of capturing frame 0.
            const bool landedFarFromTarget =
                std::abs(actualTime - targetTime) > (isExact ? 1.0 : 15.0);
            const bool loadRace = targetTime > 2.0 && actualTime < 1.0;
            if (landedFarFromTarget || loadRace) {
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
                continue;
            }

            for (int shotAttempt = 0; shotAttempt < 3 && !frameReady; ++shotAttempt) {
                if (isStale()) break;

                // Never read a frame left over from a previous request if this
                // screenshot fails to write a new file.
                DeleteFileW(m_tempThumbPathW.c_str());
                if (mpv_command(m_thumbMpv, ssCmd) < 0) break;
                if (isStale()) break;

                HANDLE hFile = CreateFileW(m_tempThumbPathW.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
                if (hFile == INVALID_HANDLE_VALUE) break;

                DWORD fileSize = GetFileSize(hFile, NULL);
                bool haveFrame = false;
                if (fileSize > 0 && fileSize < THUMB_CACHE_MAX_FILE_BYTES) {
                    m_thumbBuffer.resize(fileSize);
                    DWORD bytesRead = 0;
                    if (ReadFile(hFile, m_thumbBuffer.data(), fileSize, &bytesRead, NULL) && bytesRead == fileSize) {
                        if (isStale()) {
                            CloseHandle(hFile);
                            break;
                        }
                        // A screenshot taken before mpv has decoded the new
                        // position is a ~1.5 KB black placeholder. Real dark
                        // frames are larger (>= 2 KB at this capture size). Do
                        // not store a placeholder - a missing thumb is better
                        // than a wrong cached one.
                        if (fileSize >= THUMB_PLACEHOLDER_MAX_BYTES) {
                            ThumbCacheStore(cacheDir, targetTime, isExact, actualTime, m_thumbBuffer.data(), bytesRead);
                            emitFrame(m_thumbBuffer.data(), bytesRead, actualTime);
                            haveFrame = true;
                        }
                    }
                }
                CloseHandle(hFile);
                if (haveFrame) {
                    frameReady = true;
                } else if (shotAttempt < 2) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(60));
                }
            }
        }
    }
}

void MpvPlayer::Command(const std::vector<std::string>& args) {
    if (!m_mpv || args.empty()) return;
    std::vector<const char*> cargs;
    cargs.reserve(args.size() + 1);
    for (const auto& a : args) cargs.push_back(a.c_str());
    cargs.push_back(NULL);
    mpv_command_async(m_mpv, 0, cargs.data());
}

void MpvPlayer::Seek(double time, bool absolute, bool exact) {
    if (!m_mpv) return;
    std::ostringstream ss;
    ss.precision(3);
    ss << std::fixed << time;
    std::string timeStr = ss.str();
    std::string mode = absolute ? (exact ? "absolute+exact" : "absolute+keyframes")
                                : (exact ? "relative+exact" : "relative+keyframes");
    const char* cmd[] = { "seek", timeStr.c_str(), mode.c_str(), NULL };
    mpv_command_async(m_mpv, 0, cmd);
    if (IsPaused()) {
        const char* redrawCmd[] = { "redraw", NULL };
        mpv_command_async(m_mpv, 0, redrawCmd);
    }
}

void MpvPlayer::SetProperty(const std::string& name, const std::string& value) {
    if (!m_mpv) return;
    mpv_set_property_string(m_mpv, name.c_str(), value.c_str());
}

void MpvPlayer::SetPropertyBool(const std::string& name, bool value) {
    if (!m_mpv) return;
    int v = value ? 1 : 0;
    mpv_set_property(m_mpv, name.c_str(), MPV_FORMAT_FLAG, &v);
    if (name == "pause") {
        m_isPaused.store(value, std::memory_order_relaxed);
    }
}

void MpvPlayer::SetPropertyDouble(const std::string& name, double value) {
    if (!m_mpv) return;
    mpv_set_property(m_mpv, name.c_str(), MPV_FORMAT_DOUBLE, &value);
}

void MpvPlayer::ObserveProperty(const std::string& name, mpv_format format) {
    if (!m_mpv) return;
    mpv_observe_property(m_mpv, 0, name.c_str(), format);
}

std::string MpvPlayer::NodeToJson(const mpv_node* node) {
    if (!node) return "null";
    switch (node->format) {
        case MPV_FORMAT_STRING:
            return "\"" + Utils::EscapeJson(node->u.string ? node->u.string : "") + "\"";
        case MPV_FORMAT_FLAG:
            return node->u.flag ? "true" : "false";
        case MPV_FORMAT_INT64:
            return std::to_string(node->u.int64);
        case MPV_FORMAT_DOUBLE:
            return std::to_string(node->u.double_);
        case MPV_FORMAT_NODE_ARRAY: {
            std::string s;
            s.reserve(64);
            s += "[";
            for (int i = 0; i < node->u.list->num; i++) {
                if (i > 0) s += ",";
                s += NodeToJson(&node->u.list->values[i]);
            }
            s += "]";
            return s;
        }
        case MPV_FORMAT_NODE_MAP: {
            std::string s;
            s.reserve(128);
            s += "{";
            for (int i = 0; i < node->u.list->num; i++) {
                if (i > 0) s += ",";
                s += "\"" + Utils::EscapeJson(node->u.list->keys[i]) + "\":" + NodeToJson(&node->u.list->values[i]);
            }
            s += "}";
            return s;
        }
        default:
            return "null";
    }
}

void MpvPlayer::EventLoop() {
    while (m_running.load(std::memory_order_acquire)) {
        mpv_event* event = mpv_wait_event(m_mpv, -1);
        if (!m_running.load(std::memory_order_acquire) || !event || event->event_id == MPV_EVENT_NONE) {
            continue;
        }

        std::string jsonStr;
        if (event->event_id == MPV_EVENT_PROPERTY_CHANGE) {
            mpv_event_property* prop = static_cast<mpv_event_property*>(event->data);
            if (prop && prop->name) {
                if (strcmp(prop->name, "time-pos") == 0) {
                    if (prop->format == MPV_FORMAT_DOUBLE && prop->data) {
                        double curTime = *static_cast<double*>(prop->data);
                        ULONGLONG now = GetTickCount64();
                        if (std::abs(curTime - m_lastReportedTime) < 0.05 && (now - m_lastTimeReportTick) < 33) {
                            continue;
                        }
                        m_lastReportedTime = curTime;
                        m_lastTimeReportTick = now;
                    }
                } else if (strcmp(prop->name, "dwidth") == 0) {
                    if (prop->format == MPV_FORMAT_INT64 && prop->data) {
                        m_videoWidth.store(static_cast<int>(*static_cast<int64_t*>(prop->data)), std::memory_order_relaxed);
                    }
                } else if (strcmp(prop->name, "dheight") == 0) {
                    if (prop->format == MPV_FORMAT_INT64 && prop->data) {
                        m_videoHeight.store(static_cast<int>(*static_cast<int64_t*>(prop->data)), std::memory_order_relaxed);
                    }
                }

                std::string valStr;
                if (!prop->data) {
                    // Property temporarily unavailable (e.g. duration before load).
                    valStr = "null";
                } else if (prop->format == MPV_FORMAT_NODE) {
                    valStr = NodeToJson(static_cast<mpv_node*>(prop->data));
                } else if (prop->format == MPV_FORMAT_DOUBLE) {
                    valStr = std::to_string(*static_cast<double*>(prop->data));
                } else if (prop->format == MPV_FORMAT_FLAG) {
                    bool flagVal = (*static_cast<int*>(prop->data)) != 0;
                    valStr = flagVal ? "true" : "false";
                    if (strcmp(prop->name, "pause") == 0) {
                        m_isPaused.store(flagVal, std::memory_order_relaxed);
                    }
                } else if (prop->format == MPV_FORMAT_INT64) {
                    valStr = std::to_string(*static_cast<int64_t*>(prop->data));
                } else if (prop->format == MPV_FORMAT_STRING) {
                    valStr = "\"" + Utils::EscapeJson(static_cast<const char*>(prop->data)) + "\"";
                } else {
                    valStr = "null";
                }

                if (strcmp(prop->name, "track-list") == 0 || strcmp(prop->name, "chapter-list") == 0) {
                    valStr = "\"" + Utils::EscapeJson(valStr) + "\"";
                }

                jsonStr.reserve(64 + strlen(prop->name) + valStr.length());
                jsonStr += "{\"type\":\"property-change\",\"name\":\"";
                jsonStr += prop->name;
                jsonStr += "\",\"value\":";
                jsonStr += valStr;
                jsonStr += "}";
            }
        } else if (event->event_id == MPV_EVENT_FILE_LOADED) {
            {
                std::lock_guard<std::mutex> lock(m_isoMutex);
                m_isoFileLoaded = true;
                m_isoAttempt = -1;
                m_isoPath.clear();
            }
            m_lastReportedTime = -1.0;
            int64_t w = 0, h = 0;
            if (mpv_get_property(m_mpv, "dwidth", MPV_FORMAT_INT64, &w) >= 0) {
                m_videoWidth.store(static_cast<int>(w), std::memory_order_relaxed);
            }
            if (mpv_get_property(m_mpv, "dheight", MPV_FORMAT_INT64, &h) >= 0) {
                m_videoHeight.store(static_cast<int>(h), std::memory_order_relaxed);
            }
            jsonStr = "{\"type\":\"file-loaded\"}";
        } else if (event->event_id == MPV_EVENT_END_FILE) {
            mpv_event_end_file* eef = static_cast<mpv_event_end_file*>(event->data);
            const int endReason = eef ? eef->reason : 0;
            // A failed ISO probe is invisible: retry as Blu-ray, then DVD, before
            // reporting a playback error to the UI.
            if (endReason == MPV_END_FILE_REASON_ERROR && RetryIsoLoadAfterError()) {
                continue;
            }
            jsonStr = "{\"type\":\"end-file\",\"reason\":" + std::to_string(endReason) + "}";
        }

        if (!jsonStr.empty()) {
            std::lock_guard<std::mutex> lock(m_cbMutex);
            if (m_eventCallback) {
                m_eventCallback(jsonStr);
            }
        }
    }
}
