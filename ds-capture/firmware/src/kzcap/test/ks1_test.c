// Host test of the KS1 pass-through packet assembly (ks1pass.h), the code the firmware runs in its card interrupt.
// cc -O2 -Wall -Wextra -o ks1_test ks1_test.c && ./ks1_test
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ks1pass.h"

static uint32_t ring[KS1_SLOTS * KS1_SLOT_WORDS];
static uint32_t scratch[128];
static ks1_t k;
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

// One EF as the card interrupt sees it: command words, then the 512-byte payload, then the done callback.
static void ef(uint32_t seq, uint32_t pp, uint32_t len, const uint8_t* payload512, int accepting)
{
    uint32_t cmd0 = 0xEF000000u | (seq & 0xFFFF) << 8 | (pp & 0xFF), cmd1 = len << 16;
    uint32_t* d = ks1_piece(&k, ring, cmd0, cmd1, accepting);
    memcpy(d ? d : scratch, payload512, 512);
    ks1_pieceDone(&k);
}
// A whole packet as the DS sender sends it: one or two pieces.
static void send(uint32_t seq, const uint8_t* pkt, uint32_t len, int accepting)
{
    uint8_t buf[512];
    memset(buf, 0xEE, 512); memcpy(buf, pkt, len > 512 ? 512 : len);
    ef(seq, 0, len, buf, accepting);
    if (len > 512) { memset(buf, 0xEE, 512); memcpy(buf, pkt + 512, len - 512); ef(seq, 1, len, buf, accepting); }
}
static void mkpkt(uint8_t* p, uint32_t len, uint32_t tag)
{
    p[0] = 'K'; p[1] = 'S'; p[2] = '1';
    for (uint32_t i = 3; i < len; i++) p[i] = (uint8_t)(tag * 31 + i * 7);
}
// Takes the next packet off as the USB side would. Returns its length (0 = none).
static uint32_t take(uint8_t* out)
{
    const uint8_t* d;
    uint32_t n = ks1_next(&k, ring, &d);
    if (n) { memcpy(out, d, n); ks1_sent(&k); }
    return n;
}

int main(void)
{
    uint8_t p[1024], q[1024], pay[512];
    memset(&k, 0, sizeof k);

    // one small packet, one two-piece packet, the 1024-byte maximum, the 8-byte minimum, exactly 512 and 513
    uint32_t lens[] = { 100, 900, 1024, 8, 512, 513 };
    for (int i = 0; i < 6; i++) { mkpkt(p, lens[i], i); send(i, p, lens[i], 1); }
    CHECK(k.taken == 6 && k.drops == 0 && ks1_free(&k) == 10);
    for (int i = 0; i < 6; i++) { mkpkt(p, lens[i], i); CHECK(take(q) == lens[i] && !memcmp(p, q, lens[i])); }
    CHECK(take(q) == 0 && ks1_free(&k) == 16);

    // hello: no packet, no drop
    memset(pay, 0, 512);
    ef(0, 0xFF, 0, pay, 0);
    CHECK(k.hellos == 1 && k.drops == 0 && take(q) == 0);

    // not accepting (mode not switched yet, or no viewer): dropped, piece 1 not counted twice
    mkpkt(p, 700, 9); send(9, p, 700, 0);
    CHECK(k.drops == 1 && take(q) == 0);

    // bad lengths and a bad piece number
    ef(1, 0, 7, pay, 1); ef(2, 0, 1025, pay, 1); ef(3, 2, 100, pay, 1);
    CHECK(k.drops == 4 && take(q) == 0);

    // full ring: 16 fit, the 17th is dropped; after one is sent there is room again
    for (int i = 0; i < 16; i++) { mkpkt(p, 600, 100 + i); send(100 + i, p, 600, 1); }
    CHECK(ks1_free(&k) == 0 && k.drops == 4);
    mkpkt(p, 600, 200); send(200, p, 600, 1);
    CHECK(k.drops == 5);
    mkpkt(p, 600, 100); CHECK(take(q) == 600 && !memcmp(p, q, 600));
    mkpkt(p, 600, 201); send(201, p, 600, 1);
    CHECK(k.drops == 5 && ks1_free(&k) == 0);
    for (int i = 1; i < 16; i++) { mkpkt(p, 600, 100 + i); CHECK(take(q) == 600 && !memcmp(p, q, 600)); }
    mkpkt(p, 600, 201); CHECK(take(q) == 600 && !memcmp(p, q, 600));
    CHECK(take(q) == 0);

    // a piece 1 that does not match (number or length), a piece 1 alone, and a new packet before piece 1
    uint32_t d0 = k.drops;
    mkpkt(p, 800, 300); memcpy(pay, p, 512); ef(300, 0, 800, pay, 1); ef(301, 1, 800, pay, 1);   // wrong number
    CHECK(k.drops == d0 + 1 && take(q) == 0);
    ef(302, 0, 800, pay, 1); ef(302, 1, 900, pay, 1);                                             // wrong length
    CHECK(k.drops == d0 + 2 && take(q) == 0);
    ef(303, 1, 800, pay, 1);                                                                      // piece 1 alone
    CHECK(k.drops == d0 + 2 && take(q) == 0);
    ef(304, 0, 800, pay, 1);                                                                      // abandoned by...
    mkpkt(p, 50, 305); send(305, p, 50, 1);                                                       // ...a new packet
    CHECK(k.drops == d0 + 3 && take(q) == 50 && !memcmp(p, q, 50));
    // viewer gone between the pieces
    mkpkt(p, 800, 306); memcpy(pay, p, 512); ef(306, 0, 800, pay, 1); ef(306, 1, 800, pay + 0, 0);
    CHECK(k.drops == d0 + 4 && take(q) == 0);

    // flush (viewer went or came): what was waiting is dropped, later packets come through
    mkpkt(p, 64, 400); send(400, p, 64, 1); send(401, p, 64, 1);
    ks1_flush(&k);
    CHECK(take(q) == 0 && ks1_free(&k) == 16);
    mkpkt(p, 64, 402); send(402, p, 64, 1);
    CHECK(take(q) == 64 && !memcmp(p, q, 64));

    // a long random run with the USB side taking packets at random moments: everything taken comes out whole and in
    // order, and every packet is either taken or dropped
    srand(1);
    uint32_t sentN = 0, outN = 0, t0 = k.taken, dr0 = k.drops, nextOut = 0;
    static uint32_t lenOf[200000];
    for (int i = 0; i < 100000; i++)
    {
        uint32_t len = 8 + (uint32_t)rand() % 1017;
        uint32_t before = k.taken;
        mkpkt(p, len, sentN); send(sentN & 0xFFFF, p, len, 1);
        if (k.taken != before) lenOf[k.taken - t0 - 1] = len | (sentN << 11);
        sentN++;
        int n = (i < 99990) ? rand() % 3 : 1000;           // at the end: take everything
        while (n-- > 0)
        {
            uint32_t got = take(q);
            if (!got) break;
            uint32_t want = lenOf[nextOut] & 0x7FF, tag = lenOf[nextOut] >> 11;
            mkpkt(p, want, tag);
            if (got != want || memcmp(p, q, want)) { CHECK(0); break; }
            nextOut++; outN++;
        }
    }
    CHECK(outN == k.taken - t0);
    CHECK(k.taken - t0 + (k.drops - dr0) == sentN);
    printf("random run: %u sent, %u taken, %u dropped (ring full), %u checked\n", sentN, k.taken - t0, k.drops - dr0, outN);

    if (fails) { printf("%d FAILED\n", fails); return 1; }
    printf("ks1 pass-through: all passed\n");
    return 0;
}
