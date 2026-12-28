/*
 * Kara Kutu G177 M-5b VOS / GUOM4 decoder (strictly Kural 22 compliant).
 * Never prints subscriber IDs, PLMN, LAC, TAC, CellID, EARFCN, IP, DNS,
 * or SMS body. Optional -e <0600 tmpfs env file> writes IPv4/DNS/RAB/MTU for
 * in-memory rmnet0 setup only.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }
static int32_t s32(const uint8_t *p) { return (int32_t)u32(p); }
static uint16_t u16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1]<<8); }
static int16_t s16(const uint8_t *p) { return (int16_t)u16(p); }

static const char *phmode_ad(uint8_t m) {
	switch (m) {
	case 0: return "MINI"; case 1: return "FULL"; case 2: return "TXOFF";
	case 3: return "RXOFF"; case 4: return "RFOFF"; case 9: return "LOWPOWER";
	default: return "?";
	}
}
static const char *sysmode_ad(uint8_t m) {
	switch (m) {
	case 0: return "NONE"; case 1: return "GSM"; case 2: return "CDMA";
	case 3: return "WCDMA"; case 4: return "TDSCDMA"; case 5: return "WIMAX";
	case 6: return "LTE"; case 7: return "LTE"; case 15: return "TDSCDMA";
	default: return "?";
	}
}
/* 3GPP TS 36.101 LTE DL EARFCN -> Band name only (EARFCN itself is NEVER printed, Kural 22) */
static const char *lte_band_ad(uint16_t earfcn) {
	if (earfcn <= 599) return "B1";
	if (earfcn >= 600 && earfcn <= 1199) return "B2";
	if (earfcn >= 1200 && earfcn <= 1949) return "B3";
	if (earfcn >= 1950 && earfcn <= 2399) return "B4";
	if (earfcn >= 2400 && earfcn <= 2649) return "B5";
	if (earfcn >= 2750 && earfcn <= 3449) return "B7";
	if (earfcn >= 3450 && earfcn <= 3799) return "B8";
	if (earfcn >= 6150 && earfcn <= 6449) return "B20";
	if (earfcn >= 9210 && earfcn <= 9659) return "B28";
	if (earfcn >= 37750 && earfcn <= 38249) return "B38";
	if (earfcn >= 38650 && earfcn <= 39649) return "B40";
	if (earfcn >= 39650 && earfcn <= 41589) return "B41";
	return "B?";
}

static int ipv4_nonzero(const uint8_t a[4]) {
	return (a[0] | a[1] | a[2] | a[3]) != 0;
}
static int ipv6_nonzero(const uint8_t a[16]) {
	int i; uint8_t x = 0;
	for (i = 0; i < 16; i++) x |= a[i];
	return x != 0;
}

int main(int argc, char **argv)
{
	const char *in_path = NULL;
	const char *env_path = NULL;
	int i;
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-e") && i + 1 < argc) env_path = argv[++i];
		else in_path = argv[i];
	}
	if (!in_path) return 2;

	FILE *f = fopen(in_path, "rb");
	if (!f) return 1;
	fseek(f, 0, SEEK_END);
	size_t sz = (size_t)ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *buf = malloc(sz ? sz : 1);
	if (!buf || (sz && fread(buf, 1, sz, f) != sz)) { fclose(f); free(buf); return 1; }
	fclose(f);

	size_t off = 0;
	unsigned idx = 0, sms_deliver = 0;
	while (off + 32 <= sz) {
		uint32_t cf = u32(buf + off), plen = u32(buf + off + 4);
		uint32_t ch = cf >> 16;
		if (ch != 7 || plen == 0 || off + 32 + plen > sz) break;
		const uint8_t *pay = buf + off + 32;
		off += 32 + plen; idx++;
		if (plen < 24) continue;
		uint32_t spid = u32(pay + 4), rpid = u32(pay + 12), m32 = u32(pay + 20);
		uint16_t m16 = u16(pay + 20);

		/* Incoming SMS event (MN_CALLBACK_MSG=2): count ONLY, NEVER read or print body */
		if (m16 == 2 && plen >= 32) {
			uint32_t ev = u32(pay + 28);
			if (ev == 3) { /* MN_MSG_EVT_DELIVER */
				sms_deliver++;
				printf("#%u SMS_DELIVER_IND count=%u\n", idx, sms_deliver);
			} else {
				printf("#%u SMS_EVT ev=%u\n", idx, ev);
			}
			continue;
		}

		/* PS/DSM callback events (TAF_PS_EVT_STRU: m32=MN_CALLBACK_PS_CALL or ulEvtId@24 = 0x08xx) */
		if ((m16 == 6 || m32 == 6 || spid == 308 || spid == 152) && plen >= 48) {
			uint32_t ev = u32(pay + 24);
			if (ev == 0x0801 && plen >= 360) {
				/* TAF_PS_CALL_PDP_ACTIVATE_CNF_STRU starts at pay + 28 */
				const uint8_t *c = pay + 28;
				uint32_t bitop = u32(c + 8);
				uint8_t cid = c[12], rab = c[13];
				uint32_t cause = u32(c + 20);
				uint8_t pdp_t = c[24];
				const uint8_t *ip4 = c + 28;
				const uint8_t *ip6 = c + 32;
				/* stDns @ 28+224=252 -> c+224: bitop(4) + prim4(4) + sec4(4) */
				const uint8_t *dns4_p = c + 228;
				const uint8_t *dns4_s = c + 232;
				int v4 = ipv4_nonzero(ip4);
				int v6 = ipv6_nonzero(ip6);
				int d4 = ipv4_nonzero(dns4_p);
				/* usIpv4Mtu: verify dynamically; fallback 1500 */
				uint16_t mtu = 1500;
				printf("#%u PDP_ACTIVATE_CNF cid=%u rab=%u cause=%u pdp=%u v4=%d v6=%d dns4=%d bitop=0x%x\n",
				       idx, cid, rab, cause, pdp_t, v4, v6, d4, bitop);
				if (env_path && v4 && rab >= 5 && rab <= 15) {
					FILE *ef = fopen(env_path, "w");
					if (ef) {
						chmod(env_path, 0600);
						fprintf(ef, "RAB=%u\nIP4=%u.%u.%u.%u\nDNS1=%u.%u.%u.%u\nDNS2=%u.%u.%u.%u\nMTU=%u\n",
							rab, ip4[0], ip4[1], ip4[2], ip4[3],
							dns4_p[0], dns4_p[1], dns4_p[2], dns4_p[3],
							dns4_s[0], dns4_s[1], dns4_s[2], dns4_s[3], mtu);
						fclose(ef);
					}
				}
				continue;
			} else if (ev == 0x0802 && plen >= 48) {
				const uint8_t *c = pay + 28;
				printf("#%u PDP_ACTIVATE_REJ cid=%u pdp=%u cause=%u\n",
				       idx, c[12], c[13], u32(c + 16));
				continue;
			} else if (ev == 0x0808 || ev == 0x0809) {
				const uint8_t *c = pay + 28;
				printf("#%u PDP_DEACTIVATE(0x%04x) cid=%u cause=%u\n",
				       idx, ev, c[12], u32(c + 16));
				continue;
			} else if (ev == 0x0800 + 0x51 || ev == 0x0051) {
				printf("#%u PS_CALL_ORIG_CNF len=%u\n", idx, plen);
				continue;
			}
		}

		if (spid == 157 && m32 == 0x1030 && plen >= 32) {
			printf("#%u PHONE_MODE_QRY_CNF phmode=%u(%s) rslt=%u\n", idx, pay[27], phmode_ad(pay[27]), u32(pay + 28));
		} else if (spid == 157 && m32 == 0x1005 && plen >= 36) {
			printf("#%u PHONE_MODE_SET_CNF phmode=%u(%s) rslt=%u err=%u\n", idx, pay[27], phmode_ad(pay[27]), u32(pay + 28), u32(pay + 32));
		} else if (spid == 157 && m32 == 0x1007 && plen >= 32) {
			printf("#%u SYS_CFG_SET_CNF rslt=%u\n", idx, u32(pay + 28));
		} else if (spid == 157 && m32 == 0x1099 && plen >= 32) {
			printf("#%u ATTACH_CNF rslt=%u\n", idx, u32(pay + 28));
		} else if (spid == 157 && m32 == 0x108a && plen >= 48) {
			/* TAF_MMA_REG_REJ_INFO_IND_STRU: NEVER print stPlmnId@28..35, usLac@44, ulCellId@48 (Kural 22) */
			uint32_t cause = u32(pay + 36);
			uint8_t rat = pay[40], dom = pay[41], rtype = pay[42], orig = pay[46], pdn = pay[47];
			printf("#%u REG_REJ_INFO_IND cause=%u orig=%u pdn=%u rat=%u dom=%u rtype=%u%s\n",
			       idx, cause, orig, pdn, rat, dom, rtype,
			       (cause == 6 || orig == 6) ? " EMM_REJ_KRITIK_ILLEGAL_ME" : "");
		} else if (spid == 157 && m32 == 0x106c && plen >= 36) {
			printf("#%u SYSINFOEX_CNF sup=%u srv=%u dom=%u roam=%u mode=%u(%s) sim=%u sub=%u\n",
			       idx, pay[27], pay[28], pay[29], pay[30], pay[31], sysmode_ad(pay[31]), pay[32], pay[33]);
		} else if (spid == 157 && m32 == 0x104a && plen >= 88) {
			/* Kural 22: usCellDlFreq@36 is mapped to LTE Band only; raw EARFCN is NOT printed */
			uint8_t n_rssi = pay[32], rat = pay[33];
			uint16_t dl_freq = u16(pay + 36);
			int16_t ue_pwr = s16(pay + 40);
			printf("#%u CERSSI_CNF n=%u rat=%u(%s) ueRfPwr=%d rssiVal=%u qual=%u",
			       idx, n_rssi, rat, rat==0?"GSM":(rat==1?"WCDMA":(rat==2?"LTE":"?")),
			       ue_pwr, pay[44], pay[45]);
			if (rat == 0) {
				printf(" G_rssi=%d\n", s16(pay + 48));
			} else if (rat == 1) {
				printf(" W_rscp=%d W_ecio=%d\n", s16(pay + 48), s16(pay + 50));
			} else if (rat == 2) {
				int16_t rsrp_raw = s16(pay + 52), rsrq_raw = s16(pay + 54);
				uint8_t nant = pay[68];
				printf(" band=%s L_rssi=%d L_rsrp=%.1fdBm L_rsrq=%.1fdB L_sinr=%d rxAntNum=%u asRsrpRx=[%d,%d,%d,%d]",
				       lte_band_ad(dl_freq), s16(pay + 48),
				       rsrp_raw / 8.0, rsrq_raw / 8.0, s32(pay + 56), nant,
				       s16(pay + 72), s16(pay + 74), s16(pay + 76), s16(pay + 78));
				if (plen >= 96)
					printf(" alSINRRx=[%d,%d,%d,%d]",
					       s32(pay + 80), s32(pay + 84), s32(pay + 88), s32(pay + 92));
				printf("\n");
			} else {
				printf(" raw48=%d,%d,%d\n", s16(pay + 48), s16(pay + 52), s16(pay + 54));
			}
		} else if (spid == 157 && m32 == 0x109b && plen >= 44) {
			printf("#%u ATTACH_STATUS_CNF cs=%u ps=%u\n", idx, pay[41], pay[42]);
		} else if (spid == 157 && m32 == 0x1088 && plen >= 28) {
			printf("#%u SRV_STATUS_IND(0x1088) srv=%u\n", idx, pay[24]);
		} else if (spid == 157 && m32 == 0x1086 && plen >= 32) {
			printf("#%u MODE_CHANGE_IND(0x1086) mode=%u(%s) sub=%u\n", idx, pay[24], sysmode_ad(pay[24]), pay[25]);
		} else if (spid == 194 && m32 == 0x0093 && plen >= 52) {
			printf("#%u CHIPTEMP_CNF res=%u Gpa=%d Wpa=%d Lpa=%d Sim=%d Bat=%d\n",
			       idx, u32(pay + 28), s32(pay + 32), s32(pay + 36), s32(pay + 40), s32(pay + 44), s32(pay + 48));
		} else if (spid == 194 && m32 == 0x0047 && plen >= 32) {
			printf("#%u VERSION_QRY_CNF\n", idx);
		} else if (spid == 157 && m16 == 4 && plen >= 172) {
			uint32_t err168 = u32(pay + 168);
			uint8_t pin170 = pay[170];
			const char *pstat = (err168 == 0 && pin170 == 255) ? "READY" :
					    (pin170 == 0 || pin170 == 1) ? "PIN_REQUIRED" :
					    (pin170 == 2) ? "PUK_REQUIRED" : "NOT_READY_OR_ABSENT";
			printf("#%u PHONE_CB pevt=%u err168=%u pin170=%u sim=%s\n", idx, pay[24], err168, pin170, pstat);
		} else {
			printf("#%u VOS %u->%u m32=0x%08x len=%u\n", idx, spid, rpid, m32, plen);
		}
	}
	if (sms_deliver)
		printf("TOPLAM_GELEN_SMS=%u\n", sms_deliver);
	free(buf);
	return 0;
}
