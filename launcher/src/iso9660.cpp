// iso9660.cpp: see iso9660.h.
//
// Layout (ECMA-119): sector 16 holds the primary volume descriptor (type 1,
// "CD001"); at byte 156 of it, the root directory's record. A directory is
// a run of records, each: length (byte 0), extent LBA (bytes 2-5,
// little-endian), data length (bytes 10-13), flags (byte 25, bit 1 =
// directory), name length (byte 32), name (byte 33 on). A record never
// crosses a sector: a zero length byte means "go to the next sector". Names
// "\0" and "\1" are the directory itself and its parent; file names end in
// ";1" (the version), dropped here.

#include "iso9660.h"
#include "process.h"

#include <algorithm>
#include <cstring>
#include <filesystem>

namespace launcher
{

namespace
{
constexpr uint32_t kSector = 2048;

uint32_t le32(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
} // namespace

bool IsoImage::open(const std::string &path)
{
#ifdef _WIN32
    // UTF-8 path to the wide name Windows needs (folders with accents).
    m_file.open(pathFromUtf8(path), std::ios::binary);
#else
    m_file.open(path, std::ios::binary);
#endif
    if (!m_file)
    {
        m_error = "The file could not be opened.";
        return false;
    }
    std::vector<uint8_t> pvd;
    if (!readSectors(16, 1, pvd) || pvd[0] != 1 || std::memcmp(&pvd[1], "CD001", 5) != 0)
    {
        m_error = "This is not a disc image (.iso): no ISO 9660 volume descriptor at sector 16.";
        return false;
    }
    const uint8_t *root = &pvd[156];
    m_rootLba = le32(root + 2);
    m_rootSize = le32(root + 10);
    return true;
}

bool IsoImage::readSectors(uint32_t lba, uint32_t count, std::vector<uint8_t> &out)
{
    out.resize(size_t(count) * kSector);
    m_file.clear();
    m_file.seekg(std::streamoff(lba) * kSector);
    m_file.read(reinterpret_cast<char *>(out.data()), std::streamsize(out.size()));
    return m_file.gcount() == std::streamsize(out.size());
}

void IsoImage::walk(uint32_t lba, uint32_t size, const std::string &prefix, std::vector<IsoEntry> &out, int depth)
{
    if (depth > 16) // a loop in a damaged image
        return;
    std::vector<uint8_t> dir;
    if (!readSectors(lba, (size + kSector - 1) / kSector, dir))
        return;
    size_t pos = 0;
    while (pos < size)
    {
        const uint8_t len = dir[pos];
        if (len == 0)
        {
            pos = (pos / kSector + 1) * kSector; // next sector
            continue;
        }
        if (pos + len > dir.size() || len < 34)
            break;
        const uint8_t *r = &dir[pos];
        const uint8_t nameLen = r[32];
        std::string name(reinterpret_cast<const char *>(r + 33), nameLen);
        pos += len;
        if (nameLen == 1 && (name[0] == '\0' || name[0] == '\1'))
            continue;
        if (const size_t semi = name.find(';'); semi != std::string::npos)
            name.resize(semi);
        if (!name.empty() && name.back() == '.') // "NAME." for a file without extension
            name.pop_back();
        IsoEntry e;
        e.path = prefix.empty() ? name : prefix + "/" + name;
        e.lba = le32(r + 2);
        e.size = le32(r + 10);
        e.directory = (r[25] & 0x02) != 0;
        out.push_back(e);
        if (e.directory)
            walk(e.lba, e.size, e.path, out, depth + 1);
    }
}

std::vector<IsoEntry> IsoImage::list()
{
    std::vector<IsoEntry> out;
    walk(m_rootLba, m_rootSize, "", out, 0);
    return out;
}

bool IsoImage::read(const IsoEntry &entry, const std::function<bool(const uint8_t *, size_t)> &chunk)
{
    constexpr uint32_t kChunkSectors = 512; // 1 MB
    std::vector<uint8_t> buf;
    uint32_t left = entry.size;
    uint32_t lba = entry.lba;
    while (left > 0)
    {
        const uint32_t sectors = std::min<uint32_t>(kChunkSectors, (left + kSector - 1) / kSector);
        if (!readSectors(lba, sectors, buf))
            return false;
        const size_t n = std::min<size_t>(left, buf.size());
        if (!chunk(buf.data(), n))
            return false;
        left -= uint32_t(n);
        lba += sectors;
    }
    return true;
}

bool IsoImage::readAll(const IsoEntry &entry, std::vector<uint8_t> &out)
{
    out.clear();
    out.reserve(entry.size);
    return read(entry, [&](const uint8_t *p, size_t n)
                {
                    out.insert(out.end(), p, p + n);
                    return true;
                });
}

} // namespace launcher
