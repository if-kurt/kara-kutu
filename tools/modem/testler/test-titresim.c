#include <stdio.h>
#include <string.h>
#include "kk-titresim-karar.h"

static int g_pass, g_fail;
#define T(cond, msg) do { \
	if (cond) { g_pass++; } \
	else { g_fail++; printf("FAIL: %s\n", msg); } \
} while (0)

int main(void)
{
	struct kk_tit_kota k;
	u32 etkin = 0;
	int r, i;

	memset(&k, 0, sizeof(k));

	/* 1. VSET & whitelist checks */
	T(kk_tit_vset_uygun(0x05) == true, "vset 0x05 uygun");
	T(kk_tit_vset_uygun(0xF5) == true, "vset 0xF5 alt 3 bit 0x05 uygun");
	T(kk_tit_vset_uygun(0x04) == false, "vset 0x04 uygun degil");
	T(kk_tit_vset_uygun(0x07) == false, "vset 0x07 (3.2V) uygun degil");
	T(kk_tit_reg_izinli(0x2E, false) == true, "0x2E izinli");
	T(kk_tit_reg_izinli(0x66, false) == false, "0x66 gerekmezken yasak");
	T(kk_tit_reg_izinli(0x66, true) == true, "0x66 gerektiginde izinli");
	T(kk_tit_reg_izinli(0x19, true) == false, "0x19 LDO11 yasak");
	T(kk_tit_reg_izinli(0x1E1, true) == false, "0x1E1 yasak");

	/* 2. RMW & readback */
	T(kk_tit_ctrl_yeni(0x10, true) == 0x11, "ctrl ac ust bitleri korur");
	T(kk_tit_ctrl_yeni(0x11, false) == 0x10, "ctrl kapa ust bitleri korur");
	T(kk_tit_geri_ok_ctrl(0x11, true) == true, "geri ok ac OK");
	T(kk_tit_geri_ok_ctrl(0x10, true) == false, "geri ok ac hata");
	T(kk_tit_geri_ok_ctrl(0x10, false) == true, "geri ok kapa OK");

	/* 3. Bounds: 0=stop, 1..9 -> 10, 500 OK, 501 -> EINVAL */
	r = kk_tit_istek_denetle(&k, 0, 1000, false, &etkin);
	T(r == KK_TIT_DURDUR && etkin == 0, "0 -> DURDUR");
	r = kk_tit_istek_denetle(&k, 10, 1000, false, &etkin);
	T(r == KK_TIT_OK && etkin == 10, "10 ms -> 10 ms taban");
	r = kk_tit_istek_denetle(&k, 500, 1000, false, &etkin);
	T(r == KK_TIT_OK && etkin == 500, "500 ms -> OK");
	r = kk_tit_istek_denetle(&k, 501, 1000, false, &etkin);
	T(r == KK_TIT_RED_SINIR, "501 ms -> RED_SINIR");

	/* 4. Cooldown 20 ms */
	k.son_kapanis_ms = 2000;
	T(kk_tit_istek_denetle(&k, 40, 2010, false, &etkin) == KK_TIT_RED_SOGUMA, "10 ms soguma red");
	T(kk_tit_istek_denetle(&k, 40, 2019, false, &etkin) == KK_TIT_RED_SOGUMA, "19 ms soguma red");
	T(kk_tit_istek_denetle(&k, 40, 2020, false, &etkin) == KK_TIT_OK, "20 ms soguma OK");

	/* 5. Sliding 10s window quota <= 3000 ms */
	memset(&k, 0, sizeof(k));
	for (i = 0; i < 6; i++) {
		u64 t = 1000 + (u64)i * 600;
		r = kk_tit_istek_denetle(&k, 500, t, false, &etkin);
		T(r == KK_TIT_OK && etkin == 500, "6x500ms = 3000ms OK");
		kk_tit_kota_ekle(&k, t, etkin);
		k.son_kapanis_ms = t + etkin;
	}
	T(kk_tit_pencere_ms(&k, 5000) == 3000, "pencere 3000 ms dolu");
	T(kk_tit_istek_denetle(&k, 10, 5000, false, &etkin) == KK_TIT_RED_KOTA, "3030 ms -> RED_KOTA");
	/* After 10s passes past first pulse (bas=1000, bit=1500 -> esik=1500 @ simdi=11500), 500ms frees up */
	T(kk_tit_pencere_ms(&k, 11500) == 2500, "10 sn gecince 500 ms bosaldi");
	T(kk_tit_istek_denetle(&k, 500, 11500, false, &etkin) == KK_TIT_OK, "bosalan 500 ms kabul");

	/* 6. Lockout */
	k.kilitli = 1;
	T(kk_tit_istek_denetle(&k, 50, 20000, false, &etkin) == KK_TIT_RED_KILIT, "kilitli iken red");

	printf("test-titresim: PASS=%d FAIL=%d\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
