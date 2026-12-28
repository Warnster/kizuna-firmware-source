// KS1 pass-through (build-s10): the DS sends its GBA state-stream packets with EF commands, the DSpico forwards them
// unchanged to the PC (docs/dspico-ks1-passthrough.md). This file is the packet assembly only: no RP2040 code, so the
// host test (firmware/src/kzcap/test/ks1_test.c) runs the same code the firmware does.
//
// EF ss ss pp LL LL xx xx + 512 bytes: ss ss = packet number, pp = piece (0, 1, or 0xFF hello), LL LL = whole length.
// cmd0 = EF ss ss pp, cmd1 = LL LL xx xx (as the card interrupt code assembles them: first byte highest).
// Packets go into KS1_SLOTS slots of 1 KB in the encoder's ring, which pass-through mode takes over.
// Both ks1_piece (card interrupt) and ks1_drain bookkeeping (main loop) run on core 0.
#pragma once
#include <stdint.h>
#include <stddef.h>

#define KS1_SLOTS 16
#define KS1_SLOT_WORDS 256                // 1 KB
#define KS1_MIN_LEN 8
#define KS1_MAX_LEN 1024
#define KS1_PIECE_HELLO 0xFF

typedef struct
{
    volatile uint32_t w, r;              // packets committed / sent (slot = count % KS1_SLOTS)
    volatile uint32_t taken, drops, hellos;
    uint32_t asmSeq, asmLen;             // the packet waiting for its piece 1 (asmWait)
    uint32_t asmWait;
    uint32_t inflight;                   // what the payload now arriving completes: 0 nothing, 1 the packet, 2 its piece 0
    uint16_t len[KS1_SLOTS];
} ks1_t;

static inline uint32_t ks1_free(const ks1_t* k) { return KS1_SLOTS - (k->w - k->r); }

// The second command word has arrived: where should the 512-byte payload go? Returns a word pointer into ring, or
// NULL: the caller takes the payload into a scratch buffer and throws it away. accepting = pass-through mode is on
// and a viewer is connected.
static inline uint32_t* ks1_piece(ks1_t* k, uint32_t* ring, uint32_t cmd0, uint32_t cmd1, int accepting)
{
    uint32_t pp = cmd0 & 0xFF, seq = (cmd0 >> 8) & 0xFFFF, len = cmd1 >> 16;
    k->inflight = 0;
    if (pp == KS1_PIECE_HELLO) { k->hellos++; return NULL; }
    if (pp == 1)
    {
        int match = k->asmWait && seq == k->asmSeq && len == k->asmLen;
        if (!match)
        {
            if (k->asmWait) { k->asmWait = 0; k->drops++; }     // the packet waiting for this piece is broken
            return NULL;                                        // (its piece 0 was dropped, and counted, already)
        }
        k->asmWait = 0;
        if (!accepting) { k->drops++; return NULL; }            // viewer gone in between
        k->inflight = 1;
        return ring + (k->w % KS1_SLOTS) * KS1_SLOT_WORDS + 128;
    }
    if (k->asmWait) { k->asmWait = 0; k->drops++; }             // a new packet before the last one's piece 1
    if (pp != 0 || len < KS1_MIN_LEN || len > KS1_MAX_LEN || !accepting || ks1_free(k) == 0) { k->drops++; return NULL; }
    uint32_t slot = k->w % KS1_SLOTS;
    k->len[slot] = (uint16_t)len;
    if (len > 512) { k->asmSeq = seq; k->asmLen = len; k->inflight = 2; }
    else k->inflight = 1;
    return ring + slot * KS1_SLOT_WORDS;
}

// The payload has arrived (card interrupt, after ks1_piece). Returns 1 when a whole packet is now ready to send.
static inline int ks1_pieceDone(ks1_t* k)
{
    uint32_t f = k->inflight;
    k->inflight = 0;
    if (f == 2) { k->asmWait = 1; return 0; }
    if (f == 1) { k->w++; k->taken++; return 1; }
    return 0;
}

// The next packet to send, or 0 when none: *data = its bytes (at most KS1_MAX_LEN).
static inline uint32_t ks1_next(const ks1_t* k, const uint32_t* ring, const uint8_t** data)
{
    if (k->r == k->w) return 0;
    uint32_t slot = k->r % KS1_SLOTS;
    *data = (const uint8_t*)(ring + slot * KS1_SLOT_WORDS);
    return k->len[slot];
}
static inline void ks1_sent(ks1_t* k) { k->r++; }
// The viewer went away (or came): forget what was waiting.
static inline void ks1_flush(ks1_t* k) { k->r = k->w; }
