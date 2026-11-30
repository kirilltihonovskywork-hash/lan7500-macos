/* SPDX-License-Identifier: GPL-2.0 */
/* Host check of the LAN7500 framing helpers. Run: make -C tools/lan7500-probe test */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "lan7500_proto.h"
#include "lan7500_regs.h"

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

int main(void)
{
    /* TX header: len | FCS, then zero. */
    uint8_t h[8];
    assert(lan7500_tx_prepend(h, sizeof h, 60) == 8);
    assert(h[0] == 60 && h[1] == 0 && h[2] == 0x40 && h[3] == 0);
    assert(h[4] == 0 && h[5] == 0 && h[6] == 0 && h[7] == 0);
    assert(lan7500_tx_prepend(h, sizeof h, 13) == 0);
    assert(lan7500_tx_prepend(h, sizeof h, 1515) == 0);
    assert(lan7500_tx_prepend(h, 7, 60) == 0);

    /* RX: two records, 60-byte frame (+CRC) then 61-byte frame (+CRC). */
    uint8_t buf[256] = {0};
    size_t at = 0;
    put32(buf + at, 2 + 64);              /* cmd_a len = pad + frame + CRC */
    memset(buf + at + 10, 0xAA, 64);
    at += 10 + 64 + ((4 - (66 % 4)) % 4); /* 66 -> 2 bytes align */
    size_t second = at;
    put32(buf + at, 2 + 65);
    memset(buf + at + 10, 0xBB, 65);
    size_t total = at + 10 + 65;

    size_t off = 0, flen = 0;
    const uint8_t *f = NULL;
    uint32_t st = 0;
    assert(lan7500_rx_next(buf, total, &off, &f, &flen, &st));
    assert(flen == 64 && f == buf + 10 && f[0] == 0xAA && off == second);
    assert(lan7500_rx_next(buf, total, &off, &f, &flen, &st));
    assert(flen == 65 && f[0] == 0xBB);
    assert(!lan7500_rx_next(buf, total, &off, &f, &flen, &st));

    /* Truncated record and a too-short length are both rejected. */
    off = 0;
    assert(!lan7500_rx_next(buf, 50, &off, &f, &flen, &st));
    put32(buf, 5);
    off = 0;
    assert(!lan7500_rx_next(buf, total, &off, &f, &flen, &st));

    /* MII word: phy 1, reg 1, read -> 1<<11 | 1<<6 | BUSY. */
    assert(lan7500_mii_addr_word(1, 1, false) == 0x0841);
    assert(lan7500_mii_addr_word(1, 0, true) == 0x0803);

    /* Link resolution. */
    lan7500_link_mode m = lan7500_resolve_link(0x01E1, 0x45E1, LAN7500_ADV_1000F, LAN7500_LPA_1000F);
    assert(m.speed_mbps == 1000 && m.full_duplex);
    m = lan7500_resolve_link(0x01E1, 0x41E1, LAN7500_ADV_1000F, 0);
    assert(m.speed_mbps == 100 && m.full_duplex);
    m = lan7500_resolve_link(0x01E1, 0x0021, 0, 0);
    assert(m.speed_mbps == 10 && !m.full_duplex);

    puts("test_proto: all passed");
    return 0;
}
