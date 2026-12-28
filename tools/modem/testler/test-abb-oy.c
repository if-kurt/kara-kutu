/* Kara Kutu G179: abb_oy 0-yazma reddi host birim testi */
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
	int r;

	/* Normal acilis: 0x2 -> 0x3 */
	r = kk_abb_oy_hesapla(0x02u, true, &y);
	CHK(r == 0 && y == 0x03u, "0x02 + ac=true -> 0x03");

	/* Normal kapanis: 0x3 -> 0x2 (baslangic degerine donus, LPM3 biti korunur) */
	r = kk_abb_oy_hesapla(0x03u, false, &y);
	CHK(r == 0 && y == 0x02u, "0x03 + ac=false -> 0x02");

	/* Idempotent acilis: 0x3 -> 0x3 */
	r = kk_abb_oy_hesapla(0x03u, true, &y);
	CHK(r == 0 && y == 0x03u, "0x03 + ac=true -> 0x03");

	/* Idempotent kapanis: 0x2 -> 0x2 */
	r = kk_abb_oy_hesapla(0x02u, false, &y);
	CHK(r == 0 && y == 0x02u, "0x02 + ac=false -> 0x02");

	/* KRITIK: LPM3 biti yokken (0x1) bit0 kapatma 0 uretecek -> RED (-EPERM) */
	y = 0xdeadbeefu;
	r = kk_abb_oy_hesapla(0x01u, false, &y);
	CHK(r == -EPERM && y == 0xdeadbeefu, "0x01 + ac=false -> 0 RED (-EPERM)");

	/* KRITIK: 0x00 iken kapatma -> RED (-EPERM) */
	y = 0xdeadbeefu;
	r = kk_abb_oy_hesapla(0x00u, false, &y);
	CHK(r == -EPERM && y == 0xdeadbeefu, "0x00 + ac=false -> 0 RED (-EPERM)");

	/* 0x00 iken acma -> 0x01 (0 degil, izinli) */
	r = kk_abb_oy_hesapla(0x00u, true, &y);
	CHK(r == 0 && y == 0x01u, "0x00 + ac=true -> 0x01");

	/* Diger ust bitler korunur: 0x06 -> 0x07 -> 0x06 */
	r = kk_abb_oy_hesapla(0x06u, true, &y);
	CHK(r == 0 && y == 0x07u, "0x06 + ac=true -> 0x07");
	r = kk_abb_oy_hesapla(0x07u, false, &y);
	CHK(r == 0 && y == 0x06u, "0x07 + ac=false -> 0x06");

	/* NULL cikti -> -EINVAL */
	r = kk_abb_oy_hesapla(0x02u, true, NULL);
	CHK(r == -EINVAL, "NULL yeni -> -EINVAL");

	printf("test-abb-oy: PASS=%d FAIL=%d\n", pass_n, fail_n);
	return fail_n ? 1 : 0;
}
