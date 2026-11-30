/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Stewart Allen (smsc95xx-macos), adapted for LAN7500.
 * Derived from the Linux smsc75xx driver, Copyright (C) 2007-2010 SMSC. See NOTICE.
 *
 * LAN7500 bring-up, parameterised by register I/O callbacks so the same code runs in the
 * dext and on the host (the probe). Order follows Linux smsc75xx_reset().
 */
#ifndef LAN7500_INIT_H
#define LAN7500_INIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* read/write return 0 on success, anything else is propagated unchanged (an IOReturn in
 * the dext). read leaves *value untouched on failure. sleep_ms may not be NULL. */
typedef struct {
    void *ctx;
    int (*read)(void *ctx, uint16_t offset, uint32_t *value);
    int (*write)(void *ctx, uint16_t offset, uint32_t value);
    void (*sleep_ms)(uint32_t ms);
} lan7500_io;

/* Failures that originate here rather than in a callback: small negatives, never an
 * IOReturn (those are 0xe00002xx). */
#define LAN7500_INIT_ERR_BAD_ARG       (-1)
#define LAN7500_INIT_ERR_RESET_TIMEOUT (-2)   /* DEV_RDY, LRST or PHY_RST never settled */
#define LAN7500_INIT_ERR_E2P_TIMEOUT   (-3)
#define LAN7500_INIT_ERR_E2P_NO_EEPROM (-4)
#define LAN7500_INIT_ERR_MII_TIMEOUT   (-5)
#define LAN7500_INIT_ERR_PHY_NOT_READY (-6)   /* BMCR.RESET never cleared */
#define LAN7500_INIT_ERR_PHY_VERIFY    (-7)   /* unused; kept for the driver's error map */

/* Polls of 10 ms each while waiting for a reset bit: Linux's bound (1 s). */
#define LAN7500_INIT_POLLS     100
#define LAN7500_INIT_POLL_MS   10

/* Run the full bring-up and leave the chip receiving and transmitting, with autoneg
 * restarted on the internal PHY. Programs `mac` as the station address. When
 * `promiscuous` is true the receive filter accepts everything. On failure the chip is
 * left partly initialised and the caller must not present an interface. */
int lan7500_init_seq(const lan7500_io *io, const uint8_t mac[6], bool promiscuous);

/* Read `len` EEPROM bytes starting at `offset`. Read-only by design. */
int lan7500_eeprom_read(const lan7500_io *io, uint16_t offset, uint8_t *buf, size_t len);

/* Register name for logging; "?" when unknown. */
const char *lan7500_reg_name(uint16_t offset);

#ifdef __cplusplus
}
#endif

#endif /* LAN7500_INIT_H */
