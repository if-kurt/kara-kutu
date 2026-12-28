/* Kara Kutu G181: abb_oy CCPU bit0 kilidi + 0-yazma reddi + tek-yazma birim testi */
#include <stdio.h>
#include <stdlib.h>
#include "kk-abb-oy-karar.h"

static int pass_n, fail_n;
#define CHK(cond, msg) do { \
	if (cond) { pass_n++; } \
	else { fail_n++; fprintf(stderr, "FAIL: %s\n", msg); } \
} while (0)

int main(void)
{
	u32 y = 0xdeadbeefu;
	bool wg = true;
	int r, tur, yaz_say = 0;
	u32 reg;

	/* --- CCPU henuz yuklenmedi (ccpu_yuklendi=false) --- */
	r = kk_abb_oy_hesapla(0x02u, true, false, &y, &wg);
	CHK(r == 0 && y == 0x03u && wg == true, "CCPU=0: 0x02 ac=1 -> 0x03 yaz=1");

	r = kk_abb_oy_hesapla(0x03u, false, false, &y, &wg);
	CHK(r == 0 && y == 0x02u && wg == true, "CCPU=0: 0x03 ac=0 -> 0x02 yaz=1");

	r = kk_abb_oy_hesapla(0x03u, true, false, &y, &wg);
	CHK(r == 0 && y == 0x03u && wg == false, "CCPU=0: 0x03 ac=1 -> idempotent yaz=0");

	r = kk_abb_oy_hesapla(0x02u, false, false, &y, &wg);
	CHK(r == 0 && y == 0x02u && wg == false, "CCPU=0: 0x02 ac=0 -> idempotent yaz=0");

	/* 0-yazma yasagi CCPU=0 iken de gecerli */
	y = 0xdeadbeefu; wg = true;
	r = kk_abb_oy_hesapla(0x01u, false, false, &y, &wg);
	CHK(r == -EPERM && y == 0xdeadbeefu, "CCPU=0: 0x01 ac=0 -> 0 RED (-EPERM)");

	y = 0xdeadbeefu;
	r = kk_abb_oy_hesapla(0x00u, false, false, &y, &wg);
	CHK(r == -EPERM && y == 0xdeadbeefu, "CCPU=0: 0x00 ac=0 -> 0 RED (-EPERM)");

	r = kk_abb_oy_hesapla(0x00u, true, false, &y, &wg);
	CHK(r == 0 && y == 0x01u && wg == true, "CCPU=0: 0x00 ac=1 -> 0x01 yaz=1");

	/* --- G181 KRITIK: CCPU bir kez yuklendikten sonra (ccpu_yuklendi=true) --- */
	/* 0x03 iken bile bit0 birakma -> RED (-EPERM) */
	y = 0xdeadbeefu;
	r = kk_abb_oy_hesapla(0x03u, false, true, &y, &wg);
	CHK(r == -EPERM && y == 0xdeadbeefu, "CCPU=1: 0x03 ac=0 -> RED (-EPERM)");

	/* 0x02, 0x01, 0x07 iken bit0 birakma -> hepsi RED (-EPERM) */
	CHK(kk_abb_oy_hesapla(0x02u, false, true, &y, &wg) == -EPERM, "CCPU=1: 0x02 ac=0 -> RED");
	CHK(kk_abb_oy_hesapla(0x01u, false, true, &y, &wg) == -EPERM, "CCPU=1: 0x01 ac=0 -> RED");
	CHK(kk_abb_oy_hesapla(0x07u, false, true, &y, &wg) == -EPERM, "CCPU=1: 0x07 ac=0 -> RED");

	/* CCPU uykuda bit1 sildikten sonra (0x01) yeniden acma -> idempotent, yaz_gerek=false! */
	r = kk_abb_oy_hesapla(0x01u, true, true, &y, &wg);
	CHK(r == 0 && y == 0x01u && wg == false, "CCPU=1: 0x01 (CCPU uykuda) ac=1 -> yaz=0");

	/* CCPU uyanikken (0x03) yeniden acma -> idempotent, yaz_gerek=false! */
	r = kk_abb_oy_hesapla(0x03u, true, true, &y, &wg);
	CHK(r == 0 && y == 0x03u && wg == false, "CCPU=1: 0x03 ac=1 -> yaz=0");

	/* 20 donguluk benzetim: acilis basina YALNIZ 1 gercek yazma, 4 dongu siniri yok! */
	reg = 0x02u;
	for (tur = 0; tur < 20; tur++) {
		bool ccpu_up = (tur > 0);
		r = kk_abb_oy_hesapla(reg, true, ccpu_up, &y, &wg);
		CHK(r == 0, "20x dongu: ac=1 basarili");
		if (wg) { reg = y; yaz_say++; }
		/* CCPU uyur (bit1 siler) -> reg=0x01 (asla 0x00 olmaz!) */
		reg &= ~KK_ABB_LPM3_BIT;
		CHK(reg == 0x01u, "20x dongu: CCPU uyuyunca reg=0x01 (!=0)");
		/* bit0 silme girisimi her turda -EPERM */
		CHK(kk_abb_oy_hesapla(reg, false, true, &y, &wg) == -EPERM, "20x dongu: ac=0 -EPERM");
		/* CCPU uyanir (bit1 geri koyar) */
		reg |= KK_ABB_LPM3_BIT;
	}
	CHK(yaz_say == 1, "20x dongu: acilis basina yalniz 1 yazma");

	/* NULL argumanlar -> -EINVAL */
	CHK(kk_abb_oy_hesapla(0x02u, true, false, NULL, &wg) == -EINVAL, "NULL yeni -> -EINVAL");
	CHK(kk_abb_oy_hesapla(0x02u, true, false, &y, NULL) == -EINVAL, "NULL yaz_gerek -> -EINVAL");

	printf("test-abb-oy: PASS=%d FAIL=%d\n", pass_n, fail_n);
	return fail_n ? 1 : 0;
}
