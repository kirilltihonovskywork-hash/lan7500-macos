/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Read-only LAN7500 probe: ID_REV, EEPROM MAC, PHY ID and link, straight over USB
 * control transfers, no driver. Register map from Linux smsc75xx.h.
 * Build: make -C tools/lan7500-probe
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include "usb_backend.h"
#include "lan7500_init.h"
#include "lan7500_mii.h"
#include "lan7500_proto.h"
#include "lan7500_regs.h"

#define REQ_WRITE 0xA0
#define REQ_READ  0xA1

#define ID_REV     0x000
#define HW_CFG     0x010
#define PMT_CTL    0x014
#define E2P_CMD    0x040
#define E2P_DATA   0x044
#define RX_ADDRH   0x118
#define RX_ADDRL   0x11C
#define MII_ACCESS 0x120
#define MII_DATA   0x124

static usb_device *dev;

static int rd(uint16_t off, uint32_t *v)
{
    uint8_t b[4];
    int kr = usb_control_in(dev, REQ_READ, 0, off, b, 4);
    if (kr == 0)
        *v = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
    return kr;
}

static int wr(uint16_t off, uint32_t v)
{
    uint8_t b[4] = { v, v >> 8, v >> 16, v >> 24 };
    return usb_control_out(dev, REQ_WRITE, 0, off, b, 4);
}

static int poll_clear(uint16_t off, uint32_t bit, uint32_t *last)
{
    for (int i = 0; i < 100; i++) {
        if (rd(off, last))
            return -1;
        if (!(*last & bit))
            return 0;
    }
    return -2;
}

static int mii_read(uint8_t phy, uint8_t reg, uint16_t *out)
{
    uint32_t v;
    if (poll_clear(MII_ACCESS, 1, &v))
        return -1;
    if (wr(MII_ACCESS, (uint32_t)phy << 11 | (uint32_t)reg << 6 | 1))
        return -1;
    if (poll_clear(MII_ACCESS, 1, &v) || rd(MII_DATA, &v))
        return -1;
    *out = v & 0xFFFF;
    return 0;
}

static int e2p_read(uint16_t off, uint8_t *out, int n)
{
    uint32_t v;
    for (int i = 0; i < n; i++) {
        if (wr(E2P_CMD, 0x80000000u | ((off + i) & 0x1FF)))
            return -1;
        if (poll_clear(E2P_CMD, 0x80000000u, &v))
            return -1;
        if (v & 0x400)  /* E2P_CMD_TIMEOUT: no EEPROM answered */
            return -3;
        if (rd(E2P_DATA, &v))
            return -1;
        out[i] = v & 0xFF;
    }
    return 0;
}

/* --init: run the shared bring-up (common/lan7500_init.c) exactly as the dext will. */
static int io_rd(void *c, uint16_t o, uint32_t *v) { (void)c; return rd(o, v); }
static int io_wr(void *c, uint16_t o, uint32_t v) { (void)c; return wr(o, v); }
static void io_sleep(uint32_t ms) { usleep(ms * 1000); }

int main(int argc, char **argv)
{
    int kr = 0;
    dev = usb_open_id(0x0424, 0x7500, &kr);
    if (!dev) {
        fprintf(stderr, "open 0424:7500 failed: %s\n", usb_strerror(kr));
        return 1;
    }

    /* --traffic [a.b.c.d]: init, then send one ARP request (who-has a.b.c.d, from 0.0.0.0)
     * built with lan7500_tx_prepend, and decode 10 s of bulk IN with lan7500_rx_next.
     * Proves endpoints, both framings and the CRC handling before the dext exists. */
    if (argc > 1 && strcmp(argv[1], "--traffic") == 0) {
        lan7500_io io = { NULL, io_rd, io_wr, io_sleep };
        uint8_t mac[6];
        int rc = lan7500_eeprom_read(&io, LAN7500_EEPROM_MAC_OFFSET, mac, 6);
        if (rc == 0)
            rc = lan7500_init_seq(&io, mac, false);
        if (rc == 0)
            rc = usb_claim_interface(dev);
        if (rc != 0) {
            printf("setup failed: %d (0x%x) %s\n", rc, rc, usb_strerror(rc));
            return 1;
        }
        printf("waiting for link");
        fflush(stdout);
        for (int i = 0; i < 15; i++) {
            uint16_t bmsr = 0;
            lan7500_phy_read(&io, 1, LAN7500_MII_BMSR, &bmsr);
            lan7500_phy_read(&io, 1, LAN7500_MII_BMSR, &bmsr);
            if (bmsr & LAN7500_BMSR_LINK_UP) { printf(" up\n"); break; }
            printf("."); fflush(stdout);
            sleep(1);
        }

        uint8_t tip[4] = {0};
        if (argc > 2)
            sscanf(argv[2], "%hhu.%hhu.%hhu.%hhu", &tip[0], &tip[1], &tip[2], &tip[3]);
        uint8_t f[8 + 42];
        uint8_t *e = f + 8;
        memset(e, 0xFF, 6); memcpy(e + 6, mac, 6); e[12] = 0x08; e[13] = 0x06;
        static const uint8_t arp_hdr[8] = { 0, 1, 8, 0, 6, 4, 0, 1 };
        memcpy(e + 14, arp_hdr, 8); memcpy(e + 22, mac, 6); memset(e + 28, 0, 4);
        memset(e + 32, 0, 6); memcpy(e + 38, tip, 4);
        lan7500_tx_prepend(f, sizeof f, 42);
        rc = usb_bulk_out(dev, f, sizeof f);
        printf("TX ARP who-has %u.%u.%u.%u: %s\n", tip[0], tip[1], tip[2], tip[3], usb_strerror(rc));

        static uint8_t rx[LAN7500_RX_BURST_LEN];
        int frames = 0;
        for (int t = 0; t < 10; t++) {
            uint32_t n = sizeof rx;
            rc = usb_bulk_in(dev, rx, &n);
            if (rc != 0) { continue; }   /* 1 s timeout: nothing arrived */
            size_t off = 0, flen = 0;
            const uint8_t *fr;
            uint32_t st;
            while (lan7500_rx_next(rx, n, &off, &fr, &flen, &st)) {
                frames++;
                uint16_t et = fr[12] << 8 | fr[13];
                printf("RX %zu B (+CRC) cmd_a 0x%08x %02x:%02x:%02x:%02x:%02x:%02x -> "
                       "%02x:%02x:%02x:%02x:%02x:%02x type 0x%04x%s\n", flen - 4, st,
                       fr[6], fr[7], fr[8], fr[9], fr[10], fr[11],
                       fr[0], fr[1], fr[2], fr[3], fr[4], fr[5], et,
                       (et == 0x0806 && fr[21] == 2 && !memcmp(fr, mac, 6)) ? "  <-- ARP REPLY to us" : "");
            }
            t--;                      /* only empty seconds count down */
            if (frames > 40) break;
        }
        printf("received %d frame(s)\n", frames);
        usb_close(dev);
        return 0;
    }

    if (argc > 1 && strcmp(argv[1], "--init") == 0) {
        lan7500_io io = { NULL, io_rd, io_wr, io_sleep };
        uint8_t mac[6];
        int rc = lan7500_eeprom_read(&io, LAN7500_EEPROM_MAC_OFFSET, mac, 6);
        if (rc == 0)
            rc = lan7500_init_seq(&io, mac, false);
        printf("init_seq -> %d (0x%x)\n", rc, rc);
        if (rc != 0)
            return 1;
        for (int i = 0; i < 25; i++) {   /* give autoneg time */
            uint16_t bmsr = 0, adv = 0, lpa = 0, c1k = 0, s1k = 0;
            lan7500_phy_read(&io, 1, LAN7500_MII_BMSR, &bmsr);
            lan7500_phy_read(&io, 1, LAN7500_MII_BMSR, &bmsr);
            lan7500_phy_read(&io, 1, LAN7500_MII_ADVERTISE, &adv);
            lan7500_phy_read(&io, 1, LAN7500_MII_LPA, &lpa);
            lan7500_phy_read(&io, 1, LAN7500_MII_CTRL1000, &c1k);
            lan7500_phy_read(&io, 1, LAN7500_MII_STAT1000, &s1k);
            lan7500_link_mode m = lan7500_resolve_link(adv, lpa, c1k, s1k);
            uint32_t mcr = 0, mrx = 0, rfe = 0;
            rd(LAN7500_REG_MAC_CR, &mcr); rd(LAN7500_REG_MAC_RX, &mrx); rd(LAN7500_REG_RFE_CTL, &rfe);
            printf("t=%ds BMSR 0x%04x link=%d aneg=%d LPA 0x%04x STAT1000 0x%04x CTRL1000 0x%04x -> %u Mb/s %s | MAC_CR 0x%08x MAC_RX 0x%08x RFE 0x%08x\n",
                   i, bmsr, !!(bmsr & 4), !!(bmsr & 0x20), lpa, s1k, c1k, m.speed_mbps,
                   m.full_duplex ? "full" : "half", mcr, mrx, rfe);
            sleep(1);
        }
        usb_close(dev);
        return 0;
    }

    uint32_t id = 0, hw = 0, pmt = 0, e2p = 0, ah = 0, al = 0;
    if ((kr = rd(ID_REV, &id)) != 0) {
        fprintf(stderr, "read ID_REV failed: %s\n", usb_strerror(kr));
        return 1;
    }
    rd(HW_CFG, &hw); rd(PMT_CTL, &pmt); rd(E2P_CMD, &e2p);
    rd(RX_ADDRH, &ah); rd(RX_ADDRL, &al);
    printf("ID_REV   0x%08x (chip 0x%04x rev 0x%04x)\n", id, id >> 16, id & 0xFFFF);
    printf("HW_CFG   0x%08x\nPMT_CTL  0x%08x (DEV_RDY=%d)\n", hw, pmt, !!(pmt & 0x80));
    printf("E2P_CMD  0x%08x (EEPROM loaded=%d)\n", e2p, !!(e2p & 0x200));
    printf("RX_ADDR  %02x:%02x:%02x:%02x:%02x:%02x\n",
           al & 0xFF, al >> 8 & 0xFF, al >> 16 & 0xFF, al >> 24, ah & 0xFF, ah >> 8 & 0xFF);

    uint8_t ee[7];
    int er = e2p_read(0, ee, 7);
    if (er == 0)
        printf("EEPROM   magic 0x%02x, MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
               ee[0], ee[1], ee[2], ee[3], ee[4], ee[5], ee[6]);
    else
        printf("EEPROM   read failed (%d)\n", er);

    uint16_t id1 = 0, id2 = 0, bmcr = 0, bmsr = 0;
    if (mii_read(1, 2, &id1) || mii_read(1, 3, &id2) || mii_read(1, 0, &bmcr) ||
        mii_read(1, 1, &bmsr) || mii_read(1, 1, &bmsr)) {
        printf("PHY      MII access failed\n");
    } else {
        printf("PHY@1    ID %04x:%04x BMCR 0x%04x BMSR 0x%04x link=%d\n",
               id1, id2, bmcr, bmsr, !!(bmsr & 0x4));
    }
    usb_close(dev);
    return 0;
}
