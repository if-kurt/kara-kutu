/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G168: NXP PN553 NFC (I2C4 0x28) decision and safety whitelist.
 * Shared verbatim between kernel driver (kk-pn553.c) and host unit tests.
 *
 * Fixed hardware safety boundaries:
 *  - DLOAD (gpio28 pin 4) is NEVER driven high; gpio28 has ZERO permitted writes.
 *  - HISEE / eSE (NCI GID 0x02, NFCEE ConnID != 0, NFCEE listen routing != DH,
 *    and NXP proprietary eSE/SWP/DLOAD commands) are rejected with -EPERM.
 *  - IOCTL power setting allows only 0 (OFF) and 1 (ON); 2 (DLOAD) is rejected.
 */
#ifndef _KK_PN553_KARAR_H
#define _KK_PN553_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/errno.h>
#else
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
typedef uint8_t u8;
typedef uint32_t u32;
#ifndef BIT
#define BIT(n) (1U << (n))
#endif
#endif

/* Physical addresses verified against 4.9 canli.dts and pn547.c */
#define KK_NFC_I2C_ADDR		0x28U
#define KK_NFC_CRG_FIZ		0xfff35000UL
#define KK_NFC_SCTRL_FIZ	0xfff0a000UL
#define KK_NFC_IOMG_VEN_FIZ	0xe896c000UL
#define KK_NFC_G6_FIZ		0xe8a11000UL
#define KK_NFC_G18_FIZ		0xfff28000UL
#define KK_NFC_G28_FIZ		0xfff1d000UL

/* Clock gate and pinmux offsets */
#define KK_NFC_CRG_PEREN1	0x010U
#define KK_NFC_CRG_PERSTAT1	0x018U
#define KK_NFC_CRG_G6_BIT	BIT(6)		/* pclk_gpio6 */

#define KK_NFC_SC_EN0		0x160U
#define KK_NFC_SC_DIS0		0x164U
#define KK_NFC_SC_EN0_ST	0x168U
#define KK_NFC_SC_CLKOUT0_BIT	BIT(16)		/* clk_out0 */
#define KK_NFC_SC_G28_BIT	BIT(25)		/* pclk_ao_gpio6 (gpio28) */
#define KK_NFC_SC_EN1_ST	0x1b8U
#define KK_NFC_SC_PERSTAT1	0x1bcU
#define KK_NFC_SC_G18_BIT	BIT(9)		/* pclk_gpio18 */

#define KK_NFC_IOMG_VEN_OFS	0x098U		/* gpio051_pmx_func == 0 */

/* PL061 register offsets and pin assignments */
#define KK_NFC_VEN_PIN		3U		/* gpio6.3 */
#define KK_NFC_IRQ_PIN		3U		/* gpio18.3 */
#define KK_NFC_DLOAD_PIN	4U		/* gpio28.4 — READ ONLY, ALWAYS 0 */

#define KK_NFC_PL_DATA(pin)	(1U << ((pin) + 2U))
#define KK_NFC_PL_DIR		0x400U
#define KK_NFC_PL_IS		0x404U
#define KK_NFC_PL_IBE		0x408U
#define KK_NFC_PL_IEV		0x40cU
#define KK_NFC_PL_IE		0x410U
#define KK_NFC_PL_RIS		0x414U
#define KK_NFC_PL_MIS		0x418U
#define KK_NFC_PL_IC		0x41cU

#define KK_NFC_MAX_FRAME	258U		/* 3 B NCI header + 255 B payload */

/* IOCTL: matches pn547 magic but NEVER allows arg == 2 (DLOAD) */
#define KK_NFC_IOC_MAGIC	0xE9
#define KK_NFC_SET_PWR		_IOW(KK_NFC_IOC_MAGIC, 0x01, unsigned int)

enum kk_nfc_blok {
	KK_NFC_B_CRG = 0,
	KK_NFC_B_SCTRL = 1,
	KK_NFC_B_G6 = 2,
	KK_NFC_B_G18 = 3,
	KK_NFC_B_G28 = 4,	/* NEVER writable */
};

/* Compiled MMIO write whitelist: verifies block, offset, and value */
static inline bool kk_nfc_mmio_izinli(int blok, u32 ofs, u32 val)
{
	switch (blok) {
	case KK_NFC_B_CRG:
		return ofs == KK_NFC_CRG_PEREN1 && val == KK_NFC_CRG_G6_BIT;
	case KK_NFC_B_SCTRL:
		return (ofs == KK_NFC_SC_EN0 || ofs == KK_NFC_SC_DIS0) &&
		       val == KK_NFC_SC_CLKOUT0_BIT;
	case KK_NFC_B_G6:
		if (ofs == KK_NFC_PL_DATA(KK_NFC_VEN_PIN))
			return val == 0U || val == BIT(KK_NFC_VEN_PIN);
		if (ofs == KK_NFC_PL_DIR)
			return (val & ~0xffU) == 0U;
		return false;
	case KK_NFC_B_G18:
		if (ofs == KK_NFC_PL_DIR || ofs == KK_NFC_PL_IS ||
		    ofs == KK_NFC_PL_IBE || ofs == KK_NFC_PL_IEV ||
		    ofs == KK_NFC_PL_IE)
			return (val & ~0xffU) == 0U;
		if (ofs == KK_NFC_PL_IC)
			return val == BIT(KK_NFC_IRQ_PIN);
		return false;
	case KK_NFC_B_G28:
	default:
		/* DLOAD pin bank (gpio28) is strictly read-only for NFC */
		return false;
	}
}

/* IOCTL power argument validation: only 0 (OFF) and 1 (ON) allowed */
static inline int kk_nfc_pwr_arg_ok(unsigned long arg)
{
	if (arg == 0UL || arg == 1UL)
		return 0;
	return -EPERM;
}

/*
 * Validate RF_SET_LISTEN_MODE_ROUTING_CMD (GID=0x01, OID=0x01) payload:
 *   byte 0: More (0/1)
 *   byte 1: Number of routing entries
 *   each entry: Type (1 B), Length (1 B), Value (Length B)
 *     Value[0] is ALWAYS Target NFCEE_ID (0x00 = Device Host).
 * Reject any entry targeting a non-DH NFCEE (HISEE / eSE / UICC).
 */
static inline int kk_nfc_routing_denetle(const u8 *pl, u32 plen)
{
	u32 pos = 2, n, i;

	if (plen < 2)
		return -EINVAL;
	n = pl[1];
	for (i = 0; i < n; i++) {
		u8 elen;

		if (pos + 2 > plen)
			return -EINVAL;
		elen = pl[pos + 1];
		if (elen < 1 || pos + 2 + elen > plen)
			return -EINVAL;
		if (pl[pos + 2] != 0x00U)	/* Target != DH (0x00) -> eSE/HISEE! */
			return -EPERM;
		pos += 2 + elen;
	}
	return (pos == plen) ? 0 : -EINVAL;
}

/*
 * Kernel-level NCI TX firewall:
 * Rejects all HISEE/eSE (NFCEE), firmware download, and non-whitelisted
 * proprietary commands before they ever reach I2C4.
 * Returns 0 if permitted, -EINVAL for malformed framing, -EPERM if blocked.
 */
static inline int kk_nfc_nci_tx_izinli(const u8 *buf, u32 len)
{
	u8 mt, pbf, gid, oid, plen;

	if (!buf || len < 3U || len > KK_NFC_MAX_FRAME)
		return -EINVAL;
	plen = buf[2];
	if (len != 3U + (u32)plen)
		return -EINVAL;

	mt = (buf[0] >> 5) & 0x07U;
	pbf = (buf[0] >> 4) & 0x01U;
	gid = buf[0] & 0x0fU;
	oid = buf[1] & 0x3fU;

	/* NCI Data packet (MT=0): only Static RF Connection (ConnID == 0) */
	if (mt == 0U) {
		if (gid != 0U)
			return -EPERM;
		return 0;
	}

	/* Only Host-to-NFCC Control Commands (MT=1), non-fragmented (PBF=0) */
	if (mt != 1U || pbf != 0U)
		return -EPERM;

	switch (gid) {
	case 0x00U: /* NCI Core */
		switch (oid) {
		case 0x00U: /* CORE_RESET_CMD */
		case 0x01U: /* CORE_INIT_CMD */
		case 0x02U: /* CORE_SET_CONFIG_CMD */
		case 0x03U: /* CORE_GET_CONFIG_CMD */
		case 0x05U: /* CORE_CONN_CLOSE_CMD */
			return 0;
		case 0x04U: /* CORE_CONN_CREATE_CMD: only RF DestType 0x02 */
			if (plen < 1 || buf[3] != 0x02U)
				return -EPERM;
			return 0;
		default:
			return -EPERM;
		}
	case 0x01U: /* RF Management */
		switch (oid) {
		case 0x00U: /* RF_DISCOVER_MAP_CMD */
		case 0x02U: /* RF_GET_LISTEN_MODE_ROUTING_CMD */
		case 0x03U: /* RF_DISCOVER_CMD */
		case 0x04U: /* RF_DISCOVER_SELECT_CMD */
		case 0x06U: /* RF_DEACTIVATE_CMD */
		case 0x08U: /* RF_T3T_POLLING_CMD */
		case 0x0bU: /* RF_PARAMETER_UPDATE_CMD */
		case 0x0eU: /* RF_ISO_DEP_NAK_PRESENCE_CMD */
			return 0;
		case 0x01U: /* RF_SET_LISTEN_MODE_ROUTING_CMD: DH only */
			return kk_nfc_routing_denetle(buf + 3, plen);
		default:
			return -EPERM;
		}
	case 0x02U: /* NFCEE Management (HISEE / eSE / SWP) — ALWAYS BLOCKED */
		return -EPERM;
	case 0x0fU: /* Proprietary NXP — narrow whitelist */
		/* 2F 02 00: NXP_ACT_PROP_EXTN (needed to enable NXP RF extensions) */
		if (oid == 0x02U && plen == 0U)
			return 0;
		/* 2F 00 01 00/01: NXP_CORE_SET_POWER_MODE (standby off/on) */
		if (oid == 0x00U && plen == 1U && (buf[3] == 0x00U || buf[3] == 0x01U))
			return 0;
		return -EPERM;
	default:
		return -EPERM;
	}
}

#endif /* _KK_PN553_KARAR_H */
