#include "diagnostics.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace diagnostics
{
    namespace
    {
        constexpr size_t LAST_LINES = 40, BLOCK_LINES = 30, HEAD_LINES = 40, MAX_LINE = 400;

        std::vector<std::string> Lines(const std::string& text)
        {
            std::vector<std::string> lines;
            std::istringstream in(text);
            for (std::string line; std::getline(in, line);)
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                lines.push_back(line.size() > MAX_LINE ? line.substr(0, MAX_LINE) + "..." : line);
            }
            return lines;
        }

        bool Starts(const std::string& line, std::initializer_list<const char*> tags)
        {
            return std::any_of(tags.begin(), tags.end(), [&](const char* tag) { return line.rfind(tag, 0) == 0; });
        }

        char Fold(char c) { return c == '\\' ? '/' : char(std::tolower(uint8_t(c))); }

        // A line of settings.toml without its comment ('#' outside quotes) and the spaces before it.
        std::string WithoutComment(const std::string& line)
        {
            bool quoted = false;
            size_t end = 0;
            for (; end < line.size() && (quoted || line[end] != '#'); end++)
                if (line[end] == '"')
                    quoted = !quoted;
            while (end > 0 && std::isspace(uint8_t(line[end - 1])))
                end--;
            return line.substr(0, end);
        }

        // A fence longer than any run of backquotes inside.
        std::string Fenced(const std::string& text, const char* language)
        {
            std::string fence = "```";
            while (text.find(fence) != std::string::npos)
                fence += '`';
            return fence + language + "\n" + text + (text.empty() || text.back() == '\n' ? "" : "\n") + fence + "\n";
        }
    }

    std::string Redact(std::string text, const std::string& home)
    {
        if (home.size() > 1)
        {
            std::string out;
            for (size_t i = 0; i < text.size();)
            {
                bool match = i + home.size() <= text.size() && std::equal(home.begin(), home.end(), text.begin() + long(i), [](char a, char b) { return Fold(a) == Fold(b); });
                // "/home/ana" isn't the start of "/home/anabel".
                if (match && i + home.size() < text.size())
                    match = !std::isalnum(uint8_t(text[i + home.size()])) && uint8_t(text[i + home.size()]) < 0x80;
                if (match)
                    out += '~', i += home.size();
                else
                    out += text[i++];
            }
            text = std::move(out);
        }
        std::string out;
        auto digit = [&](size_t i) { return i < text.size() && std::isdigit(uint8_t(text[i])); };
        for (size_t i = 0; i < text.size();)
        {
            size_t end = i;
            int parts = 0;
            bool start = digit(i) && (i == 0 || (!std::isalnum(uint8_t(text[i - 1])) && text[i - 1] != '.'));
            while (start && parts < 4)
            {
                size_t from = end;
                while (digit(end) && end - from < 3)
                    end++;
                if (end == from)
                    break;
                parts++;
                if (parts < 4)
                {
                    if (end >= text.size() || text[end] != '.')
                        break;
                    end++;
                }
            }
            if (parts == 4 && !digit(end) && !(end < text.size() && text[end] == '.' && digit(end + 1)))
                out += "[IP]", i = end;
            else
                out += text[i++];
        }
        return out;
    }

    std::string LogExcerpt(const std::string& log)
    {
        std::vector<std::string> lines = Lines(log);
        lines.erase(std::remove_if(lines.begin(), lines.end(), [](const std::string& l) { return Starts(l, { "[lobby]", "[nat]", "[discord]", "[mp]" }); }), lines.end());
        std::vector<bool> keep(lines.size(), false);
        size_t head = 0;
        for (size_t i = 0; i < lines.size(); i++)
        {
            // " lr=": the trace of a call of the game, not about the machine.
            if (head < HEAD_LINES && lines[i].find(" lr=0x") == std::string::npos && Starts(lines[i], { "[vulkan]", "[gpu]", "[main]", "[saves]", "[ffmpeg]", "[audio]", "[dlss]", "[fsr]" }))
                keep[i] = true, head++;
            if (Starts(lines[i], { "[crash]", "[fatal]", "[watchdog]" }))
                for (size_t k = i; k < std::min(lines.size(), i + BLOCK_LINES); k++)
                    keep[k] = true;
            if (i + LAST_LINES >= lines.size())
                keep[i] = true;
        }
        std::string out;
        bool gap = false;
        for (size_t i = 0; i < lines.size(); i++)
        {
            if (keep[i])
                out += (gap ? "...\n" : "") + lines[i] + "\n";
            gap = !keep[i];
        }
        return out;
    }

    std::string SettingsExcerpt(const std::string& toml)
    {
        std::string out;
        bool paths = false;
        for (const std::string& raw : Lines(toml))
        {
            std::string line = WithoutComment(raw);
            size_t first = line.find_first_not_of(" \t");
            if (first == std::string::npos)
                continue;
            if (line[first] == '[')
                paths = line.compare(first, 7, "[paths]") == 0;
            if (!paths)
                out += line + "\n";
        }
        return out;
    }

    std::string Text(const Report& r)
    {
        std::string mods;
        for (const std::string& mod : r.mods)
            mods += (mods.empty() ? "" : ", ") + mod;
        std::string text = "**CrashOTT Recomp** " + (r.version.empty() ? std::string("(own build)") : r.version) + "\n\n" +
                           "- System: " + r.system + "\n- CPU: " + r.cpu + "\n- Memory: " + r.memory + "\n- GPU: " + r.gpu +
                           "\n- Mods: " + (mods.empty() ? "none" : mods) + "\n\n### Settings\n" + Fenced(SettingsExcerpt(r.settings), "toml");
        if (!r.log.empty())
            text += "\n### Last run\n" + Fenced(LogExcerpt(r.log), "");
        if (!r.previousLog.empty())
            text += "\n### The run before\n" + Fenced(LogExcerpt(r.previousLog), "");
        return Redact(text, r.home);
    }
}
