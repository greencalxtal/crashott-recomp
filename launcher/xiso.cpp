#include "xiso.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace fs = std::filesystem;

namespace xiso
{
    namespace
    {
        constexpr uint64_t SECTOR = 2048;
        constexpr char MAGIC[] = "MICROSOFT*XBOX*MEDIA";
        constexpr size_t MAGIC_SIZE = 20;
        // Where the game partition starts: an image with only it, then the full-disc layouts (XGD2, XGD3, XGD1).
        constexpr uint64_t PARTITIONS[] = { 0, 0xFD90000, 0x2080000, 0x18300000 };
        constexpr uint8_t ATTRIBUTE_FOLDER = 0x10;
        constexpr uint32_t MAX_FOLDER_BYTES = 16u << 20;
        constexpr int MAX_DEPTH = 32;
        constexpr size_t MAX_FILES = 200000;

        uint32_t Le16(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; }
        uint32_t Le32(const uint8_t* p) { return Le16(p) | Le16(p + 2) << 16; }

        std::string Lower(std::string text)
        {
            for (char& c : text)
                if (c >= 'A' && c <= 'Z')
                    c = char(c + 32);
            return text;
        }

        // A name that stays inside the destination folder on every system.
        bool SafeName(const std::string& name)
        {
            if (name.empty() || name == "." || name == "..")
                return false;
            return std::none_of(name.begin(), name.end(), [](char c) { return uint8_t(c) < 0x20 || uint8_t(c) > 0x7E || strchr("/\\:*?\"<>|", c); });
        }
    }

    bool Image::Read(uint64_t offset, void* data, size_t size)
    {
        if (offset > m_size || size > m_size - offset)
            return false;
        m_file.clear();
        m_file.seekg(std::streamoff(offset));
        m_file.read(static_cast<char*>(data), std::streamsize(size));
        return m_file.good();
    }

    bool Image::Open(const fs::path& iso, std::string& why)
    {
        m_files.clear();
        std::error_code error;
        m_size = fs::file_size(iso, error);
        m_file.close();
        m_file.open(iso, std::ios::binary);
        if (error || !m_file)
        {
            why = "The file can't be read.";
            return false;
        }
        uint8_t header[28];
        for (uint64_t partition : PARTITIONS)
        {
            if (!Read(partition + 32 * SECTOR, header, sizeof(header)) || memcmp(header, MAGIC, MAGIC_SIZE) != 0)
                continue;
            m_partition = partition;
            return ReadFolder(partition + uint64_t(Le32(header + 20)) * SECTOR, Le32(header + 24), "", 0, why);
        }
        why = "This is not an Xbox 360 disc image.";
        return false;
    }

    bool Image::ReadFolder(uint64_t offset, uint32_t size, const std::string& prefix, int depth, std::string& why)
    {
        if (!size)
            return true;
        std::vector<uint8_t> table;
        if (size <= MAX_FOLDER_BYTES && depth <= MAX_DEPTH)
            table.resize(size);
        if (table.empty() || !Read(offset, table.data(), table.size()))
        {
            why = "The disc image is damaged or incomplete.";
            return false;
        }
        std::set<uint32_t> seen;
        std::vector<uint32_t> pending{ 0 };
        while (!pending.empty())
        {
            uint32_t at = pending.back();
            pending.pop_back();
            // 0xFFFF pads the end of a sector (an empty folder is all padding).
            if (uint64_t(at) + 14 > size || Le16(&table[at]) == 0xFFFF || !seen.insert(at).second)
                continue;
            const uint8_t* entry = &table[at];
            uint32_t left = Le16(entry) * 4, right = Le16(entry + 2) * 4, sector = Le32(entry + 4), bytes = Le32(entry + 8);
            uint32_t length = entry[13];
            if (uint64_t(at) + 14 + length > size)
            {
                why = "The disc image is damaged or incomplete.";
                return false;
            }
            std::string name(reinterpret_cast<const char*>(entry + 14), length);
            uint64_t data = m_partition + uint64_t(sector) * SECTOR;
            if (!SafeName(name) || m_files.size() >= MAX_FILES)
            {
                why = "The disc image has a file name that can't be used.";
                return false;
            }
            if (entry[12] & ATTRIBUTE_FOLDER)
            {
                if (!ReadFolder(data, bytes, prefix + name + "/", depth + 1, why))
                    return false;
            }
            else if (data > m_size || bytes > m_size - data)
            {
                why = "The disc image is damaged or incomplete.";
                return false;
            }
            else
                m_files.push_back({ prefix + name, data, bytes });
            if (left)
                pending.push_back(left);
            if (right)
                pending.push_back(right);
        }
        return true;
    }

    const File* Image::Find(const std::string& path) const
    {
        for (const File& file : m_files)
            if (Lower(file.path) == Lower(path))
                return &file;
        return nullptr;
    }

    uint64_t Image::Bytes() const
    {
        uint64_t total = 0;
        for (const File& file : m_files)
            total += file.size;
        return total;
    }

    bool Image::Extract(const File& file, const fs::path& folder, const std::function<bool(uint64_t)>& progress, std::string& why)
    {
        fs::path target = folder / fs::path(file.path), part = target;
        part += ".part";
        std::error_code error;
        fs::create_directories(target.parent_path(), error);
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        std::vector<char> buffer(size_t(4) << 20);
        bool ok = bool(out), stopped = false;
        why = ok ? "" : "Can't write to the destination folder.";
        for (uint64_t done = 0; ok && done < file.size;)
        {
            size_t block = size_t(std::min<uint64_t>(buffer.size(), file.size - done));
            if (!Read(file.offset + done, buffer.data(), block))
                ok = false, why = "The disc image can't be read.";
            else if (!out.write(buffer.data(), std::streamsize(block)))
                ok = false, why = "Can't write to the destination folder (disk full?).";
            else if (done += block; progress && !progress(block))
                ok = false, stopped = true;
        }
        out.close();
        if (ok && !out)
            ok = false, why = "Can't write to the destination folder (disk full?).";
        if (ok)
        {
            fs::rename(part, target, error);
            if (error)
                ok = false, why = "Can't write to the destination folder.";
        }
        if (!ok)
            fs::remove(part, error);
        if (stopped)
            why.clear();
        return ok;
    }
}
