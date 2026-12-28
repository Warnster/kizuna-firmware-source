#ifdef KZ_REDRAW
#include "common.h"
#include "cache.h"
#include "kzSound.h"

#define REG32(a)    (*(volatile u32*)(a))
#define REG8(a)     (*(volatile u8*)(a))

/* Kizuna game sound, the loader's part (kzSound.h). Written from GBATEK (instruction encodings); no SDK code. */

extern "C" const u32 kzSound7[], kzSound7End[];

#define IMAGE_WORDS     0x800                   // 8 KB: the logger and about 200 trampolines (games have 66 to 70 stores)
#define TRAMP_WORDS     12                      // the most one trampoline takes
#define SOUND_LO        0x04000400u
#define SOUND_HI        0x04000520u

static u32 sKzSnd[IMAGE_WORDS];
static u32 sKzSndWords;

static inline u32 ror(u32 v, u32 r) { return r ? (v >> r) | (v << (32 - r)) : v; }
static inline u32 dpImm(u32 ins) { return ror(ins & 0xFF, ((ins >> 8) & 15) * 2); }

/// A pre-indexed STR/STRB/STRH with an immediate offset and no writeback: its base, offset and size code (0: byte,
/// 1: halfword, 2: word). As store() in snd7find.py.
static bool decodeStore(u32 ins, u32& base, int& offset, u32& size)
{
    if ((ins >> 28) == 15)
        return false;
    if ((ins & 0x0E500000) == 0x04000000 || (ins & 0x0E500000) == 0x04400000)
    {
        if (!((ins >> 24) & 1) || ((ins >> 21) & 1))
            return false;
        int off = ins & 0xFFF;
        offset = ((ins >> 23) & 1) ? off : -off;
        base = (ins >> 16) & 15;
        size = ((ins >> 22) & 1) ? 0 : 2;
        return true;
    }
    if ((ins & 0x0E5000F0) == 0x004000B0)
    {
        if (!((ins >> 24) & 1) || ((ins >> 21) & 1))
            return false;
        int off = ((ins >> 4) & 0xF0) | (ins & 15);
        offset = ((ins >> 23) & 1) ? off : -off;
        base = (ins >> 16) & 15;
        size = 1;
        return true;
    }
    return false;
}

enum BaseKind { KIND_NONE, KIND_LIT, KIND_IO, KIND_PART };

/// What register \p reg holds just before word \p i: a literal, 0x04000000 + channel * 16 + add (IO), or channel * 16 +
/// add with 0x04000000 still to come (PART). As base_kind() in snd7find.py. A wrong answer costs only a harmless patch:
/// the logger checks each address as the store happens. r4-r11 keep their value across calls, so for them the look-back
/// goes past bl as far as the function's start (its push), up to 200 words (#147).
static BaseKind baseKind(const u32* words, u32 count, u32 i, u32 reg, u32 depth, u32& value)
{
    bool far = reg >= 4 && reg <= 11;
    int back = far ? 200 : 14;
    for (int k = (int)i - 1; k >= 0 && k > (int)i - back; k--)
    {
        u32 ins = words[k];
        u32 rd = (ins >> 12) & 15;
        if ((ins & 0x0F7F0000) == 0x051F0000 && rd == reg)                 // LDR rd, [pc, #x]
        {
            int off = ins & 0xFFF;
            if (!((ins >> 23) & 1))
                off = -off;
            int j = k + 2 + off / 4;
            if (off % 4 != 0 || j < 0 || (u32)j >= count)
                return KIND_NONE;
            value = words[j];
            return KIND_LIT;
        }
        if (((ins & 0x0FE00000) == 0x02800000 || (ins & 0x0FE00000) == 0x02400000) && rd == reg && dpImm(ins) < 0x100)
        {                                                                   // ADD / SUB rd, rn, #small with rn a literal
            u32 inner = 0;
            if (depth < 3 && baseKind(words, count, k, (ins >> 16) & 15, depth + 1, inner) == KIND_LIT)
            {
                value = ((ins >> 22) & 1) ? inner - dpImm(ins) : inner + dpImm(ins);
                return KIND_LIT;
            }
        }
        if ((ins & 0x0FE00000) == 0x02800000 && rd == reg)                 // ADD rd, rn, #imm
        {
            u32 imm = dpImm(ins), rn = (ins >> 16) & 15;
            if (imm != 0x400 && imm != 0x500 && imm != 0x04000000)
                return KIND_NONE;
            u32 inner = 0;
            BaseKind kb = depth < 3 ? baseKind(words, count, k, rn, depth + 1, inner) : KIND_NONE;
            u32 add = (kb == KIND_IO || kb == KIND_PART) ? inner : 0;      // else rn is channel * 16
            bool io = imm == 0x04000000 || kb == KIND_IO;
            value = add + (imm == 0x04000000 ? 0 : imm);
            return io ? KIND_IO : KIND_PART;
        }
        if ((ins & 0x0FE00FF0) == 0x00800200 && rd == reg)                 // ADD rd, rn, rm, LSL #4
        {
            u32 inner = 0;
            BaseKind kb = depth < 2 ? baseKind(words, count, k, (ins >> 16) & 15, depth + 1, inner) : KIND_NONE;
            if (kb == KIND_LIT && inner >= SOUND_LO && inner < SOUND_HI)
            {
                value = inner - 0x04000000;
                return KIND_IO;
            }
            return KIND_NONE;
        }
        if (rd == reg && ((ins & 0x0C000000) == 0x00000000 || (ins & 0x0C000000) == 0x04000000)
            && !((ins & 0x0E000090) == 0x00000090)
            && !(((ins >> 20) & 1) == 0 && (ins & 0x0C000000) == 0x04000000)
            && (ins & 0x0D900000) != 0x01100000)
            return KIND_NONE;                                               // rd written by something else
        if ((ins & 0x0FFFFFF0) == 0x012FFF10 || ((ins & 0x0F000000) == 0x0B000000 && !far))
            return KIND_NONE;                                               // bx / bl: stop
        if (far && ((ins & 0x0FFF0000) == 0x092D0000 || (ins & 0x0FFF8000) == 0x08BD8000))
            return KIND_NONE;                                               // push: the function's start; pop {.., pc}
    }
    return KIND_NONE;
}

/// Puts \p reg (as it was when the trampoline saved r0-r3, r12 and lr) into \p dst.
static u32 fetchReg(u32 dst, u32 reg)
{
    int slot = reg <= 3 ? (int)reg : reg == 12 ? 4 : reg == 14 ? 5 : -1;
    if (slot >= 0)
        return 0xE59D0000 | (dst << 12) | (slot * 4);                       // ldr dst, [sp, #slot * 4]
    return 0xE1A00000 | (dst << 12) | reg;                                  // mov dst, reg
}

static inline u32 branch(u32 cond, u32 link, u32 at, u32 to)
{
    return cond | (link ? 0x0B000000 : 0x0A000000) | (((to - at - 8) >> 2) & 0xFFFFFF);
}

/// Builds the trampoline for the store \p ins that runs at \p final and patches \p word, if it can.
static bool hook(u32* word, u32 final, u32 ins, u32 base, int offset, u32 size)
{
    u32 value = (ins >> 12) & 15;
    if (value == 13 || value == 15 || base == 13 || base == 15)
        return false;
    if (sKzSndWords + TRAMP_WORDS > IMAGE_WORDS)
        return false;
    u32* t = &sKzSnd[sKzSndWords];
    u32 at = KZ_SND7_ARM7_ADDRESS + sKzSndWords * 4;
    u32 n = 0;
    t[n++] = ins;                                                           // the game's store, as it was
    t[n++] = 0xE92D500F;                                                    // stmfd sp!, {r0-r3, r12, lr}
    t[n++] = fetchReg(1, value);
    t[n++] = fetchReg(0, base);
    u32 mag = offset < 0 ? -offset : offset, op = offset < 0 ? 0xE2400000 : 0xE2800000;   // sub / add r0, r0, #imm
    if (mag & 0xFF)
        t[n++] = op | (0 << 16) | (0 << 12) | (mag & 0xFF);
    if (mag & 0xF00)
        t[n++] = op | (0xC << 8) | ((mag >> 8) & 0xF);                    // 0xF00 range: imm8 rotated right by 24
    t[n++] = 0xE3A02000 | size;                                             // mov r2, #size
    t[n] = branch(0xE0000000, 1, at + n * 4, KZ_SND7_ARM7_ADDRESS); n++;    // bl kzSnd7Log
    t[n++] = 0xE8BD500F;                                                    // ldmfd sp!, {r0-r3, r12, lr}
    t[n] = branch(0xE0000000, 0, at + n * 4, final + 4); n++;               // back to the game
    sKzSndWords += n;
    *word = branch(ins & 0xF0000000, 0, final, at);                         // b<cond> trampoline
    return true;
}

/// Looks through one block of ARM7 code (\p words in main memory, run from \p runAt) and hooks every sound store.
static u32 hookBlock(u32* words, u32 count, u32 runAt)
{
    u32 hooked = 0;
    for (u32 i = 0; i < count; i++)
    {
        u32 ins = words[i], base, size;
        int offset;
        if (!decodeStore(ins, base, offset, size) || base == 15)
            continue;
        u32 v = 0;
        BaseKind kb = baseKind(words, count, i, base, 0, v);
        bool sound = (kb == KIND_LIT && v + offset >= SOUND_LO && v + offset < SOUND_HI)
            || (kb == KIND_IO && v + offset >= 0x400 && v + offset < 0x520);
        if (sound && hook(&words[i], runAt + i * 4, ins, base, offset, size))
            hooked++;
    }
    return hooked;
}

u32 kzSoundPatchArm7(const nds_header_ntr_t* romHeader)
{
    const u32 count = kzSound7End - kzSound7;
    for (u32 i = 0; i < count; i++)
        sKzSnd[i] = kzSound7[i];
    sKzSndWords = (count + 7) & ~7u;
    u32 lo = romHeader->arm7LoadAddress, size = romHeader->arm7Size, hi = lo + size;
    u32* w = (u32*)lo;
    // The SDK's autoload table, as in arm7_blocks() of snd7find.py: (list start, list end, first source) in the first
    // 2 KB, entries of 12 bytes (dst, size, bss) or, in the TWL SDK, 16. The code before the first source runs where it is.
    u32 hooked = 0;
    bool table = false;
    for (u32 i = 0; i + 2 < 0x800 / 4 && i + 2 < size / 4 && !table; i++)
    {
        u32 ls = w[i], le = w[i + 1], src = w[i + 2];
        if (!(lo <= ls && ls < le && le <= hi && lo <= src && src < hi))
            continue;
        for (u32 stride = 12; stride <= 16 && !table; stride += 4)
        {
            if ((le - ls) % stride || le - ls > stride * 8)
                continue;
            u32 s = src;
            bool ok = true;
            for (u32 e = ls; e < le; e += stride)
            {
                u32 bytes = ((u32*)e)[1];
                if (bytes > size || s + bytes > hi) { ok = false; break; }
                s += bytes;
            }
            if (!ok)
                continue;
            table = true;
            hooked += hookBlock(w, (src - lo) / 4, lo);
            s = src;
            for (u32 e = ls; e < le; e += stride)
            {
                u32 dst = ((u32*)e)[0], bytes = ((u32*)e)[1];
                hooked += hookBlock((u32*)s, bytes / 4, dst);
                s += bytes;
            }
        }
    }
    if (!table)
        hooked = hookBlock(w, size / 4, lo);
    LOG_DEBUG("KZS: %d ARM7 sound stores hooked, %d bytes in slot C5\n", hooked, sKzSndWords * 4);
    if (!hooked)
        sKzSndWords = 0;
    return hooked;
}

void kzSoundCopyToNwram()
{
    if (!sKzSndWords)
        return;
    for (u32 i = 0; i < sKzSndWords; i++)
        REG32(KZ_SND7_ADDRESS + i * 4) = sKzSnd[i];
    REG32(KZ_SNDLOG_ADDRESS + 0) = KZ_SND_LOG_MAGIC;                        // slot C6 starts as the ARM7's, empty
    REG32(KZ_SND9_ADDRESS + 0) = 1;                                         // the sender: sound is on,
    REG32(KZ_SND9_ADDRESS + 4) = 1;                                         // and it holds slot C7
    dc_flushAll();
    dc_drainWriteBuffer();
    REG8(0x04004051) = 0x80 | (5 << 2) | 1;                                 // C5 to the ARM7, at place 5 of its window
    REG8(0x04004052) = 0x80 | (6 << 2) | 1;                                 // C6 too
}
#endif
