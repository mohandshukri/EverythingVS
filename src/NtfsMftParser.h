#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// Pure C++20 Raw NTFS $MFT Binary Parser (zero external dependencies)
// Extracts EVERY in-use file & folder including ALL NTFS Hard Links (multiple $FILE_NAME attributes),
// while skipping DOS 8.3 short-name aliases (namespace == 2).
namespace NtfsMft {

struct DataRun {
    uint64_t lcn = 0;
    uint64_t clusterCount = 0;
};

struct RawEntry {
    uint64_t frn = 0;
    uint64_t parentFrn = 0;
    uint64_t size = 0;
    uint64_t dateModified = 0;
    uint32_t attributes = 0;
    uint8_t  isFolder = 0;
    std::string nameUtf8;
};

inline uint16_t ReadU16(const uint8_t* p) {
    uint16_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline uint32_t ReadU32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline uint64_t ReadU64(const uint8_t* p) {
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

// Fast UTF-16LE -> UTF-8 encoder (no Win32 call needed inside the tight MFT loop!)
inline std::string Utf16LeToUtf8(const uint8_t* bytes, size_t codeUnits) {
    std::string out;
    out.reserve(codeUnits + (codeUnits >> 2));
    for (size_t i = 0; i < codeUnits; ++i) {
        uint32_t cp = ReadU16(bytes + i * 2);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < codeUnits) {
            uint32_t lo = ReadU16(bytes + (i + 1) * 2);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                ++i;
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

// Applies NTFS Update Sequence Array (USA) sector fixups in-place on a single MFT record buffer.
inline bool ApplyUsaFixup(uint8_t* rec, uint32_t recordSize, uint32_t bytesPerSector) {
    if (recordSize < 48 || bytesPerSector < 512 || (recordSize % bytesPerSector) != 0) return false;
    if (std::memcmp(rec, "FILE", 4) != 0) return false;

    const uint16_t usaOff   = ReadU16(rec + 4);
    const uint16_t usaCount = ReadU16(rec + 6);
    const uint32_t sectors  = recordSize / bytesPerSector;
    if (usaCount < 1 || static_cast<uint32_t>(usaCount - 1) < sectors) return false;
    if (static_cast<uint32_t>(usaOff) + static_cast<uint32_t>(usaCount) * 2 > recordSize) return false;

    const uint16_t usn = ReadU16(rec + usaOff);
    for (uint32_t s = 0; s < sectors; ++s) {
        uint32_t sectorEnd = (s + 1) * bytesPerSector - 2;
        if (ReadU16(rec + sectorEnd) != usn) {
            // Corrupt or uninitialized sector — don't trust this record
            return false;
        }
        uint16_t orig = ReadU16(rec + usaOff + (s + 1) * 2);
        std::memcpy(rec + sectorEnd, &orig, 2);
    }
    return true;
}

// Parses NTFS non-resident Data Runs from MFT Record 0's $DATA (0x80) attribute.
inline bool ParseDataRunsFromRecord0(
    const uint8_t* rec,
    uint32_t recordSize,
    std::vector<DataRun>& outRuns
) {
    outRuns.clear();
    if (recordSize < 48 || std::memcmp(rec, "FILE", 4) != 0) return false;
    uint32_t attrOff = ReadU16(rec + 20);
    while (attrOff + 16 <= recordSize) {
        uint32_t attrType = ReadU32(rec + attrOff);
        if (attrType == 0xFFFFFFFFu) break;
        uint32_t attrLen = ReadU32(rec + attrOff + 4);
        if (attrLen < 16 || attrOff + attrLen > recordSize) break;

        // If $MFT itself uses an $ATTRIBUTE_LIST (0x20), let caller fall back to USN enumeration safely
        if (attrType == 0x20u) return false;

        if (attrType == 0x80u) { // $DATA
            uint8_t nonResident = rec[attrOff + 8];
            uint8_t nameLen     = rec[attrOff + 9];
            if (nonResident == 1 && nameLen == 0 && attrLen >= 64) {
                uint16_t runOff = ReadU16(rec + attrOff + 32);
                if (runOff >= 64 && attrOff + runOff < attrOff + attrLen) {
                    const uint8_t* p   = rec + attrOff + runOff;
                    const uint8_t* end = rec + attrOff + attrLen;
                    int64_t curLcn = 0;
                    while (p < end && *p != 0) {
                        uint8_t hdr = *p++;
                        uint8_t lenBytes = hdr & 0x0Fu;
                        uint8_t offBytes = (hdr >> 4) & 0x0Fu;
                        if (lenBytes == 0 || lenBytes > 8 || offBytes > 8) return false;
                        if (p + lenBytes + offBytes > end) return false;

                        uint64_t runLen = 0;
                        for (uint8_t i = 0; i < lenBytes; ++i) {
                            runLen |= static_cast<uint64_t>(p[i]) << (i * 8);
                        }
                        p += lenBytes;

                        int64_t relOff = 0;
                        if (offBytes > 0) {
                            for (uint8_t i = 0; i < offBytes; ++i) {
                                relOff |= static_cast<int64_t>(p[i]) << (i * 8);
                            }
                            // Sign-extend relative LCN offset
                            if (p[offBytes - 1] & 0x80u) {
                                for (uint8_t i = offBytes; i < 8; ++i) {
                                    relOff |= static_cast<int64_t>(0xFF) << (i * 8);
                                }
                            }
                            p += offBytes;
                            curLcn += relOff;
                            if (curLcn < 0) return false;
                            if (runLen > 0) {
                                outRuns.push_back({ static_cast<uint64_t>(curLcn), runLen });
                            }
                        }
                    }
                    return !outRuns.empty();
                }
            }
        }
        attrOff += attrLen;
    }
    return false;
}

// Parses a single fixed-up MFT record and appends 0, 1, or MORE RawEntry items (one per Hard Link!).
// Returns number of entries emitted.
inline size_t ParseMftRecord(
    uint8_t* rec,
    uint32_t recordSize,
    uint32_t bytesPerSector,
    uint64_t frn,
    std::vector<RawEntry>& outEntries
) {
    if (!ApplyUsaFixup(rec, recordSize, bytesPerSector)) return 0;

    const uint16_t flags = ReadU16(rec + 22);
    if ((flags & 0x0001u) == 0) return 0; // Not in-use (deleted record)

    // Skip extension records (they belong to another base MFT record)
    const uint64_t baseRef = ReadU64(rec + 32) & 0x0000FFFFFFFFFFFFULL;
    if (baseRef != 0) return 0;

    // Skip internal NTFS system metafiles (FRN 0..15) except root directory (FRN 5)
    if (frn < 16 && frn != 5) return 0;

    const uint8_t isFolder = (flags & 0x0002u) ? 1 : 0;

    uint64_t stdModTime = 0;
    uint32_t stdAttrs   = isFolder ? 0x10u : 0x20u; // FILE_ATTRIBUTE_DIRECTORY / ARCHIVE
    uint64_t dataSize   = 0;

    struct FnCandidate {
        uint64_t parentFrn = 0;
        uint64_t modTime = 0;
        uint64_t realSize = 0;
        uint32_t attrs = 0;
        uint8_t  ns = 0;
        const uint8_t* nameBytes = nullptr;
        uint8_t  nameLen = 0;
    };
    FnCandidate fns[16];
    size_t fnCount = 0;

    uint32_t attrOff = ReadU16(rec + 20);
    while (attrOff + 16 <= recordSize) {
        uint32_t attrType = ReadU32(rec + attrOff);
        if (attrType == 0xFFFFFFFFu) break;
        uint32_t attrLen = ReadU32(rec + attrOff + 4);
        if (attrLen < 16 || attrOff + attrLen > recordSize) break;

        uint8_t nonResident = rec[attrOff + 8];
        if (attrType == 0x10u && nonResident == 0 && attrLen >= 24) { // $STANDARD_INFORMATION
            uint32_t valLen = ReadU32(rec + attrOff + 16);
            uint16_t valOff = ReadU16(rec + attrOff + 20);
            if (valLen >= 36 && attrOff + valOff + valLen <= attrOff + attrLen) {
                const uint8_t* si = rec + attrOff + valOff;
                stdModTime = ReadU64(si + 8);
                stdAttrs   = ReadU32(si + 32);
            }
        } else if (attrType == 0x30u && nonResident == 0 && attrLen >= 24) { // $FILE_NAME
            uint32_t valLen = ReadU32(rec + attrOff + 16);
            uint16_t valOff = ReadU16(rec + attrOff + 20);
            if (valLen >= 66 && attrOff + valOff + valLen <= attrOff + attrLen) {
                const uint8_t* fn = rec + attrOff + valOff;
                uint8_t nameLen   = fn[64];
                uint8_t nameSpace = fn[65];
                // Skip DOS 8.3 short-name aliases (namespace == 2); keep POSIX(0), Win32(1), Win32&DOS(3)
                if (nameSpace != 2 && nameLen > 0 && static_cast<uint32_t>(66 + nameLen * 2) <= valLen && fnCount < 16) {
                    FnCandidate& c = fns[fnCount++];
                    c.parentFrn = ReadU64(fn + 0) & 0x0000FFFFFFFFFFFFULL;
                    c.modTime   = ReadU64(fn + 16);
                    c.realSize  = ReadU64(fn + 48);
                    c.attrs     = ReadU32(fn + 56);
                    c.ns        = nameSpace;
                    c.nameBytes = fn + 66;
                    c.nameLen   = nameLen;
                }
            }
        } else if (attrType == 0x80u && rec[attrOff + 9] == 0) { // Unnamed $DATA stream
            if (nonResident == 0 && attrLen >= 24) {
                dataSize = ReadU32(rec + attrOff + 16);
            } else if (nonResident == 1 && attrLen >= 56) {
                dataSize = ReadU64(rec + attrOff + 48);
            }
        }
        attrOff += attrLen;
    }

    size_t emitted = 0;
    for (size_t i = 0; i < fnCount; ++i) {
        const auto& c = fns[i];
        // Skip "." root entry itself
        if (frn == 5 && c.nameLen == 1 && ReadU16(c.nameBytes) == L'.') continue;

        RawEntry re;
        re.frn          = frn;
        re.parentFrn    = c.parentFrn;
        re.isFolder     = isFolder;
        re.size         = isFolder ? 0 : (dataSize > 0 ? dataSize : c.realSize);
        re.dateModified = stdModTime > 0 ? stdModTime : c.modTime;
        re.attributes   = stdAttrs ? stdAttrs : c.attrs;
        re.nameUtf8     = Utf16LeToUtf8(c.nameBytes, c.nameLen);
        if (!re.nameUtf8.empty()) {
            outEntries.push_back(std::move(re));
            ++emitted;
        }
    }
    return emitted;
}

} // namespace NtfsMft
