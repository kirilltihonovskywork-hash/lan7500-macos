/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Stewart Allen (smsc95xx-macos), adapted for LAN7500.
 * Derived from the Linux smsc75xx driver, Copyright (C) 2007-2010 SMSC. See NOTICE.
 */
#include "lan7500_init.h"

#include "lan7500_mii.h"
#include "lan7500_proto.h"
#include "lan7500_regs.h"

#define CHK(expr)                    \
    do {                             \
        int ck_rc = (expr);          \
        if (ck_rc != 0)              \
            return ck_rc;            \
    } while (0)

static int rmw(const lan7500_io *io, uint16_t off, uint32_t clear, uint32_t set)
{
    uint32_t v = 0;
    CHK(io->read(io->ctx, off, &v));
    return io->write(io->ctx, off, (v & ~clear) | set);
}

/* Poll `off` every 10 ms until (value & mask) == want, at most LAN7500_INIT_POLLS times. */
static int wait_bits(const lan7500_io *io, uint16_t off, uint32_t mask, uint32_t want)
{
    for (int i = 0; i < LAN7500_INIT_POLLS; i++) {
        uint32_t v = 0;
        CHK(io->read(io->ctx, off, &v));
        if ((v & mask) == want)
            return 0;
        io->sleep_ms(LAN7500_INIT_POLL_MS);
    }
    return LAN7500_INIT_ERR_RESET_TIMEOUT;
}

static int phy_reset_via_pmt(const lan7500_io *io)
{
    CHK(rmw(io, LAN7500_REG_PMT_CTL, 0, LAN7500_PMT_CTL_PHY_RST));
    return wait_bits(io, LAN7500_REG_PMT_CTL, LAN7500_PMT_CTL_PHY_RST, 0);
}

/* Linux smsc75xx_phy_gig_workaround: put the PHY in 1000 Mb/s loopback until it reports
 * link, then reset it. Without it the PHY can fail to bring up a gigabit link. Linux
 * ignores its result; so do we, beyond the transport errors. */
static int phy_gig_workaround(const lan7500_io *io)
{
    uint16_t bmsr = 0;

    CHK(lan7500_phy_write(io, LAN7500_PHY_ADDR, LAN7500_MII_BMCR, 0x4040));
    /* shortcut: 2 s bound where Linux waits up to ~15 s; raise it if gig links misbehave */
    for (int i = 0; i < 200; i++) {
        CHK(lan7500_phy_read(io, LAN7500_PHY_ADDR, LAN7500_MII_BMSR, &bmsr)); /* latch */
        CHK(lan7500_phy_read(io, LAN7500_PHY_ADDR, LAN7500_MII_BMSR, &bmsr));
        if (bmsr & LAN7500_BMSR_LINK_UP)
            break;
        io->sleep_ms(LAN7500_INIT_POLL_MS);
    }
    return phy_reset_via_pmt(io);
}

static int phy_initialize(const lan7500_io *io)
{
    uint16_t bmcr = 0, src = 0;

    CHK(lan7500_phy_write(io, LAN7500_PHY_ADDR, LAN7500_MII_BMCR, LAN7500_BMCR_RESET));
    for (int i = 0; ; i++) {
        io->sleep_ms(LAN7500_INIT_POLL_MS);
        CHK(lan7500_phy_read(io, LAN7500_PHY_ADDR, LAN7500_MII_BMCR, &bmcr));
        if (!(bmcr & LAN7500_BMCR_RESET))
            break;
        if (i + 1 >= LAN7500_INIT_POLLS)
            return LAN7500_INIT_ERR_PHY_NOT_READY;
    }

    CHK(phy_gig_workaround(io));

    /* No pause advertised: the driver does not program FLOW from the negotiated result,
     * so advertising it would promise flow control we do not honour. */
    CHK(lan7500_phy_write(io, LAN7500_PHY_ADDR, LAN7500_MII_ADVERTISE,
                          LAN7500_ADV_10H | LAN7500_ADV_10F | LAN7500_ADV_100H |
                          LAN7500_ADV_100F | LAN7500_ADV_CSMA));
    CHK(lan7500_phy_write(io, LAN7500_PHY_ADDR, LAN7500_MII_CTRL1000, LAN7500_ADV_1000F));

    /* Read-then-write clears latched PHY interrupt status, as Linux does. */
    CHK(lan7500_phy_read(io, LAN7500_PHY_ADDR, LAN7500_PHY_INT_SRC, &src));
    CHK(lan7500_phy_write(io, LAN7500_PHY_ADDR, LAN7500_PHY_INT_SRC, 0xFFFF));

    CHK(lan7500_phy_read(io, LAN7500_PHY_ADDR, LAN7500_MII_BMCR, &bmcr));
    return lan7500_phy_write(io, LAN7500_PHY_ADDR, LAN7500_MII_BMCR,
                             bmcr | LAN7500_BMCR_ANENABLE | LAN7500_BMCR_ANRESTART);
}

int lan7500_init_seq(const lan7500_io *io, const uint8_t mac[6], bool promiscuous)
{
    uint32_t v = 0;

    if (io == NULL || io->read == NULL || io->write == NULL || io->sleep_ms == NULL ||
        mac == NULL)
        return LAN7500_INIT_ERR_BAD_ARG;

    CHK(wait_bits(io, LAN7500_REG_PMT_CTL, LAN7500_PMT_CTL_DEV_RDY, LAN7500_PMT_CTL_DEV_RDY));

    CHK(rmw(io, LAN7500_REG_HW_CFG, 0, LAN7500_HW_CFG_LRST));
    CHK(wait_bits(io, LAN7500_REG_HW_CFG, LAN7500_HW_CFG_LRST, 0));

    CHK(phy_reset_via_pmt(io));

    /* Station address: the MAC registers and perfect-filter slot 0. */
    {
        uint32_t lo = 0, hi = 0;
        lan7500_mac_to_regs(mac, &lo, &hi);
        CHK(io->write(io->ctx, LAN7500_REG_RX_ADDRH, hi));
        CHK(io->write(io->ctx, LAN7500_REG_RX_ADDRL, lo));
        CHK(io->write(io->ctx, LAN7500_REG_ADDR_FILTX, hi | LAN7500_ADDR_FILTX_VALID));
        CHK(io->write(io->ctx, LAN7500_REG_ADDR_FILTX + 4, lo));
    }

    CHK(rmw(io, LAN7500_REG_HW_CFG, 0, LAN7500_HW_CFG_BIR));

    /* Turbo: the chip packs several frames into one bulk IN transfer of up to
     * LAN7500_RX_BURST_LEN bytes. One frame per transfer capped RX near 120 Mb/s. */
    CHK(io->write(io->ctx, LAN7500_REG_BURST_CAP, LAN7500_BURST_CAP_INIT));
    CHK(io->write(io->ctx, LAN7500_REG_BULK_IN_DLY, LAN7500_BULK_IN_DLY_INIT));
    CHK(rmw(io, LAN7500_REG_HW_CFG, 0, LAN7500_HW_CFG_MEF | LAN7500_HW_CFG_BCE));
    CHK(io->write(io->ctx, LAN7500_REG_FCT_RX_FIFO_END, LAN7500_RX_FIFO_END_INIT));
    CHK(io->write(io->ctx, LAN7500_REG_FCT_TX_FIFO_END, LAN7500_TX_FIFO_END_INIT));
    CHK(io->write(io->ctx, LAN7500_REG_INT_STS, LAN7500_INT_STS_CLEAR_ALL));

    /* Default LED setup only when no EEPROM configured it. */
    CHK(io->read(io->ctx, LAN7500_REG_E2P_CMD, &v));
    if (!(v & LAN7500_E2P_LOADED))
        CHK(rmw(io, LAN7500_REG_LED_GPIO_CFG,
                LAN7500_LED_GPIO_CFG_LED2_FUN_SEL | LAN7500_LED_GPIO_CFG_LED10_FUN_SEL,
                LAN7500_LED_GPIO_CFG_LEDGPIO_EN | LAN7500_LED_GPIO_CFG_LED2_FUN_SEL));

    CHK(io->write(io->ctx, LAN7500_REG_FLOW, 0));
    CHK(io->write(io->ctx, LAN7500_REG_FCT_FLOW, 0));

    /* Broadcast + perfect filter + all multicast; checksum offload off (it would change
     * the RX framing contract the datapath relies on).
     * shortcut: all-multicast instead of the hash filter, so IPv6 ND and mDNS work with
     * no multicast list handling; program the hash table if the extra frames matter. */
    CHK(rmw(io, LAN7500_REG_RFE_CTL, LAN7500_RFE_CTL_CSUM | LAN7500_RFE_CTL_AU,
            LAN7500_RFE_CTL_AB | LAN7500_RFE_CTL_DPF | LAN7500_RFE_CTL_AM |
            (promiscuous ? LAN7500_RFE_CTL_AU : 0)));

    CHK(phy_initialize(io));

    /* Let the MAC follow the PHY's negotiated speed and duplex. */
    CHK(rmw(io, LAN7500_REG_MAC_CR, 0, LAN7500_MAC_CR_ADD | LAN7500_MAC_CR_ASD));

    CHK(rmw(io, LAN7500_REG_MAC_TX, 0, LAN7500_MAC_TX_TXEN));
    CHK(rmw(io, LAN7500_REG_FCT_TX_CTL, 0, LAN7500_FCT_CTL_EN));

    /* Max RX frame = MTU 1500 + 14 header + 4 FCS, set with RXEN still off. */
    CHK(rmw(io, LAN7500_REG_MAC_RX, LAN7500_MAC_RX_MAX_SIZE | LAN7500_MAC_RX_RXEN,
            ((1500u + 14u + 4u) << LAN7500_MAC_RX_MAX_SIZE_SHIFT) & LAN7500_MAC_RX_MAX_SIZE));
    CHK(rmw(io, LAN7500_REG_MAC_RX, 0, LAN7500_MAC_RX_RXEN));
    return rmw(io, LAN7500_REG_FCT_RX_CTL, 0, LAN7500_FCT_CTL_EN);
}

int lan7500_eeprom_read(const lan7500_io *io, uint16_t offset, uint8_t *buf, size_t len)
{
    uint32_t v = 0;

    if (io == NULL || io->read == NULL || io->write == NULL || buf == NULL)
        return LAN7500_INIT_ERR_BAD_ARG;
    if (len > LAN7500_E2P_SIZE || offset > LAN7500_E2P_SIZE - len)
        return LAN7500_INIT_ERR_BAD_ARG;

    for (size_t i = 0; i < len; i++) {
        CHK(io->write(io->ctx, LAN7500_REG_E2P_CMD, lan7500_e2p_read_cmd((uint16_t)(offset + i))));
        uint32_t cmd = LAN7500_E2P_BUSY;
        for (int attempt = 0; cmd & LAN7500_E2P_BUSY; attempt++) {
            if (attempt >= LAN7500_INIT_POLLS)
                return LAN7500_INIT_ERR_E2P_TIMEOUT;
            CHK(io->read(io->ctx, LAN7500_REG_E2P_CMD, &cmd));
        }
        if (cmd & LAN7500_E2P_TIMEOUT)
            return LAN7500_INIT_ERR_E2P_NO_EEPROM;
        CHK(io->read(io->ctx, LAN7500_REG_E2P_DATA, &v));
        buf[i] = (uint8_t)(v & 0xFFu);
    }
    return 0;
}

const char *lan7500_reg_name(uint16_t offset)
{
    switch (offset) {
    case LAN7500_REG_ID_REV:          return "ID_REV";
    case LAN7500_REG_INT_STS:         return "INT_STS";
    case LAN7500_REG_HW_CFG:          return "HW_CFG";
    case LAN7500_REG_PMT_CTL:         return "PMT_CTL";
    case LAN7500_REG_LED_GPIO_CFG:    return "LED_GPIO_CFG";
    case LAN7500_REG_BURST_CAP:       return "BURST_CAP";
    case LAN7500_REG_BULK_IN_DLY:     return "BULK_IN_DLY";
    case LAN7500_REG_E2P_CMD:         return "E2P_CMD";
    case LAN7500_REG_E2P_DATA:        return "E2P_DATA";
    case LAN7500_REG_RFE_CTL:         return "RFE_CTL";
    case LAN7500_REG_FCT_RX_CTL:      return "FCT_RX_CTL";
    case LAN7500_REG_FCT_TX_CTL:      return "FCT_TX_CTL";
    case LAN7500_REG_FCT_RX_FIFO_END: return "FCT_RX_FIFO_END";
    case LAN7500_REG_FCT_TX_FIFO_END: return "FCT_TX_FIFO_END";
    case LAN7500_REG_FCT_FLOW:        return "FCT_FLOW";
    case LAN7500_REG_MAC_CR:          return "MAC_CR";
    case LAN7500_REG_MAC_RX:          return "MAC_RX";
    case LAN7500_REG_MAC_TX:          return "MAC_TX";
    case LAN7500_REG_FLOW:            return "FLOW";
    case LAN7500_REG_RX_ADDRH:        return "RX_ADDRH";
    case LAN7500_REG_RX_ADDRL:        return "RX_ADDRL";
    case LAN7500_REG_MII_ACCESS:      return "MII_ACCESS";
    case LAN7500_REG_MII_DATA:        return "MII_DATA";
    case LAN7500_REG_ADDR_FILTX:      return "ADDR_FILT0_HI";
    case LAN7500_REG_ADDR_FILTX + 4:  return "ADDR_FILT0_LO";
    default:                          return "?";
    }
}
