#include "SearchEngine.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <condition_variable>
#include <cstring>
#include <cwctype>
#include <functional>
#include <mutex>
#include <regex>
#include <sstream>
#include <string_view>
#include <thread>

namespace {

// 256-byte ASCII lowercase table (1 CPU cycle per byte, zero branches!)
constexpr std::array<uint8_t, 256> MakeAsciiLowerTable() {
    std::array<uint8_t, 256> t{};
    for (int i = 0; i < 256; ++i) {
        t[static_cast<size_t>(i)] = (i >= 'A' && i <= 'Z') ? static_cast<uint8_t>(i + 32) : static_cast<uint8_t>(i);
    }
    return t;
}
constexpr auto kAsciiLower = MakeAsciiLowerTable();

inline bool IsPureAscii(const std::string& s) {
    for (unsigned char c : s) {
        if (c >= 0x80) return false;
    }
    return true;
}

inline bool IsAsciiAlpha(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

inline bool IsAsciiAlnum(unsigned char c) {
    return IsAsciiAlpha(c) || (c >= '0' && c <= '9');
}

// Fast case-insensitive ASCII substring search directly on UTF-8 nameArena (ZERO heap allocation!)
inline bool FastContainsAsciiCI(const char* hay, size_t hayLen, const char* nedLower, size_t nedLen, char firstLo, char firstHi) {
    if (nedLen == 0) return true;
    if (nedLen > hayLen) return false;
    const size_t limit = hayLen - nedLen;

    if (nedLen == 1) {
        for (size_t i = 0; i <= limit; ++i) {
            if (hay[i] == firstLo || hay[i] == firstHi) return true;
        }
        return false;
    }

    const char lastLo = nedLower[nedLen - 1];
    const char lastHi = (lastLo >= 'a' && lastLo <= 'z') ? static_cast<char>(lastLo - 32) : lastLo;

    for (size_t i = 0; i <= limit; ++i) {
        char c0 = hay[i];
        if (c0 != firstLo && c0 != firstHi) continue;
        char cl = hay[i + nedLen - 1];
        if (cl != lastLo && cl != lastHi) continue;
        bool ok = true;
        for (size_t j = 1; j + 1 < nedLen; ++j) {
            if (kAsciiLower[static_cast<unsigned char>(hay[i + j])] != static_cast<uint8_t>(nedLower[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

// Fast exact-case UTF-8 substring search using memchr + memcmp
inline bool FastContainsCS(const char* hay, size_t hayLen, const char* ned, size_t nedLen) {
    if (nedLen == 0) return true;
    if (nedLen > hayLen) return false;
    const char* cur = hay;
    const char* end = hay + (hayLen - nedLen + 1);
    const char first = ned[0];
    if (nedLen == 1) return std::memchr(hay, first, hayLen) != nullptr;
    while (cur < end) {
        const char* p = static_cast<const char*>(std::memchr(cur, first, static_cast<size_t>(end - cur)));
        if (!p) return false;
        if (std::memcmp(p + 1, ned + 1, nedLen - 1) == 0) return true;
        cur = p + 1;
    }
    return false;
}

inline int CompareUtf8AsciiCI(const char* a, size_t aLen, const char* b, size_t bLen) {
    size_t n = aLen < bLen ? aLen : bLen;
    for (size_t i = 0; i < n; ++i) {
        uint8_t ca = kAsciiLower[static_cast<unsigned char>(a[i])];
        uint8_t cb = kAsciiLower[static_cast<unsigned char>(b[i])];
        if (ca != cb) return (ca < cb) ? -1 : 1;
    }
    if (aLen != bLen) return (aLen < bLen) ? -1 : 1;
    return 0;
}

inline bool EqualsAsciiCI(const char* a, size_t aLen, const char* bLower, size_t bLen) {
    if (aLen != bLen) return false;
    for (size_t i = 0; i < aLen; ++i) {
        if (kAsciiLower[static_cast<unsigned char>(a[i])] != static_cast<uint8_t>(bLower[i])) return false;
    }
    return true;
}

inline bool EndsWithAsciiCI(const char* hay, size_t hayLen, const char* sufLower, size_t sufLen) {
    if (hayLen < sufLen) return false;
    const char* p = hay + (hayLen - sufLen);
    for (size_t i = 0; i < sufLen; ++i) {
        if (kAsciiLower[static_cast<unsigned char>(p[i])] != static_cast<uint8_t>(sufLower[i])) return false;
    }
    return true;
}

inline bool StartsWithAsciiCI(const char* hay, size_t hayLen, const char* preLower, size_t preLen) {
    if (hayLen < preLen) return false;
    for (size_t i = 0; i < preLen; ++i) {
        if (kAsciiLower[static_cast<unsigned char>(hay[i])] != static_cast<uint8_t>(preLower[i])) return false;
    }
    return true;
}

inline bool WildcardMatchAsciiCI(const char* str, const char* patLower) {
    const char* sStar = nullptr;
    const char* pStar = nullptr;
    while (*str) {
        if (*patLower == '?' || kAsciiLower[static_cast<unsigned char>(*str)] == static_cast<uint8_t>(*patLower)) {
            ++str; ++patLower;
        } else if (*patLower == '*') {
            pStar = patLower++;
            sStar = str;
        } else if (pStar) {
            patLower = pStar + 1;
            str = ++sStar;
        } else {
            return false;
        }
    }
    while (*patLower == '*') ++patLower;
    return *patLower == '\0';
}

inline bool WildcardMatchCS(const char* str, const char* pat) {
    const char* sStar = nullptr;
    const char* pStar = nullptr;
    while (*str) {
        if (*pat == '?' || *pat == *str) {
            ++str; ++pat;
        } else if (*pat == '*') {
            pStar = pat++;
            sStar = str;
        } else if (pStar) {
            pat = pStar + 1;
            str = ++sStar;
        } else {
            return false;
        }
    }
    while (*pat == '*') ++pat;
    return *pat == '\0';
}

inline bool WildcardMatchW(const wchar_t* str, const wchar_t* pat) {
    const wchar_t* sStar = nullptr;
    const wchar_t* pStar = nullptr;
    while (*str) {
        if (*pat == L'?' || *pat == *str) {
            ++str; ++pat;
        } else if (*pat == L'*') {
            pStar = pat++;
            sStar = str;
        } else if (pStar) {
            pat = pStar + 1;
            str = ++sStar;
        } else {
            return false;
        }
    }
    while (*pat == L'*') ++pat;
    return *pat == L'\0';
}

inline bool ContainsWholeWordAsciiCI(const char* hay, size_t hayLen, const char* nedLower, size_t nedLen, char firstLo, char firstHi) {
    if (nedLen == 0) return true;
    if (nedLen > hayLen) return false;
    const size_t limit = hayLen - nedLen;
    for (size_t i = 0; i <= limit; ++i) {
        if (hay[i] != firstLo && hay[i] != firstHi) continue;
        bool ok = true;
        for (size_t j = 1; j < nedLen; ++j) {
            if (kAsciiLower[static_cast<unsigned char>(hay[i + j])] != static_cast<uint8_t>(nedLower[j])) {
                ok = false; break;
            }
        }
        if (ok) {
            bool leftOk  = (i == 0) || !IsAsciiAlnum(static_cast<unsigned char>(hay[i - 1]));
            size_t end   = i + nedLen;
            bool rightOk = (end >= hayLen) || !IsAsciiAlnum(static_cast<unsigned char>(hay[end]));
            if (leftOk && rightOk) return true;
        }
    }
    return false;
}

inline bool ContainsWholeWordW(const wchar_t* hay, size_t hayLen, const wchar_t* needle, size_t nedLen) {
    if (nedLen == 0) return true;
    const wchar_t* p = wcsstr(hay, needle);
    while (p) {
        size_t pos = static_cast<size_t>(p - hay);
        bool leftOk  = (pos == 0) || !iswalnum(hay[pos - 1]);
        size_t end   = pos + nedLen;
        bool rightOk = (end >= hayLen) || !iswalnum(hay[end]);
        if (leftOk && rightOk) return true;
        p = wcsstr(p + 1, needle);
    }
    return false;
}

// Persistent lightweight search thread pool (zero OS thread creation per keystroke!)
class SearchThreadPool {
public:
    static SearchThreadPool& Instance() {
        static SearchThreadPool pool;
        return pool;
    }

    unsigned int ThreadCount() const { return m_count; }

    void RunParallel(unsigned int tasks, const std::function<void(unsigned int)>& fn) {
        if (tasks <= 1) { fn(0); return; }
        std::unique_lock<std::mutex> apiLock(m_apiMutex);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_fn = &fn;
            m_activeTasks = tasks;
            m_remaining = tasks - 1;
            ++m_gen;
        }
        m_cvWork.notify_all();
        fn(0);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cvDone.wait(lock, [&]() { return m_remaining == 0; });
            m_fn = nullptr;
        }
    }

private:
    SearchThreadPool() {
        unsigned int hw = std::thread::hardware_concurrency();
        if (hw < 2) hw = 2;
        if (hw > 16) hw = 16;
        m_count = hw;
        m_workers.reserve(m_count - 1);
        for (unsigned int i = 1; i < m_count; ++i) {
            m_workers.emplace_back([this, i]() { WorkerLoop(i); });
        }
    }

    ~SearchThreadPool() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stop = true;
            ++m_gen;
        }
        m_cvWork.notify_all();
        for (auto& w : m_workers) {
            if (w.joinable()) w.join();
        }
    }

    void WorkerLoop(unsigned int id) {
        uint64_t lastGen = 0;
        while (true) {
            const std::function<void(unsigned int)>* fn = nullptr;
            bool shouldRun = false;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cvWork.wait(lock, [&]() { return m_stop || m_gen != lastGen; });
                if (m_stop) break;
                lastGen = m_gen;
                if (id < m_activeTasks && m_fn) {
                    fn = m_fn;
                    shouldRun = true;
                }
            }
            if (shouldRun && fn) {
                (*fn)(id);
                std::lock_guard<std::mutex> lock(m_mutex);
                if (--m_remaining == 0) {
                    m_cvDone.notify_one();
                }
            }
        }
    }

    unsigned int m_count = 4;
    std::mutex m_apiMutex;
    std::mutex m_mutex;
    std::condition_variable m_cvWork;
    std::condition_variable m_cvDone;
    const std::function<void(unsigned int)>* m_fn = nullptr;
    unsigned int m_activeTasks = 0;
    unsigned int m_remaining = 0;
    uint64_t m_gen = 0;
    bool m_stop = false;
    std::vector<std::thread> m_workers;
};

template <size_t N>
inline bool ExtInSortedArrayAsciiCI(const std::array<std::string_view, N>& arr, const char* ext, size_t extLen) {
    char buf[16];
    if (extLen == 0 || extLen >= sizeof(buf)) return false;
    for (size_t i = 0; i < extLen; ++i) {
        buf[i] = static_cast<char>(kAsciiLower[static_cast<unsigned char>(ext[i])]);
    }
    std::string_view key(buf, extLen);
    return std::binary_search(arr.begin(), arr.end(), key);
}

uint64_t ParseSizeSpec(const std::wstring& s) {
    if (s.empty()) return 0;
    size_t idx = 0;
    double val = 0.0;
    try { val = std::stod(s, &idx); } catch (...) { return 0; }
    std::wstring unit = SearchEngine::ToLower(s.substr(idx));
    if (unit == L"kb" || unit == L"k") return static_cast<uint64_t>(val * 1024.0);
    if (unit == L"mb" || unit == L"m") return static_cast<uint64_t>(val * 1024.0 * 1024.0);
    if (unit == L"gb" || unit == L"g") return static_cast<uint64_t>(val * 1024.0 * 1024.0 * 1024.0);
    if (unit == L"tb" || unit == L"t") return static_cast<uint64_t>(val * 1024.0 * 1024.0 * 1024.0 * 1024.0);
    return static_cast<uint64_t>(val);
}

enum class TermKind {
    Plain,
    Wildcard,
    Regex,
    ExtList,
    FolderOnly,
    FileOnly,
    SizeCompare,
    PathSubstr
};

struct ParsedTerm {
    bool negate = false;
    TermKind kind = TermKind::Plain;
    std::wstring valueW;
    std::wstring valueLowerW;
    std::string  valueUtf8;
    std::string  valueLowerUtf8;
    bool         isAscii = true;
    char         firstLo = 0;
    char         firstHi = 0;

    std::string  wcPrefixUtf8;
    std::string  wcPrefixLowerUtf8;
    std::string  wcSuffixUtf8;
    std::string  wcSuffixLowerUtf8;

    bool pathHasSlash = false;
    std::vector<std::string> extListUtf8;
    wchar_t sizeOp = L'=';
    uint64_t sizeBytes = 0;
    bool hasRegex = false;
    std::wregex regexObj;
};

struct OrGroup {
    std::vector<ParsedTerm> alts;
};

inline int TermCost(const ParsedTerm& t, const SearchOptions& opts) {
    int base = 10;
    switch (t.kind) {
        case TermKind::FolderOnly:
        case TermKind::FileOnly:    base = 1; break;
        case TermKind::SizeCompare: base = 2; break;
        case TermKind::ExtList:     base = 3; break;
        case TermKind::Plain:
            base = opts.matchPath ? 20 : (opts.matchWholeWord ? 6 : (t.isAscii ? 4 : 7));
            break;
        case TermKind::Wildcard:
            base = opts.matchPath ? 22 : ((!t.wcSuffixLowerUtf8.empty() || !t.wcPrefixLowerUtf8.empty()) ? 4 : 5);
            break;
        case TermKind::PathSubstr:  base = 20; break;
        case TermKind::Regex:       base = 50; break;
    }
    if (t.negate) base += 3;
    return base;
}

ParsedTerm ParseSingleTerm(std::wstring raw, const SearchOptions& opts) {
    ParsedTerm t;
    if (!raw.empty() && raw[0] == L'!') {
        t.negate = true;
        raw.erase(0, 1);
    }
    std::wstring lowerW = SearchEngine::ToLower(raw);

    if (lowerW == L"folder:") { t.kind = TermKind::FolderOnly; return t; }
    if (lowerW == L"file:")   { t.kind = TermKind::FileOnly; return t; }
    if (lowerW.rfind(L"ext:", 0) == 0) {
        t.kind = TermKind::ExtList;
        std::wstringstream ss(lowerW.substr(4));
        std::wstring item;
        while (std::getline(ss, item, L';')) {
            if (!item.empty() && item[0] == L'.') item.erase(0, 1);
            if (!item.empty()) t.extListUtf8.push_back(SearchEngine::WideToUtf8(item));
        }
        return t;
    }
    if (lowerW.rfind(L"size:", 0) == 0) {
        t.kind = TermKind::SizeCompare;
        std::wstring spec = lowerW.substr(5);
        if (!spec.empty() && (spec[0] == L'>' || spec[0] == L'<' || spec[0] == L'=')) {
            t.sizeOp = spec[0];
            spec.erase(0, 1);
        }
        t.sizeBytes = ParseSizeSpec(spec);
        return t;
    }
    if (lowerW.rfind(L"path:", 0) == 0 || lowerW.rfind(L"parent:", 0) == 0) {
        t.kind = TermKind::PathSubstr;
        size_t colon = raw.find(L':');
        t.valueW = raw.substr(colon + 1);
        t.valueLowerW = SearchEngine::ToLower(t.valueW);
        t.valueUtf8 = SearchEngine::WideToUtf8(t.valueW);
        t.valueLowerUtf8 = SearchEngine::WideToUtf8(t.valueLowerW);
        t.isAscii = IsPureAscii(t.valueLowerUtf8);
        if (!t.valueLowerUtf8.empty()) {
            t.firstLo = t.valueLowerUtf8[0];
            t.firstHi = (t.firstLo >= 'a' && t.firstLo <= 'z') ? static_cast<char>(t.firstLo - 32) : t.firstLo;
        }
        t.pathHasSlash = (t.valueLowerUtf8.find('\\') != std::string::npos) || (t.valueLowerUtf8.find('/') != std::string::npos);
        return t;
    }
    if (lowerW.rfind(L"regex:", 0) == 0 || opts.matchRegex) {
        t.kind = TermKind::Regex;
        std::wstring pat = (lowerW.rfind(L"regex:", 0) == 0) ? raw.substr(6) : raw;
        try {
            auto flags = std::regex_constants::ECMAScript;
            if (!opts.matchCase) flags |= std::regex_constants::icase;
            t.regexObj = std::wregex(pat, flags);
            t.hasRegex = true;
        } catch (...) {
            t.hasRegex = false;
        }
        return t;
    }

    t.valueW = raw;
    t.valueLowerW = lowerW;
    t.valueUtf8 = SearchEngine::WideToUtf8(raw);
    t.valueLowerUtf8 = SearchEngine::WideToUtf8(lowerW);
    t.isAscii = IsPureAscii(t.valueLowerUtf8);
    if (!t.valueLowerUtf8.empty()) {
        t.firstLo = t.valueLowerUtf8[0];
        t.firstHi = (t.firstLo >= 'a' && t.firstLo <= 'z') ? static_cast<char>(t.firstLo - 32) : t.firstLo;
    }

    if (raw.find(L'*') != std::wstring::npos || raw.find(L'?') != std::wstring::npos) {
        t.kind = TermKind::Wildcard;
        if (t.isAscii) {
            size_t firstWild = t.valueUtf8.find_first_of("*?");
            if (firstWild != std::string::npos && firstWild > 0) {
                t.wcPrefixUtf8 = t.valueUtf8.substr(0, firstWild);
                t.wcPrefixLowerUtf8 = t.valueLowerUtf8.substr(0, firstWild);
            }
            size_t lastWild = t.valueUtf8.find_last_of("*?");
            if (lastWild != std::string::npos && lastWild + 1 < t.valueUtf8.size()) {
                t.wcSuffixUtf8 = t.valueUtf8.substr(lastWild + 1);
                t.wcSuffixLowerUtf8 = t.valueLowerUtf8.substr(lastWild + 1);
            }
        }
    } else {
        t.kind = TermKind::Plain;
    }
    return t;
}

std::vector<OrGroup> ParseQuery(const std::wstring& query, const SearchOptions& opts) {
    std::vector<std::wstring> tokens;
    std::wstring cur;
    bool inQuotes = false;
    for (wchar_t c : query) {
        if (c == L'"') {
            inQuotes = !inQuotes;
        } else if (!inQuotes && iswspace(c)) {
            if (!cur.empty()) { tokens.push_back(cur); cur.clear(); }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) tokens.push_back(cur);

    std::vector<OrGroup> groups;
    for (const auto& tok : tokens) {
        OrGroup g;
        size_t start = 0;
        while (start <= tok.size()) {
            size_t bar = tok.find(L'|', start);
            std::wstring part = (bar == std::wstring::npos) ? tok.substr(start) : tok.substr(start, bar - start);
            if (!part.empty()) g.alts.push_back(ParseSingleTerm(part, opts));
            if (bar == std::wstring::npos) break;
            start = bar + 1;
        }
        if (!g.alts.empty()) {
            if (g.alts.size() > 1) {
                std::stable_sort(g.alts.begin(), g.alts.end(), [&](const ParsedTerm& a, const ParsedTerm& b) {
                    return TermCost(a, opts) < TermCost(b, opts);
                });
            }
            groups.push_back(std::move(g));
        }
    }
    // Cost-Based Query Optimizer: evaluate cheapest selective filters first!
    if (groups.size() > 1) {
        std::stable_sort(groups.begin(), groups.end(), [&](const OrGroup& a, const OrGroup& b) {
            int ca = 0, cb = 0;
            for (const auto& t : a.alts) ca += TermCost(t, opts);
            for (const auto& t : b.alts) cb += TermCost(t, opts);
            return ca < cb;
        });
    }
    return groups;
}

// Zero-allocation path: matcher walking parentIdx directly over UTF-8 nameArena!
inline bool PathMatchesZeroAlloc(const IndexData& data, uint32_t idx, const ParsedTerm& t, const SearchOptions& opts) {
    if (t.valueLowerUtf8.empty()) return true;

    // Fast path 1: single-segment ASCII path query (e.g. path:winsxs) -> zero allocations!
    if (!t.pathHasSlash && t.isAscii && !opts.matchCase && idx < data.BaseSize()) {
        const auto& entries    = data.core->entries;
        const auto& arena      = data.core->nameArena;
        const auto& driveRoots = data.core->driveRoots;
        const auto& e = entries[idx];

        const char*  nedPtr = t.valueLowerUtf8.c_str();
        const size_t nedLen = t.valueLowerUtf8.size();

        int32_t cur = e.parentIdx;
        int depth = 0;
        while (cur >= 0 && static_cast<uint32_t>(cur) < entries.size() && depth < 64) {
            const auto& pe = entries[cur];
            if (pe.nameLen >= nedLen &&
                FastContainsAsciiCI(arena.data() + pe.nameOff, pe.nameLen, nedPtr, nedLen, t.firstLo, t.firstHi)) {
                return true;
            }
            int32_t next = pe.parentIdx;
            if (next == cur) break;
            cur = next;
            ++depth;
        }
        if (nedLen <= 2 && e.driveIdx < driveRoots.size()) {
            const std::wstring& drv = driveRoots[e.driveIdx];
            if (!drv.empty()) {
                char d0 = static_cast<char>(kAsciiLower[static_cast<unsigned char>(drv[0])]);
                if (nedLen == 1) return (t.firstLo == d0 || (drv.size() > 1 && t.firstLo == static_cast<char>(drv[1])));
                if (nedLen == 2 && drv.size() >= 2) return (nedPtr[0] == d0 && nedPtr[1] == static_cast<char>(drv[1]));
            }
        }
        return false;
    }

    // Fast path 2: multi-segment ASCII path query (e.g. path:windows\winsxs) -> reusable thread_local UTF-8 buffer!
    if (t.isAscii && idx < data.BaseSize()) {
        static thread_local std::string sUtf8;
        sUtf8.clear();
        const auto& entries    = data.core->entries;
        const auto& driveRoots = data.core->driveRoots;
        const auto& arena      = data.core->nameArena;
        const auto& e          = entries[idx];
        if (e.driveIdx < driveRoots.size()) {
            for (wchar_t ch : driveRoots[e.driveIdx]) sUtf8.push_back(static_cast<char>(ch));
        }
        if (e.parentIdx >= 0) {
            uint32_t chain[64];
            int depth = 0;
            int32_t cur = e.parentIdx;
            while (cur >= 0 && static_cast<uint32_t>(cur) < entries.size() && depth < 64) {
                chain[depth++] = static_cast<uint32_t>(cur);
                int32_t next = entries[cur].parentIdx;
                if (next == cur) break;
                cur = next;
            }
            for (int i = depth - 1; i >= 0; --i) {
                sUtf8.push_back('\\');
                const auto& pe = entries[chain[i]];
                sUtf8.append(arena.data() + pe.nameOff, pe.nameLen);
            }
        }
        return opts.matchCase
            ? FastContainsCS(sUtf8.c_str(), sUtf8.size(), t.valueUtf8.c_str(), t.valueUtf8.size())
            : FastContainsAsciiCI(sUtf8.c_str(), sUtf8.size(), t.valueLowerUtf8.c_str(), t.valueLowerUtf8.size(), t.firstLo, t.firstHi);
    }

    // Unicode / live-entry fallback
    std::wstring p = data.GetParentPath(idx);
    if (!opts.matchCase) p = SearchEngine::ToLower(p);
    const std::wstring& nedW = opts.matchCase ? t.valueW : t.valueLowerW;
    return p.find(nedW) != std::wstring::npos;
}

inline bool EvalTerm(const IndexData& data, uint32_t idx, const ParsedTerm& t, const SearchOptions& opts) {
    const bool isFolder = data.IsFolder(idx);
    const char* nameU8 = data.NameUtf8Ptr(idx);
    const uint16_t nameU8Len = data.NameUtf8Len(idx);
    bool hit = false;

    switch (t.kind) {
        case TermKind::Plain: {
            if (!opts.matchPath) {
                if (t.isAscii) {
                    if (opts.matchCase) {
                        hit = opts.matchWholeWord
                            ? ContainsWholeWordW(data.GetNameW(idx).c_str(), data.GetNameW(idx).size(), t.valueW.c_str(), t.valueW.size())
                            : FastContainsCS(nameU8, nameU8Len, t.valueUtf8.c_str(), t.valueUtf8.size());
                    } else {
                        hit = opts.matchWholeWord
                            ? ContainsWholeWordAsciiCI(nameU8, nameU8Len, t.valueLowerUtf8.c_str(), t.valueLowerUtf8.size(), t.firstLo, t.firstHi)
                            : FastContainsAsciiCI(nameU8, nameU8Len, t.valueLowerUtf8.c_str(), t.valueLowerUtf8.size(), t.firstLo, t.firstHi);
                    }
                } else {
                    std::wstring nw = data.GetNameW(idx);
                    if (!opts.matchCase) nw = SearchEngine::ToLower(nw);
                    const std::wstring& nedW = opts.matchCase ? t.valueW : t.valueLowerW;
                    hit = opts.matchWholeWord
                        ? ContainsWholeWordW(nw.c_str(), nw.size(), nedW.c_str(), nedW.size())
                        : (nw.find(nedW) != std::wstring::npos);
                }
            } else {
                std::wstring full = data.GetFullPath(idx);
                if (!opts.matchCase) full = SearchEngine::ToLower(full);
                const std::wstring& nedW = opts.matchCase ? t.valueW : t.valueLowerW;
                hit = opts.matchWholeWord
                    ? ContainsWholeWordW(full.c_str(), full.size(), nedW.c_str(), nedW.size())
                    : (full.find(nedW) != std::wstring::npos);
            }
            break;
        }
        case TermKind::FolderOnly:
            hit = isFolder;
            break;
        case TermKind::FileOnly:
            hit = !isFolder;
            break;
        case TermKind::ExtList: {
            if (!isFolder) {
                const char* extPtr = SearchEngine::GetExtensionPtrUtf8(nameU8, nameU8Len);
                if (extPtr) {
                    size_t extLen = static_cast<size_t>((nameU8 + nameU8Len) - extPtr);
                    for (const auto& target : t.extListUtf8) {
                        if (EqualsAsciiCI(extPtr, extLen, target.c_str(), target.size())) {
                            hit = true;
                            break;
                        }
                    }
                }
            }
            break;
        }
        case TermKind::SizeCompare:
            if (!isFolder) {
                uint64_t sz = data.FileSize(idx);
                if (t.sizeOp == L'>') hit = sz > t.sizeBytes;
                else if (t.sizeOp == L'<') hit = sz < t.sizeBytes;
                else hit = sz == t.sizeBytes;
            }
            break;
        case TermKind::PathSubstr:
            hit = PathMatchesZeroAlloc(data, idx, t, opts);
            break;
        case TermKind::Regex:
            if (t.hasRegex) {
                std::wstring target = opts.matchPath ? data.GetFullPath(idx) : data.GetNameW(idx);
                hit = std::regex_search(target, t.regexObj);
            }
            break;
        case TermKind::Wildcard: {
            if (!opts.matchPath && t.isAscii) {
                if (opts.matchCase) {
                    if (!t.wcSuffixUtf8.empty() && (nameU8Len < t.wcSuffixUtf8.size() ||
                        std::memcmp(nameU8 + nameU8Len - t.wcSuffixUtf8.size(), t.wcSuffixUtf8.c_str(), t.wcSuffixUtf8.size()) != 0)) {
                        hit = false;
                    } else if (!t.wcPrefixUtf8.empty() && (nameU8Len < t.wcPrefixUtf8.size() ||
                        std::memcmp(nameU8, t.wcPrefixUtf8.c_str(), t.wcPrefixUtf8.size()) != 0)) {
                        hit = false;
                    } else {
                        hit = WildcardMatchCS(nameU8, t.valueUtf8.c_str());
                    }
                } else {
                    if (!t.wcSuffixLowerUtf8.empty() && !EndsWithAsciiCI(nameU8, nameU8Len, t.wcSuffixLowerUtf8.c_str(), t.wcSuffixLowerUtf8.size())) {
                        hit = false;
                    } else if (!t.wcPrefixLowerUtf8.empty() && !StartsWithAsciiCI(nameU8, nameU8Len, t.wcPrefixLowerUtf8.c_str(), t.wcPrefixLowerUtf8.size())) {
                        hit = false;
                    } else {
                        hit = WildcardMatchAsciiCI(nameU8, t.valueLowerUtf8.c_str());
                    }
                }
            } else {
                std::wstring target = opts.matchPath ? data.GetFullPath(idx) : data.GetNameW(idx);
                if (!opts.matchCase) target = SearchEngine::ToLower(target);
                const wchar_t* pat = opts.matchCase ? t.valueW.c_str() : t.valueLowerW.c_str();
                hit = WildcardMatchW(target.c_str(), pat);
            }
            break;
        }
    }
    return t.negate ? !hit : hit;
}

inline bool IsCancelled(const std::atomic<uint64_t>* cancelGen, uint64_t myGen) {
    return cancelGen && cancelGen->load(std::memory_order_relaxed) != myGen;
}

} // namespace

// ---------- IndexData methods ----------

std::wstring IndexData::GetNameW(uint32_t idx) const {
    uint32_t base = BaseSize();
    if (idx >= base) {
        uint32_t lIdx = idx - base;
        if (liveEntries && lIdx < liveEntries->size()) return (*liveEntries)[lIdx].name;
        return L"";
    }
    const auto& e = core->entries[idx];
    return SearchEngine::Utf8ToWide(core->nameArena.data() + e.nameOff, e.nameLen);
}

std::wstring IndexData::GetParentPath(uint32_t idx) const {
    uint32_t base = BaseSize();
    if (idx >= base) {
        uint32_t lIdx = idx - base;
        if (liveEntries && lIdx < liveEntries->size()) return (*liveEntries)[lIdx].parentPath;
        return L"";
    }
    const auto& entries    = core->entries;
    const auto& driveRoots = core->driveRoots;
    const auto& nameArena  = core->nameArena;

    const auto& e = entries[idx];
    const std::wstring& root = (e.driveIdx < driveRoots.size()) ? driveRoots[e.driveIdx] : L"";
    if (e.parentIdx < 0) return root;

    uint32_t chain[64];
    int depth = 0;
    int32_t cur = e.parentIdx;
    while (cur >= 0 && static_cast<uint32_t>(cur) < entries.size() && depth < 64) {
        chain[depth++] = static_cast<uint32_t>(cur);
        int32_t next = entries[cur].parentIdx;
        if (next == cur) break;
        cur = next;
    }

    std::wstring res = root;
    for (int i = depth - 1; i >= 0; --i) {
        res.push_back(L'\\');
        const auto& pe = entries[chain[i]];
        res += SearchEngine::Utf8ToWide(nameArena.data() + pe.nameOff, pe.nameLen);
    }
    return res;
}

std::wstring IndexData::GetFullPath(uint32_t idx) const {
    uint32_t base = BaseSize();
    if (idx >= base) {
        uint32_t lIdx = idx - base;
        if (!liveEntries || lIdx >= liveEntries->size()) return L"";
        const auto& le = (*liveEntries)[lIdx];
        if (le.parentPath.empty()) return le.name;
        if (le.parentPath.back() == L'\\') return le.parentPath + le.name;
        return le.parentPath + L"\\" + le.name;
    }
    std::wstring p = GetParentPath(idx);
    std::wstring n = GetNameW(idx);
    if (p.empty()) return n;
    if (p.back() != L'\\') p.push_back(L'\\');
    p += n;
    return p;
}

bool IndexData::IsDeleted(uint32_t idx) const {
    if (!deletedPaths || deletedPaths->empty()) return false;
    const uint32_t base = BaseSize();
    std::wstring fullLower;
    if (idx >= base) {
        uint32_t lIdx = idx - base;
        if (!liveEntries || lIdx >= liveEntries->size()) return false;
        fullLower = (*liveEntries)[lIdx].fullPathLower;
    } else {
        fullLower = SearchEngine::ToLower(GetFullPath(idx));
    }
    if (deletedPaths->find(fullLower) != deletedPaths->end()) return true;
    size_t pos = fullLower.rfind(L'\\');
    while (pos != std::wstring::npos && pos > 2) {
        if (deletedPaths->find(fullLower.substr(0, pos)) != deletedPaths->end()) return true;
        pos = fullLower.rfind(L'\\', pos - 1);
    }
    return false;
}

// ---------- SearchEngine static helpers ----------

std::wstring SearchEngine::ToLower(const std::wstring& s) {
    std::wstring out = s;
    for (auto& ch : out) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch + 32);
        } else if (ch > 127) {
            ch = static_cast<wchar_t>(towlower(ch));
        }
    }
    return out;
}

std::string SearchEngine::WideToUtf8(const std::wstring& w) {
    std::string out;
    out.reserve(w.size() + (w.size() >> 2));
    for (size_t i = 0; i < w.size(); ++i) {
        uint32_t cp = static_cast<uint32_t>(w[i]);
        if constexpr (sizeof(wchar_t) == 2) {
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < w.size()) {
                uint32_t lo = static_cast<uint32_t>(w[i + 1]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                    ++i;
                }
            }
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::wstring SearchEngine::Utf8ToWide(const char* s, size_t len) {
    std::wstring out;
    out.reserve(len);
    size_t i = 0;
    while (i < len) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            out.push_back(static_cast<wchar_t>(c));
            ++i;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < len) {
            uint32_t cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            out.push_back(static_cast<wchar_t>(cp));
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < len) {
            uint32_t cp = ((c & 0x0Fu) << 12)
                        | ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6)
                        | (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            out.push_back(static_cast<wchar_t>(cp));
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < len) {
            uint32_t cp = ((c & 0x07u) << 18)
                        | ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12)
                        | ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6)
                        | (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
            if constexpr (sizeof(wchar_t) == 2) {
                cp -= 0x10000;
                out.push_back(static_cast<wchar_t>(0xD800 | (cp >> 10)));
                out.push_back(static_cast<wchar_t>(0xDC00 | (cp & 0x3FF)));
            } else {
                out.push_back(static_cast<wchar_t>(cp));
            }
            i += 4;
        } else {
            out.push_back(L'?');
            ++i;
        }
    }
    return out;
}

const char* SearchEngine::GetExtensionPtrUtf8(const char* name, uint16_t nameLen) {
    if (nameLen == 0) return nullptr;
    for (int i = static_cast<int>(nameLen) - 1; i >= 0; --i) {
        if (name[i] == '.') {
            return (i > 0 && i + 1 < static_cast<int>(nameLen)) ? (name + i + 1) : nullptr;
        }
    }
    return nullptr;
}

void SearchEngine::BuildDefaultOrder(IndexData& data, const std::atomic<bool>* stopFlag) {
    const uint32_t n = data.BaseSize();
    data.defaultOrder.resize(n);
    for (uint32_t i = 0; i < n; ++i) data.defaultOrder[i] = i;
    if (n <= 1) { data.hasDefaultOrder = true; return; }

    const auto* ents = data.Entries().data();
    const char* nameBase = data.NameArena().data();
    auto cmp = [ents, nameBase](uint32_t a, uint32_t b) {
        const auto& ea = ents[a];
        const auto& eb = ents[b];
        if (ea.isFolder != eb.isFolder) return ea.isFolder > eb.isFolder;
        return CompareUtf8AsciiCI(nameBase + ea.nameOff, ea.nameLen, nameBase + eb.nameOff, eb.nameLen) < 0;
    };

    auto& pool = SearchThreadPool::Instance();
    unsigned int numChunks = (n >= 65536) ? pool.ThreadCount() : 1;
    if (numChunks == 1) {
        std::sort(data.defaultOrder.begin(), data.defaultOrder.end(), cmp);
        data.hasDefaultOrder = true;
        return;
    }

    std::vector<size_t> bounds(numChunks + 1, 0);
    for (unsigned int i = 0; i <= numChunks; ++i) {
        bounds[i] = (static_cast<size_t>(n) * i) / numChunks;
    }

    pool.RunParallel(numChunks, [&](unsigned int id) {
        if (stopFlag && stopFlag->load(std::memory_order_relaxed)) return;
        std::sort(data.defaultOrder.begin() + static_cast<ptrdiff_t>(bounds[id]),
                  data.defaultOrder.begin() + static_cast<ptrdiff_t>(bounds[id + 1]), cmp);
    });
    if (stopFlag && stopFlag->load(std::memory_order_relaxed)) return;

    std::vector<uint32_t> scratch(n);
    std::vector<size_t> curBounds = bounds;
    while (curBounds.size() > 2) {
        if (stopFlag && stopFlag->load(std::memory_order_relaxed)) return;
        unsigned int pairs = static_cast<unsigned int>((curBounds.size() - 1) / 2);
        pool.RunParallel(pairs, [&](unsigned int p) {
            size_t b0 = curBounds[p * 2];
            size_t b1 = curBounds[p * 2 + 1];
            size_t b2 = curBounds[p * 2 + 2];
            std::merge(
                data.defaultOrder.begin() + static_cast<ptrdiff_t>(b0),
                data.defaultOrder.begin() + static_cast<ptrdiff_t>(b1),
                data.defaultOrder.begin() + static_cast<ptrdiff_t>(b1),
                data.defaultOrder.begin() + static_cast<ptrdiff_t>(b2),
                scratch.begin() + static_cast<ptrdiff_t>(b0),
                cmp
            );
        });
        std::vector<size_t> nextBounds;
        for (unsigned int p = 0; p < pairs; ++p) nextBounds.push_back(curBounds[p * 2]);
        if ((curBounds.size() - 1) % 2 == 1) {
            size_t tailStart = curBounds[curBounds.size() - 2];
            size_t tailEnd   = curBounds.back();
            std::copy(
                data.defaultOrder.begin() + static_cast<ptrdiff_t>(tailStart),
                data.defaultOrder.begin() + static_cast<ptrdiff_t>(tailEnd),
                scratch.begin() + static_cast<ptrdiff_t>(tailStart)
            );
            nextBounds.push_back(tailStart);
        }
        nextBounds.push_back(n);
        curBounds.swap(nextBounds);
        data.defaultOrder.swap(scratch);
    }
    data.hasDefaultOrder = true;
}

bool SearchEngine::MatchesCategory(const IndexData& data, uint32_t idx, FilterCategory cat) {
    if (cat == FilterCategory::All) return true;
    const bool isFolder = data.IsFolder(idx);
    if (cat == FilterCategory::Folder) return isFolder;
    if (isFolder) return false;

    const char* namePtr = data.NameUtf8Ptr(idx);
    const uint16_t nameLen = data.NameUtf8Len(idx);
    const char* extPtr = GetExtensionPtrUtf8(namePtr, nameLen);
    if (!extPtr) return false;
    size_t extLen = static_cast<size_t>((namePtr + nameLen) - extPtr);

    static constexpr std::array<std::string_view, 15> kAudio = {
        "aac", "ac3", "aif", "aiff", "amr", "ape", "flac", "m4a",
        "mid", "midi", "mp3", "ogg", "opus", "wav", "wma"
    };
    static constexpr std::array<std::string_view, 14> kCompressed = {
        "7z", "ace", "arj", "bz2", "cab", "gz", "gzip", "iso",
        "lz", "rar", "tar", "tgz", "xz", "zip"
    };
    static constexpr std::array<std::string_view, 29> kDocument = {
        "c", "cpp", "cs", "csv", "doc", "docx", "epub", "h", "hpp",
        "htm", "html", "ini", "java", "js", "json", "log", "md", "odt",
        "pdf", "ppt", "pptx", "py", "rtf", "sql", "ts", "txt", "xls",
        "xlsx", "xml"
    };
    static constexpr std::array<std::string_view, 10> kExecutable = {
        "bat", "cmd", "com", "dll", "exe", "msi", "ps1", "scr", "sys", "vbs"
    };
    static constexpr std::array<std::string_view, 14> kPicture = {
        "avif", "bmp", "gif", "heic", "ico", "jpeg", "jpg", "png",
        "psd", "raw", "svg", "tif", "tiff", "webp"
    };
    static constexpr std::array<std::string_view, 15> kVideo = {
        "3gp", "asf", "avi", "flv", "m2ts", "m4v", "mkv", "mov",
        "mp4", "mpeg", "mpg", "ts", "vob", "webm", "wmv"
    };

    switch (cat) {
        case FilterCategory::Audio:      return ExtInSortedArrayAsciiCI(kAudio, extPtr, extLen);
        case FilterCategory::Compressed: return ExtInSortedArrayAsciiCI(kCompressed, extPtr, extLen);
        case FilterCategory::Document:   return ExtInSortedArrayAsciiCI(kDocument, extPtr, extLen);
        case FilterCategory::Executable: return ExtInSortedArrayAsciiCI(kExecutable, extPtr, extLen);
        case FilterCategory::Picture:    return ExtInSortedArrayAsciiCI(kPicture, extPtr, extLen);
        case FilterCategory::Video:      return ExtInSortedArrayAsciiCI(kVideo, extPtr, extLen);
        default: return true;
    }
}

std::vector<uint32_t> SearchEngine::Execute(
    const IndexData& data,
    const std::wstring& query,
    const SearchOptions& opts,
    const std::atomic<uint64_t>* cancelGen,
    uint64_t myGen
) {
    const uint32_t baseTotal = data.BaseSize();
    const uint32_t liveTotal = data.LiveSize();
    const uint32_t total = baseTotal + liveTotal;
    std::vector<uint32_t> results;
    if (total == 0) return results;

    const bool useDefaultOrder = data.hasDefaultOrder && data.defaultOrder.size() == baseTotal;
    const bool hasDeleted = data.deletedPaths && !data.deletedPaths->empty();
    std::vector<OrGroup> groups = ParseQuery(query, opts);

    if (groups.empty() && opts.filter == FilterCategory::All) {
        results.reserve(total);
        if (useDefaultOrder) {
            results.insert(results.end(), data.defaultOrder.begin(), data.defaultOrder.end());
        } else {
            results.resize(baseTotal);
            for (uint32_t i = 0; i < baseTotal; ++i) results[i] = i;
        }
        for (uint32_t i = 0; i < liveTotal; ++i) {
            uint32_t liveIdx = baseTotal + i;
            if (!hasDeleted || !data.IsDeleted(liveIdx)) results.push_back(liveIdx);
        }
        if (opts.sortColumn == 0) {
            if (useDefaultOrder && !opts.sortAscending) std::reverse(results.begin(), results.end());
            return results;
        }
    } else {
        const bool isFastAsciiPlain =
            opts.filter == FilterCategory::All &&
            !opts.matchCase && !opts.matchWholeWord && !opts.matchPath && !opts.matchRegex &&
            groups.size() == 1 && groups[0].alts.size() == 1 &&
            groups[0].alts[0].kind == TermKind::Plain && !groups[0].alts[0].negate &&
            groups[0].alts[0].isAscii && !groups[0].alts[0].valueLowerUtf8.empty();

        const char*  fastNeedle    = isFastAsciiPlain ? groups[0].alts[0].valueLowerUtf8.c_str() : nullptr;
        const size_t fastNeedleLen = isFastAsciiPlain ? groups[0].alts[0].valueLowerUtf8.size() : 0;
        const char   fastFirstLo   = isFastAsciiPlain ? groups[0].alts[0].firstLo : 0;
        const char   fastFirstHi   = isFastAsciiPlain ? groups[0].alts[0].firstHi : 0;
        const char*  nameBase      = baseTotal > 0 ? data.NameArena().data() : nullptr;
        const auto*  ents          = baseTotal > 0 ? data.Entries().data() : nullptr;

        auto& pool = SearchThreadPool::Instance();
        unsigned int numThreads = (baseTotal >= 24576) ? pool.ThreadCount() : 1;

        if (numThreads == 1) {
            results.reserve(baseTotal < 4096 ? baseTotal : 4096);
            for (uint32_t i = 0; i < baseTotal; ++i) {
                if ((i & 8191) == 0 && IsCancelled(cancelGen, myGen)) return {};
                if (isFastAsciiPlain) {
                    if (FastContainsAsciiCI(nameBase + ents[i].nameOff, ents[i].nameLen, fastNeedle, fastNeedleLen, fastFirstLo, fastFirstHi)) {
                        results.push_back(i);
                    }
                    continue;
                }
                if (!MatchesCategory(data, i, opts.filter)) continue;
                bool allMatch = true;
                for (const auto& g : groups) {
                    bool anyAlt = false;
                    for (const auto& term : g.alts) {
                        if (EvalTerm(data, i, term, opts)) { anyAlt = true; break; }
                    }
                    if (!anyAlt) { allMatch = false; break; }
                }
                if (allMatch) results.push_back(i);
            }
        } else {
            std::vector<std::vector<uint32_t>> buckets(numThreads);
            uint32_t chunk = (baseTotal + numThreads - 1) / numThreads;

            pool.RunParallel(numThreads, [&](unsigned int t) {
                uint32_t begin = t * chunk;
                uint32_t end   = begin + chunk;
                if (begin >= baseTotal) return;
                if (end > baseTotal) end = baseTotal;

                auto& out = buckets[t];
                out.reserve(512);

                for (uint32_t i = begin; i < end; ++i) {
                    if ((i & 8191) == 0 && IsCancelled(cancelGen, myGen)) return;
                    if (isFastAsciiPlain) {
                        if (FastContainsAsciiCI(nameBase + ents[i].nameOff, ents[i].nameLen, fastNeedle, fastNeedleLen, fastFirstLo, fastFirstHi)) {
                            out.push_back(i);
                        }
                        continue;
                    }
                    if (!MatchesCategory(data, i, opts.filter)) continue;
                    bool allMatch = true;
                    for (const auto& g : groups) {
                        bool anyAlt = false;
                        for (const auto& term : g.alts) {
                            if (EvalTerm(data, i, term, opts)) { anyAlt = true; break; }
                        }
                        if (!anyAlt) { allMatch = false; break; }
                    }
                    if (allMatch) out.push_back(i);
                }
            });

            if (IsCancelled(cancelGen, myGen)) return {};

            size_t totalHits = 0;
            for (const auto& b : buckets) totalHits += b.size();
            results.reserve(totalHits + liveTotal);
            for (const auto& b : buckets) {
                results.insert(results.end(), b.begin(), b.end());
            }
        }

        if (hasDeleted && !results.empty()) {
            results.erase(
                std::remove_if(results.begin(), results.end(), [&](uint32_t idx) { return data.IsDeleted(idx); }),
                results.end()
            );
        }

        for (uint32_t li = 0; li < liveTotal; ++li) {
            uint32_t idx = baseTotal + li;
            if (hasDeleted && data.IsDeleted(idx)) continue;
            if (!MatchesCategory(data, idx, opts.filter)) continue;
            bool allMatch = true;
            for (const auto& g : groups) {
                bool anyAlt = false;
                for (const auto& term : g.alts) {
                    if (EvalTerm(data, idx, term, opts)) { anyAlt = true; break; }
                }
                if (!anyAlt) { allMatch = false; break; }
            }
            if (allMatch) results.push_back(idx);
        }
    }

    if (IsCancelled(cancelGen, myGen)) return {};
    if (results.size() <= 1) return results;

    if (opts.sortColumn == 0) {
        std::sort(results.begin(), results.end(), [&](uint32_t a, uint32_t b) {
            bool fa = data.IsFolder(a), fb = data.IsFolder(b);
            if (fa != fb) return opts.sortAscending ? (fa > fb) : (fa < fb);
            int c = CompareUtf8AsciiCI(data.NameUtf8Ptr(a), data.NameUtf8Len(a), data.NameUtf8Ptr(b), data.NameUtf8Len(b));
            return opts.sortAscending ? (c < 0) : (c > 0);
        });
    } else if (opts.sortColumn == 1) {
        if (results.size() <= 150000) {
            std::sort(results.begin(), results.end(), [&](uint32_t a, uint32_t b) {
                std::wstring pa = SearchEngine::ToLower(data.GetParentPath(a));
                std::wstring pb = SearchEngine::ToLower(data.GetParentPath(b));
                return opts.sortAscending ? (pa < pb) : (pa > pb);
            });
        }
    } else if (opts.sortColumn == 2) {
        std::sort(results.begin(), results.end(), [&](uint32_t a, uint32_t b) {
            uint64_t sa = data.FileSize(a), sb = data.FileSize(b);
            if (sa != sb) return opts.sortAscending ? (sa < sb) : (sa > sb);
            int c = CompareUtf8AsciiCI(data.NameUtf8Ptr(a), data.NameUtf8Len(a), data.NameUtf8Ptr(b), data.NameUtf8Len(b));
            return c < 0;
        });
    } else if (opts.sortColumn == 3) {
        std::sort(results.begin(), results.end(), [&](uint32_t a, uint32_t b) {
            uint64_t da = data.DateModified(a), db = data.DateModified(b);
            if (da != db) return opts.sortAscending ? (da < db) : (da > db);
            int c = CompareUtf8AsciiCI(data.NameUtf8Ptr(a), data.NameUtf8Len(a), data.NameUtf8Ptr(b), data.NameUtf8Len(b));
            return c < 0;
        });
    }

    return results;
}
