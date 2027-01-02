// The MULTIPLAYER screens (mp_menu.h), drawn like the settings screen (settings/settings_menu.cpp):
// the game's fonts and frames (settings/menu_art.h) in a virtual 1280x720 screen scaled to the window.
// Controller, keyboard, and the mouse / touch (Android's menus are touch as a mouse): a click on a
// row chooses it, on the game's B BACK / SELECT A hints is that button, on an option's left / right
// half changes it, on the HUB panel opens the lobby; code and password have keys on the screen.

#include "mp_menu.h"
#include "mp.h"
#include "mp_colors.h"
#include "mp_code.h"
#include "mp_lobby.h"
#include "mp_test.h"
#include "mp_tether.h"
#include "../diagnostics.h"
#include "../dev/dev_tools.h"
#include "../gpu/overlay.h"
#include "../gpu/window.h"
#include "../kernel/input.h"
#include "../kernel/kernel.h"
#include "../kernel/memory.h"
#include "../kernel/pc_input.h"
#include "../kernel/xinput_types.h"
#include "../platform/platform.h"
#include "../settings/keyboard.h"
#include "../settings/menu_art.h"
#include "../settings/menu_mouse.h"
#include "../settings/settings.h"
#include "../settings/settings_menu.h"
#include "../settings/title_logo.h"
#include "../settings/ui_text.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

PPC_EXTERN_FUNC(sub_820F5D58);  // Frontend:StartLevel(index)
PPC_EXTERN_FUNC(sub_821FB4F0);  // the managers object
PPC_EXTERN_FUNC(sub_821FA440);  // managers: subsystem n (6 = CFrontendManager)
extern "C" PPC_FUNC(__imp__sub_820F8918);  // Frontend:PauseGame(paused)
extern "C" PPC_FUNC(__imp__sub_821DAAB0);  // CFrontendManager::HaveBothPlayersJoinedGame
extern "C" PPC_FUNC(__imp__sub_821DB680);  // CFrontendManager::UpdateInputAndCheats

namespace mp::menu
{
    namespace
    {
        using settings::menu_art::Color;
        using settings::menu_art::FontId;
        using settings::menu_art::TextStyle;
        namespace art = settings::menu_art;
        namespace keyboard = settings::keyboard;

        // The frontend's nodes and exits (Frontend.bfig; docs/internals/multiplayer.md).
        constexpr uint32_t NODE_MAIN_MENU = 70, NODE_OPTIONS = 99, NODE_NEW_GAME_FADE = 322, NODE_HUB = 575, NODE_IN_GAME = 630;
        constexpr int32_t EXIT_NEW_GAME = 88, EXIT_LOAD_GAME = 89, EXIT_FIRST_LEVEL = 323, EXIT_TO_HUB = 309, EXIT_SKIP_TO_LEVEL = 51;
        // Leaving a level: the pause screen (two-player menu: RESUME, OPTIONS, DROP OUT, EXIT LEVEL), its
        // EXIT LEVEL after the confirmation (save and exit -> EpisodeComplete), the level's end screens'
        // exits to the save screens, the end screen's own way to the HUB without saving, and the HUB's
        // EXIT GAME to the main menu; 91 = the main menu's SETTINGS (the MULTIPLAYER screens' way in).
        // Without a save (a client) the pause is NoSavePauseScreen, whose EXIT LEVEL goes to the HUB
        // without a save screen (1114 -> EpisodeComplete 1115 -> ExitContinue 1116 -> LoadingHUBScreen).
        constexpr uint32_t NODE_GAME_RUNNING = 638, NODE_PAUSE = 1081, NODE_LEAVING_LEVEL = 1088;
        // A level's end screens (the MOJO tally; a mojo room's) and the way from them to the HUB (573 loads it).
        constexpr uint32_t NODE_EPISODE_COMPLETE = 1175, NODE_MOJO_ROOM_COMPLETE = 1182, NODE_LOADING_HUB = 573;
        constexpr int32_t EXIT_MOJO_ROOM_TO_HUB = 1187;
        constexpr uint32_t NODE_PAUSE_NO_SAVE = 1109, NODE_LEAVING_LEVEL_NO_SAVE = 1115;
        constexpr int32_t EXIT_DROP_OUT = 1098, EXIT_LEAVE_LEVEL = 1099, EXIT_SAVE_AND_EXIT = 1087;
        constexpr int32_t EXIT_DROP_OUT_NO_SAVE = 1123, EXIT_LEAVE_LEVEL_NO_SAVE = 1124, EXIT_EXIT_NO_SAVE = 1114;
        constexpr int32_t EXIT_CONTINUE_NO_SAVE = 1116;
        constexpr int32_t EXIT_HUB_WITHOUT_SAVING = 1179, EXIT_HUB_TO_MAIN_MENU = 598, EXIT_SETTINGS = 91;
        constexpr int32_t EXIT_PAUSE = 651;  // GameRunning's START: PauseScreen (PauseGame(true))
        // Cinematics (655, from GameRunning's TestForCinematic): its exits to each level's cutscenes (the NIS and the
        // camera ones), not TestRatcicleJack (656) nor the jacking cinematic (749). The conditions give GameRunning
        // the exit to the cutscene itself.
        constexpr uint32_t NODE_CINEMATICS = 655;
        constexpr int32_t FIRST_CUTSCENE_EXIT = 657, LAST_CUTSCENE_EXIT = 748;
        // The skin screen (SkinSelectionScreen) and its exits: the title screen's ExitSpecial goes there from
        // anywhere (the frontend takes an exit of any node), ExitConfirmed (SelectSkin) / ExitBack to the HUB.
        constexpr uint32_t NODE_SKINS = 1058;
        constexpr int32_t EXIT_TO_SKINS = 67, EXIT_SKIN_CONFIRMED = 1059, EXIT_SKIN_BACK = 1061;
        constexpr uint32_t SHOWN_SKIN = 0x82497508;  // the skin screen's preview: {skin shown, its strings, template hash}
        constexpr uint32_t FRONTEND_SKIN_TO_DISPLAY = 16640;  // CFrontendManager: the skin the skin screen starts on
        // CFrontendManager: 0x80 while a screen changes; the game ignores START while it is set.
        constexpr uint32_t FRONTEND_FLAGS = 16652;
        constexpr int32_t SAVE_EXITS[] = { 1090, 1091, 1177, 1178, 1185, 1186, 1199, 1200 };
        constexpr uint32_t MANAGERS = 0x824A7A24, LEVEL_INDEX = 24;
        // The levels (settings/direct_boot.cpp): managers +156 (count +316), a level's name at +32; the first 20 are the
        // story's (index 20 is the hidden SoundTest). The save's unlocked ones (the HUB's Level_Timeline: what it lets
        // the player replay) are a list of 20 level indices at 0x824A8070, -1 = free (sub_82213940 looks one up).
        constexpr uint32_t LEVELS = 156, LEVEL_COUNT = 316, LEVEL_NAME = 32, STORY_LEVELS = 20, UNLOCKED_LEVELS = 0x824A8070;
        constexpr int32_t EXIT_CONTINUE_STORY = 604;  // the HUB's Y: StartNextLevel

        constexpr float VIRTUAL_W = 1280.0f, VIRTUAL_H = 720.0f;
        constexpr float TITLE_Y = 18.0f, TITLE_CELL = 44.0f, SUB_Y = 84.0f, SUB_CELL = 30.0f;
        constexpr float ROWS_Y = 170.0f, ROW_PITCH = 54.0f, ROW_CELL = 40.0f;
        constexpr float LIST_PITCH = 44.0f, LIST_CELL = 32.0f;
        constexpr float HELP_Y = 540.0f, HELP_CELL = 26.0f;
        // The game's row of extra keys, over its B BACK / SELECT A (the name entry's X ERASE / DONE Y).
        constexpr float KEYS_Y = 592.0f, KEYS_CELL = 36.0f, KEYS_LEFT = 262.0f, KEYS_RIGHT = 1012.0f;
        // The code keys (SHOW / HIDE CODE, COPY CODE): smaller and higher, so the lobby's rows keep clear of them.
        constexpr float CODE_KEYS_Y = 566.0f, CODE_KEYS_CELL = 28.0f;
        constexpr uint64_t OPEN_DELAY_MS = 120, FADE_IN_MS = 220, FADE_OUT_MS = 110, BACK_PRESS_MS = 200, REDRAW_MS = 250;
        constexpr uint64_t REPEAT_DELAY_MS = 380, REPEAT_MS = 90;

        // The settings screen's colours (settings_menu.cpp): CLOTH over the emptied options screen,
        // DIMMED in the game's message frames at the HUB.
        struct Palette
        {
            TextStyle title, normal, selected, info, help, warning;
        };
        constexpr Palette CLOTH{
            { { 236, 150, 20, 255 }, { 70, 28, 0, 255 } },
            { { 214, 120, 14, 255 }, { 70, 28, 0, 255 } },
            { { 150, 218, 212, 255 }, { 30, 104, 110, 255 } },
            { { 132, 84, 26, 255 }, { 84, 42, 2, 110 } },
            { { 238, 226, 196, 255 }, { 52, 28, 4, 255 } },
            { { 232, 64, 24, 255 }, { 80, 16, 0, 255 } },
        };
        constexpr Palette DIMMED{
            { { 248, 248, 248, 255 }, { 0, 0, 0, 255 } },
            { { 232, 160, 0, 255 }, { 104, 48, 8, 255 } },
            { { 144, 216, 232, 255 }, { 24, 104, 128, 255 } },
            { { 160, 128, 80, 255 }, { 60, 36, 8, 255 } },
            { { 238, 226, 196, 255 }, { 52, 28, 4, 255 } },
            { { 255, 128, 72, 255 }, { 96, 24, 0, 255 } },
        };
        constexpr Color FRAME{ 236, 222, 190, 200 };
        constexpr Color DIM_TOP{ 14, 8, 0, 200 }, DIM_BOTTOM{ 8, 4, 0, 220 };

        enum class Screen { Root, HostMode, FindMode, Servers, Code, Password, Waiting, Message, Lobby, HostPassword, LevelMenu, Name };
        enum LevelMenuRow { ROW_RESUME, ROW_SETTINGS, ROW_QUIT, LEVEL_MENU_ROWS };  // a client's menu in a level

        // Between the threads.
        std::atomic<bool> g_requested{ false };
        std::atomic<bool> g_open{ false };       // a screen that has the controller
        std::atomic<bool> g_releasing{ false };  // closed, buttons still held
        std::atomic<uint64_t> g_backUntil{ 0 };
        std::atomic<bool> g_drawing{ false };   // the renderer calls Draw
        std::atomic<int32_t> g_forceExit{ -1 };  // host: NEW / LOAD GAME, taken from the options screen
        std::atomic<bool> g_hostNewGame{ false };  // a hosted new game goes to the HUB
        std::atomic<bool> g_started{ false };   // client: the level start was taken
        // Client: in a level the host started (until the main menu); leaving it (None, Quit: its own
        // QUIT or a closed session, to the main menu; ToLobby: the host went back to its HUB, the client
        // back to the lobby's wait).
        enum class Leaving { None, Quit, ToLobby };
        std::atomic<bool> g_clientInLevel{ false };
        std::atomic<Leaving> g_leaving{ Leaving::None };
        // Client in a level: START opens LevelMenu (the game goes on), whose QUIT leaves the level.
        std::atomic<bool> g_levelMenuRequested{ false };
        std::atomic<bool> g_quitLevel{ false };
        std::atomic<bool> g_hostReachedHub{ false };  // host: back at the main menu after it, the session closes
        std::atomic<bool> g_resumeLobby{ false };  // at the main menu: open the lobby again
        std::atomic<bool> g_resumeOpen{ false };   // the SETTINGS marker opens it at the lobby
        // A Discord invite (JoinInvite): waiting for the main menu, then the screens open joining its code.
        constexpr uint64_t INVITE_SETTLE_MS = 2000;  // player 1 needs a moment in a menu (settings/direct_boot.cpp)
        std::mutex g_inviteMutex;
        std::string g_inviteCode;
        std::atomic<bool> g_invitePending{ false }, g_inviteOpen{ false };
        std::atomic<uint64_t> g_mainMenuSince{ 0 };
        // SKIN AND COLOR: asked (the next frontend condition takes the skin screen), showing (from the host's
        // HUB or a client's wait), its colour box drawn; the host's lobby again at the HUB after it.
        std::atomic<bool> g_pickerRequest{ false }, g_picker{ false }, g_pickerShown{ false }, g_reopenLobby{ false };
        // The host's choice in its lobby at the HUB, for the game thread (OverrideExit at the HUB): a level index,
        // GO_STORY (CONTINUE STORY) or GO_NONE; and when it was made (the lobby does not open again meanwhile).
        constexpr int32_t GO_NONE = -2, GO_STORY = -1;
        std::atomic<int32_t> g_hostGo{ GO_NONE };
        std::atomic<uint64_t> g_hostGoAt{ 0 };
        // Host: taken from the HUB to the options screen (node 99), where its lobby is drawn over the game's own
        // animated cloth; back to the HUB to start what was chosen there.
        std::atomic<bool> g_hostAway{ false };
        int g_levelPick = -1;  // the level shown on the lobby's LEVEL row (an index of the game's levels)
        bool g_cutsceneHold = false;  // game thread: at a cutscene's start (lobby::HoldAtCutscene) since the last other node
        // Game thread: a level is running (gameplay, node 638, since its load). Its pause and other in-level menus
        // return to the level through node 630 (InGame, RESUME): that is not a load to wait for. Cleared where a level
        // ends (the end screens' exits, the leaving nodes, the HUB, the main menu) and where a level is started.
        bool g_levelRunning = false;
        int g_endFollow = -1;  // game thread: a client without a lobby, the host's level to load from the HUB
        std::atomic<bool> g_pickerHost{ false };
        bool ScreenChanging(PPCContext& ctx, uint8_t* base)
        {
            PPCContext call = ctx;
            sub_821FB4F0(call, base);
            call.r4.u64 = 6;
            sub_821FA440(call, base);
            return call.r3.u32 >= 0x40000000 && (PPC_LOAD_U8(call.r3.u32 + FRONTEND_FLAGS) & 0x80);
        }

        void OpenPicker(bool host);
        std::atomic<uint32_t> g_node{ UINT32_MAX };

        // Render thread.
        Screen g_screen = Screen::Root;
        int g_row = 0;
        std::vector<int> g_lobbySlots;  // the slots of the lobby's player rows when g_row was last placed
        settings::UiLanguage g_language = settings::UiLanguage::English;  // the game's language (settings::Tr)
        std::string g_field;      // the code, password or name being typed
        size_t g_cursor = 0;
        int g_key = 0;  // the keyboard's highlighted key (settings/keyboard.h)
        std::string g_joinTarget;  // what the password is for (a code or an address)
        std::string g_message;
        Screen g_afterMessage = Screen::Root;
        Screen g_returnTo = Screen::FindMode;  // where a failed join goes back to (the join field keeps its text)
        bool g_sentPassword = false;           // the last join sent a password (a refusal then means a wrong one)
        bool g_showCode = true;                // the host's code is shown (BACK hides it; shown again at each opening)
        std::string g_copyNote;                // "COPIED" / "COULD NOT COPY" after COPY CODE, for a moment
        uint64_t g_copyNoteUntil = 0;
        uint16_t g_previousButtons = 0, g_heldButton = 0;
        uint64_t g_heldSince = 0, g_lastRepeat = 0;
        uint64_t g_openedAt = 0, g_closedAt = 0, g_lastDraw = 0;
        bool g_closing = false, g_lobbyModal = false, g_levelModal = false;
        bool g_dirty = true;
        art::Canvas g_canvas;
        std::vector<uint32_t> g_pixels, g_faded;
        uint64_t g_version = 0, g_fadedVersion = 0;
        int g_drawnW = 0, g_drawnH = 0;
        const Palette* g_palette = &CLOTH;

        // The mouse / touch: what each part of the screen does, as last drawn (virtual units).
        enum class Hit : uint8_t { Row, RowLeft, RowRight, Back, Accept, Key, Erase, Confirm, Anywhere, Look, Up, Down, GameLeft, GameRight, Paste, Reveal, Copy, Kick };
        struct HitZone
        {
            float x0, y0, x1, y1;
            Hit hit;
            int index;          // the row, or the key's letter
            bool askFirst;      // a click on a row not selected yet only selects it (kick)
        };
        std::vector<HitZone> g_zones;
        uint32_t g_mouseMoves = 0, g_mouseClicks = 0;
        std::u32string g_tapped;  // letters clicked on the screen's keys

        constexpr const char* PASSWORD_LETTERS = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        // The join field takes a code or an IP (mp_code.h): up to 64 characters. Names: 12 (mp_lobby.h).
        constexpr size_t JOIN_LENGTH = 64, PASSWORD_LENGTH = 12, NAME_LENGTH = 12;
        constexpr float JOIN_CELL = 40.0f;  // the join field's lines (two at most)

        // The texts of the menu's new and rewritten screens (settings::Tr: the game's language).
        constexpr settings::UiText TXT_JOIN_TITLE = { "PASTE A CODE OR AN IP", "COLE UM CÓDIGO OU UM IP", "COLLEZ UN CODE OU UNE IP",
                                                      "CODE ODER IP EINFUEGEN", "PEGA UN CÓDIGO O UNA IP", "INCOLLA UN CODICE O UN IP",
                                                      "PLAK EEN CODE OF EEN IP" };
        constexpr settings::UiText TXT_JOIN_ABOUT = {
            "Type or paste the host's code, or its IP (with the dots)", "Digite ou cole o código do host, ou o IP dele (com os pontos)",
            "Tapez ou collez le code de l'hote, ou son IP (avec les points)", "Code oder IP des Hosts eingeben oder einfuegen (mit den Punkten)",
            "Escribe o pega el código del host, o su IP (con los puntos)", "Scrivi o incolla il codice dell'host, o il suo IP (con i punti)",
            "Typ of plak de code van de host, of zijn IP (met de punten)" };
        constexpr settings::UiText TXT_JOIN_EMPTY = { "TYPE A CODE OR AN IP", "DIGITE UM CÓDIGO OU UM IP", "TAPEZ UN CODE OU UNE IP",
                                                      "CODE ODER IP EINGEBEN", "ESCRIBE UN CÓDIGO O UNA IP", "SCRIVI UN CODICE O UN IP",
                                                      "TYP EEN CODE OF EEN IP" };
        constexpr settings::UiText TXT_JOIN_NODOTS = {
            "THE IP NEEDS ITS DOTS: FOUR NUMBERS WITH DOTS", "O IP PRECISA DOS PONTOS: QUATRO NÚMEROS COM PONTOS",
            "L'IP A BESOIN DE SES POINTS: QUATRE NOMBRES AVEC DES POINTS", "DIE IP BRAUCHT IHRE PUNKTE: VIER ZAHLEN MIT PUNKTEN",
            "LA IP NECESITA SUS PUNTOS: CUATRO NÚMEROS CON PUNTOS", "L'IP VUOLE I SUOI PUNTI: QUATTRO NUMERI CON PUNTI",
            "HET IP-ADRES HEEFT PUNTEN NODIG: VIER GETALLEN MET PUNTEN" };
        constexpr settings::UiText TXT_JOIN_NEWER = {
            "THIS CODE IS FROM A NEWER VERSION: UPDATE THE GAME", "ESTE CODIGO E DE UMA VERSAO MAIS NOVA: ATUALIZE O JOGO",
            "CE CODE VIENT D'UNE VERSION PLUS RECENTE: METTEZ LE JEU A JOUR", "DIESER CODE IST VON EINER NEUEREN VERSION: SPIEL AKTUALISIEREN",
            "ESTE CÓDIGO ES DE UNA VERSIÓN NUEVA: ACTUALIZA EL JUEGO", "QUESTO CODICE E' DI UNA VERSIONE PIU' NUOVA: AGGIORNA IL GIOCO",
            "DEZE CODE IS VAN EEN NIEUWERE VERSIE: WERK HET SPEL BIJ" };
        constexpr settings::UiText TXT_JOIN_BAD = { "NOT A VALID CODE OR IP", "NAO E UM CODIGO NEM UM IP VALIDO", "CE N'EST NI UN CODE NI UNE IP VALIDE",
                                                    "KEIN GUELTIGER CODE UND KEINE GUELTIGE IP", "NO ES UN CÓDIGO NI UNA IP VÁLIDOS",
                                                    "NON E' UN CODICE NE' UN IP VALIDO", "GEEN GELDIGE CODE OF IP" };
        constexpr settings::UiText TXT_NO_ANSWER = {
            "No answer. Check that the VPN is connected on both computers and that the firewall lets UDP 47810 through.",
            "Sem resposta. Confira se a VPN esta conectada nos dois computadores e se o firewall deixa passar UDP 47810.",
            "Pas de reponse. Verifiez que le VPN est connecte sur les deux ordinateurs et que le pare-feu laisse passer UDP 47810.",
            "Keine Antwort. Pruefen Sie, ob das VPN auf beiden Computern verbunden ist und die Firewall UDP 47810 durchlaesst.",
            "Sin respuesta. Comprueba que la VPN está conectada en los dos equipos y que el cortafuegos deja pasar UDP 47810.",
            "Nessuna risposta. Controlla che la VPN sia connessa su entrambi i computer e che il firewall lasci passare UDP 47810.",
            "Geen antwoord. Controleer of de VPN op beide computers verbonden is en of de firewall UDP 47810 doorlaat." };
        constexpr settings::UiText TXT_WRONG_PASSWORD = { "WRONG PASSWORD", "SENHA ERRADA", "MOT DE PASSE INCORRECT", "FALSCHES PASSWORT",
                                                          "CLAVE INCORRECTA", "PASSWORD ERRATA", "FOUT WACHTWOORD" };
        constexpr settings::UiText TXT_VERSION = {
            "DIFFERENT VERSION: THE HOST PLAYS ANOTHER VERSION OF THE GAME", "VERSAO DIFERENTE: O HOST JOGA OUTRA VERSAO",
            "VERSION DIFFERENTE: L'HOTE JOUE UNE AUTRE VERSION", "ANDERE VERSION: DER HOST SPIELT EINE ANDERE VERSION",
            "VERSIÓN DISTINTA: EL HOST JUEGA OTRA VERSIÓN", "VERSIONE DIVERSA: L'HOST GIOCA UN'ALTRA VERSIONE",
            "ANDERE VERSIE: DE HOST SPEELT EEN ANDERE VERSIE" };
        constexpr settings::UiText TXT_COPY = { "COPY CODE", "COPIAR CÓDIGO", "COPIER LE CODE", "CODE KOPIEREN", "COPIAR CÓDIGO",
                                                "COPIA CODICE", "CODE KOPIEREN" };
        constexpr settings::UiText TXT_COPIED = { "COPIED", "COPIADO", "COPIE", "KOPIERT", "COPIADO", "COPIATO", "GEKOPIEERD" };
        constexpr settings::UiText TXT_COPY_FAILED = { "COULD NOT COPY", "NAO FOI POSSIVEL COPIAR", "COPIE IMPOSSIBLE",
                                                       "KOPIEREN FEHLGESCHLAGEN", "NO SE PUDO COPIAR", "COPIA NON RIUSCITA", "KOPIEREN MISLUKT" };
        constexpr settings::UiText TXT_SHOW_CODE = { "SHOW CODE", "MOSTRAR CÓDIGO", "AFFICHER LE CODE", "CODE ZEIGEN", "MOSTRAR CÓDIGO",
                                                     "MOSTRA CODICE", "CODE TONEN" };
        constexpr settings::UiText TXT_HIDE_CODE = { "HIDE CODE", "OCULTAR CÓDIGO", "MASQUER LE CODE", "CODE VERBERGEN", "OCULTAR CÓDIGO",
                                                     "NASCONDI CODICE", "CODE VERBERGEN" };
        constexpr settings::UiText TXT_CODE_HIDDEN = { "CODE HIDDEN", "CÓDIGO OCULTO", "CODE CACHE", "CODE VERBORGEN", "CÓDIGO OCULTO",
                                                       "CODICE NASCOSTO", "CODE VERBORGEN" };
        constexpr settings::UiText TXT_CODE_LABEL = { "Code ", "Código ", "Code ", "Code ", "Código ", "Codice ", "Code " };
        constexpr settings::UiText TXT_PASTE = { "PASTE", "COLAR", "COLLER", "EINFUEGEN", "PEGAR", "INCOLLA", "PLAKKEN" };
        constexpr settings::UiText TXT_CONNECTING = { "Connecting...", "Conectando...", "Connexion...", "Verbinden...", "Conectando...",
                                                      "Connessione...", "Verbinden..." };

        const char* T(const settings::UiText& text) { return settings::Tr(text, g_language); }

        // ---- drawing -------------------------------------------------------------------------------

        struct View
        {
            float s, ox, oy;
            float X(float x) const { return ox + x * s; }
            float Y(float y) const { return oy + y * s; }
            int IX(float x) const { return int(std::lround(X(x))); }
            int IY(float y) const { return int(std::lround(Y(y))); }
        };

        float Width(FontId font, const std::string& text, float cell) { return art::TextWidth(font, art::Utf32(text), cell); }

        void AddZone(float x0, float y0, float x1, float y1, Hit hit, int index = 0, bool askFirst = false)
        {
            g_zones.push_back({ x0, y0, x1, y1, hit, index, askFirst });
        }

        // The game's own hints at the bottom of the options screen the full screens are drawn over
        // (x 232-375 and 873-1040 at 720p; Portuguese VOLTAR ends at ~410, SELECIONAR starts at ~786).
        void AddFooterZones()
        {
            AddZone(222.0f, 610.0f, g_language == settings::UiLanguage::Portuguese ? 418.0f : 384.0f, 676.0f, Hit::Back);
            AddZone(g_language == settings::UiLanguage::Portuguese ? 778.0f : 864.0f, 610.0f, 1048.0f, 676.0f, Hit::Accept);
        }

        // Text at most `maxWidth` wide: a little smaller, then cut with "..." (art::FitText).
        float Draw(const View& v, FontId font, const std::string& text, float x, float y, float cell, const TextStyle& style,
                   float align = 0.0f, float maxWidth = 1e9f)
        {
            float fitted = cell;
            std::u32string u = art::FitText(font, art::Utf32(text), fitted, std::max(maxWidth, 1.0f));
            y += (cell - fitted) * 0.5f;
            float width = art::TextWidth(font, u, fitted);
            float left = x - width * align;
            art::DrawGameText(g_canvas, font, u, v.X(left), v.Y(y), fitted * v.s, style);
            return left + width;
        }

        // Words of `text` in lines no wider than `width`.
        std::vector<std::string> Wrap(const std::string& text, FontId font, float cell, float width)
        {
            std::vector<std::string> lines;
            std::string line;
            size_t at = 0;
            while (at < text.size())
            {
                size_t end = text.find(' ', at);
                std::string word = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
                at = end == std::string::npos ? text.size() : end + 1;
                std::string tried = line.empty() ? word : line + " " + word;
                if (!line.empty() && Width(font, tried, cell) > width)
                {
                    lines.push_back(line);
                    line = word;
                }
                else
                    line = tried;
            }
            if (!line.empty())
                lines.push_back(line);
            return lines;
        }

        // MSG_Background mirrored into the four corners (as the settings' dialogs).
        void DrawFrame(const View& v, float x0, float y0, float x1, float y1)
        {
            art::DrawMessageFrame(g_canvas, v.IX(x0), v.IY(y0), v.IX(x1), v.IY(y1), FRAME, { 0, 0, 0, 170 });
        }

        // A message frame sized by what it holds, and the room for a line in it: clear of the border
        // and of its curls, which grow with the frame's height and reach far in over most of it
        // (art::FrameSideInset). Every framed screen lays its lines out with Top / Left / Right.
        constexpr float BOX_GAP = 10.0f;
        struct Box
        {
            float x0, y0, x1, y1;
            float Top() const { return y0 + art::FrameTopInset(y0, y1) + BOX_GAP; }
            float Inset(float y, float h) const { return art::FrameSideInset(x0, y0, x1, y1, y, y + h) + BOX_GAP; }
            float Left(float y, float h) const { return x0 + Inset(y, h); }
            float Right(float y, float h) const { return x1 - Inset(y, h); }
            float Room(float y, float h) const { return Right(y, h) - Left(y, h); }
        };

        // The box for contentW x contentH: `align` 0.5 centres it on x, 1 puts its right side there;
        // its top at `top`, or centred on the screen when top < 0.
        Box FitBox(float contentW, float contentH, float x, float align, float top)
        {
            float w, h;
            art::FrameOuterSize(contentW, contentH, BOX_GAP, w, h);
            w = std::min(w, VIRTUAL_W - 16.0f), h = std::min(h, VIRTUAL_H - 8.0f);
            Box box;
            box.x0 = std::round(std::clamp(x - w * align, 8.0f, VIRTUAL_W - 8.0f - w)), box.x1 = box.x0 + w;
            box.y0 = std::round(top >= 0.0f ? top : std::max(4.0f, (VIRTUAL_H - h) * 0.5f)), box.y1 = box.y0 + h;
            return box;
        }

        void DrawBox(const View& v, const Box& box) { DrawFrame(v, box.x0, box.y0, box.x1, box.y1); }

        // The last line of a box: B BACK at the left (a zone for the mouse), `right` at the right.
        void DrawBoxFooter(const View& v, const Box& box, float y, const std::string& back, const std::string& right, const TextStyle& backStyle,
                           const TextStyle& rightStyle)
        {
            float left = box.Left(y, HELP_CELL), end = box.Right(y, HELP_CELL);
            float backEnd = Draw(v, FontId::Small, back, left, y, HELP_CELL, backStyle, 0.0f, end - left);
            AddZone(left - 10.0f, y - 8.0f, backEnd + 10.0f, y + HELP_CELL + 8.0f, Hit::Back);
            if (!right.empty())
                Draw(v, FontId::Small, right, end, y, HELP_CELL, rightStyle, 1.0f, end - backEnd - 30.0f);
        }

        // The width of a box's last line (DrawBoxFooter).
        float FooterWidth(const std::string& back, const std::string& right)
        {
            return Width(FontId::Small, back, HELP_CELL) + (right.empty() ? 0.0f : 30.0f + Width(FontId::Small, right, HELP_CELL));
        }

        std::string Upper(std::string text)
        {
            for (char& c : text)
                c = char(toupper(uint8_t(c)));
            return text;
        }

        // MULTIPLAYER's rows: the player's name (A: the name screen), HOST GAME, FIND GAME, the colour.
        enum RootRow { ROOT_NAME, ROOT_HOST, ROOT_FIND, ROOT_COLOUR };

        // ---- the player's colour (mp_colors.h) ----------------------------------------------------

        // The Root screen's last row: COLOR  < BLUE >, left / right (or A) change it.
        constexpr int ROOT_COLOUR_ROW = ROOT_COLOUR;

        std::string ColourRowText()
        {
            const colors::Colour& c = colors::Get(colors::Mine());
            return std::string(T({ "COLOR", "COR", "COULEUR", "FARBE", "COLOR", "COLORE", "KLEUR" })) + ":  \xC2\xBA " + T(c.name) + " \xC2\xBB";
        }

        // A sample of the colour's fur: a square at (x, y) in virtual units, with a dark edge.
        void DrawSwatch(const View& v, float x, float y, float size, uint32_t colour)
        {
            uint8_t rgb[3];
            colors::Swatch(colour, rgb);
            g_canvas.Fill(v.IX(x), v.IY(y), v.IX(x + size), v.IY(y + size), { 30, 14, 0, 255 });
            g_canvas.Fill(v.IX(x + 2.0f), v.IY(y + 2.0f), v.IX(x + size - 2.0f), v.IY(y + size - 2.0f), { rgb[0], rgb[1], rgb[2], 255 });
        }

        // Left / right (A: right) on the player's colour; true if pressed.
        bool StepColour(uint16_t pressed, bool acceptToo)
        {
            int change = (pressed & XINPUT_GAMEPAD_DPAD_LEFT) ? -1
                         : (pressed & XINPUT_GAMEPAD_DPAD_RIGHT) || (acceptToo && (pressed & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START))) ? 1 : 0;
            if (change)
                colors::Step(change);
            return change != 0;
        }

        std::vector<std::string> Rows()
        {
            switch (g_screen)
            {
            case Screen::Root:
                return { std::string(T({ "NAME", "NOME", "NOM", "NAME", "NOMBRE", "NOME", "NAAM" })) + ":  " + lobby::LocalName(),
                         T({ "HOST GAME", "CRIAR PARTIDA", "CRÉER UNE PARTIE", "SPIEL HOSTEN", "CREAR PARTIDA", "CREA PARTITA", "SPEL HOSTEN" }),
                         T({ "FIND GAME", "ENCONTRAR PARTIDA", "TROUVER UNE PARTIE", "SPIEL SUCHEN", "BUSCAR PARTIDA", "CERCA PARTITA", "SPEL ZOEKEN" }), ColourRowText() };
            case Screen::HostMode: return { T({ "NEW GAME", "NOVO JOGO", "NOUVELLE PARTIE", "NEUES SPIEL", "NUEVA PARTIDA", "NUOVA PARTITA", "NIEUW SPEL" }),
                                            T({ "LOAD GAME", "CARREGAR JOGO", "CHARGER UNE PARTIE", "SPIEL LADEN", "CARGAR PARTIDA", "CARICA PARTITA", "SPEL LADEN" }) };
            case Screen::FindMode: return { T({ "SERVER LIST", "LISTA DE PARTIDAS", "LISTE DES PARTIES", "SERVERLISTE", "LISTA DE PARTIDAS", "LISTA DELLE PARTITE", "SERVERLIJST" }),
                                            T({ "ENTER CODE", "DIGITAR CÓDIGO", "ENTRER UN CODE", "CODE EINGEBEN", "INTRODUCIR CÓDIGO", "INSERISCI CODICE", "CODE INVOEREN" }) };
            default: return {};
            }
        }

        std::string Title()
        {
            switch (g_screen)
            {
            case Screen::HostMode: return T({ "HOST GAME", "CRIAR PARTIDA", "CRÉER UNE PARTIE", "SPIEL HOSTEN", "CREAR PARTIDA", "CREA PARTITA", "SPEL HOSTEN" });
            case Screen::FindMode: return T({ "FIND GAME", "ENCONTRAR PARTIDA", "TROUVER UNE PARTIE", "SPIEL SUCHEN", "BUSCAR PARTIDA", "CERCA PARTITA", "SPEL ZOEKEN" });
            case Screen::Servers: return T({ "SERVER LIST", "LISTA DE PARTIDAS", "LISTE DES PARTIES", "SERVERLISTE", "LISTA DE PARTIDAS", "LISTA DELLE PARTITE", "SERVERLIJST" });
            case Screen::Code: return settings::Tr(TXT_JOIN_TITLE);
            case Screen::Password:
            case Screen::HostPassword: return T({ "PASSWORD", "SENHA", "MOT DE PASSE", "PASSWORT", "CONTRASEÑA", "PASSWORD", "WACHTWOORD" });
            case Screen::Name: return T({ "YOUR NAME", "SEU NOME", "VOTRE NOM", "DEIN NAME", "TU NOMBRE", "IL TUO NOME", "JE NAAM" });
            case Screen::Waiting:
            case Screen::Lobby: return "LOBBY";
            default: return T({ "MULTIPLAYER", "MULTIPLAYER", "MULTIJOUEUR", "MEHRSPIELER", "MULTIJUGADOR", "MULTIGIOCATORE", "MULTIPLAYER" });
            }
        }

        // The password or the name being typed: as is, '_' where letters are missing, the one under the cursor in the
        // selected colour.
        void DrawField(const View& v, const Palette& pal, float y)
        {
            size_t length = std::min(std::max(g_field.size() + 1, size_t(6)), PASSWORD_LENGTH);
            float cell = 46.0f, pitch = 36.0f;
            float total = length * pitch, x = VIRTUAL_W * 0.5f - total * 0.5f;
            for (size_t i = 0; i < length; i++)
            {
                std::string c = i < g_field.size() ? std::string(1, g_field[i]) : "_";
                Draw(v, FontId::Large, c, x + pitch * 0.5f, y, cell, i == g_cursor ? pal.selected : i < g_field.size() ? pal.normal : pal.info, 0.5f);
                x += pitch;
            }
        }
        constexpr float FIELD_CELL = 46.0f;

        // The join field (Code): a code or an IP, shown in up to two lines (shrunk past that), its cursor at the end.
        void DrawJoinField(const View& v, const Palette& pal, float y)
        {
            std::vector<std::string> lines = Wrap(g_field + "_", FontId::Large, JOIN_CELL, 980.0f);
            for (size_t i = 0; i < lines.size() && i < 2; i++)
            {
                bool last = i + 1 == lines.size() || i == 1;
                Draw(v, FontId::Large, lines[i], VIRTUAL_W * 0.5f, y, JOIN_CELL, last ? pal.selected : pal.normal, 0.5f, 980.0f);
                y += JOIN_CELL + 4.0f;
            }
        }

        // Punctuation keys (DOT, COLON) are on the join field's keyboard only; every keyboard call takes the same flag.
        bool Punctuation() { return g_screen == Screen::Code; }

        // The field's length (the screen typing it).
        size_t FieldMaximum()
        {
            return g_screen == Screen::Code ? JOIN_LENGTH : g_screen == Screen::Name ? NAME_LENGTH : PASSWORD_LENGTH;
        }

        // A character as the field takes it (0 if it takes none). The join field: upper case letters, digits, '.' and ':',
        // and O / I / L as 0 / 1 (codes have none of them). The others: letters and digits.
        char FieldChar(char32_t c)
        {
            if (c >= 128)
                return 0;
            char ch = char(toupper(int(c)));
            if (g_screen == Screen::Code)
            {
                ch = ch == 'O' ? '0' : ch == 'I' || ch == 'L' ? '1' : ch;
                return isalnum(uint8_t(ch)) || ch == '.' || ch == ':' ? ch : 0;
            }
            return ch && strchr(PASSWORD_LETTERS, ch) ? ch : 0;
        }

        // The keys (NEW GAME's name entry keyboard) from `top`; a key that does nothing now is dimmed.
        void DrawKeys(const View& v, float top)
        {
            bool full = g_field.size() >= FieldMaximum(), empty = g_field.empty(), punctuation = Punctuation();
            keyboard::Draw(g_canvas, v.s, v.ox, v.oy, top, g_key, g_language,
                           [&](char32_t c) {
                               return c == keyboard::ERASE || c == keyboard::DONE ? !empty : !full && FieldChar(c) != 0;
                           },
                           [&](int key, float x0, float y0, float x1, float y1) {
                               char32_t c = keyboard::Keys(punctuation)[size_t(key)].c;
                               AddZone(x0, y0, x1, y1, c == keyboard::ERASE ? Hit::Erase : c == keyboard::DONE ? Hit::Confirm : Hit::Key, int(c));
                           },
                           punctuation);
        }

        // X ERASE / DONE Y as the name entry's, over the options screen's own B BACK / SELECT A. The join field has
        // PASTE (LB) in the middle.
        void DrawTypingHints(const View& v, const Palette& pal, bool paste = false)
        {
            constexpr float Y = KEYS_Y, CELL = KEYS_CELL, LEFT = KEYS_LEFT, RIGHT = KEYS_RIGHT;
            std::string erase = std::string("\xC2\xB3 ") + T({ "ERASE", "APAGAR", "EFFACER", "LÖSCHEN", "BORRAR", "CANCELLA", "WISSEN" }), done = std::string(T({ "DONE", "PRONTO", "TERMINÉ", "FERTIG", "LISTO", "FATTO", "KLAAR" })) + " \xC2\xB4";
            float end = Draw(v, FontId::Large, erase, LEFT, Y, CELL, pal.normal);
            AddZone(LEFT - 10.0f, Y - 6.0f, end + 10.0f, Y + CELL + 6.0f, Hit::Erase);
            float start = RIGHT - Width(FontId::Large, done, CELL);
            Draw(v, FontId::Large, done, RIGHT, Y, CELL, pal.normal, 1.0f);
            AddZone(start - 10.0f, Y - 6.0f, RIGHT + 10.0f, Y + CELL + 6.0f, Hit::Confirm);
            if (paste)
            {
                std::string text = std::string("\xC2\xBE ") + settings::Tr(TXT_PASTE);  // ICON_LB
                float half = Width(FontId::Large, text, CELL) * 0.5f, cx = VIRTUAL_W * 0.5f;
                Draw(v, FontId::Large, text, cx, Y, CELL, pal.normal, 0.5f);
                AddZone(cx - half - 16.0f, Y - 6.0f, cx + half + 16.0f, Y + CELL + 6.0f, Hit::Paste);
            }
        }

        void DrawHelp(const View& v, const Palette& pal, const std::vector<std::string>& lines, float y = HELP_Y)
        {
            for (const std::string& line : lines)
            {
                Draw(v, FontId::Small, line, VIRTUAL_W * 0.5f, y, HELP_CELL, pal.help, 0.5f, 980.0f);
                y += HELP_CELL + 8.0f;
            }
        }

        // The players: "N  name" at the left, HOST or (YOU) the ping at the right. In a box (the host's
        // lobby) each line keeps inside it; on the cloth (a client's wait) between x 400 and 880.
        std::string RosterName(const lobby::Player& p) { return std::to_string(p.slot + 1) + "  " + p.name; }

        std::string RosterRight(const lobby::Player& p)
        {
            std::string right = p.slot == 0 ? std::string("HOST") : std::to_string(p.pingMs) + " ms";
            if (p.me && p.slot != 0)
                right = std::string(T({ "YOU", "VOCÊ", "VOUS", "DU", "TÚ", "TU", "JIJ" })) + "  " + right;
            return right;
        }

        constexpr float ROSTER_GAP = 24.0f;

        void DrawRoster(const View& v, const Palette& pal, float y, bool host, const Box* box = nullptr, float cell = LIST_CELL,
                        float pitch = LIST_PITCH)
        {
            std::vector<lobby::Player> players = lobby::Players();
            for (size_t i = 0; i < players.size(); i++)
            {
                const lobby::Player& p = players[i];
                bool selected = host && g_lobbyModal && g_row == int(i) && p.slot != 0;
                const TextStyle& style = selected || (p.me && !host) ? pal.selected : pal.normal;
                float left = box ? box->Left(y, cell) : 400.0f, right = box ? box->Right(y, cell) : 880.0f;
                std::string side = RosterRight(p);
                float swatch = cell - 4.0f, nameX = left + swatch + 8.0f;
                float sideW = std::min(Width(FontId::Small, side, cell), (right - nameX) * 0.5f);
                if (p.colour < colors::Count())
                    DrawSwatch(v, left, y + 2.0f, swatch, p.colour);
                Draw(v, FontId::Small, RosterName(p), nameX, y, cell, style, 0.0f, right - nameX - sideW - ROSTER_GAP);
                Draw(v, FontId::Small, side, right, y, cell, style, 1.0f, sideW);
                if (host && p.slot != 0)
                    AddZone(left - 20.0f, y - 6.0f, right + 20.0f, y + cell + 6.0f, Hit::Kick, int(i), true);
                else if (p.me)  // the player's own row: left / right half change its colour
                {
                    float mid = (left + right) * 0.5f;
                    AddZone(left - 20.0f, y - 6.0f, mid, y + cell + 6.0f, Hit::RowLeft, int(i));
                    AddZone(mid, y - 6.0f, right + 20.0f, y + cell + 6.0f, Hit::RowRight, int(i));
                }
                y += pitch;
            }
        }

        // Lobby (host, at the HUB, in place of the game's HUB menu): its rows after the players. CONTINUE STORY and
        // LEVEL (the save's unlocked levels, 1-20) start the level for everybody.
        enum LobbyRow { ROW_STORY, ROW_LEVEL, ROW_LOOK, ROW_PASSWORD, ROW_MAX_PLAYERS, ROW_KNOCK_OUT, ROW_CLOSE, LOBBY_ROWS };

        int LobbyPlayerRows() { return int(lobby::Players().size()); }

        // The save's unlocked story levels (indices, in order).
        std::vector<int> UnlockedLevels()
        {
            std::vector<int> levels;
            for (uint32_t i = 0; i < STORY_LEVELS; i++)
                if (int32_t level = int32_t(LoadBE32(UNLOCKED_LEVELS + 4 * i)); level >= 0 && level < int32_t(STORY_LEVELS) &&
                                                                                std::find(levels.begin(), levels.end(), level) == levels.end())
                    levels.push_back(level);
            std::sort(levels.begin(), levels.end());
            return levels;
        }

        // The story's levels in the game's order (index 0-19; settings/direct_boot.cpp lists them from the game): their
        // HUB titles are the frontend keys Episode_<level>_Name ("A NEW HOP", "UMA NOVA PULÂNCIA").
        constexpr const char* STORY_LEVEL_NAMES[STORY_LEVELS] = { "L1_E1", "L1_E2", "L1_E3", "L1_E4", "L2_E1", "L2_E2", "L2_E4",
                                                                  "L3_E1", "L3_E1A", "L3_E1B", "L3_E2", "L3_E3", "L3_E4", "L4_E1",
                                                                  "L4_E2", "L4_E3", "L4_E4", "L5_E1", "L5_E2", "L5_E3" };

        std::string LevelName(int index)
        {
            uint32_t count = LoadBE32(MANAGERS + LEVEL_COUNT);
            uint32_t level = index >= 0 && uint32_t(index) < count && count <= 64 ? LoadBE32(MANAGERS + LEVELS + 4 * uint32_t(index)) : 0;
            uint32_t name = level >= 0x40000000 ? LoadBE32(level + LEVEL_NAME) : 0;
            return name >= 0x40000000 ? std::string(reinterpret_cast<const char*>(g_memory.Translate(name))) : std::string();
        }

        // "EP1 - A NEW HOP": the episode's number and its title as the HUB shows it (the level's name without one).
        std::string EpisodeName(int index)
        {
            std::string title = index >= 0 && index < int(STORY_LEVELS)
                                    ? settings::FrontendText(std::string("Episode_") + STORY_LEVEL_NAMES[index] + "_Name") : std::string();
            if (title.empty())
                title = LevelName(index);
            return "EP" + std::to_string(index + 1) + (title.empty() ? "" : " - " + title);
        }

        // The LEVEL row's level: the one picked if still unlocked, else the last unlocked (-1: none yet).
        int PickedLevel()
        {
            std::vector<int> levels = UnlockedLevels();
            if (levels.empty())
                return -1;
            if (std::find(levels.begin(), levels.end(), g_levelPick) == levels.end())
                g_levelPick = levels.back();
            return g_levelPick;
        }

        // The copy and show texts (the copied / failed note replaces COPY CODE for a moment).
        std::string CopyLabel()
        {
            if (!g_copyNote.empty() && plat::TickCountMs() < g_copyNoteUntil)
                return g_copyNote;
            return settings::Tr(TXT_COPY);
        }
        std::string ShowLabel() { return settings::Tr(g_showCode ? TXT_HIDE_CODE : TXT_SHOW_CODE); }

        std::string LobbyRowText(int row)
        {
            lobby::Options o = lobby::GetOptions();
            switch (row)
            {
            case ROW_STORY: return T({ "CONTINUE STORY", "CONTINUAR HISTÓRIA", "CONTINUER L'HISTOIRE", "STORY FORTSETZEN", "CONTINUAR HISTORIA", "CONTINUA LA STORIA", "VERDER MET HET VERHAAL" });
            case ROW_LEVEL:
            {
                int level = PickedLevel();
                if (level < 0)
                    return T({ "LEVEL:  NONE DONE YET", "FASE:  NENHUMA FEITA AINDA", "NIVEAU:  AUCUN TERMINÉ", "LEVEL:  NOCH KEINER", "NIVEL:  NINGUNO TERMINADO", "LIVELLO:  NESSUNO ANCORA", "LEVEL:  NOG GEEN GEHAALD" });
                return std::string(T({ "LEVEL", "FASE", "NIVEAU", "LEVEL", "NIVEL", "LIVELLO", "LEVEL" })) + ":  \xC2\xBA " + EpisodeName(level) + " \xC2\xBB";
            }
            case ROW_LOOK: return T({ "SKIN AND COLOR", "SKIN E COR", "SKIN ET COULEUR", "SKIN UND FARBE", "SKIN Y COLOR", "SKIN E COLORE", "SKIN EN KLEUR" });
            case ROW_PASSWORD:
                return std::string(T({ "PASSWORD", "SENHA", "MOT DE PASSE", "PASSWORT", "CONTRASEÑA", "PASSWORD", "WACHTWOORD" })) + ":  " + (lobby::Password().empty() ? T({ "NONE", "NENHUMA", "AUCUN", "KEINS", "NINGUNA", "NESSUNA", "GEEN" }) : lobby::Password());
            // \xC2\xBA / \xC2\xBB: the game's < > icons.
            case ROW_MAX_PLAYERS:
                // Past the game's 4: experimental (mp_players.cpp, players 5-8).
                return std::string(T({ "MAX PLAYERS", "MÁXIMO DE JOGADORES", "JOUEURS MAX", "MAX. SPIELER", "MÁXIMO DE JUGADORES", "GIOCATORI MAX", "MAX. SPELERS" })) + ":  \xC2\xBA " + std::to_string(o.maxPlayers) + " \xC2\xBB" +
                       (o.maxPlayers > lobby::STABLE_PLAYERS ? std::string("  ") + T({ "EXPERIMENTAL", "EXPERIMENTAL", "EXPÉRIMENTAL", "EXPERIMENTELL", "EXPERIMENTAL", "SPERIMENTALE", "EXPERIMENTEEL" }) : std::string());
            case ROW_KNOCK_OUT:
                return std::string(T({ "KNOCK-OUT TIME", "TEMPO NOCAUTEADO", "TEMPS K.-O.", "K.-O.-ZEIT", "TIEMPO DE K.O.", "TEMPO K.O.", "K.O.-TIJD" })) + ":  \xC2\xBA " + std::to_string(o.knockOutSeconds) + " s \xC2\xBB";
            default: return T({ "CLOSE SESSION", "ENCERRAR SESSÃO", "FERMER LA SESSION", "SITZUNG BEENDEN", "CERRAR SESIÓN", "CHIUDI SESSIONE", "SESSIE SLUITEN" });
            }
        }

        // A message (an error) in a box; A or a click anywhere goes on.
        void DrawMessage(const View& v)
        {
            constexpr float LINE = SUB_CELL + 8.0f;
            std::vector<std::string> lines = Wrap(g_message, FontId::Small, SUB_CELL, 680.0f);
            std::string ok = "\xC2\xB1 OK";
            float contentW = Width(FontId::Small, ok, SUB_CELL);
            for (const std::string& line : lines)
                contentW = std::max(contentW, Width(FontId::Small, line, SUB_CELL));
            Box box = FitBox(contentW, lines.size() * LINE + 14.0f + SUB_CELL, VIRTUAL_W * 0.5f, 0.5f, -1.0f);
            DrawBox(v, box);
            float y = box.Top();
            for (const std::string& line : lines)
            {
                Draw(v, FontId::Small, line, VIRTUAL_W * 0.5f, y, SUB_CELL, DIMMED.warning, 0.5f, box.Room(y, SUB_CELL));
                y += LINE;
            }
            Draw(v, FontId::Small, ok, VIRTUAL_W * 0.5f, y + 14.0f, SUB_CELL, DIMMED.selected, 0.5f);
        }

        // A field typed on the cloth (the code, a password, the name): what it is, the field, the keys and the
        // hints, as NEW GAME's name entry.
        void DrawTyping(const View& v, const Palette& pal, const std::string& about)
        {
            Draw(v, FontId::Small, about, VIRTUAL_W * 0.5f, SUB_Y + 4.0f, SUB_CELL, pal.help, 0.5f, 980.0f);
            DrawField(v, pal, ROWS_Y - 40.0f);
            DrawKeys(v, ROWS_Y + 26.0f);
            DrawTypingHints(v, pal);
        }

        // The join field: its text in two lines at most, the keys under them (two lines take the keys lower).
        void DrawJoin(const View& v, const Palette& pal)
        {
            Draw(v, FontId::Small, settings::Tr(TXT_JOIN_ABOUT), VIRTUAL_W * 0.5f, SUB_Y + 4.0f, SUB_CELL, pal.help, 0.5f, 980.0f);
            DrawJoinField(v, pal, ROWS_Y - 50.0f);
            DrawKeys(v, ROWS_Y + 56.0f);
            DrawTypingHints(v, pal, true);
        }

        // The host's code: the line of the code (or CODE HIDDEN). `y` is the line's top; the code line is drawn at `y`, centred.
        // The keys (DrawCodeKeys) are drawn by the screens.
        void DrawCodeLine(const View& v, const Palette& pal, float y, float cell)
        {
            std::string line = g_showCode ? settings::Tr(TXT_CODE_LABEL) + lobby::InviteCode() : settings::Tr(TXT_CODE_HIDDEN);
            Draw(v, FontId::Small, line, VIRTUAL_W * 0.5f, y, cell, pal.help, 0.5f, 980.0f);  // help: the light colour
        }

        // The code keys (no rows), as the game's extra keys: SELECT (ICON_BACK) SHOW / HIDE CODE on the left, COPY CODE
        // RB (ICON_RB) on the right (the copied note replaces COPY CODE for a moment). A click on a label works too.
        void DrawCodeKeys(const View& v, const Palette& pal)
        {
            std::string show = std::string("\xC2\xB5 ") + ShowLabel();  // ICON_BACK
            std::string copy = CopyLabel() + " \xC2\xB8";               // ICON_RB
            float end = Draw(v, FontId::Large, show, KEYS_LEFT, CODE_KEYS_Y, CODE_KEYS_CELL, pal.normal, 0.0f, 360.0f);
            AddZone(KEYS_LEFT - 10.0f, CODE_KEYS_Y - 6.0f, end + 10.0f, CODE_KEYS_Y + CODE_KEYS_CELL + 6.0f, Hit::Reveal);
            float start = KEYS_RIGHT - std::min(Width(FontId::Large, copy, CODE_KEYS_CELL), 360.0f);
            Draw(v, FontId::Large, copy, KEYS_RIGHT, CODE_KEYS_Y, CODE_KEYS_CELL, pal.normal, 1.0f, 360.0f);
            AddZone(start - 10.0f, CODE_KEYS_Y - 6.0f, KEYS_RIGHT + 10.0f, CODE_KEYS_Y + CODE_KEYS_CELL + 6.0f, Hit::Copy);
        }

        void RasterizeFull(const View& v, int width, int height)
        {
            const Palette& pal = *g_palette;
            if (g_palette == &DIMMED)
                g_canvas.FillGradient(0, 0, width, height, DIM_TOP, DIM_BOTTOM);
            Draw(v, FontId::Large, Title(), VIRTUAL_W * 0.5f, TITLE_Y, TITLE_CELL, pal.title, 0.5f, 980.0f);
            if (g_screen != Screen::Message)
                AddFooterZones();
            std::vector<std::string> rows = Rows();
            if (!rows.empty())
            {
                for (size_t i = 0; i < rows.size(); i++)
                {
                    float y = ROWS_Y + 40.0f + i * ROW_PITCH;
                    float right = Draw(v, FontId::Large, rows[i], VIRTUAL_W * 0.5f, y, ROW_CELL, int(i) == g_row ? pal.selected : pal.normal, 0.5f, 900.0f);
                    float left = VIRTUAL_W - right;
                    if (g_screen == Screen::Root && int(i) == ROOT_COLOUR_ROW)
                    {
                        DrawSwatch(v, right + 16.0f, y + 2.0f, ROW_CELL - 4.0f, colors::Mine());
                        AddZone(left - 20.0f, y - 6.0f, VIRTUAL_W * 0.5f, y + ROW_CELL + 6.0f, Hit::RowLeft, int(i));
                        AddZone(VIRTUAL_W * 0.5f, y - 6.0f, right + 60.0f, y + ROW_CELL + 6.0f, Hit::RowRight, int(i));
                    }
                    else
                        AddZone(left - 20.0f, y - 6.0f, right + 20.0f, y + ROW_CELL + 6.0f, Hit::Row, int(i));
                }
                std::string help = g_screen == Screen::Root
                                       ? g_row == ROOT_NAME ? T({ "Your name in the games online: A to change it.", "O seu nome nas partidas online: A para mudar.", "Votre nom dans les parties en ligne: A pour le changer.", "Dein Name in den Online-Spielen: A zum Ändern.", "Tu nombre en las partidas online: A para cambiarlo.", "Il tuo nome nelle partite online: A per cambiarlo.", "Je naam in de online spellen: A om het te wijzigen." })
                                         : g_row == ROOT_COLOUR ? T({ "Your Crash's color: left / right to change it.", "A cor do seu Crash: esquerda / direita para mudar.", "La couleur de votre Crash: gauche / droite pour la changer.", "Die Farbe deines Crash: links / rechts zum Ändern.", "El color de tu Crash: izquierda / derecha para cambiarlo.", "Il colore del tuo Crash: sinistra / destra per cambiarlo.", "De kleur van je Crash: links / rechts om hem te wijzigen." })
                                                            : T({ "Up to 8 players (5-8 experimental): one hosts, the others find the game in the list (same network) or by its code.", "Até 8 jogadores (5-8 experimental): um cria a partida, os outros a encontram na lista (mesma rede) ou pelo código.", "Jusqu'à 8 joueurs (5 à 8 expérimental): un crée la partie, les autres la trouvent dans la liste (même réseau) ou avec son code.", "Bis zu 8 Spieler (5-8 experimentell): einer hostet, die anderen finden das Spiel in der Liste (gleiches Netzwerk) oder über den Code.", "Hasta 8 jugadores (5-8 experimental): uno crea la partida, los demás la encuentran en la lista (misma red) o con su código.", "Fino a 8 giocatori (5-8 sperimentale): uno crea la partita, gli altri la trovano nell'elenco (stessa rete) o con il suo codice.", "Tot 8 spelers (5-8 experimenteel): één host het spel, de anderen vinden het in de lijst (zelfde netwerk) of met de code." })
                                   : g_screen == Screen::HostMode
                                       ? T({ "Start or load your game: the players wait for you at the HUB.", "Comece ou carregue o seu jogo: os jogadores esperam você no HUB.", "Commencez ou chargez votre partie: les joueurs vous attendent au HUB.", "Starte oder lade dein Spiel: die Spieler warten im HUB auf dich.", "Empieza o carga tu partida: los jugadores te esperan en el HUB.", "Inizia o carica la tua partita: i giocatori ti aspettano all'HUB.", "Start of laad je spel: de spelers wachten op je in de HUB." })
                                       : T({ "The list shows the games on this network; a code also works over the internet.", "A lista mostra as partidas desta rede; o código serve também pela internet.", "La liste montre les parties de ce réseau; un code marche aussi sur internet.", "Die Liste zeigt die Spiele in diesem Netzwerk; ein Code funktioniert auch über das Internet.", "La lista muestra las partidas de esta red; un código también funciona por internet.", "L'elenco mostra le partite di questa rete; un codice funziona anche via internet.", "De lijst toont de spellen op dit netwerk; een code werkt ook via internet." });
                DrawHelp(v, pal, { help });
                if (g_screen == Screen::HostMode)
                    DrawHelp(v, pal, { std::string(T({ "Name: ", "Nome: ", "Nom: ", "Name: ", "Nombre: ", "Nome: ", "Naam: " })) + lobby::LocalName() }, HELP_Y + 40.0f);
                return;
            }
            switch (g_screen)
            {
            case Screen::Servers:
            {
                std::vector<lobby::Server> servers = lobby::Servers();
                if (servers.empty())
                    Draw(v, FontId::Small, T({ "Looking for games on this network...", "Procurando partidas nesta rede...", "Recherche de parties sur ce réseau...", "Suche nach Spielen in diesem Netzwerk...", "Buscando partidas en esta red...", "Ricerca di partite su questa rete...", "Zoeken naar spellen op dit netwerk..." }), VIRTUAL_W * 0.5f,
                         ROWS_Y + 40.0f, LIST_CELL, pal.info, 0.5f, 980.0f);
                g_row = std::min(g_row, std::max(0, int(servers.size()) - 1));
                float y = ROWS_Y;
                for (size_t i = 0; i < servers.size() && i < 7; i++)
                {
                    const lobby::Server& s = servers[i];
                    const TextStyle& style = int(i) == g_row ? pal.selected : pal.normal;
                    std::string state = std::to_string(s.players) + "/" + std::to_string(s.maxPlayers);
                    if (s.locked)
                        state += std::string("  ") + T({ "PASSWORD", "SENHA", "MOT DE PASSE", "PASSWORT", "CONTRASEÑA", "PASSWORD", "WACHTWOORD" });
                    if (s.inGame)
                        state += std::string("  ") + T({ "IN A LEVEL", "EM FASE", "EN NIVEAU", "IN EINEM LEVEL", "EN UN NIVEL", "IN UN LIVELLO", "IN EEN LEVEL" });
                    float stateW = Width(FontId::Small, state, LIST_CELL);
                    Draw(v, FontId::Small, s.name, 300.0f, y, LIST_CELL, style, 0.0f, std::min(360.0f, 980.0f - stateW - 30.0f - 300.0f));
                    Draw(v, FontId::Small, state, 980.0f, y, LIST_CELL, style, 1.0f, 400.0f);
                    AddZone(280.0f, y - 6.0f, 1000.0f, y + LIST_CELL + 6.0f, Hit::Row, int(i));
                    y += LIST_PITCH;
                }
                DrawHelp(v, pal, { T({ "A: join    B: back", "A: entrar    B: voltar", "A: entrer    B: retour", "A: beitreten    B: zurück", "A: entrar    B: volver", "A: entra    B: indietro", "A: deelnemen    B: terug" }) });
                break;
            }
            case Screen::Code:
                DrawJoin(v, pal);
                break;
            case Screen::Password:
                DrawTyping(v, pal, T({ "This game has a password", "Esta partida tem senha", "Cette partie a un mot de passe", "Dieses Spiel hat ein Passwort", "Esta partida tiene contraseña", "Questa partita ha una password", "Dit spel heeft een wachtwoord" }));
                break;
            case Screen::Name:
                DrawTyping(v, pal, T({ "Your name in the games online (A-Z, 0-9, up to 12)", "O seu nome nas partidas online (A-Z, 0-9, até 12)", "Votre nom dans les parties en ligne (A-Z, 0-9, 12 au maximum)", "Dein Name in den Online-Spielen (A-Z, 0-9, bis zu 12)", "Tu nombre en las partidas online (A-Z, 0-9, hasta 12)", "Il tuo nome nelle partite online (A-Z, 0-9, fino a 12)", "Je naam in de online spellen (A-Z, 0-9, tot 12)" }));
                break;
            case Screen::Waiting:
            {
                lobby::State state = lobby::GetState();
                // With many players the roster's lines get closer, so it stays above the code keys and the help.
                constexpr float ROSTER_SPAN = 296.0f;
                float rosterPitch = std::min(LIST_PITCH, ROSTER_SPAN / float(std::max(size_t(1), lobby::Players().size())));
                float rosterCell = std::min(LIST_CELL, rosterPitch - 6.0f);
                if (state == lobby::State::Joining)
                {
                    Draw(v, FontId::Small, settings::Tr(TXT_CONNECTING), VIRTUAL_W * 0.5f, ROWS_Y, SUB_CELL, pal.help, 0.5f, 980.0f);
                }
                else
                {
                    DrawCodeKeys(v, pal);
                    DrawCodeLine(v, pal, SUB_Y, SUB_CELL);
                    DrawRoster(v, pal, ROWS_Y, false, nullptr, rosterCell, rosterPitch);
                    DrawHelp(v, pal, { lobby::HostInGame() ? T({ "The host is in a level: you join the next one it starts.", "O host está numa fase: você entra na próxima que ele começar.", "L'hôte est dans un niveau: vous rejoignez le prochain qu'il lance.", "Der Host ist in einem Level: du trittst dem nächsten bei, den er startet.", "El host está en un nivel: te unes al siguiente que empiece.", "L'host è in un livello: entri nel prossimo che avvia.", "De host zit in een level: je doet mee met het volgende dat hij start." })
                                                           : T({ "Waiting for the host to start a level...", "Esperando o host começar uma fase...", "En attente que l'hôte lance un niveau...", "Warten, bis der Host ein Level startet...", "Esperando a que el host empiece un nivel...", "In attesa che l'host avvii un livello...", "Wachten tot de host een level start..." }) }, HELP_Y - 16.0f);  // a little up, clear of the code keys
                }
                if (lobby::GetState() == lobby::State::Joined)
                {
                    std::string look = std::string("\xC2\xB4 ") + T({ "SKIN AND COLOR", "SKIN E COR", "SKIN ET COULEUR", "SKIN UND FARBE", "SKIN Y COLOR", "SKIN E COLORE", "SKIN EN KLEUR" });
                    // Under the players (the waiting text is at the help's place).
                    float y = ROWS_Y + float(lobby::Players().size()) * rosterPitch + 16.0f;
                    float right = Draw(v, FontId::Small, look, VIRTUAL_W * 0.5f, y, SUB_CELL, pal.selected, 0.5f, 600.0f);
                    float left = VIRTUAL_W - right;
                    AddZone(left - 20.0f, y - 6.0f, right + 20.0f, y + SUB_CELL + 6.0f, Hit::Look);
                }
                break;
            }
            case Screen::Message:
                AddZone(0.0f, 0.0f, VIRTUAL_W, VIRTUAL_H, Hit::Anywhere);
                DrawMessage(v);
                break;
            default: break;
            }
        }

        // Host, at the HUB: the lobby's password, typed in a box.
        void RasterizeHostPassword(const View& v, const Palette& pal)
        {
            constexpr float TITLE = 38.0f;
            std::string title = T({ "PASSWORD", "SENHA", "MOT DE PASSE", "PASSWORT", "CONTRASEÑA", "PASSWORD", "WACHTWOORD" });
            std::string back = std::string("\xC2\xB2 ") + T({ "BACK", "VOLTAR", "RETOUR", "ZURÜCK", "VOLVER", "INDIETRO", "TERUG" }), note = T({ "Empty = no password", "Vazia = sem senha", "Vide = pas de mot de passe", "Leer = kein Passwort", "Vacía = sin contraseña", "Vuota = nessuna password", "Leeg = geen wachtwoord" });
            float keysH = keyboard::HEIGHT;
            float contentW = std::max({ 10 * keyboard::PITCH_X, Width(FontId::Large, title, TITLE), FooterWidth(back, note) });
            Box box = FitBox(contentW, TITLE + 16.0f + FIELD_CELL + 20.0f + keysH + 16.0f + HELP_CELL, VIRTUAL_W * 0.5f, 0.5f, -1.0f);
            DrawBox(v, box);
            float y = box.Top();
            Draw(v, FontId::Large, title, VIRTUAL_W * 0.5f, y, TITLE, pal.title, 0.5f, box.Room(y, TITLE));
            y += TITLE + 16.0f;
            DrawField(v, pal, y);
            y += FIELD_CELL + 20.0f;
            DrawKeys(v, y);
            y += keysH + 16.0f;
            DrawBoxFooter(v, box, y, back, note, pal.help, pal.info);
        }

        // Host: its lobby in place of the game's HUB menu, over the emptied options screen (the game's animated
        // cloth) as the other MULTIPLAYER screens: the code, the players, CONTINUE STORY / LEVEL and the session's
        // options. With many players the lines get closer so everything fits above the help.
        void RasterizeLobby(const View& v, int width, int height)
        {
            const Palette& pal = CLOTH;
            if (g_screen == Screen::HostPassword)
            {
                RasterizeHostPassword(v, DIMMED);
                return;
            }
            constexpr float NET = 22.0f, TOP = ROWS_Y - 20.0f, BOTTOM = CODE_KEYS_Y - 8.0f;
            std::vector<lobby::Player> list = lobby::Players();
            int players = int(list.size());
            Draw(v, FontId::Large, T({ "MULTIPLAYER", "MULTIPLAYER", "MULTIJOUEUR", "MEHRSPIELER", "MULTIJUGADOR", "MULTIGIOCATORE", "MULTIPLAYER" }), VIRTUAL_W * 0.5f, TITLE_Y, TITLE_CELL, pal.title, 0.5f, 980.0f);
            DrawCodeLine(v, pal, SUB_Y, SUB_CELL);
            Draw(v, FontId::Small, lobby::InternetText(g_language), VIRTUAL_W * 0.5f, SUB_Y + SUB_CELL + 6.0f, NET, pal.help, 0.5f, 980.0f);
            // The players, then the rows (in the larger font, as the other screens' rows).
            float listPitch = std::clamp((BOTTOM - TOP) * 0.4f / std::max(players, 1), 22.0f, LIST_PITCH);
            float listCell = std::min(LIST_CELL, listPitch - 6.0f);
            DrawRoster(v, pal, TOP, true, nullptr, listCell, listPitch);
            float y = TOP + players * listPitch + 10.0f;
            float pitch = std::clamp((BOTTOM - y - (g_row < players && !list[size_t(g_row)].me ? 30.0f : 0.0f)) / float(LOBBY_ROWS), 28.0f, ROW_PITCH), cell = std::min(ROW_CELL, pitch - 8.0f);
            float cx = VIRTUAL_W * 0.5f;
            for (int row = 0; row < LOBBY_ROWS; row++)
            {
                float right = Draw(v, FontId::Large, LobbyRowText(row), cx, y, cell, g_row == players + row ? pal.selected : pal.normal, 0.5f, 900.0f);
                float left = VIRTUAL_W - right;
                if (row == ROW_MAX_PLAYERS || row == ROW_KNOCK_OUT)
                {
                    AddZone(left - 20.0f, y - 6.0f, cx, y + cell + 6.0f, Hit::RowLeft, players + row);
                    AddZone(cx, y - 6.0f, right + 20.0f, y + cell + 6.0f, Hit::RowRight, players + row);
                }
                else if (row == ROW_LEVEL)
                {
                    // The ends change the level, the middle plays it.
                    float third = (right - left) / 3.0f;
                    AddZone(left - 20.0f, y - 6.0f, left + third, y + cell + 6.0f, Hit::RowLeft, players + row);
                    AddZone(left + third, y - 6.0f, right - third, y + cell + 6.0f, Hit::Row, players + row, true);
                    AddZone(right - third, y - 6.0f, right + 20.0f, y + cell + 6.0f, Hit::RowRight, players + row);
                }
                else
                    AddZone(left - 20.0f, y - 6.0f, right + 20.0f, y + cell + 6.0f, Hit::Row, players + row, row == ROW_CLOSE);
                y += pitch;
            }
            // No help lines, as the game's menus; only A on another player needs saying (it kicks).
            if (g_row < players && !list[size_t(g_row)].me)
                DrawHelp(v, pal, { std::string("\xC2\xB4 ") + T({ "KICK", "EXPULSAR", "EXPULSER", "KICKEN", "EXPULSAR", "ESPELLI", "UITSCHOPPEN" }) }, CODE_KEYS_Y - 30.0f);
            DrawCodeKeys(v, pal);
        }

        // A client's menu in a level, over the game (which goes on).
        void RasterizeLevelMenu(const View& v)
        {
            const Palette& pal = DIMMED;
            constexpr float TITLE = 38.0f;
            const char* rows[LEVEL_MENU_ROWS] = { T({ "RESUME", "CONTINUAR", "REPRENDRE", "FORTSETZEN", "CONTINUAR", "RIPRENDI", "DOORGAAN" }), T({ "SETTINGS", "CONFIGURAÇÕES", "OPTIONS", "EINSTELLUNGEN", "OPCIONES", "OPZIONI", "INSTELLINGEN" }), T({ "QUIT TO THE MAIN MENU", "SAIR PARA O MENU PRINCIPAL", "QUITTER POUR LE MENU PRINCIPAL", "ZUM HAUPTMENÜ", "SALIR AL MENÚ PRINCIPAL", "ESCI AL MENU PRINCIPALE", "NAAR HET HOOFDMENU" }) };
            std::string back = std::string("\xC2\xB2 ") + T({ "BACK TO THE GAME", "VOLTAR AO JOGO", "RETOUR AU JEU", "ZURÜCK ZUM SPIEL", "VOLVER AL JUEGO", "TORNA AL GIOCO", "TERUG NAAR HET SPEL" });
            float contentW = std::max(Width(FontId::Large, T({ "MULTIPLAYER", "MULTIPLAYER", "MULTIJOUEUR", "MEHRSPIELER", "MULTIJUGADOR", "MULTIGIOCATORE", "MULTIPLAYER" }), TITLE), FooterWidth(back, ""));
            for (const char* row : rows)
                contentW = std::max(contentW, Width(FontId::Large, row, ROW_CELL));
            contentW = std::min(contentW, 640.0f);
            Box box = FitBox(contentW, TITLE + 20.0f + int(LEVEL_MENU_ROWS) * ROW_PITCH + 8.0f + HELP_CELL, VIRTUAL_W * 0.5f, 0.5f, -1.0f);
            DrawBox(v, box);
            float y = box.Top();
            Draw(v, FontId::Large, T({ "MULTIPLAYER", "MULTIPLAYER", "MULTIJOUEUR", "MEHRSPIELER", "MULTIJUGADOR", "MULTIGIOCATORE", "MULTIPLAYER" }), VIRTUAL_W * 0.5f, y, TITLE, pal.title, 0.5f, box.Room(y, TITLE));
            y += TITLE + 20.0f;
            for (int row = 0; row < LEVEL_MENU_ROWS; row++)
            {
                float right = Draw(v, FontId::Large, rows[row], VIRTUAL_W * 0.5f, y, ROW_CELL, row == g_row ? pal.selected : pal.normal, 0.5f,
                                   box.Room(y, ROW_CELL));
                AddZone(VIRTUAL_W - right - 20.0f, y - 6.0f, right + 20.0f, y + ROW_CELL + 6.0f, Hit::Row, row);
                y += ROW_PITCH;
            }
            DrawBoxFooter(v, box, y + 8.0f, back, "", pal.help, pal.info);
        }

        View MakeView(int width, int height)
        {
            View v;
            v.s = std::min(width / VIRTUAL_W, height / VIRTUAL_H);
            v.ox = (width - VIRTUAL_W * v.s) * 0.5f, v.oy = (height - VIRTUAL_H * v.s) * 0.5f;
            return v;
        }

        // ---- input ---------------------------------------------------------------------------------

        uint16_t Pressed(uint16_t buttons)
        {
            uint64_t now = plat::TickCountMs();
            uint16_t pressed = buttons & ~g_previousButtons;
            constexpr uint16_t DIRECTIONS = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT;
            if (pressed & DIRECTIONS)
            {
                g_heldButton = pressed & DIRECTIONS;
                g_heldSince = g_lastRepeat = now;
            }
            else if (g_heldButton && (buttons & g_heldButton) == g_heldButton)
            {
                if (now - g_heldSince >= REPEAT_DELAY_MS && now - g_lastRepeat >= REPEAT_MS)
                {
                    pressed |= g_heldButton;
                    g_lastRepeat = now;
                }
            }
            else
                g_heldButton = 0;
            g_previousButtons = buttons;
            return pressed;
        }

        // A button pressed for the game for a moment (a tap on the skin screen's arrows: the game's own left / right).
        std::atomic<uint16_t> g_gamePress{ 0 };
        std::atomic<uint64_t> g_gamePressUntil{ 0 };
        constexpr uint64_t GAME_PRESS_MS = 120;

        void PressForGame(uint16_t button)
        {
            g_gamePress = button;
            g_gamePressUntil = plat::TickCountMs() + GAME_PRESS_MS;
        }

        // The mouse / touch since the last call as buttons (and letters in g_tapped). Hover selects a
        // row; a click is taken from the game's menus.
        uint16_t MouseButtons()
        {
            uint32_t moves = input::pc::CursorMoves(), clicks = input::pc::LeftClicks();
            bool moved = moves != g_mouseMoves, clicked = clicks != g_mouseClicks;
            g_mouseMoves = moves, g_mouseClicks = clicks;
            float u, v;
            if ((!moved && !clicked) || !g_drawnW || !g_drawnH || !input::pc::CursorInClient(u, v))
                return 0;
            if (clicked)
                input::pc::TakeMenuClick();
            View view = MakeView(g_drawnW, g_drawnH);
            float x = (u * g_drawnW - view.ox) / view.s, y = (v * g_drawnH - view.oy) / view.s;
            const HitZone* zone = nullptr;
            for (const HitZone& z : g_zones)
                if (x >= z.x0 && x < z.x1 && y >= z.y0 && y < z.y1)
                    zone = &z;  // the last drawn is on top
            if (!zone)
                return 0;
            int before = g_row;
            if ((zone->hit == Hit::Row || zone->hit == Hit::Kick || zone->hit == Hit::RowLeft || zone->hit == Hit::RowRight) && g_row != zone->index)
            {
                g_row = zone->index;
                g_dirty = true;
            }
            if (!clicked)
                return 0;
            switch (zone->hit)
            {
            case Hit::Row: return zone->askFirst && before != zone->index ? 0 : XINPUT_GAMEPAD_A;
            case Hit::Kick: return before != zone->index ? 0 : XINPUT_GAMEPAD_Y;  // a second tap kicks (the lobby's Y)
            case Hit::RowLeft: return XINPUT_GAMEPAD_DPAD_LEFT;
            case Hit::RowRight: return XINPUT_GAMEPAD_DPAD_RIGHT;
            case Hit::Back: return XINPUT_GAMEPAD_B;
            case Hit::Accept:
            case Hit::Anywhere: return XINPUT_GAMEPAD_A;
            case Hit::Key: g_tapped += char32_t(zone->index); return 0;
            case Hit::Erase: return XINPUT_GAMEPAD_X;
            case Hit::Confirm: g_tapped += U'\r'; return 0;
            case Hit::Paste: return XINPUT_GAMEPAD_LEFT_SHOULDER;
            case Hit::Reveal: return XINPUT_GAMEPAD_BACK;  // the code keys (CodeButtons)
            case Hit::Copy: return XINPUT_GAMEPAD_RIGHT_SHOULDER;
            case Hit::Look: return XINPUT_GAMEPAD_Y;
            case Hit::Up: return XINPUT_GAMEPAD_DPAD_UP;
            case Hit::Down: return XINPUT_GAMEPAD_DPAD_DOWN;
            case Hit::GameLeft:
            case Hit::GameRight:
                // Not under the game's YES / NO (WEAR SKIN's question, a menu of its own: its taps are its).
                if (input::menu_mouse::Menu live; !input::menu_mouse::Live(live))
                    PressForGame(zone->hit == Hit::GameLeft ? XINPUT_GAMEPAD_DPAD_LEFT : XINPUT_GAMEPAD_DPAD_RIGHT);
                return 0;
            }
            return 0;
        }

        bool Typing()
        {
            return g_screen == Screen::Code || g_screen == Screen::Password || g_screen == Screen::HostPassword || g_screen == Screen::Name;
        }

        bool g_textEntry = false;  // the keyboard types text (a field's screen)

        std::vector<int> LobbySlots()
        {
            std::vector<int> slots;
            for (const lobby::Player& p : lobby::Players())
                slots.push_back(int(p.slot));
            return slots;
        }

        // The players' rows come before the options: one who joins or leaves must not move the cursor to another
        // row (a host about to start the story had its A kick the player who had just joined).
        void KeepLobbyRow()
        {
            std::vector<int> slots = LobbySlots();
            if (slots == g_lobbySlots)
                return;
            int before = int(g_lobbySlots.size()), now = int(slots.size());
            if (g_row >= before)
                g_row += now - before;
            else
            {
                auto same = std::find(slots.begin(), slots.end(), g_lobbySlots[size_t(g_row)]);
                g_row = same != slots.end() ? int(same - slots.begin()) : now + ROW_STORY;  // its player left
            }
            g_lobbySlots = std::move(slots);
            g_dirty = true;
        }

        void Go(Screen screen, int row = 0)
        {
            if (screen == Screen::Lobby)
                g_lobbySlots = LobbySlots();
            g_screen = screen;
            g_row = row;
            g_dirty = true;
            if (Typing() != g_textEntry)
            {
                g_textEntry = Typing();
                input::pc::SetTextEntry(g_textEntry);
                if (g_textEntry)
                    input::pc::TakeTypedText();
            }
        }

        void ShowMessage(const std::string& text, Screen after)
        {
            g_message = text;
            g_afterMessage = after;
            Go(Screen::Message);
        }

        void Open()
        {
            g_language = settings::UiLanguageOf(settings::Get().language);
            g_open = true;
            g_closing = false;
            g_openedAt = plat::TickCountMs();
            g_previousButtons = input::MenuButtons() | mp::test::MenuPad();  // the A that chose the item is not a press here
            g_heldButton = 0;
            g_mouseMoves = input::pc::CursorMoves(), g_mouseClicks = input::pc::LeftClicks();
            g_tapped.clear();
            g_showCode = true;  // the code is shown on every entry (BACK hides it)
            g_dirty = true;
            art::Ready(2000);
        }

        // `back`: B for the game, which leaves the options screen to the main menu.
        void Close(bool back)
        {
            if (g_textEntry)
                input::pc::SetTextEntry(false);
            g_textEntry = false;
            g_showCode = true;
            g_closing = !g_lobbyModal && !g_levelModal;  // the host's lobby and a client's level menu just go
            g_open = false;
            g_lobbyModal = false;
            g_levelModal = false;
            g_releasing = true;
            g_closedAt = plat::TickCountMs();
            if (back)
                g_backUntil = g_closedAt + BACK_PRESS_MS;
            g_dirty = true;
            Log("[mp] menu closed%s", back ? " (back to the main menu)" : "");
        }

        // The text of a refused session (the lobby's reason), named for each case.
        std::string ReasonMessage(lobby::Reason reason)
        {
            switch (reason)
            {
            case lobby::Reason::Password: return settings::Tr(TXT_WRONG_PASSWORD);
            case lobby::Reason::Version: return settings::Tr(TXT_VERSION);
            case lobby::Reason::NoAnswer: return settings::Tr(TXT_NO_ANSWER);
            default: return lobby::ReasonText(reason, g_language);
            }
        }

        // The text of a refused join: what is wrong with the typed code or IP (NoDots, Newer, Bad), else the reason.
        std::string JoinFailure(const std::string& text)
        {
            switch (mp::code::Parse(text).kind)
            {
            case mp::code::Kind::NoDots: return settings::Tr(TXT_JOIN_NODOTS);
            case mp::code::Kind::Newer: return settings::Tr(TXT_JOIN_NEWER);
            case mp::code::Kind::Bad: return settings::Tr(TXT_JOIN_BAD);
            default: return ReasonMessage(lobby::LastReason());
            }
        }

        // The host's code to the clipboard; the RB key says so for two seconds.
        void CopyCode()
        {
            bool ok = gpu::window::SetClipboardText(lobby::InviteCode());
            g_copyNote = settings::Tr(ok ? TXT_COPIED : TXT_COPY_FAILED);
            g_copyNoteUntil = plat::TickCountMs() + 2000;
            g_dirty = true;
            Log(ok ? "[mp] menu: the code copied" : "[mp] menu: the code could not be copied");
        }

        // The code keys, in the host's lobby and in a client's Waiting (once the join is sent): SELECT (BACK) shows or hides
        // the code, RB copies it. Here BACK is not a back (B is).
        bool CodeScreen()
        {
            return g_screen == Screen::Lobby || (g_screen == Screen::Waiting && lobby::GetState() != lobby::State::Joining);
        }

        void CodeButtons(uint16_t pressed)
        {
            if (!CodeScreen())
                return;
            if (pressed & XINPUT_GAMEPAD_BACK)
            {
                g_showCode = !g_showCode;
                g_dirty = true;
            }
            if (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER)
                CopyCode();
        }

        // A join: the field it was typed in (Code or Password) is the screen a refusal returns to, with its text.
        void Join(const std::string& target, const std::string& password)
        {
            g_joinTarget = target;
            g_returnTo = g_screen == Screen::Code || g_screen == Screen::Password ? g_screen : Screen::FindMode;
            g_sentPassword = !password.empty();
            if (!lobby::Join(target, password))
            {
                ShowMessage(JoinFailure(target), g_returnTo);
                return;
            }
            Go(Screen::Waiting);
        }

        // The field, as NEW GAME's name entry: typed letters (keyboard, taps), the D-pad from key to key, A the
        // highlighted key, X erases the last letter, Y / START (or DONE) confirm. True when confirmed.
        bool EditField(uint16_t pressed, size_t maximum)
        {
            bool confirm = false;
            auto type = [&](char32_t c) {
                if (char ch = FieldChar(c); ch && g_field.size() < maximum)
                {
                    g_field += ch;
                    g_dirty = true;
                }
            };
            auto erase = [&] {
                if (!g_field.empty())
                {
                    g_field.pop_back();
                    g_dirty = true;
                }
            };
            std::u32string typed = input::pc::TakeTypedText() + g_tapped;
            g_tapped.clear();
            for (char32_t c : typed)
            {
                if (c == U'\r')
                    confirm = true;
                else if (c == U'\b')
                    erase();
                else
                {
                    if (int key = keyboard::KeyOf(char32_t(toupper(int(c))), Punctuation()); key >= 0)
                        g_key = key;
                    type(c);
                }
            }
            if (pressed & XINPUT_GAMEPAD_DPAD_LEFT) g_key = keyboard::Step(g_key, -1, 0, Punctuation());
            if (pressed & XINPUT_GAMEPAD_DPAD_RIGHT) g_key = keyboard::Step(g_key, 1, 0, Punctuation());
            if (pressed & XINPUT_GAMEPAD_DPAD_UP) g_key = keyboard::Step(g_key, 0, -1, Punctuation());
            if (pressed & XINPUT_GAMEPAD_DPAD_DOWN) g_key = keyboard::Step(g_key, 0, 1, Punctuation());
            if (pressed & XINPUT_GAMEPAD_A)
            {
                char32_t c = keyboard::Keys(Punctuation())[size_t(g_key)].c;
                if (c == keyboard::ERASE)
                    erase();
                else if (c == keyboard::DONE)
                    confirm = true;
                else
                    type(c);
            }
            // LB pastes the clipboard into the code (the PASTE key: mouse, keyboard and gamepad alike).
            if (g_screen == Screen::Code && (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER))
            {
                for (char c : gpu::window::ClipboardText())
                    type(char32_t(uint8_t(c)));
                g_dirty = true;
            }
            if (pressed & XINPUT_GAMEPAD_X)
                erase();
            if (pressed & (XINPUT_GAMEPAD_Y | XINPUT_GAMEPAD_START))
                confirm = true;
            g_cursor = g_field.size();
            return confirm;
        }

        // Tests: CRASH_MP_CODE fills the code, CRASH_MP_PASSWORD the password (mp_lobby.h).
        std::string Prefill(const char* name)
        {
            const char* text = getenv(name);
            return text ? Upper(text) : std::string();
        }

        void BeginField(Screen screen, const std::string& text)
        {
            g_field.clear();
            for (char c : text)
                if (c != '-' && (screen != Screen::Name || isalnum(uint8_t(c))))
                    g_field += c;
            g_cursor = g_field.size();
            g_key = keyboard::KeyOf('A', screen == Screen::Code);
            Go(screen);
        }

        // The player's name online ([multiplayer] name in settings.toml, lobby::SetLocalName): asked
        // the first time MULTIPLAYER opens, unless CRASH_MP_NAME gives one (tests).
        bool NameAsked() { return !settings::Get().mpName.empty() || getenv("CRASH_MP_NAME"); }

        void SaveName(const std::string& name)
        {
            settings::Values values = settings::Get();
            values.mpName = name;
            settings::Set(values);
            settings::Save();
            lobby::SetLocalName(name);
            Log("[mp] menu: player name %s (saved)", name.c_str());
        }

        // A screen opened from the main menu.
        void UpdateFull(uint16_t pressed)
        {
            bool back = pressed & XINPUT_GAMEPAD_B;  // BACK is the code keys' SELECT (CodeButtons), not a back
            CodeButtons(pressed);
            int rows = int(Rows().size());
            if (rows)
            {
                if (pressed & XINPUT_GAMEPAD_DPAD_UP)
                    g_row = (g_row + rows - 1) % rows;
                if (pressed & XINPUT_GAMEPAD_DPAD_DOWN)
                    g_row = (g_row + 1) % rows;
            }
            bool accept = pressed & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START);
            switch (g_screen)
            {
            case Screen::Root:
                if (back)
                    Close(true);
                else if (accept && g_row == ROOT_NAME)
                    BeginField(Screen::Name, lobby::LocalName());
                else if (g_row == ROOT_COLOUR_ROW)
                    StepColour(pressed, true);
                else if (accept)
                    Go(g_row == ROOT_HOST ? Screen::HostMode : Screen::FindMode);
                break;
            case Screen::Name:
                if (back)
                {
                    Go(Screen::Root, ROOT_NAME);
                    break;
                }
                if (EditField(pressed, NAME_LENGTH))
                {
                    if (g_field.empty())
                        ShowMessage(T({ "TYPE YOUR NAME", "DIGITE O SEU NOME", "TAPEZ VOTRE NOM", "GIB DEINEN NAMEN EIN", "ESCRIBE TU NOMBRE", "SCRIVI IL TUO NOME", "TYP JE NAAM" }), Screen::Name);
                    else
                    {
                        SaveName(g_field);
                        Go(Screen::Root, ROOT_HOST);
                    }
                }
                break;
            case Screen::HostMode:
                if (back)
                    Go(Screen::Root, ROOT_HOST);
                else if (accept)
                {
                    if (!lobby::Host())
                    {
                        ShowMessage(lobby::ReasonText(lobby::LastReason(), g_language), Screen::HostMode);
                        break;
                    }
                    bool newGame = g_row == 0;
                    g_hostNewGame = newGame;
                    g_forceExit = newGame ? EXIT_NEW_GAME : EXIT_LOAD_GAME;
                    Log("[mp] menu: hosting, %s", newGame ? "new game" : "load game");
                    Close(false);
                }
                break;
            case Screen::FindMode:
                if (back)
                    Go(Screen::Root, ROOT_FIND);
                else if (accept && g_row == 0)
                {
                    lobby::Search();
                    Go(Screen::Servers);
                }
                else if (accept)
                    BeginField(Screen::Code, Prefill("CRASH_MP_CODE"));
                break;
            case Screen::Servers:
            {
                std::vector<lobby::Server> servers = lobby::Servers();
                int count = int(std::min<size_t>(servers.size(), 7));
                if (count && (pressed & XINPUT_GAMEPAD_DPAD_UP))
                    g_row = (g_row + count - 1) % count;
                if (count && (pressed & XINPUT_GAMEPAD_DPAD_DOWN))
                    g_row = (g_row + 1) % count;
                if (back)
                {
                    lobby::Leave();
                    Go(Screen::FindMode, 0);
                }
                else if (accept && g_row < count)
                {
                    const lobby::Server& s = servers[size_t(g_row)];
                    std::string target = lobby::FormatAddress(s.ip, s.port);
                    if (s.locked)
                    {
                        g_joinTarget = target;
                        BeginField(Screen::Password, Prefill("CRASH_MP_PASSWORD"));
                    }
                    else
                        Join(target, "");
                }
                break;
            }
            case Screen::Code:
                if (back)
                {
                    Go(Screen::FindMode, 1);
                    break;
                }
                if (EditField(pressed, JOIN_LENGTH))
                {
                    if (g_field.empty())
                        ShowMessage(settings::Tr(TXT_JOIN_EMPTY), Screen::Code);
                    else
                        Join(g_field, "");
                }
                break;
            case Screen::Password:
                if (back)
                {
                    lobby::Leave();
                    Go(Screen::FindMode, 0);
                    break;
                }
                if (EditField(pressed, PASSWORD_LENGTH))
                    Join(g_joinTarget, g_field);
                break;
            case Screen::Waiting:
            {
                lobby::State state = lobby::GetState();
                if (back)
                {
                    lobby::Leave();
                    Go(Screen::Root, ROOT_FIND);
                }
                else if (state == lobby::State::Joined && (pressed & XINPUT_GAMEPAD_Y))
                    OpenPicker(false);
                else if (state == lobby::State::Joined && StepColour(pressed, false))
                    break;
                else if (state == lobby::State::Failed)
                {
                    lobby::Reason reason = lobby::LastReason();
                    if (reason == lobby::Reason::Password && !g_sentPassword)
                    {
                        BeginField(Screen::Password, Prefill("CRASH_MP_PASSWORD"));  // g_joinTarget stays
                        Log("[mp] menu: the host asks for a password");
                    }
                    else
                        ShowMessage(ReasonMessage(reason), reason == lobby::Reason::Password ? Screen::Password : g_returnTo);
                }
                break;
            }
            case Screen::Message:
                if (accept || back)
                    Go(g_afterMessage);
                break;
            default: break;
            }
        }

        // The host's lobby at the HUB: CONTINUE STORY or a level goes to the game thread (OverrideExit at the HUB).
        void HostGo(int32_t go)
        {
            g_hostGoAt = plat::TickCountMs();
            g_hostGo = go;
            Log("[mp] menu: the host starts %s", go == GO_STORY ? "the story" : (LevelName(go) + " (" + EpisodeName(go) + ")").c_str());
            Close(false);
        }

        // The host's lobby at the HUB.
        void UpdateLobby(uint16_t pressed)
        {
            int players = LobbyPlayerRows(), rows = players + LOBBY_ROWS;
            if (g_screen == Screen::HostPassword)
            {
                if (pressed & XINPUT_GAMEPAD_B)
                    Go(Screen::Lobby, players + ROW_PASSWORD);
                else if (EditField(pressed, PASSWORD_LENGTH))
                {
                    lobby::SetPassword(g_field);
                    Go(Screen::Lobby, players + ROW_PASSWORD);
                }
                return;
            }
            KeepLobbyRow();
            CodeButtons(pressed);
            // B (the options screen's own BACK hint) goes to CLOSE SESSION, the way back; A there confirms.
            // (BACK is the code keys' SELECT, CodeButtons.)
            if (pressed & XINPUT_GAMEPAD_B)
                g_row = players + ROW_CLOSE;
            if (pressed & XINPUT_GAMEPAD_DPAD_UP)
                g_row = (g_row + rows - 1) % rows;
            if (pressed & XINPUT_GAMEPAD_DPAD_DOWN)
                g_row = (g_row + 1) % rows;
            g_row = std::clamp(g_row, 0, rows - 1);
            bool accept = pressed & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START);
            int change = (pressed & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : (pressed & XINPUT_GAMEPAD_DPAD_RIGHT) || accept ? 1 : 0;
            if (g_row < players)
            {
                std::vector<lobby::Player> list = lobby::Players();
                if (list[size_t(g_row)].me)
                    StepColour(pressed, true);  // the host's own row: its colour
                else if (pressed & XINPUT_GAMEPAD_Y)
                    lobby::Kick(list[size_t(g_row)].slot);
                return;
            }
            int row = g_row - players;
            lobby::Options o = lobby::GetOptions();
            int side = (pressed & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : (pressed & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : 0;
            if (row == ROW_STORY && accept)
                HostGo(GO_STORY);
            else if (row == ROW_LEVEL && side)
            {
                std::vector<int> levels = UnlockedLevels();
                if (!levels.empty())
                {
                    int at = int(std::find(levels.begin(), levels.end(), PickedLevel()) - levels.begin());
                    g_levelPick = levels[size_t((at + side + int(levels.size())) % int(levels.size()))];
                }
            }
            else if (row == ROW_LEVEL && accept && PickedLevel() >= 0)
                HostGo(PickedLevel());
            else if (row == ROW_LOOK && accept)
                OpenPicker(true);
            else if (row == ROW_PASSWORD && accept)
                BeginField(Screen::HostPassword, lobby::Password());
            else if (row == ROW_MAX_PLAYERS && change)
            {
                o.maxPlayers = uint32_t(std::clamp(int(o.maxPlayers) + change, 2, int(lobby::MAX_PLAYERS)));
                lobby::SetOptions(o);
            }
            else if (row == ROW_KNOCK_OUT && change)
            {
                static const uint32_t TIMES[] = { 3, 5, 10 };
                int at = int(std::find(std::begin(TIMES), std::end(TIMES), o.knockOutSeconds) - std::begin(TIMES));
                o.knockOutSeconds = TIMES[std::clamp(at + change, 0, 2)];
                lobby::SetOptions(o);
            }
            else if (row == ROW_CLOSE && accept)
            {
                lobby::Leave();
                Close(false);
            }
        }

        // A client's START in a level: RESUME, SETTINGS or QUIT TO THE MAIN MENU (A); B / START resume too.
        void UpdateLevelMenu(uint16_t pressed)
        {
            if (pressed & XINPUT_GAMEPAD_DPAD_UP)
                g_row = (g_row + LEVEL_MENU_ROWS - 1) % LEVEL_MENU_ROWS;
            if (pressed & XINPUT_GAMEPAD_DPAD_DOWN)
                g_row = (g_row + 1) % LEVEL_MENU_ROWS;
            if ((pressed & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_START)) ||
                ((pressed & XINPUT_GAMEPAD_A) && g_row == ROW_RESUME))
                Close(false);
            else if ((pressed & XINPUT_GAMEPAD_A) && g_row == ROW_SETTINGS)
            {
                Close(false);
                settings::menu::RequestOpenOverGame();  // the settings screen, over the game too
                Log("[mp] menu: client: settings");
            }
            else if (pressed & XINPUT_GAMEPAD_A)
            {
                g_quitLevel = true;
                Log("[mp] menu: client: quit to the main menu");
                Close(false);
            }
        }

        // SKIN AND COLOR: the screens close and the next frontend condition (OverrideExit) takes the skin screen.
        void OpenPicker(bool host)
        {
            g_pickerHost = host;
            g_pickerRequest = true;
            Close(false);
            Log("[mp] menu: SKIN AND COLOR (%s)", host ? "host" : "client, from the wait");
        }

        bool PickerWanted() { return g_picker && g_node == NODE_SKINS && lobby::GetState() != lobby::State::Off; }

        // A disc of `colour`'s fur with the game's dark edge (the colour's sample next to its name).
        void DrawDisc(const View& v, float x, float y, float size, uint32_t colour)
        {
            uint8_t rgb[3];
            colors::Swatch(colour, rgb);
            int d = std::max(4, int(std::lround(size * v.s)));
            art::Image disc;
            disc.w = disc.h = d;
            disc.px.assign(size_t(d) * d, 0);
            float r = d * 0.5f, edge = std::max(1.5f, d * 0.09f);
            for (int py = 0; py < d; py++)
                for (int px = 0; px < d; px++)
                {
                    float dx = px + 0.5f - r, dy = py + 0.5f - r, dist = std::sqrt(dx * dx + dy * dy);
                    float cover = std::clamp(r - dist, 0.0f, 1.0f);
                    if (cover <= 0.0f)
                        continue;
                    float inside = std::clamp(r - edge - dist, 0.0f, 1.0f);  // 1 in the colour, 0 on the edge
                    float c[3] = { rgb[0] * inside + 40.0f * (1.0f - inside), rgb[1] * inside + 16.0f * (1.0f - inside),
                                   rgb[2] * inside };
                    auto p = [&](float value) { return uint32_t(std::lround(value * cover)); };
                    disc.px[size_t(py) * d + px] = p(c[0]) | p(c[1]) << 8 | p(c[2]) << 16 | uint32_t(std::lround(cover * 255.0f)) << 24;
                }
            g_canvas.Blit(disc, v.IX(x), v.IY(y));
        }

        // SKIN AND COLOR over the game's skin screen, in its own look: on the left the colour (its title as the
        // skin's name, the up / down arrows as the menus' left / right ones around the colour's name and disc),
        // at the bottom between BACK and WEAR SKIN the hint as the game's buttons. Up / down (or a tap on an
        // arrow) change the colour, the game's left / right the skin.
        void RasterizePicker(const View& v)
        {
            constexpr TextStyle TITLE{ { 64, 26, 2, 255 }, { 200, 124, 30, 255 } };  // the skin's name on the cloth
            constexpr TextStyle HINT{ { 236, 150, 20, 255 }, { 70, 28, 0, 255 } };   // BACK / WEAR SKIN
            constexpr float CX = 222.0f, TITLE_CELL = 38.0f, NAME_CELL = 34.0f, ARROW = 34.0f, DISC = 30.0f;
            constexpr float HINT_Y = 624.0f, HINT_CELL = 36.0f, HINT_ARROW = 22.0f;
            const colors::Colour& c = colors::Get(colors::Mine());
            float y = 236.0f;
            Draw(v, FontId::Large, T({ "COLOR", "COR", "COULEUR", "FARBE", "COLOR", "COLORE", "KLEUR" }), CX, y, TITLE_CELL, TITLE, 0.5f, 380.0f);
            y += TITLE_CELL + 14.0f;
            float arrowW = art::IconWidth(art::ICON_LEFT, ARROW);  // turned, the arrow is ARROW wide and arrowW high
            art::DrawIconTurned(g_canvas, art::ICON_LEFT, v.X(CX - ARROW * 0.5f), v.Y(y), ARROW * v.s, true);
            AddZone(CX - 80.0f, y - 8.0f, CX + 80.0f, y + arrowW + 6.0f, Hit::Up);
            y += arrowW + 10.0f;
            std::string name = T(c.name);
            float nameW = std::min(Width(FontId::Large, name, NAME_CELL), 300.0f), total = DISC + 12.0f + nameW;
            DrawDisc(v, CX - total * 0.5f, y + (NAME_CELL - DISC) * 0.5f, DISC, colors::Mine());
            Draw(v, FontId::Large, name, CX - total * 0.5f + DISC + 12.0f, y, NAME_CELL, HINT, 0.0f, nameW);
            y += NAME_CELL + 10.0f;
            art::DrawIconTurned(g_canvas, art::ICON_LEFT, v.X(CX - ARROW * 0.5f), v.Y(y), ARROW * v.s, false);
            AddZone(CX - 80.0f, y - 6.0f, CX + 80.0f, y + arrowW + 8.0f, Hit::Down);
            // The hint: the two arrows one over the other, then COLOR, as the game's B BACK.
            std::string hint = T({ "COLOR", "COR", "COULEUR", "FARBE", "COLOR", "COLORE", "KLEUR" });
            float hintArrowH = art::IconWidth(art::ICON_LEFT, HINT_ARROW);
            float hintW = HINT_ARROW + 8.0f + Width(FontId::Large, hint, HINT_CELL), hx = VIRTUAL_W * 0.5f - hintW * 0.5f;
            float top = HINT_Y + HINT_CELL * 0.5f - hintArrowH - 1.0f;
            art::DrawIconTurned(g_canvas, art::ICON_LEFT, v.X(hx), v.Y(top), HINT_ARROW * v.s, true);
            art::DrawIconTurned(g_canvas, art::ICON_LEFT, v.X(hx), v.Y(top + hintArrowH + 2.0f), HINT_ARROW * v.s, false);
            Draw(v, FontId::Large, hint, hx + HINT_ARROW + 8.0f, HINT_Y, HINT_CELL, HINT);
            AddZone(hx - 10.0f, HINT_Y - 8.0f, hx + hintW + 10.0f, HINT_Y + HINT_CELL + 8.0f, Hit::Down);
            // The game's own arrows around the preview (its left / right: the skin), for the mouse and the touch.
            // On its page (640 x 480) at x 189 and 451, y 394 of the 1280 x 720 picture; the page is 2 picture
            // units a page unit wide, 1.5 on a picture that is not 16:9 (settings/menu_mouse.h). A finger's zone:
            // from the colour's arrows to near the preview, most of the screen's height (only the arrow's own
            // drawing missed most taps on a phone).
            float page = input::menu_mouse::PageScale();
            for (int side = 0; side < 2; side++)
            {
                float x = VIRTUAL_W * 0.5f + ((side ? 451.0f : 189.0f) - 320.0f) * page, half = 70.0f * page;
                float x0 = x - half, x1 = x + half;
                if (side)
                    x0 = std::max(x0, VIRTUAL_W * 0.5f + 60.0f * page);
                else
                    x0 = std::max(x0, CX + 90.0f), x1 = std::min(x1, VIRTUAL_W * 0.5f - 60.0f * page);
                AddZone(x0, 200.0f, x1, 580.0f, side ? Hit::GameRight : Hit::GameLeft);
            }
        }

        // True while something is drawn.
        bool Update()
        {
            uint64_t now = plat::TickCountMs();
            // The host's own way to node 99 raises the SETTINGS marker: its lobby opens below, the session stays.
            if (g_requested.exchange(false) && !g_open && !(g_hostAway && lobby::GetState() == lobby::State::Hosting))
            {
                bool resume = g_resumeOpen.exchange(false) && lobby::GetState() == lobby::State::Joined;
                if (!resume && lobby::GetState() != lobby::State::Off)
                    lobby::Leave();  // a session left behind (the host went back to the main menu)
                g_palette = &CLOTH;
                g_lobbyModal = false;
                // The saved name, for the session; the first time (none saved, no CRASH_MP_NAME) the
                // name screen comes first.
                lobby::SetLocalName(settings::Get().mpName);
                std::string invite;
                if (g_inviteOpen.exchange(false))
                {
                    std::lock_guard lock(g_inviteMutex);
                    invite = g_inviteCode;
                }
                if (resume)
                    Go(Screen::Waiting);
                else if (!invite.empty())
                    BeginField(Screen::Code, invite);  // FIND GAME > ENTER CODE, typed for the player
                else if (NameAsked())
                    Go(Screen::Root, ROOT_HOST);
                else
                    BeginField(Screen::Name, lobby::LocalName());
                Open();
                Log("[mp] menu opened%s", resume ? " at the lobby (back from the host's level)" : !invite.empty() ? " for a Discord invite" : "");
                if (!invite.empty())
                    Join(g_field, "");
            }
            if (!g_open && g_levelMenuRequested.exchange(false))
            {
                g_language = settings::UiLanguageOf(settings::Get().language);
                g_palette = &DIMMED;
                g_lobbyModal = false;
                g_levelModal = true;
                Go(Screen::LevelMenu);
                Open();
                g_openedAt = now - OPEN_DELAY_MS;
                Log("[mp] menu: the client's menu in the level (the game goes on)");
            }
            bool picker = PickerWanted();
            // The host at the HUB: its lobby in place of the game's HUB menu (also back from SKIN AND COLOR or a
            // level), but not while a level it chose is starting.
            bool starting = g_hostGo.load() != GO_NONE || now - g_hostGoAt.load() < 3000;
            if (!g_open && g_hostAway && g_node == NODE_OPTIONS && lobby::GetState() == lobby::State::Hosting && !picker &&
                !g_pickerRequest && !g_releasing && !g_closing && !starting)
            {
                bool again = g_reopenLobby.exchange(false);
                g_palette = &DIMMED;
                g_lobbyModal = true;
                Go(Screen::Lobby, LobbyPlayerRows() + (again ? ROW_LOOK : ROW_STORY));
                Open();
                g_resumeOpen = false;
                Log("[mp] lobby opened over the options screen%s", again ? " (after SKIN AND COLOR)" : "");
            }
            if (!g_open && !g_releasing && !g_closing && !picker)
            {
                g_pickerShown = false;
                return false;
            }
            uint16_t buttons = input::MenuButtons() | mp::test::MenuPad();
            if ((buttons & ~g_previousButtons) & XINPUT_GAMEPAD_START)
                Log("[mp] menu: START seen by the menu: %s", g_open ? "the open screen gets it" : g_releasing ? "ignored: a screen is closing" : g_closing ? "ignored: a screen is closing" : "no screen open (the game gets it)");
            if (!g_open)
            {
                uint16_t pressed = Pressed(buttons) | (picker && g_pickerShown ? MouseButtons() : 0);
                if (picker && (pressed & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)))
                {
                    colors::Step(pressed & XINPUT_GAMEPAD_DPAD_UP ? -1 : 1);
                    g_dirty = true;
                }
                g_pickerShown = picker;
                if (g_releasing && !buttons && now >= g_backUntil)
                    g_releasing = false;
                if (g_closing && now - g_closedAt >= FADE_OUT_MS)
                    g_closing = false;
                if (now - g_lastDraw >= REDRAW_MS)
                    g_dirty = true;
                return picker || g_closing;
            }
            if (g_started.exchange(false))
            {
                Close(false);
                return true;
            }
            if (g_lobbyModal && (g_node != NODE_OPTIONS || lobby::GetState() != lobby::State::Hosting))
            {
                Close(false);  // the level started, or the session closed
                return true;
            }
            if (g_levelModal && (!g_clientInLevel || g_leaving != Leaving::None))
            {
                Close(false);  // leaving the level anyway
                return true;
            }
            if (now - g_openedAt < OPEN_DELAY_MS)
            {
                g_previousButtons = buttons;
                g_mouseMoves = input::pc::CursorMoves(), g_mouseClicks = input::pc::LeftClicks();
                return true;
            }
            uint16_t pressed = Pressed(buttons) | MouseButtons();
            if (pressed || !g_tapped.empty())
                g_dirty = true;
            if (g_levelModal)
                UpdateLevelMenu(pressed);
            else if (g_lobbyModal)
                UpdateLobby(pressed);
            else
                UpdateFull(pressed);
            if (now - g_lastDraw >= REDRAW_MS)
                g_dirty = true;
            return true;
        }

        void Render(int width, int height)
        {
            if (width != g_drawnW || height != g_drawnH)
            {
                art::ClearCache();
                g_drawnW = width, g_drawnH = height;
                g_dirty = true;
            }
            if (!g_dirty)
                return;
            g_canvas.Reset(width, height);
            g_zones.clear();
            View v = MakeView(width, height);
            if (g_open && g_lobbyModal)
                RasterizeLobby(v, width, height);
            else if (g_open && g_levelModal)
                RasterizeLevelMenu(v);
            else if (g_open || g_closing)
            {
                if (!g_lobbyModal)
                    RasterizeFull(v, width, height);
            }
            if (!g_open && g_pickerShown)
                RasterizePicker(v);
            g_canvas.Export(g_pixels);
            g_version++;
            g_dirty = false;
            g_lastDraw = plat::TickCountMs();
        }
    }

    void Init()
    {
        std::vector<std::string> keys;
        for (const char* level : STORY_LEVEL_NAMES)
            keys.push_back(std::string("Episode_") + level + "_Name");
        settings::CaptureFrontendTexts(keys);
    }

    void RequestOpen()
    {
        if (!g_drawing)
        {
            Log("[mp] the MULTIPLAYER screens need the renderer; ignored");
            return;
        }
        g_requested = true;
    }

    bool ReopensLobby() { return g_resumeOpen; }

    void JoinInvite(const std::string& code)
    {
        {
            std::lock_guard lock(g_inviteMutex);
            g_inviteCode = code;
        }
        g_invitePending = true;
        Log("[mp] Discord invite to %s: joined from the main menu", code.c_str());
    }

    bool BlocksGameInput()
    {
        // The host's way between its HUB and the options screen takes no buttons either: B there would leave to
        // the main menu.
        return g_open || g_releasing || g_requested || (g_hostAway && (g_node == NODE_HUB || g_node == NODE_OPTIONS)) ||
            (g_hostGo.load() != GO_NONE && g_node == NODE_HUB);
    }

    bool TakesTouch()
    {
        return g_open;
    }

    uint16_t GameButtons()
    {
        uint64_t now = plat::TickCountMs();
        return (now < g_backUntil ? XINPUT_GAMEPAD_B : 0) | (now < g_gamePressUntil.load() ? g_gamePress.load() : 0);
    }

    uint16_t HiddenButtons()
    {
        return g_pickerShown ? XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN : 0;
    }

    uint32_t Node() { return g_node; }

    bool AtLevelEnd()
    {
        uint32_t node = g_node;
        return node == NODE_EPISODE_COMPLETE || node == NODE_MOJO_ROOM_COMPLETE || node == NODE_LOADING_HUB || node == NODE_HUB;
    }

    bool PickerOpen() { return g_picker && g_node == NODE_SKINS; }

    int PreviewColour() { return PickerOpen() ? int(colors::Mine()) : -1; }

    int32_t OverrideExit(PPCContext& ctx, uint8_t* base, uint32_t tree, uint32_t node, int32_t exit)
    {
        uint32_t previous = g_node.exchange(node);
        lobby::State state = lobby::GetState();
        if (node == NODE_GAME_RUNNING)
            g_levelRunning = true;
        else if (node == NODE_HUB || node == NODE_MAIN_MENU || node == NODE_NEW_GAME_FADE || node == NODE_LEAVING_LEVEL ||
                 node == NODE_LEAVING_LEVEL_NO_SAVE || exit == EXIT_SAVE_AND_EXIT || exit == EXIT_EXIT_NO_SAVE ||
                 exit == EXIT_HUB_WITHOUT_SAVING || exit == EXIT_CONTINUE_NO_SAVE || std::find(std::begin(SAVE_EXITS), std::end(SAVE_EXITS), exit) != std::end(SAVE_EXITS))
            g_levelRunning = false;
        // Always on, on changes only: the frontend's node and exit during a session (the playtest logs).
        if (state == lobby::State::Hosting || state == lobby::State::Joined || net::GameRole() != net::Role::None)
        {
            static uint32_t loggedNode = UINT32_MAX;
            static int32_t loggedExit = -2;
            if (node != loggedNode || exit != loggedExit)
            {
                loggedNode = node, loggedExit = exit;
                Log("[mp] menu: frontend node %u exit %d (level running %d)", node, exit, int(g_levelRunning));
            }
        }
        // Host: NEW / LOAD GAME leave the options screen through the main menu's own exits.
        if (node == NODE_OPTIONS && !g_open && g_forceExit >= 0)
        {
            int32_t forced = g_forceExit.exchange(-1);
            Log("[mp] menu: exit %d from the options screen (%s)", forced, forced == EXIT_NEW_GAME ? "new game" : "load game");
            return forced;
        }
        if (node == NODE_MAIN_MENU)
            g_forceExit = -1;
        // A Discord invite: the screens over the options screen, as from the MULTIPLAYER item, once the main menu
        // has had the time to make the controller that pressed START player 1.
        if (node == NODE_MAIN_MENU && previous != NODE_MAIN_MENU)
            g_mainMenuSince = plat::TickCountMs();
        if (node == NODE_MAIN_MENU && exit < 0 && g_invitePending && !g_open && !g_requested &&
            plat::TickCountMs() - g_mainMenuSince >= INVITE_SETTLE_MS)
        {
            g_invitePending = false;
            g_inviteOpen = true;
            g_resumeOpen = true;  // the SETTINGS marker opens these screens (Update: not at the lobby, no session)
            Log("[mp] menu: Discord invite: MULTIPLAYER (exit %d)", EXIT_SETTINGS);
            return EXIT_SETTINGS;
        }
        // A hosted new game: from its last screen to the HUB instead of the first level.
        if (node == NODE_NEW_GAME_FADE && exit == EXIT_FIRST_LEVEL && g_hostNewGame.exchange(false) && state == lobby::State::Hosting)
        {
            Log("[mp] menu: hosted new game: to the HUB (exit %d instead of %d)", EXIT_TO_HUB, exit);
            return EXIT_TO_HUB;
        }
        // Client in a level: START opens its own menu over the game instead of the game's pause.
        if (g_clientInLevel && state == lobby::State::Joined && node == NODE_GAME_RUNNING && exit == EXIT_PAUSE)
        {
            const char* why = g_open ? "ignored: a menu is open" : g_releasing ? "ignored: a menu is closing"
                              : g_leaving != Leaving::None ? "ignored: leaving the level" : "the client's menu over the game";
            Log("[mp] menu: START in the level: %s", why);
            if (!g_open && !g_releasing && g_leaving == Leaving::None)
                g_levelMenuRequested = true;
            return -1;
        }
        if (node == NODE_GAME_RUNNING && exit == EXIT_PAUSE && (state == lobby::State::Hosting || state == lobby::State::Joined))
            Log("[mp] menu: START in the game: the game's pause (exit %d)", exit);
        // The host back at the main menu after its HUB: the session closes (the clients go to theirs).
        if (state == lobby::State::Hosting)
        {
            if (node == NODE_HUB)
                g_hostReachedHub = true;
            else if (node == NODE_MAIN_MENU && g_hostReachedHub.exchange(false))
            {
                Log("[mp] menu: the host is back at the main menu: the session closes");
                lobby::Leave();
                state = lobby::GetState();
            }
        }
        // Pause in a session: the game's DROP OUT leaves the player out of a co-op level (a black screen
        // waiting for B); online it is EXIT LEVEL (with the game's confirmation).
        if ((exit == EXIT_DROP_OUT || exit == EXIT_DROP_OUT_NO_SAVE) && (state == lobby::State::Hosting || state == lobby::State::Joined))
        {
            Log("[mp] menu: DROP OUT is EXIT LEVEL online");
            exit = exit == EXIT_DROP_OUT ? EXIT_LEAVE_LEVEL : EXIT_LEAVE_LEVEL_NO_SAVE;
        }
        // Host: EXIT LEVEL takes the clients to the HUB at once (the host saves and goes to its HUB).
        if (state == lobby::State::Hosting && node == NODE_PAUSE && exit == EXIT_SAVE_AND_EXIT)
            lobby::HostBackInMenus();
        // Client: only the host keeps a save. Out of a level by the end screen's way to the HUB (no save
        // screen), then from the HUB to the main menu: after its own QUIT (or a closed session) the main menu
        // itself, after the host's return to its HUB the lobby's wait (the host's next level is followed from there).
        if (g_clientInLevel)
        {
            for (int32_t save : SAVE_EXITS)
                if (exit == save)
                {
                    Log("[mp] menu: client: no save (exit %d -> %d)", exit, EXIT_HUB_WITHOUT_SAVING);
                    exit = EXIT_HUB_WITHOUT_SAVING;
                }
            Leaving leaving = g_leaving;
            if (leaving == Leaving::None)
            {
                if (exit == EXIT_SAVE_AND_EXIT || exit == EXIT_EXIT_NO_SAVE || g_quitLevel.exchange(false))
                    leaving = Leaving::Quit;
                else if (state != lobby::State::Joined)
                    leaving = Leaving::Quit;  // the session closed (the host quit, a time-out)
                else if (lobby::TakeHostLeftLevel() || (node == NODE_HUB && !lobby::HostInGame()))
                    leaving = Leaving::ToLobby;
                if (leaving != Leaving::None)
                {
                    g_leaving = leaving;
                    // No more host records on the level being unloaded (its actors go away).
                    net::SetRole(net::Role::None, 0, 1, 0, 0);
                    Log("[mp] menu: client leaving the level (%s)", leaving == Leaving::Quit ? "to the main menu" : "back to the lobby");
                }
            }
            if (leaving != Leaving::None)
            {
                if ((node == NODE_GAME_RUNNING || node == NODE_PAUSE || node == NODE_PAUSE_NO_SAVE) && exit < 0)
                    return EXIT_EXIT_NO_SAVE;  // its music / pause / stats clean-up, then the end screen
                if (node == NODE_LEAVING_LEVEL)
                    return EXIT_HUB_WITHOUT_SAVING;
                if (node == NODE_LEAVING_LEVEL_NO_SAVE)
                    return EXIT_CONTINUE_NO_SAVE;
                if (node == NODE_HUB)
                {
                    g_clientInLevel = false;
                    g_leaving = Leaving::None;
                    if (leaving == Leaving::ToLobby && lobby::GetState() == lobby::State::Joined)
                        g_resumeLobby = true;
                    else
                        lobby::Leave();
                    Log("[mp] menu: client at the HUB: to the main menu%s (exit %d)", g_resumeLobby ? " and the lobby" : "",
                        EXIT_HUB_TO_MAIN_MENU);
                    return EXIT_HUB_TO_MAIN_MENU;
                }
            }
        }
        // Client: a level's end screens are the host's to leave. Its own ways out (CONTINUE, the save screens')
        // are held: alone at the HUB it could start a level or quit. Once the host is gone from the level, out by
        // the HUB: a screen still shown when the next level loads would stay over it.
        if (node == NODE_IN_GAME)
            g_endFollow = -1;
        if ((node == NODE_EPISODE_COMPLETE || node == NODE_MOJO_ROOM_COMPLETE) &&
            (g_clientInLevel || net::GameRole() == net::Role::Client))
        {
            int32_t toHub = node == NODE_EPISODE_COMPLETE ? EXIT_HUB_WITHOUT_SAVING : EXIT_MOJO_ROOM_TO_HUB;
            int level = net::HostOtherLevel();
            if (g_leaving != Leaving::None || level >= 0)
            {
                if (!g_clientInLevel)
                    g_endFollow = level;
                Log("[mp] menu: client: off the end screen with the host (node %u exit %d)", node, toHub);
                return toHub;
            }
            if (exit == toHub || exit == EXIT_HUB_WITHOUT_SAVING ||
                std::find(std::begin(SAVE_EXITS), std::end(SAVE_EXITS), exit) != std::end(SAVE_EXITS))
            {
                static uint64_t logged = 0;
                if (plat::TickCountMs() - logged > 2000)
                {
                    logged = plat::TickCountMs();
                    Log("[mp] menu: client: the end screen waits for the host (exit %d held)", exit);
                }
                return -1;
            }
        }
        if (node == NODE_HUB && g_endFollow >= 0)
        {
            if (exit >= 0)
                return -1;
            PPCContext call = ctx;
            call.r3.u64 = tree;
            call.r4.s64 = g_endFollow;
            sub_820F5D58(call, base);
            Log("[mp] menu: client: following the host into level %d from the HUB", g_endFollow);
            g_endFollow = -1;
            g_levelRunning = false;
            return EXIT_SKIP_TO_LEVEL;
        }
        // The lobby over the options screen, as from the MULTIPLAYER item (a level the host starts
        // meanwhile is followed from there).
        if (node == NODE_MAIN_MENU && g_resumeLobby.exchange(false) && lobby::GetState() == lobby::State::Joined)
        {
            g_resumeOpen = true;
            Log("[mp] menu: back in the lobby (exit %d)", EXIT_SETTINGS);
            return EXIT_SETTINGS;
        }
        // Host: its lobby is on the options screen (the game's animated cloth), not over the HUB. There and back
        // by exits of other screens, as the skin screen's: nothing of the loaded game is touched.
        if (node == NODE_HUB || node == NODE_MAIN_MENU)
        {
            bool starting = g_hostGo.load() != GO_NONE || plat::TickCountMs() - g_hostGoAt.load() < 3000;
            g_hostAway = false;
            if (node == NODE_HUB && exit < 0 && state == lobby::State::Hosting && !lobby::HostInGame() && !starting &&
                !g_pickerRequest && !g_picker)
            {
                g_hostAway = true;
                g_resumeOpen = true;  // the SETTINGS marker is ours, not the settings screen's
                Log("[mp] menu: host: from the HUB to the options screen for its lobby (exit %d)", EXIT_SETTINGS);
                return EXIT_SETTINGS;
            }
        }
        if (g_hostAway && node == NODE_OPTIONS && !g_pickerRequest &&
            (state != lobby::State::Hosting || g_hostGo.load() != GO_NONE))
        {
            g_resumeOpen = false;
            Log("[mp] menu: host: back to the HUB (exit %d)", EXIT_TO_HUB);
            return EXIT_TO_HUB;
        }
        // SKIN AND COLOR: the game's skin screen from the host's HUB or a client's wait, showing the skin worn.
        if (g_pickerRequest && (node == NODE_HUB || node == NODE_OPTIONS) && (state == lobby::State::Hosting || state == lobby::State::Joined))
        {
            g_pickerRequest = false;
            // As the HUB's doll does (Frontend:SetSkinToDisplay): the skin the screen starts on, in the
            // frontend manager (managers subsystem 6) +16640.
            int skin = dev::skins::Current(ctx, base);
            PPCContext call = ctx;
            sub_821FB4F0(call, base);
            call.r4.u64 = 6;
            sub_821FA440(call, base);
            if (call.r3.u32 >= 0x40000000)
                StoreBE32(call.r3.u32 + FRONTEND_SKIN_TO_DISPLAY, uint32_t(skin >= 0 && skin != dev::skins::HULK ? skin : dev::skins::CRASH));
            g_picker = true;
            Log("[mp] menu: SKIN AND COLOR: the skin screen (exit %d from node %u, skin %d)", EXIT_TO_SKINS, node, skin);
            return EXIT_TO_SKINS;
        }
        if (g_picker && node == NODE_SKINS && (exit == EXIT_SKIN_CONFIRMED || exit == EXIT_SKIN_BACK))
        {
            g_picker = false;
            if (g_pickerHost || state != lobby::State::Joined)
            {
                g_reopenLobby = state == lobby::State::Hosting;
                return exit;  // to the HUB (ExitConfirmed wears the skin)
            }
            // A client: the skin worn here (the exit's own SelectSkin would go to the HUB), then the wait.
            if (exit == EXIT_SKIN_CONFIRMED)
            {
                int skin = int32_t(LoadBE32(SHOWN_SKIN));
                Log("[mp] menu: SKIN AND COLOR: %s", dev::skins::Select(ctx, base, skin, false, true).c_str());
            }
            g_resumeOpen = true;
            Log("[mp] menu: SKIN AND COLOR: back to the wait (exit %d)", EXIT_SETTINGS);
            return EXIT_SETTINGS;
        }
        // Host: the level start the clients follow, and the way back.
        if (state == lobby::State::Hosting)
        {
            if (node == NODE_IN_GAME && previous != NODE_IN_GAME)
                lobby::HostLevelStarted(int32_t(LoadBE32(MANAGERS + LEVEL_INDEX)));
            else if (node == NODE_HUB && lobby::HostInGame())
                lobby::HostBackInMenus();
            // The host's choice in its lobby: CONTINUE STORY (the HUB's own Y), or a level (StartLevel + SkipToLevel,
            // as a client follows the host).
            if (node == NODE_HUB && exit < 0 && !g_open && !ScreenChanging(ctx, base))
            {
                int32_t go = g_hostGo.exchange(GO_NONE);
                if (go == GO_STORY)
                    return EXIT_CONTINUE_STORY;
                if (go >= 0)
                {
                    PPCContext call = ctx;
                    call.r3.u64 = tree;
                    call.r4.s64 = go;
                    g_levelRunning = false;  // a level starts: its load is waited for at node 630
                    sub_820F5D58(call, base);
                    return EXIT_SKIP_TO_LEVEL;
                }
            }
        }
        else
            g_hostGo = GO_NONE;
        // The cutscenes start together (lobby::HoldAtCutscene): the level's start (InGame once loaded: its intro
        // cutscene or the game) and a cutscene's way in (GameRunning's exit through Cinematics to it, the one the
        // conditions give: "node 638 exit 657"; not the jacking one) wait there until every machine of the session
        // is at the same place.
        if (mp::Trace() && (node == NODE_IN_GAME || node == NODE_GAME_RUNNING) && exit >= 0)
            Log("[mp] menu: node %u exit %d", node, exit);
        if (state == lobby::State::Hosting || state == lobby::State::Joined)
        {
            // The level's start: InGame once a level is loaded, not InGame back from its pause (RESUME 1103).
            bool resume = node == NODE_IN_GAME && exit >= 0 && g_levelRunning;
            bool load = node == NODE_IN_GAME && exit >= 0 && !g_levelRunning;
            if (resume)
                Log("[mp] menu: back in the level from its menu (node %u exit %d): no level start to wait for", node, exit);
            bool cutscene = (node == NODE_GAME_RUNNING || node == NODE_CINEMATICS) && exit >= FIRST_CUTSCENE_EXIT &&
                            exit <= LAST_CUTSCENE_EXIT;
            if (load || cutscene)
            {
                g_cutsceneHold = true;
                if (lobby::HoldAtCutscene(load ? NODE_IN_GAME : uint32_t(exit), load))
                    return -1;
            }
            else if (g_cutsceneHold && node != NODE_IN_GAME)
            {
                g_cutsceneHold = false;
                lobby::CutsceneHoldDone();
            }
        }
        // Client: the host started a level.
        if (state == lobby::State::Joined && exit < 0 && (node == NODE_OPTIONS || node == NODE_MAIN_MENU || node == NODE_HUB || node == NODE_SKINS))
        {
            int32_t level;
            if (lobby::TakeStart(level))
            {
                PPCContext call = ctx;
                call.r3.u64 = tree;
                call.r4.s64 = level;
                sub_820F5D58(call, base);
                g_started = true;
                g_picker = false;
                g_clientInLevel = true;
                g_leaving = Leaving::None;
                g_quitLevel = false;
                lobby::TakeHostLeftLevel();  // an older one
                g_levelRunning = false;      // a level starts: its load is waited for at node 630
                Log("[mp] menu: following the host into level %d (StartLevel + SkipToLevel from node %u)", level, node);
                return EXIT_SKIP_TO_LEVEL;
            }
        }
        return exit;
    }

    void Draw(uint32_t width, uint32_t height)
    {
        g_drawing = true;
        if (!Update() || !width || !height)
        {
            tether::DrawHud(width, height);  // the distance notice, over the game (mp_tether.h)
            return;
        }
        Render(int(width), int(height));
        uint64_t now = plat::TickCountMs();
        float t = 1.0f;
        if (g_closing && !g_open)
            t = 1.0f - float(now - g_closedAt) / FADE_OUT_MS;
        else if (g_open && !g_lobbyModal && !g_levelModal)
            t = (float(now - g_openedAt) - OPEN_DELAY_MS) / FADE_IN_MS;
        t = std::clamp(t, 0.0f, 1.0f);
        if (t <= 0.0f)
        {
            tether::DrawHud(width, height);
            return;
        }
        float eased = 1.0f - (1.0f - t) * (1.0f - t);
        const uint32_t* pixels = g_pixels.data();
        uint64_t version = g_version;
        if (t < 1.0f)
        {
            uint32_t k = uint32_t(std::lround(eased * 256.0f));
            g_faded.resize(g_pixels.size());
            for (size_t i = 0; i < g_pixels.size(); i++)
                g_faded[i] = (g_pixels[i] & 0x00FFFFFFu) | (((g_pixels[i] >> 24) * k >> 8) << 24);
            pixels = g_faded.data();
            version = (1ull << 63) | ++g_fadedVersion;
        }
        gpu::overlay::DrawBitmap(width, height, pixels, int(width), int(height), 0, 0, version, gpu::overlay::BITMAP_MULTIPLAYER);
    }
}

// Frontend:PauseGame(paused) (r4): in a session the game never stops. Its pause (the host's), the
// tutorials and the other screens GameRunning opens show over the running level: the other machines go
// on with it.
PPC_FUNC(sub_820F8918)
{
    mp::lobby::State state = mp::lobby::GetState();
    bool session = state == mp::lobby::State::Hosting || state == mp::lobby::State::Joined;
    if (ctx.r4.u8 && session)
    {
        // Every pause request in a session (START's pause is one): skipped here, or let through to the game.
        bool skipped = mp::menu::g_node == mp::menu::NODE_GAME_RUNNING;
        Log("[mp] menu: PauseGame(true) at frontend node %u: %s", mp::menu::g_node.load(),
            skipped ? "skipped: the session goes on" : "let through to the game");
        if (skipped)
            return;
    }
    __imp__sub_820F8918(ctx, base);
}

// CFrontendManager::HaveBothPlayersJoinedGame: the frontend's two-player variants ask it, the pause's page
// (COND TwoPlayer / OnePlayer, sub_820F6420, chosen once when the pause opens) and its exits (node 1081 in
// sub_820F9BA8). In a session the host gets the one-player pause (RESUME, OPTIONS, EXIT LEVEL: save and exit,
// the clients back to the lobby) instead of the two-player one with DROP OUT. Not for UpdateInputAndCheats
// (sub_821DB680): there "not both joined" lets another controller drop in as player 2.
static thread_local bool t_inputUpdate = false;

PPC_FUNC(sub_821DB680)
{
    t_inputUpdate = true;
    __imp__sub_821DB680(ctx, base);
    t_inputUpdate = false;
}

PPC_FUNC(sub_821DAAB0)
{
    mp::lobby::State state = mp::lobby::GetState();
    if (!t_inputUpdate && (state == mp::lobby::State::Hosting || state == mp::lobby::State::Joined))
    {
        ctx.r3.u64 = 0;
        return;
    }
    __imp__sub_821DAAB0(ctx, base);
}
