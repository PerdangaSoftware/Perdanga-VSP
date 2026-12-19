#include "mpv_player.h"
#include "utils.h"
#include <iostream>
#include <fstream>
#include <sstream>
#include <cmath>
#include <cstring>
#include <chrono>
#include <queue>
#include <filesystem>
#include <algorithm>

namespace {
    std::vector<double> BuildProgressiveSlots(double duration) {
        std::vector<double> result;
        if (duration <= 0.25) return result;

        double step = (std::max)(1.0, duration / 120.0);
        int totalSlots = static_cast<int>(std::ceil(duration / step));
        if (totalSlots < 10) totalSlots = 10;
        if (totalSlots > 120) totalSlots = 120;
        double actualStep = duration / static_cast<double>(totalSlots);
        double maxSeek = (std::max)(0.0, duration - 0.15);

        std::vector<double> slotTimes(totalSlots);
        for (int i = 0; i < totalSlots; ++i) {
            double t = (static_cast<double>(i) + 0.5) * actualStep;
            slotTimes[i] = std::clamp(t, 0.0, maxSeek);
        }

        std::vector<bool> visited(totalSlots, false);
        auto pushSlot = [&](int idx) {
            if (idx >= 0 && idx < totalSlots && !visited[idx]) {
                visited[idx] = true;
                result.push_back(slotTimes[idx]);
            }
        };

        result.reserve(totalSlots);
        pushSlot(0);
        pushSlot(totalSlots - 1);

        std::queue<std::pair<int, int>> ranges;
        if (totalSlots > 2) {
            ranges.push({ 0, totalSlots - 1 });
        }
        while (!ranges.empty()) {
            auto [lo, hi] = ranges.front();
            ranges.pop();
            if (hi - lo <= 1) continue;
            int mid = lo + (hi - lo) / 2;
            pushSlot(mid);
            if (mid - lo > 1) ranges.push({ lo, mid });
            if (hi - mid > 1) ranges.push({ mid, hi });
        }

        return result;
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
    mpv_set_option_string(m_mpv, "demuxer-max-bytes", "33554432");
    mpv_set_option_string(m_mpv, "demuxer-max-back-bytes", "8388608");
    mpv_set_option_string(m_mpv, "demuxer-readahead-secs", "20");
    mpv_set_option_string(m_mpv, "demuxer-lavf-buffersize", "524288");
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

    ObserveProperty("time-pos");
    ObserveProperty("duration");
    ObserveProperty("pause");
    ObserveProperty("track-list");
    ObserveProperty("chapter-list");
    ObserveProperty("volume");
    ObserveProperty("speed");
    ObserveProperty("eof-reached");
    ObserveProperty("sub-delay");
    ObserveProperty("container-fps");
    ObserveProperty("fps");
    ObserveProperty("estimated-vf-fps");
    ObserveProperty("dwidth");
    ObserveProperty("dheight");

    m_thumbMpv = mpv_create();
    if (m_thumbMpv) {
        mpv_set_option_string(m_thumbMpv, "vo", "null");
        mpv_set_option_string(m_thumbMpv, "config", "no");
        mpv_set_option_string(m_thumbMpv, "load-scripts", "no");
        mpv_set_option_string(m_thumbMpv, "ytdl", "no");
        mpv_set_option_string(m_thumbMpv, "load-auto-profiles", "no");
        mpv_set_option_string(m_thumbMpv, "msg-level", "all=no");
        mpv_set_option_string(m_thumbMpv, "audio", "no");
        mpv_set_option_string(m_thumbMpv, "sub", "no");
        mpv_set_option_string(m_thumbMpv, "aid", "no");
        mpv_set_option_string(m_thumbMpv, "sid", "no");
        mpv_set_option_string(m_thumbMpv, "secondary-sid", "no");
        mpv_set_option_string(m_thumbMpv, "pause", "yes");
        mpv_set_option_string(m_thumbMpv, "idle", "yes");
        mpv_set_option_string(m_thumbMpv, "keep-open", "always");
        mpv_set_option_string(m_thumbMpv, "vf", "scale=w=320:h=180:force_original_aspect_ratio=decrease");
        mpv_set_option_string(m_thumbMpv, "hwdec", "no");
        mpv_set_option_string(m_thumbMpv, "sws-scaler", "fast-bilinear");
        mpv_set_option_string(m_thumbMpv, "sws-fast", "yes");
        mpv_set_option_string(m_thumbMpv, "video-sync", "desync");
        mpv_set_option_string(m_thumbMpv, "cache", "yes");
        mpv_set_option_string(m_thumbMpv, "demuxer-max-bytes", "16777216");
        mpv_set_option_string(m_thumbMpv, "demuxer-max-back-bytes", "4194304");
        mpv_set_option_string(m_thumbMpv, "demuxer-readahead-secs", "0");
        mpv_set_option_string(m_thumbMpv, "demuxer-lavf-buffersize", "1048576");
        mpv_set_option_string(m_thumbMpv, "demuxer-mkv-probe-start-time", "no");
        mpv_set_option_string(m_thumbMpv, "vd-lavc-threads", "4");
        mpv_set_option_string(m_thumbMpv, "vd-lavc-fast", "yes");
        mpv_set_option_string(m_thumbMpv, "vd-lavc-skiploopfilter", "all");
        mpv_set_option_string(m_thumbMpv, "vd-lavc-dr", "yes");
        mpv_set_option_string(m_thumbMpv, "vd-lavc-software-fallback", "1");
        mpv_set_option_string(m_thumbMpv, "hr-seek", "no");
        mpv_set_option_string(m_thumbMpv, "hr-seek-framedrop", "yes");
        mpv_set_option_string(m_thumbMpv, "screenshot-high-bit-depth", "no");
        mpv_set_option_string(m_thumbMpv, "osc", "no");
        mpv_set_option_string(m_thumbMpv, "osd-bar", "no");

        if (mpv_initialize(m_thumbMpv) < 0) {
            mpv_destroy(m_thumbMpv);
            m_thumbMpv = nullptr;
        }
    }

    m_running.store(true, std::memory_order_release);
    m_eventThread = std::thread(&MpvPlayer::EventLoop, this);
    m_thumbThread = std::thread(&MpvPlayer::ThumbnailLoop, this);
    SetThreadPriority(m_thumbThread.native_handle(), THREAD_PRIORITY_BELOW_NORMAL);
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
    if (m_mpv) {
        mpv_destroy(m_mpv);
        m_mpv = nullptr;
    }
}

void MpvPlayer::SetEventCallback(EventCallback cb) {
    std::lock_guard<std::mutex> lock(m_cbMutex);
    m_eventCallback = std::move(cb);
}

void MpvPlayer::SetThumbnailCallback(ThumbnailCallback cb) {
    std::lock_guard<std::mutex> lock(m_thumbCbMutex);
    m_thumbCallback = std::move(cb);
}

void MpvPlayer::LoadFile(const std::string& filePath) {
    if (!m_mpv) return;
    uint64_t nextGen = m_mediaGen.fetch_add(1, std::memory_order_acq_rel) + 1;

    const char* cmd[] = { "loadfile", filePath.c_str(), "replace", NULL };
    mpv_command_async(m_mpv, 0, cmd);

    if (m_thumbMpv) {
        {
            std::lock_guard<std::mutex> lock(m_thumbMutex);
            m_pendingLoadPath = filePath;
            m_pendingLoadGen = nextGen;
            m_hasPendingLoad.store(true, std::memory_order_release);
            m_hasHoverReq.store(false, std::memory_order_release);
            m_hasPrefetchReq.store(false, std::memory_order_release);
            m_pendingHoverTime = -1.0;
            m_pendingPrefetchTime = -1.0;
            m_latestReqId.store(0, std::memory_order_release);
        }
        mpv_wakeup(m_thumbMpv);
        m_thumbCv.notify_one();
    }

    std::string genJson = "{\"type\":\"media-gen\",\"mediaGen\":" + std::to_string(nextGen) + "}";
    std::lock_guard<std::mutex> lock(m_cbMutex);
    if (m_eventCallback) {
        m_eventCallback(genJson);
    }
}

void MpvPlayer::RequestThumbnail(double time, bool exact, uint64_t reqId, uint64_t mediaGen) {
    uint64_t activeGen = m_mediaGen.load(std::memory_order_acquire);
    if (mediaGen != 0 && mediaGen != activeGen) return;
    uint64_t effectiveGen = mediaGen != 0 ? mediaGen : activeGen;

    {
        std::lock_guard<std::mutex> lock(m_thumbMutex);
        m_pendingHoverTime = time;
        m_pendingHoverExact = exact;
        m_pendingHoverReqId = reqId;
        m_pendingHoverMediaGen = effectiveGen;
        m_latestReqId.store(reqId, std::memory_order_release);
        m_hasHoverReq.store(true, std::memory_order_release);
    }
    if (m_thumbMpv) mpv_wakeup(m_thumbMpv);
    m_thumbCv.notify_one();
}

void MpvPlayer::RequestPrefetchThumbnail(double time, uint64_t mediaGen) {
    uint64_t activeGen = m_mediaGen.load(std::memory_order_acquire);
    if (mediaGen != 0 && mediaGen != activeGen) return;
    uint64_t effectiveGen = mediaGen != 0 ? mediaGen : activeGen;

    {
        std::lock_guard<std::mutex> lock(m_thumbMutex);
        m_pendingPrefetchTime = time;
        m_pendingPrefetchMediaGen = effectiveGen;
        m_hasPrefetchReq.store(true, std::memory_order_release);
    }
    if (m_thumbMpv) mpv_wakeup(m_thumbMpv);
    m_thumbCv.notify_one();
}

void MpvPlayer::SetThumbnailHoverActive(bool active) {
    bool prev = m_hoverActive.exchange(active, std::memory_order_acq_rel);
    if (prev && !active) {
        m_thumbCv.notify_one();
    }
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

void MpvPlayer::DrainThumbEvents() {
    if (!m_thumbMpv) return;
    while (true) {
        mpv_event* ev = mpv_wait_event(m_thumbMpv, 0.0);
        if (!ev || ev->event_id == MPV_EVENT_NONE) break;
    }
}

bool MpvPlayer::HasRealVideoTrack(mpv_handle* handle) {
    if (!handle) return false;
    mpv_node node{};
    if (mpv_get_property(handle, "track-list", MPV_FORMAT_NODE, &node) < 0) {
        return false;
    }
    bool found = false;
    if (node.format == MPV_FORMAT_NODE_ARRAY && node.u.list) {
        for (int i = 0; i < node.u.list->num; ++i) {
            const mpv_node& item = node.u.list->values[i];
            if (item.format != MPV_FORMAT_NODE_MAP || !item.u.list) continue;
            bool isVideo = false;
            bool isAlbumArt = false;
            bool isImage = false;
            for (int k = 0; k < item.u.list->num; ++k) {
                const char* key = item.u.list->keys[k];
                const mpv_node& val = item.u.list->values[k];
                if (!key) continue;
                if (strcmp(key, "type") == 0 && val.format == MPV_FORMAT_STRING && val.u.string) {
                    if (strcmp(val.u.string, "video") == 0) isVideo = true;
                } else if (strcmp(key, "albumart") == 0 && val.format == MPV_FORMAT_FLAG) {
                    if (val.u.flag) isAlbumArt = true;
                } else if (strcmp(key, "image") == 0 && val.format == MPV_FORMAT_FLAG) {
                    if (val.u.flag) isImage = true;
                }
            }
            if (isVideo && !isAlbumArt && !isImage) {
                found = true;
                break;
            }
        }
    }
    mpv_free_node_contents(&node);
    if (found) return true;
    int64_t dw = 0, dh = 0;
    if (mpv_get_property(handle, "dwidth", MPV_FORMAT_INT64, &dw) >= 0 &&
        mpv_get_property(handle, "dheight", MPV_FORMAT_INT64, &dh) >= 0 &&
        dw > 0 && dh > 0) {
        return true;
    }
    return false;
}

bool MpvPlayer::CaptureRawThumbnail(double actualTime, double reqTime, double duration, uint64_t mediaGen, uint64_t reqId, double pixelAspect, bool isExact, bool isBackground, ThumbnailFrame& out) {
    if (!m_thumbMpv) return false;
    mpv_node result{};
    const char* ssCmd[] = { "screenshot-raw", "video", NULL };
    if (mpv_command_ret(m_thumbMpv, ssCmd, &result) < 0) {
        return false;
    }

    int64_t w = 0;
    int64_t h = 0;
    int64_t stride = 0;
    std::string fmt;
    const uint8_t* rawBytes = nullptr;
    size_t rawSize = 0;

    if (result.format == MPV_FORMAT_NODE_MAP && result.u.list) {
        for (int i = 0; i < result.u.list->num; ++i) {
            const char* key = result.u.list->keys[i];
            const mpv_node& val = result.u.list->values[i];
            if (!key) continue;
            if (strcmp(key, "w") == 0 && val.format == MPV_FORMAT_INT64) w = val.u.int64;
            else if (strcmp(key, "h") == 0 && val.format == MPV_FORMAT_INT64) h = val.u.int64;
            else if (strcmp(key, "stride") == 0 && val.format == MPV_FORMAT_INT64) stride = val.u.int64;
            else if (strcmp(key, "format") == 0 && val.format == MPV_FORMAT_STRING && val.u.string) fmt = val.u.string;
            else if (strcmp(key, "data") == 0 && val.format == MPV_FORMAT_BYTE_ARRAY && val.u.ba) {
                rawBytes = static_cast<const uint8_t*>(val.u.ba->data);
                rawSize = val.u.ba->size;
            }
        }
    }

    if (w <= 0 || h <= 0 || w > 640 || h > 640 || !rawBytes || rawSize == 0 || stride == 0) {
        mpv_free_node_contents(&result);
        return false;
    }

    size_t width = static_cast<size_t>(w);
    size_t height = static_cast<size_t>(h);
    size_t absStride = static_cast<size_t>(stride > 0 ? stride : -stride);
    if (absStride < width * 4 || absStride * height > rawSize) {
        mpv_free_node_contents(&result);
        return false;
    }

    int mode = -1;
    if (fmt == "bgr0" || fmt == "bgra") mode = 0;
    else if (fmt == "rgba" || fmt == "rgb0") mode = 1;
    else if (fmt == "argb") mode = 2;
    else if (fmt == "abgr") mode = 3;

    if (mode < 0) {
        mpv_free_node_contents(&result);
        return false;
    }

    size_t rowBytes = ((width * 3) + 3) & ~static_cast<size_t>(3);
    size_t pixelBytes = rowBytes * height;
    size_t fileSize = 54 + pixelBytes;

    out.bmp.assign(fileSize, 0);
    uint8_t* hdr = out.bmp.data();
    hdr[0] = 'B';
    hdr[1] = 'M';
    uint32_t bfSize = static_cast<uint32_t>(fileSize);
    uint32_t bfOffBits = 54;
    uint32_t biSize = 40;
    int32_t biWidth = static_cast<int32_t>(width);
    int32_t biHeight = static_cast<int32_t>(height);
    uint16_t biPlanes = 1;
    uint16_t biBitCount = 24;
    uint32_t biCompression = 0;
    uint32_t biSizeImage = static_cast<uint32_t>(pixelBytes);
    int32_t biPpm = 2835;

    std::memcpy(hdr + 2, &bfSize, 4);
    std::memcpy(hdr + 10, &bfOffBits, 4);
    std::memcpy(hdr + 14, &biSize, 4);
    std::memcpy(hdr + 18, &biWidth, 4);
    std::memcpy(hdr + 22, &biHeight, 4);
    std::memcpy(hdr + 26, &biPlanes, 2);
    std::memcpy(hdr + 28, &biBitCount, 2);
    std::memcpy(hdr + 30, &biCompression, 4);
    std::memcpy(hdr + 34, &biSizeImage, 4);
    std::memcpy(hdr + 38, &biPpm, 4);
    std::memcpy(hdr + 42, &biPpm, 4);

    uint8_t* dstBase = out.bmp.data() + 54;

    for (size_t y = 0; y < height; ++y) {
        size_t srcRowIdx = stride > 0 ? (height - 1 - y) : y;
        const uint8_t* srcRow = rawBytes + srcRowIdx * absStride;
        uint8_t* dstRow = dstBase + y * rowBytes;

        if (mode == 0) {
            for (size_t x = 0; x < width; ++x) {
                const uint8_t* s = srcRow + x * 4;
                uint8_t* d = dstRow + x * 3;
                d[0] = s[0];
                d[1] = s[1];
                d[2] = s[2];
            }
        } else if (mode == 1) {
            for (size_t x = 0; x < width; ++x) {
                const uint8_t* s = srcRow + x * 4;
                uint8_t* d = dstRow + x * 3;
                d[0] = s[2];
                d[1] = s[1];
                d[2] = s[0];
            }
        } else if (mode == 2) {
            for (size_t x = 0; x < width; ++x) {
                const uint8_t* s = srcRow + x * 4;
                uint8_t* d = dstRow + x * 3;
                d[0] = s[3];
                d[1] = s[2];
                d[2] = s[1];
            }
        } else {
            for (size_t x = 0; x < width; ++x) {
                const uint8_t* s = srcRow + x * 4;
                uint8_t* d = dstRow + x * 3;
                d[0] = s[1];
                d[1] = s[2];
                d[2] = s[3];
            }
        }
    }

    mpv_free_node_contents(&result);

    double par = (pixelAspect > 0.1 && pixelAspect < 5.0) ? pixelAspect : 1.0;
    double dar = (static_cast<double>(width) / static_cast<double>(height)) * par;

    out.mediaGen = mediaGen;
    out.reqId = reqId;
    out.actualTime = actualTime;
    out.requestedTime = reqTime;
    out.duration = duration;
    out.width = static_cast<int>(width);
    out.height = static_cast<int>(height);
    out.displayAspect = dar;
    out.isExact = isExact;
    out.isBackground = isBackground;
    return true;
}

void MpvPlayer::EmitThumbnail(ThumbnailFrame&& frame) {
    std::lock_guard<std::mutex> lock(m_thumbCbMutex);
    if (m_thumbCallback) {
        m_thumbCallback(std::move(frame));
    }
}

void MpvPlayer::ThumbnailLoop() {
    enum class JobKind { None, Hover, Prefetch, Background };

    uint64_t loadedGen = 0;
    bool fileReady = false;
    double fileDuration = 0.0;
    double fileDar = 0.0;
    double lastDecodedTime = -1000.0;
    uint64_t seekCmdSeq = 1;
    std::vector<double> bgSlots;
    size_t bgIndex = 0;
    auto bgStartAfter = std::chrono::steady_clock::now();
    bool isHighPriority = false;

    auto setPriority = [&](bool high) {
        if (high != isHighPriority) {
            isHighPriority = high;
            SetThreadPriority(GetCurrentThread(), high ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_BELOW_NORMAL);
        }
    };

    while (m_running.load(std::memory_order_acquire)) {
        if (m_hasPendingLoad.load(std::memory_order_acquire)) {
            std::string loadPath;
            uint64_t loadGen = 0;
            {
                std::lock_guard<std::mutex> lock(m_thumbMutex);
                loadPath = m_pendingLoadPath;
                loadGen = m_pendingLoadGen;
                m_hasPendingLoad.store(false, std::memory_order_release);
            }

            loadedGen = loadGen;
            fileReady = false;
            fileDuration = 0.0;
            fileDar = 0.0;
            lastDecodedTime = -1000.0;
            bgSlots.clear();
            bgIndex = 0;

            if (!m_thumbMpv || loadPath.empty()) continue;

            setPriority(false);
            DrainThumbEvents();

            uint64_t loadCmdId = ++seekCmdSeq;
            const char* tcmd[] = { "loadfile", loadPath.c_str(), "replace", NULL };
            mpv_command_async(m_thumbMpv, loadCmdId, tcmd);

            bool sawStartFile = false;
            bool gotFileLoaded = false;
            bool gotInitialFrame = false;
            auto loadDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15000);

            while (m_running.load(std::memory_order_acquire) &&
                   !m_hasPendingLoad.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < loadDeadline) {
                mpv_event* ev = mpv_wait_event(m_thumbMpv, 0.015);
                if (!ev) continue;
                if (ev->event_id == MPV_EVENT_START_FILE) {
                    sawStartFile = true;
                } else if (ev->event_id == MPV_EVENT_FILE_LOADED) {
                    gotFileLoaded = true;
                    loadDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4000);
                } else if (ev->event_id == MPV_EVENT_PLAYBACK_RESTART && gotFileLoaded) {
                    gotInitialFrame = true;
                    break;
                } else if (ev->event_id == MPV_EVENT_END_FILE && sawStartFile && !gotFileLoaded) {
                    break;
                }
            }

            if (!m_running.load(std::memory_order_acquire) || m_hasPendingLoad.load(std::memory_order_acquire)) {
                continue;
            }

            if (gotFileLoaded && HasRealVideoTrack(m_thumbMpv)) {
                double dur = 0.0;
                mpv_get_property(m_thumbMpv, "duration", MPV_FORMAT_DOUBLE, &dur);
                if (dur > 0.2) {
                    fileDuration = dur;
                }
                double par = 1.0;
                if (mpv_get_property(m_thumbMpv, "video-params/par", MPV_FORMAT_DOUBLE, &par) >= 0 && par > 0.1 && par < 5.0) {
                    fileDar = par;
                } else {
                    fileDar = 1.0;
                }

                fileReady = true;

                std::error_code fsec;
                uintmax_t fileBytes = std::filesystem::file_size(std::filesystem::path(Utils::Utf8ToUtf16(loadPath)), fsec);
                bool allowBackgroundWarmup = !fsec && fileBytes > 0 && fileBytes <= (1610612736ULL) && fileDuration > 0.2;
                if (allowBackgroundWarmup) {
                    bgSlots = BuildProgressiveSlots(fileDuration);
                    bgIndex = 0;
                    bgStartAfter = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
                } else {
                    bgSlots.clear();
                    bgIndex = 0;
                }

                if (gotInitialFrame && m_mediaGen.load(std::memory_order_acquire) == loadedGen) {
                    double initPos = 0.0;
                    mpv_get_property(m_thumbMpv, "time-pos", MPV_FORMAT_DOUBLE, &initPos);
                    lastDecodedTime = initPos;
                    ThumbnailFrame frame;
                    if (CaptureRawThumbnail(initPos, 0.0, fileDuration, loadedGen, 0, fileDar, false, true, frame)) {
                        EmitThumbnail(std::move(frame));
                    }
                }
            }
            continue;
        }

        JobKind kind = JobKind::None;
        double targetTime = -1.0;
        bool isExact = false;
        uint64_t targetReqId = 0;
        uint64_t targetGen = loadedGen;

        {
            std::unique_lock<std::mutex> lock(m_thumbMutex);
            auto mainSeekCooldownActive = [&]() {
                ULONGLONG lastSeek = m_lastMainSeekTick.load(std::memory_order_acquire);
                return lastSeek > 0 && (GetTickCount64() - lastSeek) < 1500;
            };
            auto hasImmediateWork = [&]() {
                return !m_running.load(std::memory_order_acquire) ||
                       m_hasPendingLoad.load(std::memory_order_acquire) ||
                       (fileReady && m_hasHoverReq.load(std::memory_order_acquire)) ||
                       (fileReady && m_hasPrefetchReq.load(std::memory_order_acquire) && !mainSeekCooldownActive());
            };

            if (!hasImmediateWork()) {
                bool canWarm = fileReady && bgIndex < bgSlots.size() && !m_hoverActive.load(std::memory_order_acquire) && !mainSeekCooldownActive();
                if (canWarm) {
                    auto now = std::chrono::steady_clock::now();
                    if (now < bgStartAfter) {
                        m_thumbCv.wait_until(lock, bgStartAfter, [&]() {
                            return hasImmediateWork() || m_hoverActive.load(std::memory_order_acquire);
                        });
                    }
                } else if (fileReady && bgIndex < bgSlots.size() && !m_hoverActive.load(std::memory_order_acquire) && mainSeekCooldownActive()) {
                    m_thumbCv.wait_for(lock, std::chrono::milliseconds(250), [&]() {
                        return hasImmediateWork();
                    });
                } else {
                    m_thumbCv.wait(lock, [&]() {
                        return hasImmediateWork() ||
                               (fileReady && bgIndex < bgSlots.size() && !m_hoverActive.load(std::memory_order_acquire));
                    });
                }
            }

            if (!m_running.load(std::memory_order_acquire)) break;
            if (m_hasPendingLoad.load(std::memory_order_acquire)) continue;

            if (fileReady && m_hasHoverReq.load(std::memory_order_acquire)) {
                kind = JobKind::Hover;
                targetTime = m_pendingHoverTime;
                isExact = m_pendingHoverExact;
                targetReqId = m_pendingHoverReqId;
                targetGen = m_pendingHoverMediaGen;
                m_hasHoverReq.store(false, std::memory_order_release);
            } else if (fileReady && m_hasPrefetchReq.load(std::memory_order_acquire) && !mainSeekCooldownActive()) {
                kind = JobKind::Prefetch;
                targetTime = m_pendingPrefetchTime;
                isExact = false;
                targetReqId = 0;
                targetGen = m_pendingPrefetchMediaGen;
                m_hasPrefetchReq.store(false, std::memory_order_release);
            } else if (fileReady && bgIndex < bgSlots.size() && !m_hoverActive.load(std::memory_order_acquire) && !mainSeekCooldownActive()) {
                if (std::chrono::steady_clock::now() >= bgStartAfter) {
                    kind = JobKind::Background;
                    targetTime = bgSlots[bgIndex++];
                    isExact = false;
                    targetReqId = 0;
                    targetGen = loadedGen;
                }
            }
        }

        if (kind == JobKind::None || !m_thumbMpv || !fileReady || targetTime < 0.0) continue;
        if (targetGen != loadedGen || m_mediaGen.load(std::memory_order_acquire) != loadedGen) continue;
        if (kind == JobKind::Hover && targetReqId > 0 && targetReqId < m_latestReqId.load(std::memory_order_acquire)) continue;

        setPriority(kind != JobKind::Background);

        if (fileDuration <= 0.2) {
            double dur = 0.0;
            if (mpv_get_property(m_thumbMpv, "duration", MPV_FORMAT_DOUBLE, &dur) >= 0 && dur > 0.2) {
                fileDuration = dur;
            }
        }

        double maxSeek = fileDuration > 0.2 ? (std::max)(0.0, fileDuration - 0.15) : targetTime;
        double clampedTime = std::clamp(targetTime, 0.0, maxSeek);
        bool seekOk = false;

        double reuseThreshold = isExact ? 0.025 : 0.12;
        if (std::abs(clampedTime - lastDecodedTime) <= reuseThreshold) {
            seekOk = true;
        } else {
            DrainThumbEvents();

            std::ostringstream ss;
            ss.precision(3);
            ss << std::fixed << clampedTime;
            std::string timeStr = ss.str();
            const char* seekMode = isExact ? "absolute+exact" : "absolute+keyframes";
            const char* seekCmd[] = { "seek", timeStr.c_str(), seekMode, NULL };

            uint64_t thisSeekId = ++seekCmdSeq;
            mpv_command_async(m_thumbMpv, thisSeekId, seekCmd);

            bool gotReply = false;
            bool replyFailed = false;
            bool sawSeekEvent = false;
            bool aborted = false;
            auto startClock = std::chrono::steady_clock::now();
            auto replyClock = startClock;
            auto deadline = startClock + std::chrono::milliseconds(isExact ? 3500 : 2500);

            while (m_running.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) {
                if (m_hasPendingLoad.load(std::memory_order_acquire) ||
                    m_mediaGen.load(std::memory_order_acquire) != loadedGen) {
                    aborted = true;
                    break;
                }

                if (kind == JobKind::Background &&
                    (m_hasHoverReq.load(std::memory_order_acquire) || m_hasPrefetchReq.load(std::memory_order_acquire))) {
                    if (bgIndex > 0) bgIndex--;
                    aborted = true;
                    break;
                }

                if (kind == JobKind::Prefetch && m_hasHoverReq.load(std::memory_order_acquire)) {
                    aborted = true;
                    break;
                }

                if (kind == JobKind::Hover && isExact && m_hasHoverReq.load(std::memory_order_acquire)) {
                    aborted = true;
                    break;
                }

                mpv_event* ev = mpv_wait_event(m_thumbMpv, 0.005);
                if (!ev) continue;

                if (ev->event_id == MPV_EVENT_COMMAND_REPLY && ev->reply_userdata == thisSeekId) {
                    gotReply = true;
                    replyClock = std::chrono::steady_clock::now();
                    if (ev->error < 0) {
                        replyFailed = true;
                        break;
                    }
                } else if (ev->event_id == MPV_EVENT_SEEK) {
                    sawSeekEvent = true;
                } else if (ev->event_id == MPV_EVENT_PLAYBACK_RESTART) {
                    seekOk = true;
                    break;
                } else if (ev->event_id == MPV_EVENT_NONE) {
                    if (gotReply && !replyFailed && !sawSeekEvent) {
                        auto sinceReply = std::chrono::steady_clock::now() - replyClock;
                        if (sinceReply >= std::chrono::milliseconds(40)) {
                            seekOk = true;
                            break;
                        }
                    }
                }
            }

            if (aborted || replyFailed) continue;
        }

        if (!seekOk) continue;
        if (m_hasPendingLoad.load(std::memory_order_acquire) ||
            m_mediaGen.load(std::memory_order_acquire) != loadedGen) {
            continue;
        }

        double actualTime = clampedTime;
        mpv_get_property(m_thumbMpv, "time-pos", MPV_FORMAT_DOUBLE, &actualTime);
        lastDecodedTime = actualTime;

        ThumbnailFrame frame;
        if (CaptureRawThumbnail(actualTime, targetTime, fileDuration, loadedGen, targetReqId, fileDar, isExact, kind != JobKind::Hover, frame)) {
            if (!m_hasPendingLoad.load(std::memory_order_acquire) &&
                m_mediaGen.load(std::memory_order_acquire) == loadedGen) {
                EmitThumbnail(std::move(frame));
            }
        }

        if (kind == JobKind::Background) {
            std::unique_lock<std::mutex> lock(m_thumbMutex);
            m_thumbCv.wait_for(lock, std::chrono::milliseconds(45), [&]() {
                return !m_running.load(std::memory_order_acquire) ||
                       m_hasPendingLoad.load(std::memory_order_acquire) ||
                       m_hasHoverReq.load(std::memory_order_acquire) ||
                       m_hasPrefetchReq.load(std::memory_order_acquire);
            });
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
    m_lastMainSeekTick.store(GetTickCount64(), std::memory_order_release);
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

void MpvPlayer::ObserveProperty(const std::string& name) {
    if (!m_mpv) return;
    mpv_observe_property(m_mpv, 0, name.c_str(), MPV_FORMAT_NODE);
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
                if (prop->format == MPV_FORMAT_NODE) {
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
                    valStr = "\"" + Utils::EscapeJson(*static_cast<char**>(prop->data)) + "\"";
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
            m_lastReportedTime = -1.0;
            int64_t w = 0, h = 0;
            if (mpv_get_property(m_mpv, "dwidth", MPV_FORMAT_INT64, &w) >= 0) {
                m_videoWidth.store(static_cast<int>(w), std::memory_order_relaxed);
            }
            if (mpv_get_property(m_mpv, "dheight", MPV_FORMAT_INT64, &h) >= 0) {
                m_videoHeight.store(static_cast<int>(h), std::memory_order_relaxed);
            }
            jsonStr = "{\"type\":\"file-loaded\",\"mediaGen\":" + std::to_string(m_mediaGen.load(std::memory_order_acquire)) + "}";
        } else if (event->event_id == MPV_EVENT_END_FILE) {
            mpv_event_end_file* eef = static_cast<mpv_event_end_file*>(event->data);
            jsonStr = "{\"type\":\"end-file\",\"reason\":" + std::to_string(eef ? eef->reason : 0) + "}";
        }

        if (!jsonStr.empty()) {
            std::lock_guard<std::mutex> lock(m_cbMutex);
            if (m_eventCallback) {
                m_eventCallback(jsonStr);
            }
        }
    }
}
