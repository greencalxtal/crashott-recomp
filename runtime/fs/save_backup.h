#pragma once

// Copies of the saved games in userdata\save_backups\, made right before the game overwrites or
// deletes one: the game truncates the save and writes it in place, so a crash or a power cut halfway
// loses it (and it deletes a save it finds damaged).
//
//   userdata\save_backups\<slot>\<yyyymmdd-hhmmss>\<slot>\...    the save's folder
//   userdata\save_backups\<slot>\<yyyymmdd-hhmmss>\<slot>.header  what the game lists it with
//
// To restore one, copy both back over userdata\content\<profile>\565507E4\00000001\ with the game closed.

#include <filesystem>
#include <string>

namespace saves
{
    constexpr int BACKUPS_KEPT = 30;  // of each slot; a save is about 2 KB

    // Copies the save at `package` (its .header is next to it) under `root`, unless it is empty or the
    // same as the newest copy, and removes the oldest copies beyond `keep`. The new copy's folder, or
    // empty when none was made; `error` says why when that was a failure.
    std::filesystem::path Backup(const std::filesystem::path& package, const std::filesystem::path& root, int keep, std::string& error);

    // Backup() of the save that `host` (a file or folder of userdata\content) belongs to, with a line in the log.
    // Anything that isn't a saved game is ignored.
    void BeforeChange(const std::filesystem::path& userData, const std::filesystem::path& host);

    // A path as UTF-8. path::string() throws on Windows when the ANSI code page lacks a character.
    std::string Utf8(const std::filesystem::path& path);

    // Whether the game can write its saves in `userData`; first clears the read-only mark of the saves
    // and settings (copied from a disc or an old backup). `error`: the system's reason.
    bool EnsureWritable(const std::filesystem::path& userData, std::string& error);
}
