#pragma once
#include <mpv/client.h>
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include <functional>
#include <thread>
#include <atomic>
#include <mutex>
#include <condition_variable>

struct ThumbnailFrame {
    uint64_t mediaGen = 0;
    uint64_t reqId = 0;
    double actualTime = 0.0;
    double requestedTime = 0.0;
    double duration = 0.0;
    int width = 0;
    int height = 0;
    double displayAspect = 0.0;
    bool isExact = false;
    bool isBackground = false;
    std::vector<uint8_t> bmp;
};

class MpvPlayer {
public:
    using EventCallback = std::function<void(const std::string& jsonEvent)>;
    using ThumbnailCallback = std::function<void(ThumbnailFrame&& frame)>;

    MpvPlayer();
    ~MpvPlayer();

    bool Initialize(HWND videoHwnd);
    void Destroy();

    void LoadFile(const std::string& filePath);
    void Command(const std::vector<std::string>& args);
    void Seek(double time, bool absolute, bool exact = true);
    void SetProperty(const std::string& name, const std::string& value);
    void SetPropertyBool(const std::string& name, bool value);
    void SetPropertyDouble(const std::string& name, double value);
    void ObserveProperty(const std::string& name);

    void SetEventCallback(EventCallback cb);
    void SetThumbnailCallback(ThumbnailCallback cb);
    mpv_handle* GetHandle() const { return m_mpv; }
    bool IsPaused() const { return m_isPaused.load(std::memory_order_relaxed); }
    uint64_t GetMediaGen() const { return m_mediaGen.load(std::memory_order_acquire); }

    void RequestThumbnail(double time, bool exact = false, uint64_t reqId = 0, uint64_t mediaGen = 0);
    void RequestPrefetchThumbnail(double time, uint64_t mediaGen = 0);
    void SetThumbnailHoverActive(bool active);
    bool GetVideoDimensions(int& width, int& height) const;

private:
    void EventLoop();
    void ThumbnailLoop();
    void DrainThumbEvents();
    bool HasRealVideoTrack(mpv_handle* handle);
    bool CaptureRawThumbnail(double actualTime, double reqTime, double duration, uint64_t mediaGen, uint64_t reqId, double pixelAspect, bool isExact, bool isBackground, ThumbnailFrame& out);
    void EmitThumbnail(ThumbnailFrame&& frame);
    std::string NodeToJson(const mpv_node* node);
    void ApplyHighFidelityRenderProfiles();

    mpv_handle* m_mpv = nullptr;
    std::thread m_eventThread;
    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_isPaused{ true };
    std::atomic<int> m_videoWidth{ 0 };
    std::atomic<int> m_videoHeight{ 0 };
    std::atomic<uint64_t> m_mediaGen{ 0 };
    EventCallback m_eventCallback;
    std::mutex m_cbMutex;
    ThumbnailCallback m_thumbCallback;
    std::mutex m_thumbCbMutex;

    double m_lastReportedTime = -1.0;
    ULONGLONG m_lastTimeReportTick = 0;

    mpv_handle* m_thumbMpv = nullptr;
    std::thread m_thumbThread;
    std::mutex m_thumbMutex;
    std::condition_variable m_thumbCv;
    std::string m_pendingLoadPath;
    uint64_t m_pendingLoadGen = 0;
    std::atomic<bool> m_hasPendingLoad{ false };

    double m_pendingHoverTime = -1.0;
    bool m_pendingHoverExact = false;
    uint64_t m_pendingHoverReqId = 0;
    uint64_t m_pendingHoverMediaGen = 0;
    std::atomic<bool> m_hasHoverReq{ false };
    std::atomic<uint64_t> m_latestReqId{ 0 };

    double m_pendingPrefetchTime = -1.0;
    uint64_t m_pendingPrefetchMediaGen = 0;
    std::atomic<bool> m_hasPrefetchReq{ false };

    std::atomic<bool> m_hoverActive{ false };
    std::atomic<ULONGLONG> m_lastMainSeekTick{ 0 };
};