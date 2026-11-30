/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Stewart Allen (smsc95xx-macos), adapted for LAN7500.
 * Derived from the Linux smsc75xx driver, Copyright (C) 2007-2010 SMSC. See NOTICE.
 *
 * Pure encode/decode helpers for the LAN7500 register protocol. No I/O, no allocation,
 * so everything here is testable on the host (tools/lan7500-probe/tests/test_proto.c).
 */
#ifndef LAN7500_PROTO_H
#define LAN7500_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* MII_ACCESS value that starts a PHY register access (BUSY always, WRITE if `write`). */
uint32_t lan7500_mii_addr_word(uint8_t phy, uint8_t reg, bool write);

/* E2P_CMD value that starts a read of one EEPROM byte. */
uint32_t lan7500_e2p_read_cmd(uint16_t offset);

void lan7500_id_rev_split(uint32_t id_rev, uint16_t *chip, uint16_t *rev);

/* Six-byte MAC <-> RX_ADDRL/RX_ADDRH. */
void lan7500_mac_to_regs(const uint8_t mac[6], uint32_t *addrl, uint32_t *addrh);

bool lan7500_eeprom_sig_valid(uint8_t sig);
bool lan7500_bmsr_link_up(uint16_t bmsr);

/* Write the 8-byte TX header for a `frame_len`-byte frame into `buf`. Returns
 * LAN7500_TX_HEADER_LEN, or 0 if buflen is too small or frame_len is outside
 * [LAN7500_FRAME_MIN, LAN7500_FRAME_MAX]. */
size_t lan7500_tx_prepend(uint8_t *buf, size_t buflen, size_t frame_len);

/* Iterate the frames in one bulk IN transfer. Start with *offset == 0, call until false.
 * On success *frame points into buf (after the 2 pad bytes), *frame_len INCLUDES the
 * 4-byte CRC, *status is rx_cmd_a. False at end of buffer or on a malformed record. */
bool lan7500_rx_next(const uint8_t *buf, size_t len, size_t *offset,
                     const uint8_t **frame, size_t *frame_len, uint32_t *status);

typedef enum {
    LAN7500_MAC_PLAUSIBLE = 0,
    LAN7500_MAC_ALL_ZEROS,
    LAN7500_MAC_ALL_ONES,
    LAN7500_MAC_MULTICAST
} lan7500_mac_check;

lan7500_mac_check lan7500_mac_plausible(const uint8_t mac[6]);

/* Link speed/duplex resolved from the PHY's own advertisement and its partner's. */
typedef struct {
    uint32_t speed_mbps;   /* 10, 100 or 1000; 0 if nothing in common */
    bool     full_duplex;
} lan7500_link_mode;

lan7500_link_mode lan7500_resolve_link(uint16_t adv, uint16_t lpa,
                                       uint16_t ctrl1000, uint16_t stat1000);

#ifdef __cplusplus
}
#endif

#endif /* LAN7500_PROTO_H */
