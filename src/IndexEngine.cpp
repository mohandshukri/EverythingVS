#include "IndexEngine.h"
#include "NtfsMftParser.h"
#include "resource.h"
#include <winioctl.h>
#include <condition_variable>
#include <cstring>
#include <cwctype>
#include <deque>
#include <fstream>
#include <limits>
#include <vector>

namespace {

// Zero-allocation flat open-addressing hash map for NTFS folder FRN -> entry index.
class FlatFrnMap {
public:
    explicit FlatFrnMap(size_t initialCapacityPow2 = 131072) {
        size_t cap = 1024;
        while (cap < initialCapacityPow2) cap <<= 1;
        m_keys.assign(cap, kEmptyKey);
        m_vals.assign(cap, 0);
        m_mask = cap - 1;
    }

    inline void Emplace(uint64_t key, uint32_t val) {
        if (key == kEmptyKey) return;
        if ((m_size + 1) * 10 >= m_keys.size() * 7) Grow();
        size_t slot = Hash(key) & m_mask;
        while (m_keys[slot] != kEmptyKey) {
            if (m_keys[slot] == key) {
                m_vals[slot] = val;
                return;
            }
            slot = (slot + 1) & m_mask;
        }
        m_keys[slot] = key;
        m_vals[slot] = val;
        ++m_size;
    }

    inline bool Find(uint64_t key, uint32_t& outVal) const {
        if (key == kEmptyKey) return false;
        size_t slot = Hash(key) & m_mask;
        while (m_keys[slot] != kEmptyKey) {
            if (m_keys[slot] == key) {
                outVal = m_vals[slot];
                return true;
            }
            slot = (slot + 1) & m_mask;
        }
        return false;
    }

private:
    static constexpr uint64_t kEmptyKey = ~uint64_t(0);

    static inline size_t Hash(uint64_t x) {
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27;
        x *= 0x94d049bb133111ebULL;
        x ^= x >> 31;
        return static_cast<size_t>(x);
    }

    void Grow() {
        size_t newCap = m_keys.size() << 1;
        size_t newMask = newCap - 1;
        std::vector<uint64_t> nk(newCap, kEmptyKey);
        std::vector<uint32_t> nv(newCap, 0);
        for (size_t i = 0; i < m_keys.size(); ++i) {
            uint64_t k = m_keys[i];
            if (k != kEmptyKey) {
                size_t slot = Hash(k) & newMask;
                while (nk[slot] != kEmptyKey) slot = (slot + 1) & newMask;
                nk[slot] = k;
                nv[slot] = m_vals[i];
            }
        }
        m_keys.swap(nk);
        m_vals.swap(nv);
        m_mask = newMask;
    }

    std::vector<uint64_t> m_keys;
    std::vector<uint32_t> m_vals;
    size_t m_mask = 0;
    size_t m_size = 0;
};

static inline uint64_t FileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

static inline uint32_t AppendUtf8ToArena(std::vector<char>& arena, const std::string& utf8, uint16_t& outLen) {
    uint32_t off = static_cast<uint32_t>(arena.size());
    size_t len = utf8.size();
    if (len > 65535) len = 65535;
    outLen = static_cast<uint16_t>(len);
    arena.resize(off + len + 1);
    std::memcpy(arena.data() + off, utf8.data(), len);
    arena[off + len] = '\0';
    return off;
}

static inline uint32_t AppendWideAsUtf8ToArena(std::vector<char>& arena, const wchar_t* src, uint16_t wLen, uint16_t& outByteLen) {
    std::string u8 = SearchEngine::WideToUtf8(std::wstring(src, wLen));
    return AppendUtf8ToArena(arena, u8, outByteLen);
}

static bool ReadVolumeAt(HANDLE hVol, uint64_t byteOffset, void* dst, DWORD bytesToRead) {
    LARGE_INTEGER li = {};
    li.QuadPart = static_cast<LONGLONG>(byteOffset);
    if (!SetFilePointerEx(hVol, li, nullptr, FILE_BEGIN)) return false;
    DWORD totalRead = 0;
    auto* p = static_cast<uint8_t*>(dst);
    while (totalRead < bytesToRead) {
        DWORD chunkRead = 0;
        if (!ReadFile(hVol, p + totalRead, bytesToRead - totalRead, &chunkRead, nullptr) || chunkRead == 0) {
            return false;
        }
        totalRead += chunkRead;
    }
    return true;
}

} // namespace

IndexEngine::IndexEngine()
    : m_snapshot(std::make_shared<const IndexData>()) {}

IndexEngine::~IndexEngine() {
    Stop();
}

void IndexEngine::Stop() {
    m_stopFlag.store(true);
    StopLiveWatchers();
    if (m_indexThread.joinable()) m_indexThread.join();
}

void IndexEngine::StopLiveWatchers() {
    m_watchingLive.store(false);
    if (m_watcherStopEvent) SetEvent(m_watcherStopEvent);
    for (auto& t : m_watcherThreads) {
        if (t.joinable()) t.join();
    }
    m_watcherThreads.clear();
    if (m_watcherStopEvent) {
        CloseHandle(m_watcherStopEvent);
        m_watcherStopEvent = nullptr;
    }
}

void IndexEngine::StartLiveWatchers(const std::vector<wchar_t>& drives, HWND notifyHwnd) {
    StopLiveWatchers();
    if (m_stopFlag.load() || drives.empty()) return;

    m_watcherStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_watcherStopEvent) return;

    m_watchingLive.store(true);
    m_watcherThreads.reserve(drives.size());
    for (wchar_t letter : drives) {
        m_watcherThreads.emplace_back(&IndexEngine::DriveWatcherLoop, this, letter, notifyHwnd);
    }
}

void IndexEngine::DriveWatcherLoop(wchar_t driveLetter, HWND notifyHwnd) {
    wchar_t root[4] = { driveLetter, L':', L'\\', L'\0' };
    HANDLE hDir = CreateFileW(
        root,
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
        nullptr
    );
    if (hDir == INVALID_HANDLE_VALUE) return;

    HANDLE hIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hIoEvent) {
        CloseHandle(hDir);
        return;
    }

    constexpr DWORD kBufSize = 64 * 1024;
    std::vector<BYTE> buffer(kBufSize);
    std::wstring drivePrefix = std::wstring(1, driveLetter) + L":\\";

    while (!m_stopFlag.load()) {
        ResetEvent(hIoEvent);
        OVERLAPPED ov = {};
        ov.hEvent = hIoEvent;

        BOOL ok = ReadDirectoryChangesW(
            hDir,
            buffer.data(),
            kBufSize,
            TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME,
            nullptr,
            &ov,
            nullptr
        );
        if (!ok) break;

        HANDLE waitHandles[2] = { hIoEvent, m_watcherStopEvent };
        DWORD waitRes = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
        if (waitRes != WAIT_OBJECT_0 || m_stopFlag.load()) {
            CancelIoEx(hDir, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(hDir, &ov, &dummy, TRUE);
            break;
        }

        DWORD bytesTransferred = 0;
        if (!GetOverlappedResult(hDir, &ov, &bytesTransferred, FALSE) || bytesTransferred == 0) {
            continue;
        }

        std::vector<std::wstring> added;
        std::vector<std::wstring> removed;

        DWORD offset = 0;
        while (offset < bytesTransferred) {
            auto* fni = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data() + offset);
            size_t nameChars = fni->FileNameLength / sizeof(wchar_t);
            if (nameChars > 0) {
                std::wstring rel(fni->FileName, nameChars);
                std::wstring full = drivePrefix + rel;
                if (fni->Action == FILE_ACTION_ADDED || fni->Action == FILE_ACTION_RENAMED_NEW_NAME) {
                    added.push_back(std::move(full));
                } else if (fni->Action == FILE_ACTION_REMOVED || fni->Action == FILE_ACTION_RENAMED_OLD_NAME) {
                    removed.push_back(std::move(full));
                }
            }
            if (fni->NextEntryOffset == 0) break;
            offset += fni->NextEntryOffset;
        }

        if (!added.empty() || !removed.empty()) {
            ApplyLiveDelta(added, removed, notifyHwnd);
        }
    }

    CloseHandle(hIoEvent);
    CloseHandle(hDir);
}

void IndexEngine::ApplyLiveDelta(
    const std::vector<std::wstring>& addedPaths,
    const std::vector<std::wstring>& removedPaths,
    HWND notifyHwnd
) {
    bool changed = false;
    std::shared_ptr<std::vector<LiveEntry>> nextLive;
    std::shared_ptr<std::unordered_set<std::wstring>> nextDeleted;

    {
        std::lock_guard<std::mutex> lock(m_liveMutex);

        for (const auto& full : removedPaths) {
            std::wstring key = SearchEngine::ToLower(full);
            m_liveMap.erase(key);
            std::wstring prefix = key + L"\\";
            for (auto it = m_liveMap.begin(); it != m_liveMap.end(); ) {
                if (it->first.rfind(prefix, 0) == 0) it = m_liveMap.erase(it);
                else ++it;
            }
            m_deletedSet.insert(std::move(key));
            changed = true;
        }

        for (const auto& full : addedPaths) {
            size_t slash = full.find_last_of(L'\\');
            if (slash == std::wstring::npos || slash + 1 >= full.size()) continue;

            std::wstring key = SearchEngine::ToLower(full);
            m_deletedSet.erase(key);

            LiveEntry le;
            le.parentPath    = full.substr(0, slash);
            le.name          = full.substr(slash + 1);
            le.nameUtf8      = SearchEngine::WideToUtf8(le.name);
            le.nameLower     = SearchEngine::ToLower(le.name);
            le.fullPathLower = key;

            WIN32_FILE_ATTRIBUTE_DATA fad = {};
            if (GetFileAttributesExW(full.c_str(), GetFileExInfoStandard, &fad)) {
                le.attributes   = fad.dwFileAttributes;
                le.isFolder     = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
                le.size         = le.isFolder ? 0 : ((static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow);
                le.dateModified = FileTimeToU64(fad.ftLastWriteTime);
                le.dateCreated  = FileTimeToU64(fad.ftCreationTime);
            }

            m_liveMap[key] = std::move(le);
            changed = true;
        }

        if (!changed) return;

        nextLive = std::make_shared<std::vector<LiveEntry>>();
        nextLive->reserve(m_liveMap.size());
        for (const auto& kv : m_liveMap) nextLive->push_back(kv.second);
        nextDeleted = std::make_shared<std::unordered_set<std::wstring>>(m_deletedSet);
    }

    {
        std::lock_guard<std::mutex> sLock(m_snapMutex);
        auto updated = std::make_shared<IndexData>();
        if (m_snapshot) {
            updated->core            = m_snapshot->core;
            updated->defaultOrder    = m_snapshot->defaultOrder;
            updated->hasDefaultOrder = m_snapshot->hasDefaultOrder;
        }
        updated->liveEntries  = std::move(nextLive);
        updated->deletedPaths = std::move(nextDeleted);
        m_snapshot = std::move(updated);
    }

    if (notifyHwnd && !m_stopFlag.load()) {
        PostMessageW(notifyHwnd, WM_APP_INDEX_UPDATED, 0, 0);
    }
}

size_t IndexEngine::IndexedCount() const {
    if (m_indexing.load()) return m_progressCount.load();
    auto snap = GetSnapshot();
    return snap ? snap->Size() : 0;
}

IndexDataPtr IndexEngine::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(m_snapMutex);
    return m_snapshot;
}

void IndexEngine::PublishSnapshot(std::shared_ptr<IndexData>&& data) {
    std::lock_guard<std::mutex> lock(m_snapMutex);
    m_snapshot = std::move(data);
}

std::vector<uint32_t> IndexEngine::Query(const std::wstring& query, const SearchOptions& opts, IndexDataPtr& outSnap) const {
    outSnap = GetSnapshot();
    if (!outSnap) return {};
    return SearchEngine::Execute(*outSnap, query, opts);
}

void IndexEngine::StartIndexing(HWND notifyHwnd) {
    Stop();
    {
        std::lock_guard<std::mutex> lock(m_liveMutex);
        m_liveMap.clear();
        m_deletedSet.clear();
    }
    m_stopFlag.store(false);
    m_indexing.store(true);
    m_usedNtfsMft.store(false);
    m_ntfsDriveCount.store(0);
    m_totalDriveCount.store(0);
    m_progressCount.store(0);
    m_indexThread = std::thread(&IndexEngine::IndexWorker, this, notifyHwnd);
}

// Direct Raw NTFS $MFT Reader — captures 100% of files & ALL Hard Links (WinSxS, System32, etc.)
// with file sizes & timestamps directly from MFT records in 4 MB sequential reads!
bool IndexEngine::IndexVolumeRawMft(wchar_t driveLetter, DriveBatch& batch) {
    wchar_t volPath[16] = {};
    swprintf_s(volPath, L"\\\\.\\%c:", driveLetter);

    HANDLE hVol = CreateFileW(
        volPath,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr
    );
    if (hVol == INVALID_HANDLE_VALUE) return false;

    NTFS_VOLUME_DATA_BUFFER volData = {};
    DWORD retBytes = 0;
    if (!DeviceIoControl(hVol, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &volData, sizeof(volData), &retBytes, nullptr)) {
        CloseHandle(hVol);
        return false;
    }

    const uint32_t bytesPerSector  = volData.BytesPerSector;
    const uint32_t bytesPerCluster = volData.BytesPerCluster;
    const uint32_t recordSize      = volData.BytesPerFileRecordSegment;
    const uint64_t mftStartOffset  = static_cast<uint64_t>(volData.MftStartLcn.QuadPart) * bytesPerCluster;
    const uint64_t mftValidBytes   = static_cast<uint64_t>(volData.MftValidDataLength.QuadPart);

    if (bytesPerSector < 512 || bytesPerCluster < bytesPerSector || recordSize < 512 || recordSize > 4096 || mftValidBytes < recordSize) {
        CloseHandle(hVol);
        return false;
    }

    // Read MFT Record 0 ($MFT itself) to decode the exact disk extents (Data Runs) of $MFT
    std::vector<uint8_t> rec0(recordSize);
    if (!ReadVolumeAt(hVol, mftStartOffset, rec0.data(), recordSize) ||
        !NtfsMft::ApplyUsaFixup(rec0.data(), recordSize, bytesPerSector)) {
        CloseHandle(hVol);
        return false;
    }

    std::vector<NtfsMft::DataRun> runs;
    if (!NtfsMft::ParseDataRunsFromRecord0(rec0.data(), recordSize, runs)) {
        CloseHandle(hVol);
        return false;
    }

    const uint64_t maxRecords = mftValidBytes / recordSize;
    batch.driveRoot = std::wstring(1, driveLetter) + L":";
    batch.entries.reserve(static_cast<size_t>(maxRecords < 1000000 ? maxRecords : 500000));
    batch.nameArena.reserve(static_cast<size_t>((maxRecords < 1000000 ? maxRecords : 500000) * 28));

    FlatFrnMap folderFrnToIdx(131072);
    std::vector<uint64_t> parentFrns;
    parentFrns.reserve(batch.entries.capacity());

    constexpr uint32_t kChunkBytes = 4 * 1024 * 1024; // 4 MB aligned sequential reads!
    std::vector<uint8_t> chunkBuf(kChunkBytes);
    std::vector<NtfsMft::RawEntry> parsedRec;
    parsedRec.reserve(8);

    uint64_t currentFrn = 0;
    uint64_t bytesProcessed = 0;

    for (const auto& run : runs) {
        if (m_stopFlag.load() || bytesProcessed >= mftValidBytes) break;

        uint64_t runOffset = run.lcn * bytesPerCluster;
        uint64_t runBytes  = run.clusterCount * bytesPerCluster;
        if (bytesProcessed + runBytes > mftValidBytes) {
            runBytes = mftValidBytes - bytesProcessed;
        }
        // Align down to recordSize
        runBytes = (runBytes / recordSize) * recordSize;

        uint64_t posInRun = 0;
        while (posInRun < runBytes && !m_stopFlag.load()) {
            uint64_t rem = runBytes - posInRun;
            DWORD toRead = static_cast<DWORD>(rem > kChunkBytes ? kChunkBytes : rem);
            // Align to sector/recordSize
            toRead = (toRead / recordSize) * recordSize;
            if (toRead == 0) break;

            if (!ReadVolumeAt(hVol, runOffset + posInRun, chunkBuf.data(), toRead)) {
                CloseHandle(hVol);
                batch.entries.clear();
                batch.nameArena.clear();
                return false;
            }

            size_t chunkAdded = 0;
            uint32_t numRecs = toRead / recordSize;
            for (uint32_t r = 0; r < numRecs; ++r, ++currentFrn) {
                parsedRec.clear();
                uint8_t* recPtr = chunkBuf.data() + static_cast<size_t>(r) * recordSize;
                if (NtfsMft::ParseMftRecord(recPtr, recordSize, bytesPerSector, currentFrn, parsedRec) > 0) {
                    for (const auto& re : parsedRec) {
                        uint32_t idx = static_cast<uint32_t>(batch.entries.size());
                        uint16_t nameLen = 0;
                        uint32_t off = AppendUtf8ToArena(batch.nameArena, re.nameUtf8, nameLen);

                        CompactEntry ce;
                        ce.nameOff      = off;
                        ce.nameLen      = nameLen;
                        ce.driveIdx     = 0;
                        ce.parentIdx    = -1;
                        ce.size         = re.size;
                        ce.dateModified = re.dateModified;
                        ce.attributes   = re.attributes;
                        ce.isFolder     = re.isFolder;

                        batch.entries.push_back(ce);
                        parentFrns.push_back(re.parentFrn);
                        if (re.isFolder) {
                            folderFrnToIdx.Emplace(re.frn, idx);
                        }
                        ++chunkAdded;
                    }
                }
            }
            m_progressCount.fetch_add(chunkAdded, std::memory_order_relaxed);
            posInRun += toRead;
            bytesProcessed += toRead;
        }
    }
    CloseHandle(hVol);

    if (m_stopFlag.load() || batch.entries.empty()) {
        batch.entries.clear();
        batch.nameArena.clear();
        return false;
    }

    // Resolve parent folder indices and prune orphaned entries that don't connect to root FRN 5
    const size_t n = batch.entries.size();
    std::vector<uint8_t> reachable(n, 0);
    for (size_t i = 0; i < n; ++i) {
        if (parentFrns[i] == 5) {
            batch.entries[i].parentIdx = -1;
            reachable[i] = 1;
        } else {
            uint32_t pIdx = 0;
            if (folderFrnToIdx.Find(parentFrns[i], pIdx) && pIdx != static_cast<uint32_t>(i)) {
                batch.entries[i].parentIdx = static_cast<int32_t>(pIdx);
            } else {
                batch.entries[i].parentIdx = -2; // Unresolved orphan
            }
        }
    }

    // Verify full parent chain reaches root (-1)
    for (size_t i = 0; i < n; ++i) {
        if (reachable[i]) continue;
        if (batch.entries[i].parentIdx == -2) continue;
        int32_t cur = batch.entries[i].parentIdx;
        int depth = 0;
        bool ok = false;
        while (cur >= 0 && static_cast<size_t>(cur) < n && depth < 64) {
            if (reachable[cur]) { ok = true; break; }
            int32_t nxt = batch.entries[cur].parentIdx;
            if (nxt == -1) { ok = true; break; }
            if (nxt == -2 || nxt == cur) break;
            cur = nxt;
            ++depth;
        }
        if (ok) reachable[i] = 1;
    }

    // Compact away any unreachable deleted-parent orphans while remapping parentIdx
    std::vector<int32_t> remap(n, -1);
    std::vector<CompactEntry> cleanEntries;
    cleanEntries.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        if (reachable[i]) {
            remap[i] = static_cast<int32_t>(cleanEntries.size());
            cleanEntries.push_back(batch.entries[i]);
        }
    }
    for (auto& ce : cleanEntries) {
        if (ce.parentIdx >= 0) {
            ce.parentIdx = remap[static_cast<size_t>(ce.parentIdx)];
        }
    }
    batch.entries.swap(cleanEntries);
    batch.usedMft = true;
    return !batch.entries.empty();
}

bool IndexEngine::IndexVolumeNtfsUsn(wchar_t driveLetter, DriveBatch& batch) {
    wchar_t volPath[16] = {};
    swprintf_s(volPath, L"\\\\.\\%c:", driveLetter);

    HANDLE hVol = CreateFileW(
        volPath,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr
    );
    if (hVol == INVALID_HANDLE_VALUE) return false;

    USN_JOURNAL_DATA_V0 journalData = {};
    DWORD bytesReturned = 0;
    USN highUsn = MAXLONGLONG;
    if (DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &journalData, sizeof(journalData), &bytesReturned, nullptr)) {
        highUsn = journalData.NextUsn;
    }

    batch.driveRoot = std::wstring(1, driveLetter) + L":";
    batch.entries.reserve(250000);
    batch.nameArena.reserve(8 * 1024 * 1024);

    FlatFrnMap folderFrnToIdx(131072);
    std::vector<uint64_t> parentFrns;
    parentFrns.reserve(250000);

    MFT_ENUM_DATA_V0 med = {};
    med.StartFileReferenceNumber = 0;
    med.LowUsn = 0;
    med.HighUsn = highUsn;

    constexpr DWORD kBufSize = 2 * 1024 * 1024;
    std::vector<BYTE> buffer(kBufSize);

    bool gotAnyBatch = false;
    while (!m_stopFlag.load()) {
        DWORD retBytes = 0;
        BOOL ok = DeviceIoControl(
            hVol,
            FSCTL_ENUM_USN_DATA,
            &med,
            sizeof(med),
            buffer.data(),
            kBufSize,
            &retBytes,
            nullptr
        );
        if (!ok || retBytes <= sizeof(USN)) break;
        gotAnyBatch = true;

        DWORD offset = sizeof(USN);
        size_t batchCount = 0;
        while (offset < retBytes) {
            auto* rec = reinterpret_cast<PUSN_RECORD_V2>(buffer.data() + offset);
            if (rec->RecordLength == 0) break;

            uint16_t wLen = static_cast<uint16_t>(rec->FileNameLength / sizeof(wchar_t));
            if (wLen > 0 && rec->FileName[0] != L'$') {
                uint32_t idx = static_cast<uint32_t>(batch.entries.size());
                uint16_t u8Len = 0;
                uint32_t off = AppendWideAsUtf8ToArena(batch.nameArena, rec->FileName, wLen, u8Len);

                CompactEntry ce;
                ce.nameOff    = off;
                ce.nameLen    = u8Len;
                ce.driveIdx   = 0;
                ce.parentIdx  = -1;
                ce.attributes = rec->FileAttributes;
                ce.isFolder   = (rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;

                batch.entries.push_back(ce);
                parentFrns.push_back(rec->ParentFileReferenceNumber);

                if (ce.isFolder) {
                    folderFrnToIdx.Emplace(rec->FileReferenceNumber, idx);
                }
                ++batchCount;
            }
            offset += rec->RecordLength;
        }
        m_progressCount.fetch_add(batchCount, std::memory_order_relaxed);
        med.StartFileReferenceNumber = *reinterpret_cast<DWORDLONG*>(buffer.data());
    }
    CloseHandle(hVol);

    if (m_stopFlag.load() || !gotAnyBatch) {
        batch.entries.clear();
        batch.nameArena.clear();
        return false;
    }

    const size_t n = batch.entries.size();
    for (size_t i = 0; i < n; ++i) {
        uint32_t pIdx = 0;
        if (folderFrnToIdx.Find(parentFrns[i], pIdx) && pIdx != static_cast<uint32_t>(i)) {
            batch.entries[i].parentIdx = static_cast<int32_t>(pIdx);
        }
    }
    batch.usedMft = true;
    return true;
}

void IndexEngine::IndexVolumeFallback(const std::wstring& rootPath, DriveBatch& batch) {
    std::wstring cleanRoot = rootPath;
    if (!cleanRoot.empty() && cleanRoot.back() == L'\\') cleanRoot.pop_back();
    batch.driveRoot = cleanRoot;

    struct DirJob {
        std::wstring fullPath;
        int32_t parentIdx;
    };

    std::mutex queueMutex;
    std::condition_variable queueCv;
    std::deque<DirJob> dirs;
    dirs.push_back({ cleanRoot, -1 });
    int activeWorkers = 0;

    std::mutex batchMutex;
    batch.entries.reserve(65536);
    batch.nameArena.reserve(2 * 1024 * 1024);

    constexpr int kWorkers = 4;
    std::vector<std::thread> workers;
    workers.reserve(kWorkers);

    for (int w = 0; w < kWorkers; ++w) {
        workers.emplace_back([&]() {
            std::vector<CompactEntry> localEntries;
            std::vector<char>         localNames;
            std::vector<std::pair<std::wstring, size_t>> localSubdirs;
            localEntries.reserve(512);
            localNames.reserve(16384);
            localSubdirs.reserve(64);

            while (!m_stopFlag.load()) {
                DirJob job;
                {
                    std::unique_lock<std::mutex> lock(queueMutex);
                    queueCv.wait(lock, [&]() {
                        return m_stopFlag.load() || !dirs.empty() || activeWorkers == 0;
                    });
                    if (m_stopFlag.load() || (dirs.empty() && activeWorkers == 0)) break;
                    job = std::move(dirs.front());
                    dirs.pop_front();
                    ++activeWorkers;
                }

                localEntries.clear();
                localNames.clear();
                localSubdirs.clear();

                std::wstring searchPattern = (job.fullPath.size() >= 200)
                    ? (L"\\\\?\\" + job.fullPath + L"\\*")
                    : (job.fullPath + L"\\*");

                WIN32_FIND_DATAW fd = {};
                HANDLE hFind = FindFirstFileExW(
                    searchPattern.c_str(),
                    FindExInfoBasic,
                    &fd,
                    FindExSearchNameMatch,
                    nullptr,
                    FIND_FIRST_EX_LARGE_FETCH
                );
                if (hFind != INVALID_HANDLE_VALUE) {
                    do {
                        if (m_stopFlag.load()) break;
                        const wchar_t* name = fd.cFileName;
                        if (name[0] == L'.' && (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0'))) continue;

                        uint16_t wLen = static_cast<uint16_t>(wcslen(name));
                        if (wLen == 0) continue;

                        uint16_t u8Len = 0;
                        uint32_t localOff = AppendWideAsUtf8ToArena(localNames, name, wLen, u8Len);

                        CompactEntry ce;
                        ce.nameOff      = localOff;
                        ce.nameLen      = u8Len;
                        ce.driveIdx     = 0;
                        ce.parentIdx    = job.parentIdx;
                        ce.attributes   = fd.dwFileAttributes;
                        ce.isFolder     = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
                        ce.size         = ce.isFolder ? 0 : ((static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
                        ce.dateModified = FileTimeToU64(fd.ftLastWriteTime);

                        size_t localIdx = localEntries.size();
                        localEntries.push_back(ce);

                        if (ce.isFolder && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                            localSubdirs.emplace_back(job.fullPath + L"\\" + std::wstring(name, wLen), localIdx);
                        }
                    } while (FindNextFileW(hFind, &fd));
                    FindClose(hFind);
                }

                uint32_t globalEntryBase = 0;
                if (!localEntries.empty()) {
                    std::lock_guard<std::mutex> bLock(batchMutex);
                    globalEntryBase = static_cast<uint32_t>(batch.entries.size());
                    uint32_t globalCharBase = static_cast<uint32_t>(batch.nameArena.size());
                    batch.nameArena.insert(batch.nameArena.end(), localNames.begin(), localNames.end());
                    for (auto& ce : localEntries) {
                        ce.nameOff += globalCharBase;
                        batch.entries.push_back(ce);
                    }
                    m_progressCount.fetch_add(localEntries.size(), std::memory_order_relaxed);
                }

                {
                    std::lock_guard<std::mutex> lock(queueMutex);
                    for (auto& sd : localSubdirs) {
                        dirs.push_back({ std::move(sd.first), static_cast<int32_t>(globalEntryBase + sd.second) });
                    }
                    --activeWorkers;
                    if (!localSubdirs.empty() || (dirs.empty() && activeWorkers == 0)) {
                        queueCv.notify_all();
                    }
                }
            }
        });
    }

    for (auto& t : workers) {
        if (t.joinable()) t.join();
    }
}

std::shared_ptr<IndexCore> IndexEngine::BuildMergedCore(const std::vector<DriveBatch>& batches) const {
    size_t totalEntries = 0;
    size_t totalBytes   = 0;
    for (const auto& b : batches) {
        if (!b.ready) continue;
        totalEntries += b.entries.size();
        totalBytes   += b.nameArena.size();
    }

    auto core = std::make_shared<IndexCore>();
    core->entries.reserve(totalEntries);
    core->nameArena.reserve(totalBytes);

    for (const auto& b : batches) {
        if (!b.ready || b.entries.empty()) continue;
        uint32_t entryBase = static_cast<uint32_t>(core->entries.size());
        uint32_t byteBase  = static_cast<uint32_t>(core->nameArena.size());
        uint8_t  driveId   = static_cast<uint8_t>(core->driveRoots.size());
        core->driveRoots.push_back(b.driveRoot);

        core->nameArena.insert(core->nameArena.end(), b.nameArena.begin(), b.nameArena.end());
        for (auto ce : b.entries) {
            ce.nameOff += byteBase;
            ce.driveIdx = driveId;
            if (ce.parentIdx >= 0) ce.parentIdx += static_cast<int32_t>(entryBase);
            core->entries.push_back(ce);
        }
    }
    return core;
}

void IndexEngine::IndexWorker(HWND notifyHwnd) {
    std::vector<wchar_t> drives;
    DWORD driveMask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(driveMask & (1u << i))) continue;
        wchar_t letter = static_cast<wchar_t>(L'A' + i);
        wchar_t root[4] = { letter, L':', L'\\', L'\0' };
        if (GetDriveTypeW(root) == DRIVE_FIXED) drives.push_back(letter);
    }
    m_totalDriveCount.store(static_cast<int>(drives.size()));

    const bool hadExistingCache = !GetSnapshot()->Empty();

    std::vector<DriveBatch> batches(drives.size());
    std::mutex publishMutex;
    std::atomic<size_t> finishedDrives{0};
    std::vector<std::thread> driveThreads;
    driveThreads.reserve(drives.size());

    for (size_t idx = 0; idx < drives.size(); ++idx) {
        wchar_t letter = drives[idx];
        driveThreads.emplace_back([&, idx, letter]() {
            wchar_t root[4] = { letter, L':', L'\\', L'\0' };
            wchar_t fsName[32] = {};
            bool isNtfs = GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, fsName, 32)
                          && (_wcsicmp(fsName, L"NTFS") == 0);

            // Try Raw NTFS $MFT first (100% complete including ALL Hard Links + sizes/timestamps!),
            // then fall back to FSCTL_ENUM_USN_DATA, then 4-thread parallel crawler!
            bool okMft = false;
            if (isNtfs) {
                okMft = IndexVolumeRawMft(letter, batches[idx]);
                if (!okMft && !m_stopFlag.load()) {
                    okMft = IndexVolumeNtfsUsn(letter, batches[idx]);
                }
            }
            if (okMft) {
                m_usedNtfsMft.store(true);
                m_ntfsDriveCount.fetch_add(1);
            } else if (!m_stopFlag.load()) {
                IndexVolumeFallback(root, batches[idx]);
            }

            if (m_stopFlag.load()) return;

            size_t done = finishedDrives.fetch_add(1) + 1;
            {
                std::lock_guard<std::mutex> lock(publishMutex);
                batches[idx].ready = true;
                if (!hadExistingCache && done < drives.size()) {
                    auto partial = std::make_shared<IndexData>();
                    partial->core = BuildMergedCore(batches);
                    PublishSnapshot(std::move(partial));
                    if (notifyHwnd && !m_stopFlag.load()) {
                        PostMessageW(notifyHwnd, WM_APP_INDEX_UPDATED, 0, 0);
                    }
                }
            }
        });
    }
    for (auto& t : driveThreads) t.join();

    if (m_stopFlag.load()) {
        m_indexing.store(false);
        return;
    }

    auto finalCore = BuildMergedCore(batches);
    for (auto& b : batches) {
        b.entries.clear();   b.entries.shrink_to_fit();
        b.nameArena.clear(); b.nameArena.shrink_to_fit();
    }

    StartLiveWatchers(drives, notifyHwnd);

    auto unsortedSnap = std::make_shared<IndexData>();
    unsortedSnap->core = finalCore;
    m_indexing.store(false);
    PublishSnapshot(std::move(unsortedSnap));
    if (notifyHwnd && !m_stopFlag.load()) {
        PostMessageW(notifyHwnd, WM_APP_INDEX_COMPLETE, 0, 0);
    }

    if (!m_stopFlag.load()) {
        auto sortedSnap = std::make_shared<IndexData>();
        sortedSnap->core = finalCore;
        SearchEngine::BuildDefaultOrder(*sortedSnap, &m_stopFlag);
        if (!m_stopFlag.load()) {
            std::lock_guard<std::mutex> sLock(m_snapMutex);
            if (m_snapshot) {
                sortedSnap->liveEntries  = m_snapshot->liveEntries;
                sortedSnap->deletedPaths = m_snapshot->deletedPaths;
            }
            m_snapshot = std::move(sortedSnap);
            if (notifyHwnd) PostMessageW(notifyHwnd, WM_APP_INDEX_UPDATED, 0, 0);
        }
    }
    // Trim freed temporary indexing pages so Task Manager immediately shows lean RAM!
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}

bool IndexEngine::ExportEfu(const std::wstring& filePath, const IndexDataPtr& snap, const std::vector<uint32_t>& indices) const {
    if (!snap || !snap->core) return false;
    std::ofstream ofs(filePath, std::ios::binary);
    if (!ofs) return false;
    ofs << "\xEF\xBB\xBF" << "Filename,Size,Date Modified,Date Created,Attributes\r\n";

    for (uint32_t idx : indices) {
        if (idx >= snap->Size()) continue;
        std::string full = SearchEngine::WideToUtf8(snap->GetFullPath(idx));
        ofs << "\"" << full << "\","
            << (snap->IsFolder(idx) ? "" : std::to_string(snap->FileSize(idx))) << ","
            << snap->DateModified(idx) << ","
            << snap->DateCreated(idx) << ","
            << snap->Attributes(idx) << "\r\n";
    }
    return true;
}

bool IndexEngine::SaveDatabase(const std::wstring& dbPath) const {
    auto snap = GetSnapshot();
    if (!snap || snap->BaseSize() == 0) return false;
    std::ofstream ofs(dbPath, std::ios::binary);
    if (!ofs) return false;

    const auto& entries    = snap->Entries();
    const auto& nameArena  = snap->NameArena();
    const auto& driveRoots = snap->DriveRoots();

    uint32_t magic      = 0x35564545; // 'EEV5' compact 32B entries + single UTF-8 arena
    uint32_t entryCount = static_cast<uint32_t>(entries.size());
    uint32_t arenaBytes = static_cast<uint32_t>(nameArena.size());
    uint32_t driveCount = static_cast<uint32_t>(driveRoots.size());
    uint32_t orderCount = snap->hasDefaultOrder ? static_cast<uint32_t>(snap->defaultOrder.size()) : 0;

    ofs.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    ofs.write(reinterpret_cast<const char*>(&entryCount), sizeof(entryCount));
    ofs.write(reinterpret_cast<const char*>(&arenaBytes), sizeof(arenaBytes));
    ofs.write(reinterpret_cast<const char*>(&driveCount), sizeof(driveCount));
    ofs.write(reinterpret_cast<const char*>(&orderCount), sizeof(orderCount));

    for (const auto& dr : driveRoots) {
        uint32_t len = static_cast<uint32_t>(dr.size());
        ofs.write(reinterpret_cast<const char*>(&len), sizeof(len));
        if (len > 0) ofs.write(reinterpret_cast<const char*>(dr.data()), len * sizeof(wchar_t));
    }

    if (entryCount > 0) ofs.write(reinterpret_cast<const char*>(entries.data()), static_cast<std::streamsize>(entryCount) * sizeof(CompactEntry));
    if (arenaBytes > 0) ofs.write(nameArena.data(), static_cast<std::streamsize>(arenaBytes));
    if (orderCount > 0) ofs.write(reinterpret_cast<const char*>(snap->defaultOrder.data()), static_cast<std::streamsize>(orderCount) * sizeof(uint32_t));
    return ofs.good();
}

bool IndexEngine::LoadDatabase(const std::wstring& dbPath) {
    std::ifstream ifs(dbPath, std::ios::binary);
    if (!ifs) return false;

    uint32_t magic = 0, entryCount = 0, arenaBytes = 0, driveCount = 0, orderCount = 0;
    ifs.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    if (magic != 0x35564545) return false;
    ifs.read(reinterpret_cast<char*>(&entryCount), sizeof(entryCount));
    ifs.read(reinterpret_cast<char*>(&arenaBytes), sizeof(arenaBytes));
    ifs.read(reinterpret_cast<char*>(&driveCount), sizeof(driveCount));
    ifs.read(reinterpret_cast<char*>(&orderCount), sizeof(orderCount));
    if (!ifs || entryCount == 0 || entryCount > 20000000 || arenaBytes == 0 || driveCount == 0 || driveCount > 64) return false;
    if (orderCount != 0 && orderCount != entryCount) return false;

    auto core = std::make_shared<IndexCore>();
    core->driveRoots.resize(driveCount);
    for (uint32_t i = 0; i < driveCount; ++i) {
        uint32_t len = 0;
        ifs.read(reinterpret_cast<char*>(&len), sizeof(len));
        if (!ifs || len > 32) return false;
        core->driveRoots[i].resize(len);
        if (len > 0) ifs.read(reinterpret_cast<char*>(core->driveRoots[i].data()), len * sizeof(wchar_t));
    }

    core->entries.resize(entryCount);
    core->nameArena.resize(arenaBytes);
    ifs.read(reinterpret_cast<char*>(core->entries.data()), static_cast<std::streamsize>(entryCount) * sizeof(CompactEntry));
    ifs.read(core->nameArena.data(), static_cast<std::streamsize>(arenaBytes));
    if (!ifs) return false;

    auto data = std::make_shared<IndexData>();
    data->core = std::move(core);
    if (orderCount > 0) {
        data->defaultOrder.resize(orderCount);
        ifs.read(reinterpret_cast<char*>(data->defaultOrder.data()), static_cast<std::streamsize>(orderCount) * sizeof(uint32_t));
        if (!ifs) return false;
        data->hasDefaultOrder = true;
    }

    PublishSnapshot(std::move(data));
    return true;
}
