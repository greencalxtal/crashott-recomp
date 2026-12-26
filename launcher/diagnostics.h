// The text of the launcher's DIAGNOSTICS row (diagnostics.inc): what a bug report needs, without what
// it shouldn't say about the player. No window or OS code here: tests/unit builds it alone.
#pragma once

#include <string>
#include <vector>

namespace diagnostics
{
    // `text` without the user's folder (shown as "~", with either slash and in any case) and with every
    // IPv4 address hidden.
    std::string Redact(std::string text, const std::string& home);

    // The lines of a game log that matter: what the machine is, every [crash] / [fatal] / [watchdog] block
    // and the last lines. The lines of the online lobby, NAT and Discord are left out (invite codes, names).
    std::string LogExcerpt(const std::string& log);

    // settings.toml without comments, empty lines and the [paths] section.
    std::string SettingsExcerpt(const std::string& toml);

    struct Report
    {
        std::string version, system, cpu, memory, gpu, home, settings, log, previousLog;
        std::vector<std::string> mods;
    };
    // Markdown, ready to paste in an issue.
    std::string Text(const Report& report);
}
