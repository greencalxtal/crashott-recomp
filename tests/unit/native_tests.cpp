// Tests of the C++ that needs neither the game nor a window. tests/unit/test_native.py builds and runs it:
//   native_tests                       the save copies and the diagnostics text
//   native_tests iso <image> [folder]  lists an image as "size offset path", or extracts it
#include "../../launcher/diagnostics.h"
#include "../../launcher/xiso.h"
#include "../../runtime/diagnostics.h"
#include "../../runtime/fs/save_backup.h"
#include "../../runtime/online/mp_addresses.h"
#include "../../runtime/online/mp_code.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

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

static void TestAddresses()
{
    using mp::addresses::Interface;
    using mp::addresses::Select;
    auto ip = [](uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return a << 24 | b << 16 | c << 8 | d; };
    std::vector<Interface> nics = {
        { "docker0", ip(172, 17, 0, 1), true },
        { "eth0", ip(192, 168, 1, 20), true },
        { "wlan0", ip(0, 0, 0, 0), true },
        { "lo", ip(127, 0, 0, 1), true },
        { "eth1", ip(169, 254, 3, 4), true },
        { "tailscale0", ip(100, 101, 102, 103), true },
        { "eth2", ip(10, 0, 0, 5), false },
        { "eth3", ip(224, 0, 0, 1), true },
        { "vmnet8", ip(192, 168, 80, 1), true },
        { "eth0", ip(192, 168, 1, 20), true },  // a duplicate
        { "enp5", ip(203, 0, 113, 7), true },
    };

    // Filtered, deduplicated, LANs first, Docker and VM last.
    std::vector<uint32_t> want = { ip(192, 168, 1, 20), ip(100, 101, 102, 103), ip(203, 0, 113, 7), ip(172, 17, 0, 1), ip(192, 168, 80, 1) };
    CHECK(Select(nics, 0) == want);

    // The public address goes after the real networks and before the virtual ones.
    want = { ip(192, 168, 1, 20), ip(100, 101, 102, 103), ip(203, 0, 113, 7), ip(198, 51, 100, 9), ip(172, 17, 0, 1), ip(192, 168, 80, 1) };
    CHECK(Select(nics, ip(198, 51, 100, 9)) == want);
    // A public address that is also a local one is not listed twice.
    want = { ip(192, 168, 1, 20), ip(100, 101, 102, 103), ip(203, 0, 113, 7), ip(172, 17, 0, 1), ip(192, 168, 80, 1) };
    CHECK(Select(nics, ip(203, 0, 113, 7)) == want);
    CHECK(Select({}, 0).empty());
    want = { ip(198, 51, 100, 9) };
    CHECK(Select({}, ip(198, 51, 100, 9)) == want);

    // The cap: five real ones and one virtual, then the public kept over a sixth real one.
    std::vector<Interface> many;
    for (uint32_t i = 1; i <= 8; i++)
        many.push_back({ "eth" + std::to_string(i), ip(10, 0, 0, i), true });
    many.push_back({ "docker0", ip(172, 17, 0, 1), true });
    std::vector<uint32_t> six = Select(many, 0);
    CHECK(six.size() == mp::addresses::MAX_ADDRESSES && six.front() == ip(10, 0, 0, 1) && six.back() == ip(10, 0, 0, 6));
    six = Select(many, ip(198, 51, 100, 9));
    CHECK(six.size() == mp::addresses::MAX_ADDRESSES && six.back() == ip(198, 51, 100, 9) && six.front() == ip(10, 0, 0, 1));
    CHECK(six[4] == ip(10, 0, 0, 5) && std::find(six.begin(), six.end(), ip(172, 17, 0, 1)) == six.end());
}

static void TestCode()
{
    using namespace mp::code;
    auto ip = [](uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return a << 24 | b << 16 | c << 8 | d; };
    auto invite = [&](int n, uint16_t port) {
        Invite in;
        in.session = uint16_t(0xBEEF ^ n);
        in.port = port;
        for (int k = 0; k < n; ++k)
            in.addresses.push_back(ip(192, 168, uint32_t(k), uint32_t(10 + k)));
        return in;
    };
    auto same = [](const Invite& a, const Invite& b) {
        return a.session == b.session && a.port == b.port && a.addresses == b.addresses;
    };
    auto chars = [](const std::string& text) {
        return size_t(std::count_if(text.begin(), text.end(), [](char c) { return c != '-'; }));
    };

    // Round trip: 1 to 6 addresses, a port other than the default
    for (int n = 1; n <= 6; ++n)
    {
        Invite in = invite(n, 47811 + n);
        std::string text = Encode(in);
        Parsed p = Parse(text);
        CHECK(p.kind == Kind::Code && p.hasSession && same(p.invite, in));
        CHECK(text.size() >= 16 && text[4] == '-' && text.back() != '-');
    }
    // Lengths on the default port: one address is 15 characters, two are 21
    CHECK(chars(Encode(invite(1, DEFAULT_PORT))) == 15);
    CHECK(chars(Encode(invite(2, DEFAULT_PORT))) == 21);
    CHECK(Encode(invite(0, DEFAULT_PORT)).empty() && Encode(invite(7, DEFAULT_PORT)).empty());

    // Spaces, dashes and lowercase do not matter; O is 0 and I, L are 1
    Invite in = invite(3, 50000);
    std::string text = Encode(in), loose, lower, letters;
    for (char c : text)
    {
        if (c == '-')
            loose += " ";
        else
            loose += c, loose += ' ';
        lower += char(std::tolower(uint8_t(c)));
        letters += c == '0' ? 'o' : c == '1' ? 'L' : c;
    }
    CHECK(same(Parse(loose).invite, in) && Parse(loose).kind == Kind::Code);
    CHECK(same(Parse(lower).invite, in) && Parse(lower).kind == Kind::Code);
    CHECK(same(Parse(letters).invite, in) && Parse(letters).kind == Kind::Code);

    // Every single-character typo is rejected
    static const char ALPHABET[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] == '-')
            continue;
        for (const char* c = ALPHABET; *c; ++c)
        {
            if (*c == text[i])
                continue;
            std::string typo = text;
            typo[i] = *c;
            CHECK(Parse(typo).kind != Kind::Code);
        }
    }

    // Addresses typed by hand
    Parsed a = Parse("192.168.0.10");
    CHECK(a.kind == Kind::Address && a.invite.addresses.size() == 1 && a.invite.addresses[0] == ip(192, 168, 0, 10));
    CHECK(a.invite.port == DEFAULT_PORT && !a.hasSession);
    a = Parse(" 192.168.0.10:47811 ");
    CHECK(a.kind == Kind::Address && a.invite.port == 47811);
    for (const char* bad : { "0.0.0.0", "224.0.0.1", "255.255.255.255", "256.1.1.1", "192.168.0", "1.2.3.4.5",
                             "192.168.0.10:0", "192.168.0.10:70000", "a.b.c.d", "1.2.3.", "192.168.0.10:" })
        CHECK(Parse(bad).kind == Kind::Bad);

    // Digits only: not a code, not an address
    CHECK(Parse("3232235786").kind == Kind::NoDots);
    CHECK(Parse("").kind == Kind::Bad);

    // Garbage
    CHECK(Parse(std::string(129, 'A')).kind == Kind::Bad);
    CHECK(Parse(std::string("\xff\x00\t\x7f", 4)).kind == Kind::Bad);
    std::string cut = text.substr(0, text.size() - 1);
    CHECK(Parse(cut).kind != Kind::Code);
    std::mt19937 rng(7);
    const std::string pool = "0123456789ABCDEFGHJKMNPQRSTVWXYZ-. :x\xff";
    for (int i = 0; i < 5000; ++i)
    {
        std::string junk(rng() % 140, '\0');
        for (char& c : junk)
            c = pool[rng() % pool.size()];
        Parsed p = Parse(junk);
        CHECK(p.kind != Kind::Code || !p.invite.addresses.empty());
    }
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
    TestAddresses();
    TestCode();
    printf(g_failed ? "%d failed\n" : "ok\n", g_failed);
    return g_failed ? 1 : 0;
}
