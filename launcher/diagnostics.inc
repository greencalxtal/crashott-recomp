// DIAGNOSTICS in the SETUP tab: what a bug report needs (diagnostics.h), copied to the clipboard and
// written to userdata\diagnostics.txt. Nothing is sent. Included inside launcher.cpp's anonymous namespace.

std::string ReadText(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

std::string SystemName()
{
#ifdef _WIN32
    // GetVersionEx answers "Windows 8" to an exe without a manifest; ntdll's doesn't.
    OSVERSIONINFOW version{ sizeof(version) };
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    if (auto get = reinterpret_cast<RtlGetVersion>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))))
        get(&version);
    return "Windows " + std::to_string(version.dwMajorVersion) + "." + std::to_string(version.dwMinorVersion) + " build " + std::to_string(version.dwBuildNumber);
#else
    std::string name;
#ifdef __ANDROID__
    name = "Android";
#else
    std::ifstream release("/etc/os-release");
    for (std::string line; std::getline(release, line);)
        if (line.rfind("PRETTY_NAME=", 0) == 0)
            name = line.substr(12);
    name.erase(std::remove(name.begin(), name.end(), '"'), name.end());
#endif
    utsname kernel{};
    if (uname(&kernel) == 0)
        name += std::string(name.empty() ? "" : ", ") + kernel.sysname + " " + kernel.release;
    if (const char* session = getenv("XDG_SESSION_TYPE"))
        name += std::string(", ") + session;
    return name;
#endif
}

std::string CpuName()
{
#if defined(__x86_64__) || defined(_M_X64)
    unsigned words[12] = {};
    for (unsigned i = 0; i < 3; i++)
        if (!__get_cpuid(0x80000002u + i, &words[i * 4], &words[i * 4 + 1], &words[i * 4 + 2], &words[i * 4 + 3]))
            return "?";
    std::string name(reinterpret_cast<const char*>(words), sizeof(words));
    name.resize(strlen(name.c_str()));
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
#else
    std::string name = "ARM64";
#endif
    return name + ", " + std::to_string(std::thread::hardware_concurrency()) + " threads";
}

std::string MemorySize()
{
    uint64_t bytes = 0;
#ifdef _WIN32
    MEMORYSTATUSEX status{ sizeof(status) };
    if (GlobalMemoryStatusEx(&status))
        bytes = status.ullTotalPhys;
#else
    bytes = uint64_t(sysconf(_SC_PHYS_PAGES)) * uint64_t(sysconf(_SC_PAGE_SIZE));
#endif
    return std::to_string((bytes + (1ull << 29)) >> 30) + " GB";
}

// The report, also written to userdata\diagnostics.txt.
std::string MakeDiagnostics()
{
    diagnostics::Report report;
    report.version = ReadText(paths::ExeDir() / VERSION_FILE);
    report.version.erase(std::remove_if(report.version.begin(), report.version.end(), [](char c) { return isspace(uint8_t(c)); }), report.version.end());
    report.system = SystemName(), report.cpu = CpuName(), report.memory = MemorySize();
    GpuInfo gpu = DetectGpu();
    report.gpu = gpu.name.empty() ? std::string("no Vulkan 1.3 GPU found") : gpu.name;
#ifdef _WIN32
    if (const wchar_t* home = _wgetenv(L"USERPROFILE"))
        report.home = Narrow(home);
#else
    if (const char* home = getenv("HOME"))
        report.home = home;
#endif
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(paths::Mods(), error))
        if (entry.is_directory(error))
            report.mods.push_back(Narrow(entry.path().filename().wstring()));
    fs::path userData = paths::UserData();
    report.settings = ReadText(userData / "settings.toml");
    report.log = ReadText(userData / "crashottrecomp_log.txt");
    report.previousLog = ReadText(userData / "crashottrecomp_log_prev.txt");

    std::string text = diagnostics::Text(report);
    std::ofstream out(userData / "diagnostics.txt", std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    Log("[launcher] diagnostics: %zu bytes%s", text.size(), out ? ", in userdata/diagnostics.txt" : "; userdata/diagnostics.txt can't be written");
    return text;
}

void CopyDiagnostics()
{
    ImGui::SetClipboardText(MakeDiagnostics().c_str());
    g_message[0] = T({ "Diagnostics copied: paste them in your report.", "Diagnóstico copiado: cole no seu relato." });
    g_message[1] = T({ "Have a look first. Also saved as diagnostics.txt.", "Dê uma olhada antes. Também salvo em diagnostics.txt." });
    g_modal = Modal::Message;
}
