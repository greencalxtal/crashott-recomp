#include "mp_props.h"
#include "mp.h"
#include "../diagnostics.h"
#include "../kernel/memory.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    // A breakable's vtable (mp_net.cpp: BREAKABLE_VTABLE) and its CStatePropBehaviour (mp_watch.cpp: STATE_PROP). The
    // behaviour hangs off the actor's controller within RENDER_REACH of its start (mp_watch.cpp: RENDER_REACH).
    constexpr uint32_t BREAKABLE_VTABLE = 0x82016794, STATE_PROP = 0x8201641C;
    constexpr uint32_t RENDER_REACH = 0x100;
    constexpr uint32_t STAGES = 4;
    // The state struct (the behaviour's entity +20): stage (u32, +64), frame of the stage (f32, +68).
    constexpr uint32_t STAGE_AT = 64, FRAME_AT = 68;
    constexpr uint64_t REBUILD_MS = 1000;  // the list of breakables (name -> state struct) is made again this often
    constexpr uint64_t SEND_MS = 250;
    constexpr float LEAD = 2.0f;        // client: the frame it is put at is the host's + this
    constexpr float AHEAD = 15.0f;       // frames: this near a change, being one stage ahead is not a fault
    constexpr float FRAME_SLACK = 8.0f; // client: a frame further than this from the host's (+LEAD) is put back
    constexpr float STAGE_END = 0.5f;   // client: on another stage, the frame goes to the host's stage length - this
    constexpr float MIN_LENGTH = 1.0f;  // client: a stage length at or under this is not known (nothing to move to)
    // u64 name, u8 stage, f32 frame, 4 f32 length (the longest frame the host saw in each stage).
    constexpr size_t RECORD = 8 + 1 + 4 + STAGES * 4;  // 29
    constexpr uint32_t PER_EVENT = 30;
    static_assert(5 + PER_EVENT * RECORD <= 900, "a props event must fit in one message (900 bytes)");

    struct Record
    {
        uint32_t stage = 0;
        float frame = 0;
        float length[STAGES]{};
    };

    // One breakable as this machine sees it. The host's fields (the phase it is in and what it has seen) are kept
    // across the list's rebuilds, by name.
    struct Piece
    {
        uint32_t st = 0;       // its state struct (0: none)
        int lastStage = -1;    // host: the stage of the last read (-1: none yet)
        bool cyclic = false;   // host: it has gone from a stage above 0 back to 0
        bool read = false;     // host: read in this tick (its stage and frame are valid)
        uint32_t stage = 0;    // host: the last read
        float frame = 0;       // host: the last read
        float maxFrame[STAGES]{};  // host: the longest frame seen in each stage
        bool sent = false;     // host: a frame was sent
        float sentFrame = 0;   // host: the frame last sent
    };

    struct Pending
    {
        uint32_t level = 0;
        Record r;
    };

    std::unordered_map<uint64_t, Piece> g_pieces;    // both: the breakables of this level, by name
    std::unordered_map<uint64_t, Pending> g_pending; // client: the host's records not applied yet, by name
    uint64_t g_lastRebuild = 0, g_lastSend = 0;

    bool Pointer(uint32_t p) { return (p >= 0x40000000 && p < 0x7F000000) || (p >= 0xA0000000 && p < 0xC0000000); }

    float LoadF(uint32_t guest)
    {
        uint32_t bits = LoadBE32(guest);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }

    void StoreF(uint32_t guest, float f)
    {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        StoreBE32(guest, bits);
    }

    void Put32(uint8_t* p, uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            p[i] = uint8_t(v >> (24 - i * 8));
    }

    uint32_t Get32(const uint8_t* p)
    {
        return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    }

    void PutF(uint8_t* p, float f)
    {
        uint32_t bits;
        memcpy(&bits, &f, 4);
        Put32(p, bits);
    }

    float GetF(const uint8_t* p)
    {
        uint32_t bits = Get32(p);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }

    void PutRecord(uint8_t* p, uint64_t name, const Piece& piece)
    {
        Put32(p, uint32_t(name >> 32));
        Put32(p + 4, uint32_t(name));
        p[8] = uint8_t(piece.stage);
        PutF(p + 9, piece.frame);
        for (uint32_t i = 0; i < STAGES; ++i)
            PutF(p + 13 + i * 4, piece.maxFrame[i]);
    }

    void GetRecord(const uint8_t* p, uint64_t& name, Record& r)
    {
        name = uint64_t(Get32(p)) << 32 | Get32(p + 4);
        r.stage = p[8];
        r.frame = GetF(p + 9);
        for (uint32_t i = 0; i < STAGES; ++i)
            r.length[i] = GetF(p + 13 + i * 4);
    }

    // The state struct of a breakable: its controller holds the CStatePropBehaviour (the first one within reach), which
    // names its entity; the entity's +20 is the state. 0 if any of it is not there.
    uint32_t StateOf(uint32_t actor)
    {
        uint32_t controller = LoadBE32(actor + 0x1C);
        if (!Pointer(controller))
            return 0;
        for (uint32_t o = 0; o < RENDER_REACH; o += 4)
        {
            uint32_t b = LoadBE32(controller + o);
            if (!Pointer(b) || (b & 3) || LoadBE32(b) != STATE_PROP)
                continue;
            uint32_t entity = LoadBE32(b + 60);
            if (!Pointer(entity))
                return 0;
            uint32_t st = LoadBE32(entity + 20);
            return Pointer(st) ? st : 0;
        }
        return 0;
    }

    // The list of breakables of this level, by name. Each one keeps what the host has seen of it.
    void Rebuild(const mp::props::Link& link, uint64_t now)
    {
        g_lastRebuild = now;
        std::unordered_map<uint64_t, Piece> fresh;
        for (uint32_t actor : link.actors())
        {
            uint32_t controller = Pointer(actor) ? LoadBE32(actor + 0x1C) : 0;
            if (!Pointer(controller) || LoadBE32(controller) != BREAKABLE_VTABLE)
                continue;
            uint32_t st = StateOf(actor);
            if (!st)
                continue;
            uint64_t name = link.name(actor);
            Piece piece;
            if (auto old = g_pieces.find(name); old != g_pieces.end())
                piece = old->second;
            piece.st = st;
            fresh[name] = piece;
        }
        g_pieces.swap(fresh);
    }

    // Host, every tick: reads each breakable's stage and frame, keeps the longest frame of each stage and marks the ones
    // that cycle (a stage above 0 that comes back to 0). A stage past the last one is not used.
    void Observe()
    {
        for (auto& entry : g_pieces)
        {
            Piece& piece = entry.second;
            piece.read = false;
            if (!Pointer(piece.st))
                continue;
            uint32_t stage = LoadBE32(piece.st + STAGE_AT);
            float frame = LoadF(piece.st + FRAME_AT);
            if (stage >= STAGES || !std::isfinite(frame))
                continue;
            if (piece.lastStage > 0 && stage == 0)
                piece.cyclic = true;
            piece.lastStage = int(stage);
            piece.maxFrame[stage] = std::max(piece.maxFrame[stage], frame);
            piece.stage = stage;
            piece.frame = frame;
            piece.read = true;
        }
    }

    // Host, every SEND_MS: the cycling breakables whose frame changed since the last send (a far one is not updated by
    // the game, so it is not sent), to each client in a level.
    void Send(const mp::props::Link& link)
    {
        std::vector<std::pair<uint64_t, Piece*>> list;
        for (auto& entry : g_pieces)
        {
            Piece& piece = entry.second;
            if (!piece.cyclic || !piece.read || (piece.sent && piece.frame == piece.sentFrame))
                continue;
            list.push_back({ entry.first, &piece });
        }
        if (list.empty())
            return;
        for (auto& item : list)
        {
            item.second->sent = true;
            item.second->sentFrame = item.second->frame;
        }
        for (uint32_t slot = 1; slot < link.players && slot < mp::MAX_PLAYERS; ++slot)
        {
            if (slot == link.mySlot || !(link.inPlay & (1u << slot)))
                continue;
            for (size_t i = 0; i < list.size(); i += PER_EVENT)
            {
                size_t n = std::min<size_t>(PER_EVENT, list.size() - i);
                std::vector<uint8_t> data(5 + n * RECORD);
                Put32(data.data(), link.level);
                data[4] = uint8_t(n);
                for (size_t j = 0; j < n; ++j)
                    PutRecord(data.data() + 5 + j * RECORD, list[i + j].first, *list[i + j].second);
                mp::net::SendEvent(slot, mp::props::EVENT_PROPS, data.data(), data.size());
            }
        }
    }

    // Client, every tick: each host record not applied yet goes once, to the breakable of that name. Its stage is the
    // host's: the frame goes to the host's frame (+LEAD) when it is far off. Another stage: the frame goes to the end of
    // the stage the host has seen, so the game moves on to the next stage (a few sends bring it to the host's stage).
    void Apply(const mp::props::Link& link)
    {
        for (auto it = g_pending.begin(); it != g_pending.end();)
        {
            if (it->second.level != link.level)
            {
                it = g_pending.erase(it);
                continue;
            }
            auto found = g_pieces.find(it->first);
            if (found == g_pieces.end() || !Pointer(found->second.st))
            {
                ++it;  // not here yet (the list is made again every REBUILD_MS)
                continue;
            }
            const uint32_t st = found->second.st;
            const Record& r = it->second.r;
            uint32_t own = LoadBE32(st + STAGE_AT);
            float ownFrame = LoadF(st + FRAME_AT);
            if (own < STAGES && std::isfinite(ownFrame))
            {
                if (own == r.stage)
                {
                    if (std::fabs(ownFrame - (r.frame + LEAD)) > FRAME_SLACK)
                    {
                        StoreF(st + FRAME_AT, r.frame + LEAD);
                        if (mp::Trace())
                            Log("[mp][props] %016llX frame %.1f -> %.1f (stage %u)", (unsigned long long)it->first,
                                double(ownFrame), double(r.frame + LEAD), unsigned(own));
                    }
                }
                // Just past a change the host is about to make: waiting is enough (forcing on would go all round).
                else if (own == (r.stage + 1) % STAGES && ownFrame < AHEAD && r.frame > r.length[r.stage] - AHEAD)
                {
                }
                else if (r.length[own] > MIN_LENGTH)
                {
                    StoreF(st + FRAME_AT, r.length[own] - STAGE_END);
                    if (mp::Trace())
                        Log("[mp][props] %016llX stage %u -> %u (frame %.1f -> %.1f, the host's stage length %.1f)",
                            (unsigned long long)it->first, unsigned(own), unsigned(r.stage), double(ownFrame),
                            double(r.length[own] - STAGE_END), double(r.length[own]));
                }
            }
            it = g_pending.erase(it);
        }
    }
}

namespace mp::props
{
    bool Enabled()
    {
        static const bool on = [] {
            const char* e = getenv("CRASH_MP_PROPS");
            return !e || strcmp(e, "0");
        }();
        return on;
    }

    void Tick(const Link& link)
    {
        if (!Enabled() || (!link.host && !link.client) || !link.actors || !link.name)
            return;
        uint64_t now = mp::NowMs();
        if (g_lastRebuild == 0 || now - g_lastRebuild >= REBUILD_MS)
            Rebuild(link, now);
        if (link.host)
        {
            Observe();
            if (now - g_lastSend < SEND_MS)
                return;
            g_lastSend = now;
            if (link.inPlay)
                Send(link);
        }
        else
            Apply(link);
    }

    void Receive(const uint8_t* data, size_t size)
    {
        if (!Enabled() || size < 5)
            return;
        uint32_t level = Get32(data);
        size_t n = data[4];
        if (n > PER_EVENT || size < 5 + n * RECORD)
            return;
        for (size_t j = 0; j < n; ++j)
        {
            uint64_t name = 0;
            Record r;
            GetRecord(data + 5 + j * RECORD, name, r);
            if (r.stage >= STAGES || !std::isfinite(r.frame))
                continue;
            bool finite = true;
            for (float len : r.length)
                finite = finite && std::isfinite(len);
            if (!finite)
                continue;
            g_pending[name] = Pending{ level, r };
        }
    }

    void NewLevel(uint32_t level)
    {
        // The host's records may come before this machine loads the level (as the movers' do): only the others go.
        std::erase_if(g_pending, [&](const auto& e) { return e.second.level != level; });
        g_pieces.clear();
        g_lastRebuild = 0;
    }

    void Reloaded()
    {
        g_pieces.clear();
        g_pending.clear();
        g_lastRebuild = 0;
    }

    void SessionReset()
    {
        g_pieces.clear();
        g_pending.clear();
        g_lastRebuild = 0;
        g_lastSend = 0;
    }
}
