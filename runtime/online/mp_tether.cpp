#include "mp_tether.h"
#include "mp.h"
#include "mp_menu.h"
#include "../diagnostics.h"
#include "../gpu/overlay.h"
#include "../settings/menu_art.h"
#include "../settings/settings.h"
#include "../settings/skip_cinematics.h"
#include "../settings/ui_text.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace mp::tether
{
    namespace
    {
        constexpr float DEFAULT_LIMIT = 120.0f;  // units
        constexpr float MARGIN = 10.0f;          // units: back this close to the limit cancels the countdown
        constexpr uint64_t GRACE_MS = 5000;      // the first part of a level is not counted
        constexpr uint64_t COUNTDOWN_MS = 10000;
        constexpr uint64_t MAX_STEP_MS = 1000;   // a longer jump of the game clock (a stall) counts as this much
        constexpr float TELEPORT_OFFSET = 2.0f;  // units: where the client's player lands, beside the host's

        // Language: 0 English, 1 Portuguese, 2 Spanish (the game's own languages, settings.h).
        std::atomic<settings::UiLanguage> g_lang{ settings::UiLanguage::English };  // the texts (settings::Tr)
        // What the render thread draws: 0 nothing, 1 the client's VUELVE, 2 the host's notice.
        std::atomic<int> g_mode{ 0 };
        std::atomic<uint32_t> g_remainingMs{ 0 };  // client: the countdown left, in game ms
        std::atomic<uint64_t> g_hostSince{ 0 };    // host: when the client went away (NowMs)

        // Game thread only.
        bool g_away = false;          // the countdown runs (or is frozen by a pause)
        uint32_t g_remaining = 0;     // the countdown left, in game ms
        bool g_inLevel = false;
        uint64_t g_levelMs = 0;       // game ms since this level started
        uint64_t g_lastMs = 0;
        bool g_haveLast = false;
        uint32_t g_hostSlot = 0;

        float g_limit = -1.0f;        // read once (CRASH_MP_MAX_DISTANCE)

        void SetLanguage()
        {
            g_lang.store(settings::UiLanguageOf(settings::Get().language));
        }

        const char* UiTr(const settings::UiText& text) { return settings::Tr(text, g_lang.load()); }

        void Send(uint8_t state)
        {
            mp::net::SendEvent(0, EVENT_TETHER, &state, 1);
        }
    }

    float Limit()
    {
        if (g_limit < 0.0f)
        {
            const char* at = getenv("CRASH_MP_MAX_DISTANCE");
            float value = at ? strtof(at, nullptr) : DEFAULT_LIMIT;
            g_limit = value > 0.0f ? value : 0.0f;
        }
        return g_limit;
    }

    bool Tick(uint32_t myIndex, const float host[3], const float mine[3])
    {
        float limit = Limit();
        if (limit <= 0.0f || mp::net::GameRole() != mp::net::Role::Client || !host || !mine)
        {
            if (g_away || g_mode.load() == 1)  // the host's notice (OnEvent) is not this machine's to clear
                Reset();
            return false;
        }

        // The game clock since the last frame (a stall or a load does not count as more than MAX_STEP_MS).
        uint64_t now = mp::GameMs();
        uint64_t step = g_haveLast && now > g_lastMs ? now - g_lastMs : 0;
        if (step > MAX_STEP_MS)
            step = MAX_STEP_MS;
        g_lastMs = now;
        g_haveLast = true;

        if (!mp::InLevel())
        {
            Reset();
            return false;
        }
        if (!g_inLevel)
        {
            g_inLevel = true;
            g_levelMs = 0;
            SetLanguage();
        }
        g_levelMs += step;

        // Not counted: the first seconds of a level, a cutscene, a menu over the game (pause), a knock-out.
        // A countdown already running freezes until then.
        bool counted = g_levelMs >= GRACE_MS && !mp::menu::BlocksGameInput() && !cutscenes::CutscenePlaying()
                       && mp::PlayerOnFoot(myIndex) && !mp::HitpointsHeld(myIndex);
        if (!counted)
            return false;

        float dx = mine[0] - host[0], dy = mine[1] - host[1], dz = mine[2] - host[2];
        float distance = std::sqrt(dx * dx + dy * dy + dz * dz);

        if (!g_away)
        {
            if (distance > limit)
            {
                g_away = true;
                g_remaining = uint32_t(COUNTDOWN_MS);
                Send(STATE_AWAY);
                Log("[mp][tether] %.1f units from the host (limit %.1f): come back, %llu ms",
                    distance, limit, (unsigned long long)COUNTDOWN_MS);
            }
        }
        else if (distance < limit - MARGIN)
        {
            g_away = false;
            g_remaining = 0;
            Send(STATE_BACK);
            Log("[mp][tether] back at %.1f units from the host: countdown cancelled", distance);
        }
        else if (step >= g_remaining)
        {
            g_away = false;
            g_remaining = 0;
            Send(STATE_RETURNED);
            Log("[mp][tether] countdown over: the player goes next to the host");
            g_remainingMs.store(0);
            g_mode.store(0);
            return true;
        }
        else
        {
            g_remaining -= uint32_t(step);
        }

        g_remainingMs.store(g_remaining);
        g_mode.store(g_away ? 1 : 0);
        return false;
    }

    void Target(const float host[3], float out[3])
    {
        out[0] = host[0] + TELEPORT_OFFSET;
        out[1] = host[1];
        out[2] = host[2];
    }

    void OnEvent(uint32_t fromSlot, uint8_t type, const uint8_t* data, size_t size)
    {
        if (type != EVENT_TETHER || size < 1 || !data)
            return;
        SetLanguage();
        switch (data[0])
        {
        case STATE_AWAY:
            g_hostSlot = fromSlot;
            g_hostSince.store(mp::NowMs());
            g_mode.store(2);
            Log("[mp][tether] player %u is too far from the host", fromSlot + 1);
            break;
        case STATE_BACK:
        case STATE_RETURNED:
            if (fromSlot == g_hostSlot)
                g_mode.store(0);
            break;
        default:
            break;
        }
    }

    void Reset()
    {
        g_away = false;
        g_remaining = 0;
        g_inLevel = false;
        g_levelMs = 0;
        g_haveLast = false;
        g_remainingMs.store(0);
        g_mode.store(0);
    }

    void DrawHud(uint32_t width, uint32_t height)
    {
        int mode = g_mode.load();
        if (!mode || !width || !height || !settings::menu_art::Ready(0))
            return;

        // The countdown in whole seconds, rounded up (10 s at the start, 1 s on the last one).
        uint64_t left = 0;
        if (mode == 1)
            left = g_remainingMs.load();
        else
        {
            uint64_t since = g_hostSince.load();
            uint64_t elapsed = mp::NowMs() - since;
            left = elapsed < COUNTDOWN_MS ? COUNTDOWN_MS - elapsed : 0;
        }
        unsigned seconds = unsigned((left + 999) / 1000);

        std::string title = mode == 1
            ? UiTr({ "COME BACK", "VOLTA", "REVIENS", "ZURÜCK ZU DIR", "VUELVE", "TORNA", "KOM TERUG" })
            : UiTr({ "YOUR PARTNER IS FAR AWAY", "SEU COMPANHEIRO ESTA LONGE", "TON PARTENAIRE EST LOIN", "DEIN PARTNER IST WEIT WEG", "TU COMPAÑERO ESTA LEJOS", "IL TUO COMPAGNO È LONTANO", "JE MAATJE IS VER WEG" });
        std::string hint = mode == 1
            ? UiTr({ "Go back to your partner", "Volte para o seu companheiro", "Retourne auprès de ton partenaire", "Geh zurück zu deinem Partner", "Vuelve junto a tu compañero", "Torna dal tuo compagno", "Ga terug naar je maatje" })
            : UiTr({ "Brought back to you in", "Trazido de volta para perto de você em", "Ramené vers toi dans", "Zu dir zurückgebracht in", "Te lo llevamos de vuelta en", "Ti riportiamo da te tra", "We brengen je terug bij je maatje over" });
        std::string count = std::to_string(seconds) + " s";

        float scale = std::fmin(float(width) / 1280.0f, float(height) / 720.0f);
        static settings::menu_art::Canvas canvas;
        canvas.Reset(int(width), int(height));

        using settings::menu_art::FontId;
        using settings::menu_art::TextStyle;
        const TextStyle titleStyle{ { 255, 214, 40, 255 }, { 30, 10, 0, 255 }, 1.0f };
        const TextStyle textStyle{ { 255, 255, 255, 255 }, { 20, 10, 0, 255 }, 1.0f };

        auto line = [&](const std::string& text, FontId font, float cell, float y, const TextStyle& style) {
            std::u32string u = settings::menu_art::Utf32(text);
            float fitted = cell * scale;
            u = settings::menu_art::FitText(font, u, fitted, float(width) * 0.9f);
            float w = settings::menu_art::TextWidth(font, u, fitted);
            settings::menu_art::DrawGameText(canvas, font, u, (float(width) - w) * 0.5f, y, fitted, style);
        };
        line(title, FontId::Large, 72.0f, float(height) * 0.26f, titleStyle);
        line(hint, FontId::Small, 40.0f, float(height) * 0.26f + 90.0f * scale, textStyle);
        line(count, FontId::Large, 64.0f, float(height) * 0.26f + 150.0f * scale, titleStyle);

        static std::vector<uint32_t> pixels;
        static uint64_t version = 0;
        canvas.Export(pixels);
        gpu::overlay::DrawBitmap(width, height, pixels.data(), int(width), int(height), 0, 0, ++version,
                                 gpu::overlay::BITMAP_MULTIPLAYER);
    }
}
