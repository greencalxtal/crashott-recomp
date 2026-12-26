// Tests of the C++ that needs neither the game nor a window. tests/unit/test_native.py builds and runs it:
//   native_tests                       the save copies and the diagnostics text
//   native_tests iso <image> [folder]  lists an image as "size offset path", or extracts it
#include "../../launcher/diagnostics.h"
#include "../../launcher/xiso.h"
#include "../../runtime/diagnostics.h"
#include "../../runtime/fs/save_backup.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

void Log(const char*, ...) {}

static int g_failed = 0;
#define CHECK(condition) ((condition) ? void() : (void)(g_failed++, printf("FAILED line %d: %s\n", __LINE__, #condition)))

static void Write(const fs::path& file, const std::string& text)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

static std::string Read(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

static size_t Count(const fs::path& folder)
{
    std::error_code error;
    return size_t(std::distance(fs::directory_iterator(folder, error), fs::directory_iterator()));
}

static void TestSaves(const fs::path& temp)
{
    fs::path userData = temp / "userdata", type = userData / "content" / "B13EBABEBABEBABE" / "565507E4" / "00000001";
    fs::path slot = type / "CrashOTT GameSlot 1", file = slot / "CrashOTT GameSlot 1", copies = userData / "save_backups" / "CrashOTT GameSlot 1";
    Write(file, "first");
    Write(type / "CrashOTT GameSlot 1.header", "header");

    saves::BeforeChange(userData, file);
    saves::BeforeChange(userData, slot);  // unchanged: no second copy
    CHECK(Count(copies) == 1);
    fs::path copy = fs::directory_iterator(copies)->path();
    CHECK(Read(copy / "CrashOTT GameSlot 1" / "CrashOTT GameSlot 1") == "first");
    CHECK(Read(copy / "CrashOTT GameSlot 1.header") == "header");

    Write(file, "");  // cut short: must not push the good copy out
    saves::BeforeChange(userData, slot);
    CHECK(Count(copies) == 1);

    std::string error;
    for (int i = 0; i < 12; i++)
    {
        Write(file, "save " + std::to_string(i));
        CHECK(!saves::Backup(slot, userData / "save_backups", 5, error).empty() && error.empty());
    }
    CHECK(Count(copies) == 5);
    std::string newest;
    fs::path last;
    for (const auto& entry : fs::directory_iterator(copies))
        if (entry.path() > last)
            last = entry.path();
    CHECK(Read(last / "CrashOTT GameSlot 1" / "CrashOTT GameSlot 1") == "save 11");

    // Not saves: the profile's other content, and files outside userdata\content.
    Write(userData / "content" / "B13EBABEBABEBABE" / "565507E4" / "00000002" / "dlc" / "dlc", "x");
    saves::BeforeChange(userData, userData / "content" / "B13EBABEBABEBABE" / "565507E4" / "00000002" / "dlc" / "dlc");
    saves::BeforeChange(userData, userData / "cache" / "a" / "b" / "00000001" / "c");
    CHECK(Count(userData / "save_backups") == 1);

    CHECK(saves::EnsureWritable(userData, error));
    CHECK(!fs::exists(userData / "content" / ".write_test"));
    fs::permissions(file, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
    CHECK(saves::EnsureWritable(userData, error));
    CHECK((fs::status(file).permissions() & fs::perms::owner_write) != fs::perms::none);
    Write(temp / "file", "x");
    CHECK(!saves::EnsureWritable(temp / "file", error) && !error.empty());  // a file where the folder should be
}

static void TestDiagnostics()
{
    using namespace diagnostics;
    CHECK(Redact("/home/ana/games /home/anabel /HOME/ana", "/home/ana") == "~/games /home/anabel ~");
    CHECK(Redact("C:\\Users\\Ana\\x c:/users/ana/y", "C:\\Users\\Ana") == "~\\x ~/y");
    CHECK(Redact("from 192.168.1.20:5000, v1.10.2, 10.0.0.1.", "") == "from [IP]:5000, v1.10.2, [IP].");
    CHECK(Redact("driver 32.0.15.6094", "") == "driver 32.0.15.6094");
    CHECK(SettingsExcerpt("# c\n[video]\nvsync = true\n\n[paths]\ngame = \"/home/ana\"\n[audio]\nmusic = 50   # 0-100\nname = \"a#b\"\n") == "[video]\nvsync = true\n[audio]\nmusic = 50\nname = \"a#b\"\n");

    std::string log = "[vulkan] GPU\n";
    for (int i = 0; i < 500; i++)
        log += "[kernel] line " + std::to_string(i) + "\n" + (i == 200 ? "[crash] here\n" : "") + (i == 498 ? "[lobby] code ABCD\n" : "");
    std::string excerpt = LogExcerpt(log);
    CHECK(excerpt.find("[vulkan] GPU") != std::string::npos && excerpt.find("[crash] here") != std::string::npos);
    CHECK(excerpt.find("line 499") != std::string::npos && excerpt.find("line 100\n") == std::string::npos);
    CHECK(excerpt.find("ABCD") == std::string::npos);

    Report report;
    report.home = "/home/ana", report.log = "[main] ``` /home/ana/x\n";
    std::string text = Text(report);
    CHECK(text.find("ana") == std::string::npos && text.find("````") != std::string::npos);
}

int main(int argc, char** argv)
{
    if (argc >= 3 && strcmp(argv[1], "iso") == 0)
    {
        xiso::Image image;
        std::string why;
        if (!image.Open(argv[2], why))
            return printf("%s\n", why.c_str()), 1;
        for (const xiso::File& file : image.Files())
        {
            if (argc < 4)
                printf("%u %llu %s\n", file.size, (unsigned long long)file.offset, file.path.c_str());
            else if (!image.Extract(file, argv[3], nullptr, why))
                return printf("%s\n", why.c_str()), 1;
        }
        return 0;
    }
    if (argc != 2)
        return 2;
    TestSaves(argv[1]);
    TestDiagnostics();
    printf(g_failed ? "%d failed\n" : "ok\n", g_failed);
    return g_failed ? 1 : 0;
}
