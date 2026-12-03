#pragma once
#include <mpv/client.h>
#include <windows.h>
#include <string>
#include <vector>
#include <functional>
#include <thread>
#include <atomic>
#include <mutex>
#include <condition_variable>

class MpvPlayer {
public:
    using EventCallback = std::function<void(const std::string& jsonEvent)>;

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
    void ObserveProperty(const std::string& name, mpv_format format = MPV_FORMAT_NODE);

    void SetEventCallback(EventCallback cb);
    mpv_handle* GetHandle() const { return m_mpv; }
    bool IsPaused() const { return m_isPaused.load(std::memory_order_relaxed); }

    void RequestThumbnail(double time, bool exact = false, uint64_t reqId = 0);
    bool GetVideoDimensions(int& width, int& height) const;

private:
    void EventLoop();
    void ThumbnailLoop();
    bool RetryIsoLoadAfterError();
    std::string NodeToJson(const mpv_node* node);
    void ApplyHighFidelityRenderProfiles();

    mpv_handle* m_mpv = nullptr;
    std::thread m_eventThread;
    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_isPaused{ true };
    std::atomic<int> m_videoWidth{ 0 };
    std::atomic<int> m_videoHeight{ 0 };
    EventCallback m_eventCallback;
    std::mutex m_cbMutex;

    double m_lastReportedTime = -1.0;
    ULONGLONG m_lastTimeReportTick = 0;

    mpv_handle* m_thumbMpv = nullptr;
    HWND m_thumbHwnd = NULL;
    std::thread m_thumbThread;
    std::mutex m_thumbMutex;
    std::condition_variable m_thumbCv;
    std::string m_tempThumbPath;      // UTF-8, passed to libmpv
    std::wstring m_tempThumbPathW;    // Win32 file APIs
    std::wstring m_tempThumbDirW;     // temp directory to clean up
    double m_pendingThumbTime = -1.0;
    bool m_pendingThumbExact = false;
    uint64_t m_pendingThumbReqId = 0;
    std::atomic<bool> m_hasPendingThumbRequest{ false };
    std::atomic<uint64_t> m_latestReqId{ 0 };
    std::atomic<uint64_t> m_thumbGeneration{ 0 };
    std::vector<unsigned char> m_thumbBuffer;

    // ISO images need bd:// / dvd:// with the image path as the disc device.
    std::mutex m_isoMutex;
    std::string m_isoPath;
    int m_isoAttempt = -1;  // -1: not an ISO, 0: plain path, 1: bd://, 2: dvd://
    bool m_isoFileLoaded = false;
};