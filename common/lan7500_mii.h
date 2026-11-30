/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Stewart Allen (smsc95xx-macos), adapted for LAN7500.
 * Derived from the Linux smsc75xx driver, Copyright (C) 2007-2010 SMSC. See NOTICE.
 *
 * Clause 22 PHY register access through MII_ACCESS/MII_DATA. Polls are bounded.
 */
#ifndef LAN7500_MII_H
#define LAN7500_MII_H

#include "lan7500_init.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LAN7500_MII_POLLS 100

int lan7500_phy_read(const lan7500_io *io, uint8_t phy, uint8_t reg, uint16_t *value);
int lan7500_phy_write(const lan7500_io *io, uint8_t phy, uint8_t reg, uint16_t value);

#ifdef __cplusplus
}
#endif

#endif /* LAN7500_MII_H */
