#pragma once
#include "SearchEngine.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class IndexEngine {
public:
    IndexEngine();
    ~IndexEngine();

    // Starts ultra-fast parallel Raw NTFS $MFT (including all Hard Links) / USN indexing across all fixed drives
    // + automatic real-time live file-system watcher (ReadDirectoryChangesW) on every drive!
    void StartIndexing(HWND notifyHwnd);
    void Stop();

    bool IsIndexing() const { return m_indexing.load(); }
    bool UsedNtfsMft() const { return m_usedNtfsMft.load(); }
    bool IsWatchingLive() const { return m_watchingLive.load(); }
    int  NtfsDriveCount() const { return m_ntfsDriveCount.load(); }
    int  TotalDriveCount() const { return m_totalDriveCount.load(); }
    size_t IndexedCount() const;

    // O(1) zero-copy immutable snapshot retrieval
    IndexDataPtr GetSnapshot() const;

    // Convenience query for HTTP server
    std::vector<uint32_t> Query(const std::wstring& query, const SearchOptions& opts, IndexDataPtr& outSnap) const;

    // Export results to Everything EFU / CSV format
    bool ExportEfu(const std::wstring& filePath, const IndexDataPtr& snap, const std::vector<uint32_t>& indices) const;

    // Ultra-fast flat binary database cache (Everything.db — compact single UTF-8 arena EEV5 format!)
    bool SaveDatabase(const std::wstring& dbPath) const;
    bool LoadDatabase(const std::wstring& dbPath);

private:
    struct DriveBatch {
        std::wstring driveRoot;
        std::vector<CompactEntry> entries;
        std::vector<char>         nameArena; // Single compact UTF-8 arena
        bool                      usedMft = false;
        bool                      ready = false;
    };

    void IndexWorker(HWND notifyHwnd);
    bool IndexVolumeRawMft(wchar_t driveLetter, DriveBatch& batch);
    bool IndexVolumeNtfsUsn(wchar_t driveLetter, DriveBatch& batch);
    void IndexVolumeFallback(const std::wstring& rootPath, DriveBatch& batch);
    std::shared_ptr<IndexCore> BuildMergedCore(const std::vector<DriveBatch>& batches) const;
    void PublishSnapshot(std::shared_ptr<IndexData>&& data);

    // Real-time live file watcher (captures new, renamed, and deleted files in <100ms!)
    void StartLiveWatchers(const std::vector<wchar_t>& drives, HWND notifyHwnd);
    void StopLiveWatchers();
    void DriveWatcherLoop(wchar_t driveLetter, HWND notifyHwnd);
    void ApplyLiveDelta(
        const std::vector<std::wstring>& addedPaths,
        const std::vector<std::wstring>& removedPaths,
        HWND notifyHwnd
    );

    mutable std::mutex m_snapMutex;
    IndexDataPtr       m_snapshot;

    std::atomic<bool>   m_stopFlag{false};
    std::atomic<bool>   m_indexing{false};
    std::atomic<bool>   m_usedNtfsMft{false};
    std::atomic<bool>   m_watchingLive{false};
    std::atomic<int>    m_ntfsDriveCount{0};
    std::atomic<int>    m_totalDriveCount{0};
    std::atomic<size_t> m_progressCount{0};

    std::thread m_indexThread;

    // Live watcher state
    std::mutex                                  m_liveMutex;
    std::unordered_map<std::wstring, LiveEntry> m_liveMap;
    std::unordered_set<std::wstring>            m_deletedSet;
    HANDLE                                      m_watcherStopEvent = nullptr;
    std::vector<std::thread>                    m_watcherThreads;
};
