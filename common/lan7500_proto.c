/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Stewart Allen (smsc95xx-macos), adapted for LAN7500.
 * Derived from the Linux smsc75xx driver, Copyright (C) 2007-2010 SMSC. See NOTICE.
 */
#include "lan7500_proto.h"
#include "lan7500_regs.h"

uint32_t lan7500_mii_addr_word(uint8_t phy, uint8_t reg, bool write)
{
    uint32_t word = LAN7500_MII_BUSY;

    word |= ((uint32_t)(phy & LAN7500_MII_PHY_MASK)) << LAN7500_MII_PHY_SHIFT;
    word |= ((uint32_t)(reg & LAN7500_MII_REG_MASK)) << LAN7500_MII_REG_SHIFT;
    if (write)
        word |= LAN7500_MII_WRITE;
    return word;
}

uint32_t lan7500_e2p_read_cmd(uint16_t offset)
{
    /* Opcode READ is zero, so the command is just BUSY plus the address. */
    return LAN7500_E2P_BUSY | ((uint32_t)offset & LAN7500_E2P_ADDR_MASK);
}

void lan7500_id_rev_split(uint32_t id_rev, uint16_t *chip, uint16_t *rev)
{
    *chip = (uint16_t)(id_rev >> 16);
    *rev  = (uint16_t)(id_rev & 0xFFFFu);
}

void lan7500_mac_to_regs(const uint8_t mac[6], uint32_t *addrl, uint32_t *addrh)
{
    *addrl = (uint32_t)mac[0]        | ((uint32_t)mac[1] << 8) |
             ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24);
    *addrh = (uint32_t)mac[4]        | ((uint32_t)mac[5] << 8);
}

bool lan7500_eeprom_sig_valid(uint8_t sig)
{
    return sig == LAN7500_EEPROM_SIGNATURE;
}

bool lan7500_bmsr_link_up(uint16_t bmsr)
{
    return (bmsr & LAN7500_BMSR_LINK_UP) != 0;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

size_t lan7500_tx_prepend(uint8_t *buf, size_t buflen, size_t frame_len)
{
    if (buflen < LAN7500_TX_HEADER_LEN)
        return 0;
    if (frame_len < LAN7500_FRAME_MIN || frame_len > LAN7500_FRAME_MAX)
        return 0;

    put_le32(buf, ((uint32_t)frame_len & LAN7500_TX_CMD_A_LEN_MASK) | LAN7500_TX_CMD_A_FCS);
    put_le32(buf + 4, 0);
    return LAN7500_TX_HEADER_LEN;
}

bool lan7500_rx_next(const uint8_t *buf, size_t len, size_t *offset,
                     const uint8_t **frame, size_t *frame_len, uint32_t *status)
{
    size_t at = *offset;

    if (at + LAN7500_RX_HEADER_LEN > len)
        return false;

    uint32_t cmd_a = get_le32(buf + at);
    size_t   field = cmd_a & LAN7500_RX_CMD_A_LEN_MASK;   /* pad + frame + CRC */

    /* A record shorter than pad + CRC cannot be decoded; one that runs past the
     * transfer means the length is corrupt. */
    if (field < LAN7500_RX_PAD + LAN7500_RX_CRC_LEN)
        return false;
    size_t flen = field - LAN7500_RX_PAD;
    if (at + LAN7500_RX_HEADER_LEN + flen > len)
        return false;

    *frame     = buf + at + LAN7500_RX_HEADER_LEN;
    *frame_len = flen;
    *status    = cmd_a;

    /* Linux: align_count = (4 - ((size + RXW_PADDING) % 4)) % 4, after the frame. */
    *offset = at + LAN7500_RX_HEADER_LEN + flen + ((4 - (field % 4)) % 4);
    return true;
}

lan7500_mac_check lan7500_mac_plausible(const uint8_t mac[6])
{
    bool all_zeros = true, all_ones = true;

    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0x00)
            all_zeros = false;
        if (mac[i] != 0xFF)
            all_ones = false;
    }
    if (all_zeros)
        return LAN7500_MAC_ALL_ZEROS;
    if (all_ones)
        return LAN7500_MAC_ALL_ONES;
    if (mac[0] & 0x01)
        return LAN7500_MAC_MULTICAST;
    return LAN7500_MAC_PLAUSIBLE;
}

lan7500_link_mode lan7500_resolve_link(uint16_t adv, uint16_t lpa,
                                       uint16_t ctrl1000, uint16_t stat1000)
{
    lan7500_link_mode m = { 0, false };
    uint16_t common = adv & lpa;

    /* Priority order of IEEE 802.3 Annex 28B: best common mode wins. */
    if ((ctrl1000 & LAN7500_ADV_1000F) && (stat1000 & LAN7500_LPA_1000F)) {
        m.speed_mbps = 1000; m.full_duplex = true;
    } else if (common & LAN7500_ADV_100F) {
        m.speed_mbps = 100;  m.full_duplex = true;
    } else if (common & LAN7500_ADV_100H) {
        m.speed_mbps = 100;
    } else if (common & LAN7500_ADV_10F) {
        m.speed_mbps = 10;   m.full_duplex = true;
    } else if (common & LAN7500_ADV_10H) {
        m.speed_mbps = 10;
    }
    return m;
}
