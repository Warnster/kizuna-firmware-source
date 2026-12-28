// dsview: draws both screens of a DS game from the DSpico's "KZR1" packets, as they arrive. The browser part of the DSi
// redraw work (docs/ds-live-view-design.md). It decodes the records described at the top of dsi/redraw/kzr.c, the same way
// as emulator/harness/kzview.cpp, and lets melonDS's emulation of the DS graphics hardware draw them. No game code runs
// here: both processors stay halted.
//
// Licence: GPL version 3 or later. It is one work with melonDS (Copyright melonDS team), which it links.
//
//   dsv_init(); then for each packet: copy it to dsv_in() (1,024 bytes) and call dsv_push(length); then dsv_step() until it
//   returns 0. 1 = a new picture is at dsv_picture(): 256 x 384 RGBA, top screen first.
//   Sound (kizuna-ds-capture ADR 0003): dsv_sound(rate) at the browser's sample rate; then after each picture
//   dsv_sound_take() samples (stereo, 16 bits, left first) are at dsv_sound_out(). dsv_sound(0) stops it again.
//
// The game's sound: the DS logs every write the game makes to the sound chip, and sends each sample (wave) the first time
// a channel plays it. Here the writes go to melonDS's sound chip at the line they were made, a frame behind the picture
// they came with (they arrive with the frame after), and the samples go where the game had them in main memory.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <vector>
#include "NDS.h"
#include "GPU.h"
#include "GPU_Soft.h"
#include "SPI_Firmware.h"
#include "SPU.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#define API extern "C" EMSCRIPTEN_KEEPALIVE
#else
#define API extern "C"
#endif
using namespace melonDS;
namespace melonDS { extern GPU3D* g_KzGxNoRun; extern void (*g_KzLineHook)(GPU*, u32); }

namespace
{
struct Ev { u32 addr, val; u8 size; };
struct Op { u32 line; u8 kind; u32 a, b, c; std::vector<u32> data; };        // kind 0 register, 1 memory copy, 2 memory fill
struct Group { std::vector<Ev> q3d; std::vector<Op> vis, vbl, pre, rows; u32 fc = 0; };   // what one frame of the game did
struct Port { u32 port, val; };
enum { DRAWN, MISSING, DAMAGED, SKIPPED, FRAME, NEEDSTART, RESTARTS, SNDGAPS, SNDLOST, SNDWAVES, NSTAT };

std::unique_ptr<NDS> ds;
std::vector<Ev> part; size_t packed; std::deque<Ev> q;                                       // 3D commands on their way to the 3D engine
std::vector<Op> lineQ; size_t lineNext = 0;
std::map<u32, std::vector<u32>> lists;
std::vector<Port> ports; std::vector<std::vector<u32>> pieces;
std::vector<u32> st; size_t at = 0;                     // records not decoded yet
std::vector<size_t> holes;                              // places in st where packets are missing
Group cur, prev; bool havePrev, resync, wait3D; u32 waited, lostWords, curV, curEarly, lastFrame; int lastSeq;
u8 in[1024]; u32 picture[256 * 384]; u32 stat[NSTAT];
u32 capturedAt = 0xFFFFFFF0u;                           // the picture number of the last frame with a display capture

/* Sound. Times are lines of the game's frame count: frame * 263 + line - 192, so frame n starts at its vertical blank. */
struct SndW { s64 at; u32 addr, val; u8 size; u32 frame; };     // frame: of the half of the log it came in
std::deque<SndW> sndRing;                               // words of streamed sound's rings ('R'), written into memory at their line
std::deque<SndW> sndQ; std::vector<u32> sndMsg; int sndSeq = -1; bool sndIn = false;
u32 sndFc = 0, sndLine = 0; double sndRate = 0;
s16 sndOut[2 * 16384]; u32 sndN = 0;

/* The sound chip's channels, which melonDS keeps private: a member pointer taken in an explicit instantiation, which
 * C++ allows (no change to melonDS). */
using SndChans = std::array<melonDS::SPUChannel, 16> melonDS::SPU::*;
SndChans SndChansOf();
template<SndChans P> struct SndChansTaker { friend SndChans SndChansOf() { return P; } };
template struct SndChansTaker<&melonDS::SPU::Channels>;

/* A sample often comes after the write that starts its note (the DS sends it in parts while the note plays; at 740 KB/s
 * a big one is complete up to 0.8 s later, kizuna-ds-capture#173). The chip has by then read the old contents of that
 * memory: its read-ahead words, and for ADPCM the start value and step from the first word, from which the whole note
 * decodes. So when a part lands in what a playing channel reads, that channel is set as if the sample had been there
 * from the note's start: its read-ahead read again, and an ADPCM channel's value and step decoded again from the
 * start to where it is. The note keeps its timing. A loop gives the same values at the same place on every pass. */
void SndLate(u32 at, u32 len)
{
    auto& chans = ds->SPU.*SndChansOf();
    const u8* ram = ds->MainRAM; u32 mask = ds->MainRAMMask;
    for (melonDS::SPUChannel& c : chans)
    {
        u32 type = (c.Cnt >> 29) & 3, total = c.LoopPos + c.Length;
        if (!(c.Cnt & (1u << 31)) || c.KeyOn || type == 3 || total < 16 || (c.SrcAddr >> 24) != 2) continue;
        u32 src = c.SrcAddr & mask;
        if (at >= src + total || at + len <= src) continue;
        auto rd32 = [&](u32 off) { u32 v; memcpy(&v, ram + ((src + off) & mask), 4); return v; };
        // the read-ahead: word j back from the next one holds offset FIFOReadOffset - 4(j + 1), unless the read-ahead
        // has already gone round the loop (it is then behind where the channel plays), where those below the loop's
        // start are the sample's last words
        s32 playing = c.Pos < 0 ? 0 : type == 0 ? c.Pos : type == 1 ? 2 * c.Pos : c.Pos >> 1;
        bool round = (s32)c.FIFOReadOffset < playing;
        for (u32 j = 0; j < 8; j++)
        {
            s32 off = (s32)c.FIFOReadOffset - 4 * (s32)(j + 1);
            if (round && off < (s32)c.LoopPos) off += total - c.LoopPos;
            if (off >= 0 && off < (s32)total) c.FIFO[(c.FIFOWritePos - 1 - j) & 7] = rd32(off);
        }
        if (type != 2 || c.Pos < 0) continue;
        u32 head = rd32(0);
        s32 val = (s16)(head & 0xFFFF), idx = (head >> 16) & 0x7F; if (idx > 88) idx = 88;
        s32 valLoop = val, idxLoop = idx; u8 byte = 0;
        for (s32 p = 8; p <= c.Pos; p++)                // as melonDS's NextSample_ADPCM, without the loop's jump
        {
            byte = ram[(src + (p >> 1)) & mask]; if (p & 1) byte >>= 4;
            u16 t = melonDS::SPUChannel::ADPCMTable[idx], diff = t >> 3;
            if (byte & 1) diff += t >> 2;
            if (byte & 2) diff += t >> 1;
            if (byte & 4) diff += t;
            if (byte & 8) { val -= diff; if (val < -0x7FFF) val = -0x7FFF; } else { val += diff; if (val > 0x7FFF) val = 0x7FFF; }
            idx += melonDS::SPUChannel::ADPCMIndexTable[byte & 7]; if (idx < 0) idx = 0; else if (idx > 88) idx = 88;
            if (p == (s32)(c.LoopPos << 1)) { valLoop = val; idxLoop = idx; }
        }
        c.ADPCMVal = val; c.ADPCMIndex = idx; c.ADPCMValLoop = valLoop; c.ADPCMIndexLoop = idxLoop; c.ADPCMCurByte = byte;
        if (c.Pos >= 8) c.CurSample = (s16)val;
    }
}

/* One message of the DS's sound stream, once all its words are here (dsi/redraw/kzsnd.c). */
void SndMessage(const std::vector<u32>& m)
{
    u32 k = m[0] >> 24, n = m[0] & 0xFFFF;
    if (k == 'S')                                       // writes: frame, line, lost, then key and value pairs
    {
        stat[SNDLOST] += m[3];
        for (u32 j = 0; j < n; j++)
        {
            u32 key = m[4 + 2 * j], off = key & 0x3FF, size = (key >> 10) & 3;
            if (off >= 0x120 || size == 3) continue;
            sndQ.push_back({ (s64)m[1] * 263 + (key >> 12) - 192, 0x04000400 + off, m[5 + 2 * j], (u8)(1 << size), m[1] });
        }
    }
    else if (k == 'U')                                  // the sound chip's registers, when the stream starts again
        for (u32 j = 0; j < 72; j++) sndQ.push_back({ (s64)m[1] * 263 + m[2] - 192, 0x04000400 + 4 * j, m[3 + j], 4, m[1] });
    else if (k == 'R')                                  // part of a streamed sound's ring, read by the DS at a line: the
    {                                                   // game rewrites the ring soon after it plays, so not before then
        s64 when = (s64)m[1] * 263 + m[2] - 192;
        for (u32 j = 0; j < n; j++) sndRing.push_back({ when, m[3] + 4 * j, m[4 + j], 0, m[1] });
    }
    else if (k == 'A')                                  // part of a sample: address, size, offset of this part, check
    {
        u32 at = (m[1] + m[3]) & ds->MainRAMMask & ~3u;
        if (at + 4 * n <= ds->MainRAMMask + 1) { memcpy(ds->MainRAM + at, &m[5], 4 * n); SndLate(at, 4 * n); }
        if (!m[3]) stat[SNDWAVES]++;
    }
}
u32 SndNeed(u32 h) { u32 k = h >> 24, n = h & 0xFFFF; return k == 'S' ? 4 + 2 * n : k == 'U' ? 75 : k == 'A' ? 5 + n : k == 'R' ? 4 + n : 0; }
/* A 'D' record of mode 0xFD: three words of the sound stream, numbered, the first of a message marked. */
void SndRecord(u32 h, const u32* p)
{
    int seq = h & 0x7FFF;
    if (sndSeq >= 0 && seq != ((sndSeq + 1) & 0x7FFF)) { stat[SNDGAPS]++; sndIn = false; }
    sndSeq = seq;
    if (h & 0x8000) { sndMsg.clear(); sndIn = true; }
    if (!sndIn) return;
    sndMsg.insert(sndMsg.end(), p, p + 3);
    u32 want = SndNeed(sndMsg[0]);
    if (!want || want > 4 + 2 * 4096) { sndIn = false; return; }
    if (sndMsg.size() >= want) { SndMessage(sndMsg); sndIn = false; }
}
/* Plays the writes due by now: during the picture of frame n, the game's frame n - 1, which came in with frame n (the
 * writes of frame n wait for the next picture, even when they are here already). */
void SndRun()
{
    s64 now = ((s64)sndFc - 1) * 263 + sndLine++;
    while (!sndQ.empty() && sndQ.front().at <= now && sndQ.front().frame < sndFc)
    {
        const SndW& w = sndQ.front();
        if (w.size == 4) ds->SPU.Write32(w.addr, w.val); else if (w.size == 2) ds->SPU.Write16(w.addr, (u16)w.val); else ds->SPU.Write8(w.addr, (u8)w.val);
        sndQ.pop_front();
    }
    while (!sndRing.empty() && sndRing.front().at <= now && sndRing.front().frame < sndFc)
    {
        const SndW& w = sndRing.front(); u32 at = w.addr & ds->MainRAMMask & ~3u;
        memcpy(ds->MainRAM + at, &w.val, 4);
        sndRing.pop_front();
    }
    if (sndQ.size() > 200000) sndQ.clear();             // nothing has been drawn for a long time
    if (sndRing.size() > 200000) sndRing.clear();
}
void SndTake()                                          // the sound of the frame just run
{
    if (!sndRate) { s16 skip[2 * 2048]; while (ds->SPU.ReadOutput(skip, 2048) == 2048) {} return; }
    sndN += ds->SPU.ReadOutput(sndOut + 2 * sndN, 8192 - sndN);
}

bool Is3D(u32 a) { return (a >= 0x04000060 && a < 0x04000064) || (a >= 0x04000320 && a < 0x040006A4); }
bool IsDisplayReg(u32 a)
{
    u32 o = a & 0x1FFF;
    if (o < 0x70 && !(o >= 4 && o < 6) && !(o >= 0x60 && o < 0x64)) return true;
    if (o >= 0x1000 && o < 0x1070 && !(o >= 0x1004 && o < 0x1008)) return true;
    if (o >= 0x240 && o < 0x24A && o != 0x247) return true;                         // video memory bank control
    return o == 0x304 || o == 0x305;                                                // power control
}
bool IsPicture(u32 a, u32 bytes) { return a >= 0x05000000 && a < 0x08000000 && bytes <= 0xA4000; }
void Write(u32 a, u32 v, u32 size) { if (size == 4) ds->ARM9Write32(a, v); else if (size == 2) ds->ARM9Write16(a, (u16)v); else ds->ARM9Write8(a, (u8)v); }
void Apply(const Op& o)
{
    if (o.kind == 0) Write(o.a, o.b, o.c);
    else if (o.kind == 1) for (u32 k = 0; k + 1 < o.c; k += 2) ds->ARM9Write16(o.a + k, (u16)(o.data[k >> 2] >> (k & 2 ? 16 : 0)));
    else for (u32 k = 0; k < o.c; k += o.data[0]) Write(o.a + k, o.b, o.data[0]);
}
void LineHook(GPU* g, u32 line)
{
    if (g != &ds->GPU) return;
    if (g->CaptureEnable) capturedAt = stat[DRAWN];
    SndRun();
    while (lineNext < lineQ.size() && (int)lineQ[lineNext].line + 1 <= (int)line) Apply(lineQ[lineNext++]);
}
void Pump()                                             // feeds the 3D engine up to the end of its frame
{
    auto& g = ds->GPU.GPU3D;
    for (;;)
    {
        while (!g.CmdPIPE.IsEmpty() && !g.FlushRequest) g.ExecuteCommand();
        if (q.empty() || g.FlushRequest || !g.CmdPIPE.IsEmpty()) break;
        Ev e = q.front(); q.pop_front();
        if (e.size == 4) g.Write32(e.addr, e.val); else if (e.size == 2) g.Write16(e.addr, (u16)e.val); else g.Write8(e.addr, (u8)e.val);
    }
}
u32 PortAt(const Port& w) { u32 x = w.val + (w.val << 5); x += x >> 17 | x << 15; x += x << 9; return x >> 20 ^ w.port << 5; }
void Keep(const u8* d)
{
    u32 w[64], a = 64, b = 0; memcpy(w, d, 256);
    for (u32 x : w) { a = x + (a << 1 | a >> 31); b += a; }
    pieces[(b * 0x85EBCA6Bu) >> 20].assign(w, w + 64);
}

/* Length in words of the record that starts with h, 0 if there is no such record. */
u32 Need(u32 h)
{
    u32 n = h & 0xFFFF;
    switch (h >> 24)
    {
    case 'J': case 'K': case 'V': return 1;
    case 'N': case 'B': case 'W': case 'R': case 'F': return 2;
    case 'P': case 'D': return 4;
    case 'C': return 1 + n;
    case 'L': return 2 + n;
    case 'H': return 3 + n;
    case 'M': case 'Q': return 2 + ((n + 3) >> 2);
    }
    return 0;
}
/* A frame mark whose number follows the last one (or any number), with records behind it that make sense. */
bool FrameMark(size_t i, bool any = false)
{
    if (st[i] != 0x46000000u || (!any && lastFrame && st[i + 1] - lastFrame - 1 > 36000) || st[i + 1] >= 0x01000000u) return false;
    for (int n = 0; n < 8 && i < st.size(); n++) { u32 k = Need(st[i]); if (!k) return false; i += k; }
    return true;
}
/* The DS's 'resend starts' mark ('D' 0xFE, 0: sent when a page connects in the middle of a game), with records behind it
 * that make sense. */
bool ResendMark(size_t i)
{
    for (int n = 0; n < 8 && i < st.size(); n++) { u32 k = Need(st[i]); if (!k) return false; i += k; }
    return true;
}
/* Three marks in a row that count up from a number long gone: the DS started again. */
bool Earlier(size_t i)
{
    if (!lastFrame || i + 2 > st.size() || st[i + 1] + 60 > lastFrame || !FrameMark(i, true)) return false;
    size_t end = holes.empty() ? st.size() : holes[0]; u32 f = st[i + 1]; int seen = 1;
    while (i < end && seen < 3) { u32 k = Need(st[i]); if (!k) return false; i += k; if (i + 1 < end && st[i] == 0x46000000u) { if (st[i + 1] != ++f) return false; seen++; } }
    return seen == 3;
}
/* Queues 3D commands, whole ones only. Each word names its command's port, so a command that stops short (a packet is
 * missing, or a kept word is not up to date yet) shows. The 3D engine only counts words: one too few, and it would take
 * every later word for another one, for good. */
u32 Words(u32 port)                                     // GBATEK "DS 3D Geometry Commands"
{
    static const u8 n[] = { 1,0,1,1,1,0,16,12,16,12,9,3,3,0,0,0,  1,1,1,2,1,1,1,1,1,1,1,1,0,0,0,0,  1,1,1,1,32,0,0,0 };   // from 0x440
    if (port >= 0x440 && port < 0x4E0) return n[(port - 0x440) >> 2];
    return port == 0x500 || port == 0x540 || port == 0x580 || port == 0x5C8 ? 1 : port == 0x5C0 ? 3 : port == 0x5C4 ? 2 : 0;
}
void Queue3D(const Ev& e)
{
    u32 port = e.addr & 0xFFF;
    if (port < 0x400 || port >= 0x600) { q.push_back(e); return; }                      // a register, not a command
    if (port < 0x440)                                   // four commands in a word, then the words they take
    {
        if (part.empty() || part[0].addr != 0x04000400)
        {
            part.clear(); packed = 1;
            for (int s = 0; s < 32; s += 8) packed += Words(0x400 + ((e.val >> s & 0xFF) << 2));
        }
        part.push_back({ 0x04000400, e.val, 4 });
        if (part.size() < packed) return;
    }
    else
    {
        if (!part.empty() && part[0].addr != e.addr) part.clear();
        part.push_back(e);
        if (part.size() < Words(port)) return;
    }
    q.insert(q.end(), part.begin(), part.end()); part.clear();
}
/* Draws group g. The writes of the vertical blank after it are in prev already. */
void Draw(Group g)
{
    for (auto& e : g.q3d) Queue3D(e);
    // Settings read at the vertical blank that no logged write explains were made some time in this frame. If the game's
    // logged writes also touched the place, the reading only says how the frame ended.
    for (auto& o : g.pre)
    {
        bool logged = false;
        for (auto& w : g.vis) if ((w.kind == 0) == (o.kind == 0) && w.a < o.a + o.c && o.a < w.a + w.c) { logged = true; break; }
        if (!logged) Apply(o); else { o.line = 191; g.vis.push_back(std::move(o)); }
    }
    Pump();
    if (!g.rows.empty())                                // the hardware's rows first at each line's end, then the program's writes
    {
        std::vector<Op> m = std::move(g.rows); for (auto& o : g.vis) m.push_back(std::move(o));
        std::stable_sort(m.begin(), m.end(), [](const Op& x, const Op& y) { return (int)x.line < (int)y.line; });
        g.vis = std::move(m);
    }
    lineQ = std::move(g.vis); for (auto& o : prev.vbl) lineQ.push_back(std::move(o)); prev.vbl.clear();
    lineNext = 0; sndFc = g.fc; sndLine = 0; ds->RunFrame(); SndTake();
    for (int extra = 0; extra < 4; extra++)             // a missed frame mark: more than one 3D frame in this group
    {
        if (std::none_of(q.begin(), q.end(), [](const Ev& e) { return e.addr == 0x04000540; })) break;
        Pump(); ds->RunFrame(); SndTake();
    }
    while (lineNext < lineQ.size()) Apply(lineQ[lineNext++]);
    lineQ.clear(); lineNext = 0;
    void* t = nullptr; void* b = nullptr;
    // A game that uses display capture shows on one screen a copy of a picture of the frame before: 5 bits a colour,
    // where the 3D engine drew 6. Mario Kart's fly-over swaps its 3D between the screens every frame, so each screen
    // alternates between the two depths, which a computer screen shows as a 30 Hz flicker (a DS screen hides it).
    // While a game captures, both screens are shown at 5 bits (kizuna-ds-capture#33).
    bool five = stat[DRAWN] - capturedAt < 8;
    if (ds->GPU.GetFramebuffers(&t, &b) && t && b)
        for (int s = 0; s < 2; s++)
        {
            const u32* f = (const u32*)(s ? b : t); u32* o = picture + s * 49152;
            for (int n = 0; n < 49152; n++)
            {
                u32 c = f[n];
                if (five) { c &= 0xF8F8F8u; c |= c >> 5 & 0x070707u; }
                o[n] = 0xFF000000u | (c & 0xFF) << 16 | (c & 0xFF00) | (c >> 16 & 0xFF);
            }
        }
    stat[DRAWN]++; stat[FRAME] = g.fc;
}
void Place(Op op)
{
    // Writes made while the game drew lines 0-191 wait for the same line of this frame; writes of the vertical blank belong
    // to the blank of the frame before; the frame comparison's results (tag 0x200) go just before this frame.
    if (curV < 192) { op.line = curV - curEarly; cur.vis.push_back(std::move(op)); }
    else if (curV == 0x200) cur.pre.push_back(std::move(op));
    else if (curV != 0xFFFF && !cur.vis.empty()) { op.line = curV; cur.vis.push_back(std::move(op)); }
    else { op.line = curV == 0xFFFF ? 192 : curV; cur.vbl.push_back(std::move(op)); }
}
/* One record of n words; false if it cannot be right. */
bool Record(const u32* r, u32 n)
{
    u32 h = r[0], k = h >> 24; const u32* p = r + 1;
    switch (k)
    {
    case 'L': { auto& v = lists[p[0]]; v.assign(p + 1, r + n); for (u32 w : v) cur.q3d.push_back({ 0x04000400, w, 4 }); break; }
    case 'R': { auto it = lists.find(p[0]); if (it != lists.end() && it->second.size() == (h & 0xFFFF)) for (u32 w : it->second) cur.q3d.push_back({ 0x04000400, w, 4 }); break; }
    case 'C': for (u32 i = 1; i < n; i++) cur.q3d.push_back({ 0x04000400, r[i], 4 }); break;
    case 'N': { Port w = { h & 0x7F, p[0] }; ports[PortAt(w)] = w; cur.q3d.push_back({ 0x04000400 | w.port << 2, w.val, 4 }); break; }
    case 'K': case 'J': for (int s = k == 'K' ? 12 : 0; s >= 0; s -= 12) { const Port& w = ports[(h >> s) & 0xFFF]; cur.q3d.push_back({ 0x04000400 | w.port << 2, w.val, 4 }); } break;
    case 'W':
    {
        u32 size = (h >> 16) & 0xFF, a = 0x04000000 | (h & 0xFFFF), v = p[0];
        if (size != 1 && size != 2 && size != 4) return false;
        if (size < 4) v &= (1u << (8 * size)) - 1;
        if (Is3D(a)) cur.q3d.push_back({ a, v, (u8)size }); else if (IsDisplayReg(a)) Place({ 0, 0, a, v, size, {} });
        break;
    }
    case 'B': if (!IsPicture(p[0], 256)) return false; Place({ 0, 1, p[0], 0, 256, pieces[h & 0xFFF] }); break;
    case 'M': case 'Q':
    {
        u32 bytes = h & 0xFFFF, dst = p[0]; if (!IsPicture(dst, bytes)) return false;
        if (k == 'Q') for (u32 o = -dst & 255; o + 256 <= bytes; o += 256) Keep((const u8*)(p + 1) + o);
        Place({ 0, 1, dst, 0, bytes, std::vector<u32>(p + 1, r + n) }); break;
    }
    case 'P': { u32 unit = (h >> 16) & 0xFF; if ((unit != 2 && unit != 4) || !IsPicture(p[0], p[1])) return false; Place({ 0, 2, p[0], p[2], p[1], { unit } }); break; }
    case 'H':
    {
        u32 dst = p[0], ctrl = p[1], unit = ctrl & (1u << 26) ? 4 : 2, count = ctrl & 0x1FFFFF, dm = (ctrl >> 21) & 3, first = curV < 192 ? curV : 0;
        if (dst >> 24 != 4 || (u64)(192 - first) * count * unit > 4ull * (n - 3)) return false;
        const u8* d8 = (const u8*)(p + 2);
        for (u32 l = first, i = 0; l < 192; l++) for (u32 c = 0; c < count; c++, i++) { u32 v = 0; memcpy(&v, d8 + i * unit, unit); cur.rows.push_back({ l, 0, dst + (dm == 2 ? 0 : c * unit), v, unit, {} }); }
        break;
    }
    case 'V': curV = h & 0x3FF; curEarly = (h >> 10) & 1; break;
    case 'D': if (((h >> 16) & 0xFF) == 0xFD) SndRecord(h, p); break;
    }
    return true;
}
/* Something is missing. What did arrive of the frame in progress still counts, except its 3D: half a frame of that would
 * shift every command after it. */
void Broken()
{
    for (auto* l : { &prev.vbl, &prev.pre, &prev.vis, &cur.vbl, &cur.pre, &cur.vis }) for (auto& o : *l) Apply(o);
    cur = Group(); prev = Group(); havePrev = false; curV = 0xFFFF; q.clear(); part.clear(); resync = wait3D = true; stat[SKIPPED]++;
    // The 3D engine may be in the middle of a command. Left like that it would take every later word for another one.
    auto& g = ds->GPU.GPU3D;
    g.CmdFIFO.Clear(); g.CmdPIPE.Clear(); g.CmdStallQueue.Clear();
    g.NumCommands = g.CurCommand = g.ParamCount = g.TotalParams = g.ExecParamCount = 0;
}
}

API void dsv_reset()
{
    melonDS::g_KzGxNoRun = nullptr; melonDS::g_KzLineHook = nullptr;
    NDSArgs args {}; args.Firmware = Firmware(0); args.JIT = std::nullopt; if (sndRate) args.OutputSampleRate = sndRate;
    ds = std::make_unique<NDS>(std::move(args), nullptr);
    ds->SetRenderer(std::make_unique<SoftRenderer>(*ds));
    ds->Reset(); ds->Start();
    ds->ARM9Write32(0x02000000, 0xEAFFFFFE);            // "b .", should one ever wake
    ds->ARM9.JumpTo(0x02000000); ds->ARM7.JumpTo(0x02000000);
    ds->IME[0] = ds->IME[1] = 0; ds->IE[0] = ds->IE[1] = 0;
#ifndef DSV_NO_HALT
    ds->ARM9.Halt(1); ds->ARM7.Halt(1);
#endif
    // Both screen engines on, as in a running game. melonDS ignores palette and sprite-table writes to an engine that is off,
    // and a page that joins in the middle gets the game's power setting only after the palettes: they were lost, so text
    // boxes stayed black and a screen stayed blank until the game changed them (kizuna-ds-capture#151).
    ds->ARM9Write16(0x04000304, 0x820F);
    ds->SPU.SetPowerCnt(1);                             // the sound chip's power (POWCNT2), which only the halted ARM7 would set
    ds->SPU.SetApplyBias(false);                        // as a DSi plays a DS game: no SOUNDBIAS offset (an unset one would clip)
    melonDS::g_KzGxNoRun = &ds->GPU.GPU3D;              // the 3D engine only moves when we feed it
    melonDS::g_KzLineHook = LineHook;
    q.clear(); part.clear(); lineQ.clear(); lineNext = 0; lists.clear(); st.clear(); at = 0; holes.clear(); cur = Group(); prev = Group();
    ports.resize(4096); for (u32 i = 0; i < 4096; i++) ports[i] = { i >> 5, 0 };         // before anything is kept: a 0 for that port
    pieces.assign(4096, std::vector<u32>(64));
    havePrev = resync = wait3D = false; capturedAt = 0xFFFFFFF0u; curV = 0xFFFF; curEarly = waited = lostWords = 0; lastFrame = 0; lastSeq = -1;
    memset(stat, 0, sizeof stat); memset(picture, 0, sizeof picture);
    sndQ.clear(); sndRing.clear(); sndMsg.clear(); sndSeq = -1; sndIn = false; sndN = 0;
}
API u8* dsv_in() { return in; }
API u32* dsv_picture() { return picture; }
API u32* dsv_stats() { return stat; }                   // pictures drawn, packets missing, damaged, frames skipped, game's frame number, joined late, DS restarts

/* The DS started again: none of what we kept is true any more. */
void Restart()
{
    u32 missing = stat[MISSING], damaged = stat[DAMAGED], restarts = stat[RESTARTS] + 1; dsv_reset();
    stat[MISSING] = missing; stat[DAMAGED] = damaged; stat[RESTARTS] = restarts;
}
API void dsv_push(u32 len)
{
    u32 magic; u16 seq, words; memcpy(&magic, in, 4); memcpy(&seq, in + 4, 2); memcpy(&words, in + 6, 2);
    if (len < 8 || len > 1024 || magic != 0x31525A4B || len != 8u + 4 * words) { stat[DAMAGED]++; return; }
    if (seq == 0 && lastSeq >= 0 && lastSeq != 0xFFFF) Restart();
    if (at > (1u << 16)) { st.erase(st.begin(), st.begin() + at); for (auto& x : holes) x -= at; at = 0; }
    if (lastSeq < 0 && seq != 0) { stat[NEEDSTART] = 1; resync = true; }                 // we joined after the start
    else if (lastSeq >= 0 && seq != ((lastSeq + 1) & 0xFFFF)) { u32 gap = (seq - lastSeq - 1) & 0xFFFF; if (gap < 0x8000) stat[MISSING] += gap; holes.push_back(st.size()); }
    lastSeq = seq; size_t n = st.size(); st.resize(n + words); memcpy(&st[n], in + 8, 4 * words);
}
API int dsv_step()
{
    for (;;)
    {
        size_t end = holes.empty() ? st.size() : holes[0];
        if (resync)
        {
            // look a little ahead: the check of a frame mark wants to see what follows it
            size_t from = at;
            // ... or at the DS's 'resend starts' mark, when a page joins in the middle (seen before any frame mark): the resend
            // begins with the screen settings, which come before its first frame mark (kizuna-ds-capture#151)
            while (at + 2 <= end && !(st[at] == 0x46000000u && at + 64 <= end && (FrameMark(at) || Earlier(at))) && !(st[at] == 0x46000000u && at + 64 > end)
                   && !(!lastFrame && st[at] == 0x44FE0000u && at + 64 <= end && ResendMark(at))) at++;
            if ((lostWords += at - from) > 60000) lastFrame = 0;         // about a second: the number we go by may be the damaged one
            bool more = at + 64 > end;
            if (more && holes.empty()) return 0;
            if (more) { at = end; holes.erase(holes.begin()); continue; }
            if (Earlier(at))                            // the first packets after a restart were lost
            {
                std::vector<u32> rest(st.begin() + at, st.end()); std::vector<size_t> h = holes; int seq = lastSeq;
                for (auto& x : h) x -= at;
                Restart(); st = std::move(rest); holes = std::move(h); lastSeq = seq; resync = true; stat[NEEDSTART] = 1; continue;
            }
            if (st[at] == 0x44FE0000u) { resync = false; lostWords = 0; continue; }   // take all of the resend, from its mark on
            resync = false; lostWords = 0; lastFrame = st[at + 1]; at += 2; continue;
        }
        u32 n = at < end ? Need(st[at]) : 1;
        if (!n) { stat[DAMAGED]++; Broken(); at++; continue; }
        if (at + n > end)
        {
            if (holes.empty()) return 0;
            at = end; holes.erase(holes.begin()); Broken(); continue;
        }
        const u32* r = &st[at]; at += n;
        if (r[0] >> 24 != 'F') { if (!Record(r, n)) { stat[DAMAGED]++; Broken(); } continue; }
        cur.fc = lastFrame = r[1]; curV = 0xFFFF;
        if (wait3D)                                     // 3D starts again behind the game's next buffer swap, where a command ends
        {
            auto s = std::find_if(cur.q3d.begin(), cur.q3d.end(), [](const Ev& e) { return e.addr == 0x04000540; });
            wait3D = s == cur.q3d.end() && ++waited < 30;
            cur.q3d.erase(cur.q3d.begin(), s == cur.q3d.end() ? s : s + 1);
            if (!wait3D) waited = 0;
        }
        if (!havePrev) { for (auto& o : cur.vbl) Apply(o); cur.vbl.clear(); prev = std::move(cur); cur = Group(); havePrev = true; continue; }
        Group g = std::move(prev); prev = std::move(cur); cur = Group();
        Draw(std::move(g)); return 1;
    }
}
API void dsv_init() { dsv_reset(); }
API void dsv_sound(double rate) { sndRate = rate > 8000 && rate < 200000 ? rate : 0; if (ds) ds->SPU.SetOutputSampleRate(sndRate ? sndRate : 48000); sndN = 0; }
API s16* dsv_sound_out() { return sndOut; }
API u32 dsv_sound_take() { u32 n = sndN; sndN = 0; return n; }
