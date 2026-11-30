/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Stewart Allen (smsc95xx-macos), adapted for LAN7500.
 * Derived from the Linux smsc75xx driver, Copyright (C) 2007-2010 SMSC. See NOTICE.
 */
#include "lan7500_mii.h"

#include "lan7500_proto.h"
#include "lan7500_regs.h"

static int wait_mii_not_busy(const lan7500_io *io)
{
    for (int i = 0; i < LAN7500_MII_POLLS; i++) {
        uint32_t v = 0;
        int rc = io->read(io->ctx, LAN7500_REG_MII_ACCESS, &v);
        if (rc != 0)
            return rc;
        if (!(v & LAN7500_MII_BUSY))
            return 0;
    }
    return LAN7500_INIT_ERR_MII_TIMEOUT;
}

int lan7500_phy_read(const lan7500_io *io, uint8_t phy, uint8_t reg, uint16_t *value)
{
    int rc = wait_mii_not_busy(io);
    if (rc != 0)
        return rc;
    rc = io->write(io->ctx, LAN7500_REG_MII_ACCESS, lan7500_mii_addr_word(phy, reg, false));
    if (rc != 0)
        return rc;
    rc = wait_mii_not_busy(io);
    if (rc != 0)
        return rc;

    uint32_t data = 0;
    rc = io->read(io->ctx, LAN7500_REG_MII_DATA, &data);
    if (rc == 0)
        *value = (uint16_t)(data & 0xFFFFu);
    return rc;
}

int lan7500_phy_write(const lan7500_io *io, uint8_t phy, uint8_t reg, uint16_t value)
{
    int rc = wait_mii_not_busy(io);
    if (rc != 0)
        return rc;
    /* MII_DATA before MII_ACCESS, as Linux does. */
    rc = io->write(io->ctx, LAN7500_REG_MII_DATA, value);
    if (rc != 0)
        return rc;
    rc = io->write(io->ctx, LAN7500_REG_MII_ACCESS, lan7500_mii_addr_word(phy, reg, true));
    if (rc != 0)
        return rc;
    return wait_mii_not_busy(io);
}
