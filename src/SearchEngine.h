#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

// Ultra-compact trivially-copyable entry (32 bytes -> 2 entries per 64-byte CPU cache line!)
struct CompactEntry {
    uint32_t nameOff = 0;      // Byte offset into IndexCore::nameArena (null-terminated UTF-8)
    int32_t  parentIdx = -1;   // Index of parent folder in entries (-1 = drive root)
    uint64_t size = 0;
    uint64_t dateModified = 0; // FILETIME as uint64
    uint32_t attributes = 0;
    uint16_t nameLen = 0;      // Byte length in UTF-8
    uint8_t  driveIdx = 0;     // Index into IndexCore::driveRoots (e.g. "C:")
    uint8_t  isFolder = 0;
};
static_assert(sizeof(CompactEntry) == 32, "CompactEntry must be 32 bytes for optimal RAM & cache-line density");

// Real-time live entry captured by the background file-system watcher (ReadDirectoryChangesW)
struct LiveEntry {
    std::string  nameUtf8;
    std::wstring name;
    std::wstring nameLower;
    std::wstring parentPath;
    std::wstring fullPathLower;
    uint32_t     attributes = 0;
    uint64_t     size = 0;
    uint64_t     dateModified = 0;
    uint64_t     dateCreated = 0;
    uint8_t      isFolder = 0;
};

// Single compact UTF-8 nameArena (NO duplicated lowerArena -> ~65% less string RAM & 2x higher cache density!)
struct IndexCore {
    std::vector<CompactEntry> entries;
    std::vector<char>         nameArena;   // Single-copy null-terminated UTF-8 names
    std::vector<std::wstring> driveRoots;  // e.g. L"C:", L"D:"
};

struct IndexData {
    std::shared_ptr<const IndexCore>                        core = std::make_shared<const IndexCore>();
    std::shared_ptr<const std::vector<LiveEntry>>           liveEntries;
    std::shared_ptr<const std::unordered_set<std::wstring>> deletedPaths;
    std::vector<uint32_t>                                   defaultOrder; // Pre-sorted base indices
    bool                                                    hasDefaultOrder = false;

    inline const std::vector<CompactEntry>& Entries() const { return core->entries; }
    inline const std::vector<char>&         NameArena() const { return core->nameArena; }
    inline const std::vector<std::wstring>& DriveRoots() const { return core->driveRoots; }

    inline uint32_t BaseSize() const { return core ? static_cast<uint32_t>(core->entries.size()) : 0; }
    inline uint32_t LiveSize() const { return liveEntries ? static_cast<uint32_t>(liveEntries->size()) : 0; }
    inline size_t   Size() const { return static_cast<size_t>(BaseSize()) + static_cast<size_t>(LiveSize()); }
    inline bool     Empty() const { return Size() == 0; }

    inline bool IsLive(uint32_t idx) const { return idx >= BaseSize(); }

    inline const char* NameUtf8Ptr(uint32_t idx) const {
        uint32_t base = BaseSize();
        if (idx < base) return core->nameArena.data() + core->entries[idx].nameOff;
        return (*liveEntries)[idx - base].nameUtf8.c_str();
    }
    inline uint16_t NameUtf8Len(uint32_t idx) const {
        uint32_t base = BaseSize();
        if (idx < base) return core->entries[idx].nameLen;
        return static_cast<uint16_t>((*liveEntries)[idx - base].nameUtf8.size());
    }
    inline bool IsFolder(uint32_t idx) const {
        uint32_t base = BaseSize();
        if (idx < base) return core->entries[idx].isFolder != 0;
        return (*liveEntries)[idx - base].isFolder != 0;
    }
    inline uint64_t FileSize(uint32_t idx) const {
        uint32_t base = BaseSize();
        if (idx < base) return core->entries[idx].size;
        return (*liveEntries)[idx - base].size;
    }
    inline uint64_t DateModified(uint32_t idx) const {
        uint32_t base = BaseSize();
        if (idx < base) return core->entries[idx].dateModified;
        return (*liveEntries)[idx - base].dateModified;
    }
    inline uint64_t DateCreated(uint32_t idx) const {
        uint32_t base = BaseSize();
        if (idx < base) return core->entries[idx].dateModified;
        return (*liveEntries)[idx - base].dateCreated;
    }
    inline uint32_t Attributes(uint32_t idx) const {
        uint32_t base = BaseSize();
        if (idx < base) return core->entries[idx].attributes;
        return (*liveEntries)[idx - base].attributes;
    }

    // Decodes UTF-8 filename to UTF-16 on-demand (only called for visible UI rows or Unicode regex/path)
    std::wstring GetNameW(uint32_t idx) const;
    std::wstring GetParentPath(uint32_t idx) const;
    std::wstring GetFullPath(uint32_t idx) const;
    bool IsDeleted(uint32_t idx) const;
};

using IndexDataPtr = std::shared_ptr<const IndexData>;

enum class FilterCategory {
    All = 0,
    Audio,
    Compressed,
    Document,
    Executable,
    Folder,
    Picture,
    Video
};

struct SearchOptions {
    bool matchCase = false;
    bool matchWholeWord = false;
    bool matchPath = false;
    bool matchRegex = false;
    FilterCategory filter = FilterCategory::All;
    int sortColumn = 0;       // 0=Name, 1=Path, 2=Size, 3=DateModified
    bool sortAscending = true;
};

class SearchEngine {
public:
    static std::wstring ToLower(const std::wstring& s);
    static std::string  WideToUtf8(const std::wstring& w);
    static std::wstring Utf8ToWide(const char* s, size_t len);
    static const char*  GetExtensionPtrUtf8(const char* name, uint16_t nameLen);
    static void         BuildDefaultOrder(IndexData& data, const std::atomic<bool>* stopFlag = nullptr);

    static std::vector<uint32_t> Execute(
        const IndexData& data,
        const std::wstring& query,
        const SearchOptions& opts,
        const std::atomic<uint64_t>* cancelGen = nullptr,
        uint64_t myGen = 0
    );

private:
    static bool MatchesCategory(const IndexData& data, uint32_t idx, FilterCategory cat);
};
