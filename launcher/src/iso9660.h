// iso9660.h: reads the player's PS2 disc image (.iso) without mounting it.
//
// PS2 DVDs carry an ISO 9660 file system (with a UDF bridge on some discs;
// the ISO 9660 side is always there). The launcher needs the directory tree
// and the files' bytes to copy the game's files into the install folder
// (decision D20); mounting the image would need Windows' disk tools and a
// drive letter. Only what a PS2 disc uses is supported: 2048-byte sectors,
// the primary volume descriptor, files in one extent.

#pragma once

#include <cstdint>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace launcher
{

struct IsoEntry
{
    std::string path; // "MODULES/PADMAN.IRX" ("/"-separated, no ";1")
    uint32_t lba = 0;  // first sector
    uint32_t size = 0; // bytes
    bool directory = false;
};

class IsoImage
{
public:
    // Opens the image and reads the primary volume descriptor. Returns false
    // with a reason in error() when it is not an ISO 9660 image.
    bool open(const std::string &path);
    const std::string &error() const { return m_error; }
    // Every file and directory, depth first.
    std::vector<IsoEntry> list();
    // A file's bytes in chunks (to hash or copy large files).
    bool read(const IsoEntry &entry, const std::function<bool(const uint8_t *, size_t)> &chunk);
    // A whole small file.
    bool readAll(const IsoEntry &entry, std::vector<uint8_t> &out);

private:
    bool readSectors(uint32_t lba, uint32_t count, std::vector<uint8_t> &out);
    void walk(uint32_t lba, uint32_t size, const std::string &prefix, std::vector<IsoEntry> &out, int depth);

    std::ifstream m_file;
    std::string m_error;
    uint32_t m_rootLba = 0;
    uint32_t m_rootSize = 0;
};

} // namespace launcher
