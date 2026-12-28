#include <stdio.h>
#include <stdint.h>
#include <assert.h>

#define CONFIG_KK_MODEM_M5B 1
#include "kk-modem-m4-karar.h"

static int pass_n, fail_n;
#define CHK(cond, msg) do { \
	if (cond) { pass_n++; } \
	else { fail_n++; fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

int main(void)
{
	/* Valid System RAM ranges from /proc/iomem */
	CHK(kk_m4_dma_adres_gecerli(0x03718000ULL, 2048), "low RAM < 0x10000000");
	CHK(kk_m4_dma_adres_gecerli(0x10B00000ULL, 2048), "System RAM 0x10B00000");
	CHK(kk_m4_dma_adres_gecerli(0x10E00000ULL, 2048), "System RAM 0x10E00000");
	CHK(kk_m4_dma_adres_gecerli(0x12D00000ULL, 2048), "System RAM 0x12D00000");
	CHK(kk_m4_dma_adres_gecerli(0x29500000ULL, 2048), "System RAM 0x29500000 (was wrongly rejected)");
	CHK(kk_m4_dma_adres_gecerli(0x29F00000ULL, 2048), "System RAM 0x29F00000");
	CHK(kk_m4_dma_adres_gecerli(0x3471C000ULL, 2048), "System RAM 0x3471C000");

	/* Forbidden reserved / modem / MMIO ranges */
	CHK(!kk_m4_dma_adres_gecerli(0x10000000ULL, 2048), "modem shared DDR start");
	CHK(!kk_m4_dma_adres_gecerli(0x1079A000ULL, 2048), "IPF SHM");
	CHK(!kk_m4_dma_adres_gecerli(0x10AFF800ULL, 2048), "modem shared DDR end");
	CHK(!kk_m4_dma_adres_gecerli(0x10C00000ULL, 2048), "reserved 0x10C00000");
	CHK(!kk_m4_dma_adres_gecerli(0x13700000ULL, 2048), "IOMCU reserved");
	CHK(!kk_m4_dma_adres_gecerli(0x19B00000ULL, 2048), "TEE reserved");
	CHK(!kk_m4_dma_adres_gecerli(0x20000000ULL, 2048), "CCPU modem-s start");
	CHK(!kk_m4_dma_adres_gecerli(0x294FF800ULL, 2048), "CCPU modem-s end");
	CHK(!kk_m4_dma_adres_gecerli(0x2D500000ULL, 2048), "reserved 0x2D500000");
	CHK(!kk_m4_dma_adres_gecerli(0xE0000000ULL, 2048), "MMIO start");
	CHK(!kk_m4_dma_adres_gecerli(0xFF038000ULL, 2048), "IPF MMIO");
	CHK(!kk_m4_dma_adres_gecerli(0x00000000ULL, 2048), "NULL addr");
	CHK(!kk_m4_dma_adres_gecerli(0x30000004ULL, 2048), "unaligned addr");

	printf("test-m4-iomem: PASS=%d FAIL=%d\n", pass_n, fail_n);
	return fail_n ? 1 : 0;
}
