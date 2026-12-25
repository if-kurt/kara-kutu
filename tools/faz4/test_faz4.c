/* SPDX-License-Identifier: GPL-2.0 */
/* G156-C birim testi: kk-faz4-karar.h (BC1.2 B1-B3 + kademeli DCP IIN + DPM/buck_ok/OTG/cikar-tak) */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define BIT(n) (1u << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define IS_ENABLED(x) 0

#include "kk-faz4-karar.h"

struct sahte_bc {
	unsigned int r[0x50];
	unsigned int ms;
	int mod; /* 0=SDP, 1=CDP, 2=DCP, 3=UNKNOWN(DCD timeout), 4=boz_geri */
	int yasak;
};

static unsigned int b_rd(void *ctx, unsigned int off)
{
	struct sahte_bc *s = ctx;
	if (!kk_f4_bc_okuma_izinli(off)) { s->yasak++; return 0; }
	if (off == KK_F4_BC_STS2) {
		unsigned int v = 0;
		unsigned int c5 = s->r[KK_F4_BC_CTRL5];
		if (c5 & KK_F4_BC5_DCD_EN) {
			/* DCD: mod==3 ise fs_vplus hep 1 (timeout); digerlerinde 0 */
			if (s->mod == 3) v |= KK_F4_STS2_FS_VPLUS;
		} else if ((c5 & (KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN)) == (KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN)) {
			if (!(c5 & KK_F4_BC5_CHRG_SEL)) {
				/* Primary: SDP -> 0, CDP/DCP -> 1 */
				if (s->mod == 1 || s->mod == 2) v |= KK_F4_STS2_CHG_DET;
			} else {
				/* Secondary: CDP -> 0, DCP -> 1 */
				if (s->mod == 2) v |= KK_F4_STS2_CHG_DET;
			}
		}
		return v;
	}
	return s->r[off];
}

static void b_wr(void *ctx, unsigned int off, unsigned int val)
{
	struct sahte_bc *s = ctx;
	if (off != KK_F4_BC_CTRL3 && off != KK_F4_BC_CTRL4 && off != KK_F4_BC_CTRL5) {
		s->yasak++;
		return;
	}
	if (s->mod == 4 && off == KK_F4_BC_CTRL5)
		return; /* geri okuma hatasi benzetimi */
	s->r[off] = val;
}

static void b_ms(void *ctx, unsigned int ms) { ((struct sahte_bc *)ctx)->ms += ms; }
static unsigned int b_now(void *ctx) { return ((struct sahte_bc *)ctx)->ms; }

int main(void)
{
	/* 1. Beyaz liste denetimleri */
	struct kk_f4_ayar ay2000 = { .dcp_tavan_ma = 2000 };
	struct kk_f4_ayar ay1500 = { .dcp_tavan_ma = 1500 };
	assert(kk_f4_kod_izinli(KK_F4_KOD_470, &ay2000) == 1);
	assert(kk_f4_kod_izinli(KK_F4_KOD_1000, &ay2000) == 1);
	assert(kk_f4_kod_izinli(KK_F4_KOD_1500, &ay2000) == 1);
	assert(kk_f4_kod_izinli(KK_F4_KOD_2000, &ay2000) == 1);
	assert(kk_f4_kod_izinli(KK_F4_KOD_2000, &ay1500) == 0);
	assert(kk_f4_kod_izinli(3, &ay2000) == 0);  /* 900 yedek yok! */
	assert(kk_f4_kod_izinli(15, &ay2000) == 0); /* >2000 yasak! */
	assert(kk_f4_deger_izinli(0x0a) == 1 && kk_f4_deger_izinli(0x12) == 1);
	assert(kk_f4_deger_izinli(0x26) == 1 && kk_f4_deger_izinli(0x3a) == 1);
	assert(kk_f4_deger_izinli(0x0e) == 0 && kk_f4_deger_izinli(0x3e) == 0);
	assert(kk_f4_yaz_deger(0x0a, KK_F4_KOD_1000) == 0x12);
	assert(kk_f4_yaz_deger(0x0a, KK_F4_KOD_1500) == 0x26);
	assert(kk_f4_yaz_deger(0x0a, KK_F4_KOD_2000) == 0x3a);

	/* 2. BC1.2 4 tip + temiz cikis (BC_CTRL3==0) + hata geri alma */
	int beklenen[5] = { KK_F4_SDP, KK_F4_CDP, KK_F4_DCP, KK_F4_UNKNOWN, KK_F4_UNKNOWN };
	for (int m = 0; m < 5; m++) {
		struct sahte_bc sb;
		struct kk_f4_bc_io io = { .ctx = &sb, .rd = b_rd, .wr = b_wr, .ms = b_ms, .now_ms = b_now, .dcp_kapat = 1 };
		struct kk_f4_bc_ozet z;
		memset(&sb, 0, sizeof(sb));
		sb.r[KK_F4_BC_CTRL4] = KK_F4_BC4_SUSPENDM;
		sb.mod = m;
		int t = kk_f4_bc_kos(&io, &z);
		assert(t == beklenen[m] && sb.yasak == 0);
		assert((z.son[0] & KK_F4_BC3_MODE) == 0); /* her tipte BC_CTRL3=0 temiz donus! */
		assert((z.son[1] & KK_F4_BC4_SUSPENDM) != 0);
		assert((z.son[2] & KK_F4_BC5_MASKE) == 0);
	}

	/* 3. SDP, CDP ve UNKNOWN: 0x60 yazmasi 0, tavan 470, bagli oturumda bc_tetikle=0 */
	int tipler[3] = { KK_F4_SDP, KK_F4_CDP, KK_F4_UNKNOWN };
	for (int i = 0; i < 3; i++) {
		struct kk_f4_durum d;
		struct kk_f4_cikti c;
		memset(&d, 0, sizeof(d));
		for (int t = 0; t < 10; t++) {
			struct kk_f4_girdi g = { .pmic_vbus = 1, .status0 = 0x80, .otg2 = 0x08,
						 .bc_yeni = (t == 0 ? tipler[i] : -1), .sarj = 0,
						 .otg_aktif = 0, .mevcut_ma = 470 };
			kk_f4_tik(&d, &ay2000, &g, &c);
			assert(c.yaz_kod == KK_F4_NONE && c.hedef_kod == KK_F4_KOD_470);
			assert(c.tavan_ma == 470 && c.bc_tetikle == 0);
		}
	}

	/* 4. Kesin DCP: kademeli 470 -> 1000 -> 1500 -> 2000 (her kademe 2 sn) */
	{
		struct kk_f4_durum d;
		struct kk_f4_cikti c;
		memset(&d, 0, sizeof(d));
		int mev = 470;
		int sira[3] = { 1000, 1500, 2000 };
		int k_idx = 0;
		for (int t = 0; t < 10; t++) {
			struct kk_f4_girdi g = { .pmic_vbus = 1, .status0 = 0x80, .otg2 = 0x08,
						 .bc_yeni = (t == 0 ? KK_F4_DCP : -1), .sarj = 0,
						 .otg_aktif = 0, .mevcut_ma = mev };
			kk_f4_tik(&d, &ay2000, &g, &c);
			if (c.yaz_kod != KK_F4_NONE) {
				mev = kk_f4_kod_ma(c.yaz_kod);
				assert(k_idx < 3 && mev == sira[k_idx]);
				k_idx++;
			}
		}
		assert(k_idx == 3 && mev == 2000 && c.tavan_ma == 2000);

		/* 5. DPM=1 ilk tikte <= 1 sn'de 470 + oturum boyu kilit! */
		struct kk_f4_girdi gdpm = { .pmic_vbus = 1, .status0 = 0x84, .otg2 = 0x08,
					    .bc_yeni = -1, .sarj = 1, .otg_aktif = 0, .mevcut_ma = 2000 };
		kk_f4_tik(&d, &ay2000, &gdpm, &c);
		assert(c.yaz_kod == KK_F4_KOD_470 && d.dpm_kilit == 1); /* SARJ'da bile aninda dusurur! */
		/* DPM gecse de oturum boyu 470 kalir */
		for (int t = 0; t < 5; t++) {
			struct kk_f4_girdi gok = { .pmic_vbus = 1, .status0 = 0x80, .otg2 = 0x08,
						   .bc_yeni = -1, .sarj = 0, .otg_aktif = 0, .mevcut_ma = 470 };
			kk_f4_tik(&d, &ay2000, &gok, &c);
			assert(c.yaz_kod == KK_F4_NONE && c.hedef_kod == KK_F4_KOD_470);
		}

		/* 6. Cikar-tak (2 ardisik VBUS=0 -> yeni VBUS=1): bc_tetikle=1 yalniz bir kez! */
		struct kk_f4_girdi g0 = { .pmic_vbus = 0, .status0 = 0x00, .otg2 = 0x08,
					  .bc_yeni = -1, .sarj = 0, .otg_aktif = 0, .mevcut_ma = 470 };
		kk_f4_tik(&d, &ay2000, &g0, &c);
		kk_f4_tik(&d, &ay2000, &g0, &c);
		assert(d.vbus == 0 && d.vbus_kesildi == 1 && c.olay == KK_F4_OLAY_CIKARMA);

		struct kk_f4_girdi g1 = { .pmic_vbus = 1, .status0 = 0x80, .otg2 = 0x08,
					  .bc_yeni = -1, .sarj = 0, .otg_aktif = 0, .mevcut_ma = 470 };
		kk_f4_tik(&d, &ay2000, &g1, &c);
		assert(c.bc_tetikle == 1 && c.olay == KK_F4_OLAY_BC_ISTEK);
		/* Sonraki tiklerde artik bc_tetikle=0 (bagli oturumda BC'ye dokunulmaz!) */
		kk_f4_tik(&d, &ay2000, &g1, &c);
		assert(c.bc_tetikle == 0);
	}

	/* 7. OTG aktifken 470 + BC yok + 3 yazma hatasinda kalici kilit */
	{
		struct kk_f4_durum d;
		struct kk_f4_cikti c;
		memset(&d, 0, sizeof(d));
		struct kk_f4_girdi gotg = { .pmic_vbus = 1, .status0 = 0x80, .otg2 = 0x08,
					    .bc_yeni = KK_F4_DCP, .sarj = 0, .otg_aktif = 1, .mevcut_ma = 1500 };
		kk_f4_tik(&d, &ay2000, &gotg, &c);
		assert(c.yaz_kod == KK_F4_KOD_470 && c.bc_tetikle == 0);
		kk_f4_yazma_sonuc(&d, 0);
		kk_f4_yazma_sonuc(&d, 0);
		assert(d.kilit == 0 && d.yukselt_yasak == 1);
		kk_f4_yazma_sonuc(&d, 0);
		assert(d.kilit == 1);
	}

	printf("test_faz4: TUM 7 GRUP GECTI (0 hata)\n");
	return 0;
}
