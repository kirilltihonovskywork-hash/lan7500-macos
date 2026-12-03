/* SPDX-License-Identifier: GPL-2.0 */
/*
 * LAN7500 register map, transcribed from Linux drivers/net/usb/smsc75xx.h
 * (Copyright (C) 2007-2010 SMSC). Only what this driver uses.
 */
#ifndef LAN7500_REGS_H
#define LAN7500_REGS_H

/* Vendor control requests: offset in wIndex, little-endian u32 payload. */
#define LAN7500_REQ_WRITE_REGISTER  0xA0
#define LAN7500_REQ_READ_REGISTER   0xA1

/* ---- register offsets ---- */
#define LAN7500_REG_ID_REV          0x000
#define LAN7500_REG_INT_STS         0x00C
#define LAN7500_REG_HW_CFG          0x010
#define LAN7500_REG_PMT_CTL         0x014
#define LAN7500_REG_LED_GPIO_CFG    0x018
#define LAN7500_REG_BURST_CAP       0x034
#define LAN7500_REG_BULK_IN_DLY     0x03C
#define LAN7500_REG_E2P_CMD         0x040
#define LAN7500_REG_E2P_DATA        0x044
#define LAN7500_REG_RFE_CTL         0x060
#define LAN7500_REG_FCT_RX_CTL      0x090
#define LAN7500_REG_FCT_TX_CTL      0x094
#define LAN7500_REG_FCT_RX_FIFO_END 0x098
#define LAN7500_REG_FCT_TX_FIFO_END 0x09C
#define LAN7500_REG_FCT_FLOW        0x0A0
#define LAN7500_REG_MAC_CR          0x100
#define LAN7500_REG_MAC_RX          0x104
#define LAN7500_REG_MAC_TX          0x108
#define LAN7500_REG_FLOW            0x10C
#define LAN7500_REG_RX_ADDRH        0x118
#define LAN7500_REG_RX_ADDRL        0x11C
#define LAN7500_REG_MII_ACCESS      0x120
#define LAN7500_REG_MII_DATA        0x124
#define LAN7500_REG_ADDR_FILTX      0x300   /* perfect filter slot 0: hi word, lo at +4 */

/* ---- bits ---- */
#define LAN7500_INT_STS_CLEAR_ALL   0xFFFFFFFFu

#define LAN7500_HW_CFG_LRST         0x00000002u
#define LAN7500_HW_CFG_BIR          0x00000080u
#define LAN7500_HW_CFG_MEF          0x00000010u   /* multiple frames per bulk IN */
#define LAN7500_HW_CFG_BCE          0x00000004u   /* burst cap enable            */

#define LAN7500_PMT_CTL_PHY_RST     0x00000010u
#define LAN7500_PMT_CTL_PHY_PWRUP   0x00000400u
#define LAN7500_PMT_CTL_DEV_RDY     0x00000080u

#define LAN7500_LED_GPIO_CFG_LED2_FUN_SEL  0x80000000u
#define LAN7500_LED_GPIO_CFG_LED10_FUN_SEL 0x40000000u
#define LAN7500_LED_GPIO_CFG_LEDGPIO_EN    0x0000F000u

#define LAN7500_E2P_BUSY            0x80000000u
#define LAN7500_E2P_TIMEOUT         0x00000400u
#define LAN7500_E2P_LOADED          0x00000200u
#define LAN7500_E2P_ADDR_MASK       0x000001FFu
#define LAN7500_E2P_SIZE            (LAN7500_E2P_ADDR_MASK + 1u)

#define LAN7500_RFE_CTL_AB          0x00000400u   /* accept broadcast        */
#define LAN7500_RFE_CTL_AM          0x00000200u   /* accept all multicast    */
#define LAN7500_RFE_CTL_AU          0x00000100u   /* accept all unicast      */
#define LAN7500_RFE_CTL_DPF         0x00000002u   /* destination perfect filter */
#define LAN7500_RFE_CTL_PRMS        (LAN7500_RFE_CTL_AM | LAN7500_RFE_CTL_AU)
#define LAN7500_RFE_CTL_CSUM        0x00001800u   /* TCPUDP_CKM | IP_CKM: kept off */

#define LAN7500_FCT_CTL_EN          0x80000000u

#define LAN7500_MAC_CR_ASD          0x00000800u   /* auto speed detect  */
#define LAN7500_MAC_CR_ADD          0x00001000u   /* auto duplex detect */

#define LAN7500_MAC_RX_RXEN         0x00000001u
#define LAN7500_MAC_RX_MAX_SIZE     0x3FFF0000u
#define LAN7500_MAC_RX_MAX_SIZE_SHIFT 16

#define LAN7500_MAC_TX_TXEN         0x00000001u

#define LAN7500_ADDR_FILTX_VALID    0x80000000u

#define LAN7500_MII_BUSY            0x00000001u
#define LAN7500_MII_WRITE           0x00000002u
#define LAN7500_MII_PHY_SHIFT       11
#define LAN7500_MII_REG_SHIFT       6
#define LAN7500_MII_PHY_MASK        0x1Fu
#define LAN7500_MII_REG_MASK        0x1Fu

/* ---- PHY (internal, address 1) ---- */
#define LAN7500_PHY_ADDR            1
#define LAN7500_MII_BMCR            0x00
#define LAN7500_MII_BMSR            0x01
#define LAN7500_MII_PHYID1          0x02
#define LAN7500_MII_PHYID2          0x03
#define LAN7500_MII_ADVERTISE       0x04
#define LAN7500_MII_LPA             0x05
#define LAN7500_MII_CTRL1000        0x09
#define LAN7500_MII_STAT1000        0x0A
#define LAN7500_PHY_INT_SRC         29
#define LAN7500_PHY_INT_MASK        30

#define LAN7500_BMCR_RESET          0x8000u
#define LAN7500_BMCR_ANRESTART      0x0200u
#define LAN7500_BMCR_ANENABLE       0x1000u
#define LAN7500_BMSR_LINK_UP        0x0004u
#define LAN7500_BMSR_ANEG_DONE      0x0020u

#define LAN7500_ADV_10H             0x0020u
#define LAN7500_ADV_10F             0x0040u
#define LAN7500_ADV_100H            0x0080u
#define LAN7500_ADV_100F            0x0100u
#define LAN7500_ADV_PAUSE           0x0400u
#define LAN7500_ADV_PAUSE_ASYM      0x0800u
#define LAN7500_ADV_CSMA            0x0001u
#define LAN7500_ADV_1000F           0x0200u       /* CTRL1000 */
#define LAN7500_LPA_1000F           0x0800u       /* STAT1000 */
#define LAN7500_LPA_1000H           0x0400u

/* ---- EEPROM ---- */
#define LAN7500_EEPROM_SIG_OFFSET   0x00
#define LAN7500_EEPROM_SIGNATURE    0xA5
#define LAN7500_EEPROM_MAC_OFFSET   0x01
#define LAN7500_MAC_LEN             6

/* ---- framing ---- */
/* TX: two LE words ahead of the frame. cmd_a = len | FCS (chip appends CRC), cmd_b = 0. */
#define LAN7500_TX_HEADER_LEN       8
#define LAN7500_TX_CMD_A_FCS        0x00400000u
#define LAN7500_TX_CMD_A_LEN_MASK   0x000FFFFFu
#define LAN7500_FRAME_MIN           14            /* the chip pads runts itself */
#define LAN7500_FRAME_MAX           1514

/* RX: cmd_a, cmd_b, then 2 bytes of padding, then the frame. cmd_a's length counts the
 * 2 pad bytes and the trailing 4-byte CRC. */
#define LAN7500_RX_HEADER_LEN       10
#define LAN7500_RX_PAD              2
#define LAN7500_RX_CMD_A_LEN_MASK   0x00003FFFu
#define LAN7500_RX_CMD_A_RED        0x00400000u   /* receive error detected */
#define LAN7500_RX_CMD_A_RUNT       0x00100000u
#define LAN7500_RX_CMD_A_LONG       0x00080000u
#define LAN7500_RX_CMD_A_FCS        0x00010000u
#define LAN7500_RX_CRC_LEN          4

/* ---- init values (Linux smsc75xx_reset, turbo mode at high speed) ---- */
/* Bulk IN transfer size the host must post: the chip packs frames up to BURST_CAP
 * 512-byte USB packets into one transfer. */
#define LAN7500_RX_BURST_LEN        (16u * 1024u + 5u * 512u)
#define LAN7500_BURST_CAP_INIT      (LAN7500_RX_BURST_LEN / 512u)
#define LAN7500_BULK_IN_DLY_INIT    0x00002000u
#define LAN7500_RX_FIFO_END_INIT    ((20u * 1024u - 512u) / 512u)
#define LAN7500_TX_FIFO_END_INIT    ((12u * 1024u - 512u) / 512u)

#endif /* LAN7500_REGS_H */
