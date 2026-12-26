// Reads the files of an Xbox 360 disc image (.iso) for the installer, so the player doesn't need a
// third-party tool to extract the game first. tools/xiso.py is the same for setup.py.
//
// The format (XDVDFS): the game partition starts at one of a few fixed offsets of the image; its
// sector 32 holds "MICROSOFT*XBOX*MEDIA" and where the root folder is. A folder is a table of entries
// linked as a binary tree. Every offset and size read from the image is checked against the file.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace xiso
{
    struct File
    {
        std::string path;  // "shaders/simple.updb", as the disc has it
        uint64_t offset;   // in the image
        uint32_t size;
    };

    class Image
    {
    public:
        // False, with `why` in English, when it isn't an Xbox 360 disc image or it is damaged.
        bool Open(const std::filesystem::path& iso, std::string& why);
        const std::vector<File>& Files() const { return m_files; }
        const File* Find(const std::string& path) const;  // case-insensitive
        uint64_t Bytes() const;

        // Writes one file under `folder`: through a .part file, so a stopped copy never looks complete.
        // `progress` gets the bytes of each block and returns false to stop.
        bool Extract(const File& file, const std::filesystem::path& folder, const std::function<bool(uint64_t)>& progress, std::string& why);

    private:
        bool ReadFolder(uint64_t offset, uint32_t size, const std::string& prefix, int depth, std::string& why);
        bool Read(uint64_t offset, void* data, size_t size);

        std::ifstream m_file;
        uint64_t m_size = 0, m_partition = 0;
        std::vector<File> m_files;
    };
}
