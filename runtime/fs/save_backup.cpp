#include "save_backup.h"

#include "../diagnostics.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iterator>
#include <mutex>
#include <vector>

namespace fs = std::filesystem;

namespace saves
{
    namespace
    {
        constexpr const char* SAVED_GAME_TYPE = "00000001";  // XCONTENT_DATA content type, as the folder is named

        std::string ReadAll(const fs::path& file)
        {
            std::ifstream in(file, std::ios::binary);
            return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
        }

        std::vector<fs::path> FilesOf(const fs::path& folder)
        {
            std::vector<fs::path> files;
            std::error_code error;
            for (fs::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
                if (it->is_regular_file(error))
                    files.push_back(it->path().lexically_relative(folder));
            std::sort(files.begin(), files.end());
            return files;
        }

        bool SameContents(const fs::path& a, const fs::path& b)
        {
            std::vector<fs::path> files = FilesOf(a);
            return files == FilesOf(b) && std::all_of(files.begin(), files.end(), [&](const fs::path& f) { return ReadAll(a / f) == ReadAll(b / f); });
        }

        // The copies of one slot, the oldest first (the names sort by date).
        std::vector<fs::path> Copies(const fs::path& slot)
        {
            std::vector<fs::path> copies;
            std::error_code error;
            for (fs::directory_iterator it(slot, error), end; !error && it != end; it.increment(error))
                if (it->is_directory(error) && it->path().extension() != ".part")
                    copies.push_back(it->path());
            std::sort(copies.begin(), copies.end());
            return copies;
        }

        std::string Now()
        {
            std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            std::tm local{};
#ifdef _WIN32
            localtime_s(&local, &now);
#else
            localtime_r(&now, &local);
#endif
            char text[32];
            std::strftime(text, sizeof(text), "%Y%m%d-%H%M%S", &local);
            return text;
        }
    }

    std::string Utf8(const fs::path& path)
    {
        std::u8string text = path.u8string();
        return { text.begin(), text.end() };
    }

    fs::path Backup(const fs::path& package, const fs::path& root, int keep, std::string& error)
    {
        error.clear();
        std::vector<fs::path> files = FilesOf(package);
        std::error_code ec;
        // An empty save is one cut short: copying it would only push a good copy out.
        if (std::none_of(files.begin(), files.end(), [&](const fs::path& f) { return fs::file_size(package / f, ec) > 0 && !ec; }))
            return {};
        fs::path name = package.filename(), slot = root / name;
        std::vector<fs::path> copies = Copies(slot);
        if (!copies.empty() && SameContents(package, copies.back() / name))
            return {};

        fs::path target = slot / Now();
        if (!copies.empty() && target <= copies.back())
        {
            // The same second, or a clock set back: "<newest>-002", so the names still sort by age.
            std::string newest = Utf8(copies.back().filename());
            size_t stamp = std::min<size_t>(newest.size(), 15);
            char next[16];
            snprintf(next, sizeof(next), "-%03d", (newest.size() > stamp ? atoi(newest.c_str() + stamp + 1) : 1) + 1);
            target = slot / (newest.substr(0, stamp) + next);
        }
        // Under another name until it is whole.
        fs::path part = target;
        part += ".part";
        fs::create_directories(part, ec);
        if (!ec)
            fs::copy(package, part / name, fs::copy_options::recursive, ec);
        fs::path header = package;
        header += ".header";
        std::error_code ignored;
        if (!ec && fs::exists(header, ignored))
            fs::copy_file(header, part / header.filename(), ec);
        if (!ec)
            fs::rename(part, target, ec);
        if (ec)
        {
            error = ec.message();
            fs::remove_all(part, ignored);
            return {};
        }
        copies.push_back(target);
        for (size_t i = 0; i + size_t(std::max(keep, 1)) < copies.size(); i++)
            fs::remove_all(copies[i], ignored);
        return target;
    }

    void BeforeChange(const fs::path& userData, const fs::path& host)
    {
        // <userdata>\content\<XUID>\<title>\<type>\<slot>[\file]
        fs::path relative = host.lexically_relative(userData / "content");
        std::vector<fs::path> parts(relative.begin(), relative.end());
        if (parts.size() < 4 || parts[0] == ".." || parts[2] != SAVED_GAME_TYPE)
            return;
        static std::mutex mutex;
        std::lock_guard lock(mutex);
        std::string error;
        fs::path copy = Backup(userData / "content" / parts[0] / parts[1] / parts[2] / parts[3], userData / "save_backups", BACKUPS_KEPT, error);
        if (!copy.empty())
            Log("[saves] %s copied to %s", Utf8(parts[3]).c_str(), Utf8(copy).c_str());
        else if (!error.empty())
            Log("[saves] could not copy %s: %s", Utf8(parts[3]).c_str(), error.c_str());
    }

    bool EnsureWritable(const fs::path& userData, std::string& error)
    {
        std::error_code ec;
        fs::path content = userData / "content";
        fs::create_directories(content, ec);
        auto unlock = [](const fs::path& path) {
            std::error_code ignored;
            if ((fs::status(path, ignored).permissions() & fs::perms::owner_write) == fs::perms::none && !ignored)
            {
                fs::permissions(path, fs::perms::owner_write, fs::perm_options::add, ignored);
                Log("[saves] %s was read-only: %s", Utf8(path).c_str(), ignored ? ignored.message().c_str() : "cleared");
            }
        };
        unlock(userData);
        unlock(content);
        unlock(userData / "settings.toml");
        std::error_code walk;
        for (fs::recursive_directory_iterator it(content, walk), end; !walk && it != end; it.increment(walk))
            unlock(it->path());

        fs::path probe = content / ".write_test";
        {
            std::ofstream out(probe, std::ios::binary | std::ios::trunc);
            out << "ok";
            out.flush();
            if (!out)
            {
                error = ec ? ec.message() : "access denied";
                return false;
            }
        }
        fs::remove(probe, ec);
        return true;
    }
}
