/* G160-A birim sinamasi: kk-iomcu-accel-prot.h (I2C, DYNLOAD, parcalama/birlestirme, TAG_ACCEL veri) */
#include <stdio.h>
#include <assert.h>
#include "../wt-sh/drivers/misc/kk-iomcu-accel-prot.h"

struct sim_hat {
	int parca_say;
	struct kk_sh_linker lk;
	const struct kk_sh_pkt_hdr *son;
};

static int hat_tx(const u8 *chunk, unsigned int len, void *ctx)
{
	struct sim_hat *h = (struct sim_hat *)ctx;
	h->parca_say++;
	h->son = kk_sh_birles(&h->lk, chunk, len);
	return 0;
}

int main(void)
{
	/* 1) I2C salt okuma paketi */
	struct kk_sh_i2c_req ireq;
	unsigned int ilen = kk_sh_i2c_oku_paket(&ireq, 7, 0, 0x68, 0x00);
	assert(ilen == 18 && ireq.hd.tag == KK_SH_TAG_I2C && ireq.hd.cmd == KK_SH_CMD_I2C_TRANS_REQ);
	assert(ireq.busid == 0 && ireq.i2c_addr == 0x68 && ireq.rx_len == 1 && ireq.tx_len == 1 && ireq.tx[0] == 0x00);

	/* 2) DYNLOAD paketi */
	struct kk_sh_dynload_req dreq;
	unsigned int dlen = kk_sh_dynload_paket(&dreq, 8, KK_SH_FILE_BMI160_ACC);
	assert(dlen == 14 && dreq.end == 1 && dreq.file_count == 2 && dreq.file_list[0] == 0 && dreq.file_list[1] == 33);

	/* 3) >32 B paket parcalama + birlestirme (4.9 unpack + normalpack) */
	struct {
		struct kk_sh_pkt_hdr hd;
		u32 subcmd;
		struct kk_sh_acc_cfg cfg;
	} __attribute__((packed)) cpkt;
	memset(&cpkt, 0, sizeof(cpkt));
	cpkt.hd.tag = KK_SH_TAG_ACCEL;
	cpkt.hd.cmd = KK_SH_CMD_CONFIG_REQ;
	cpkt.hd.length = (u16)(sizeof(cpkt) - sizeof(cpkt.hd));
	cpkt.subcmd = KK_SH_SUBCMD_SET_PARAM;
	cpkt.cfg.i2c_addr = 0x68;
	cpkt.cfg.axis_map_x = 1;
	cpkt.cfg.negate_z = 1;

	struct sim_hat h;
	memset(&h, 0, sizeof(h));
	kk_sh_linker_sifirla(&h.lk);
	u8 po = 5;
	assert(kk_sh_parcala_gonder(&cpkt, sizeof(cpkt), &po, hat_tx, &h) == 0);
	assert(h.parca_say >= 3 && h.son != NULL);
	assert(h.son->tag == KK_SH_TAG_ACCEL && h.son->cmd == KK_SH_CMD_CONFIG_REQ);
	assert(memcmp(h.son, &cpkt, sizeof(cpkt)) == 0);

	/* 4) TAG_ACCEL veri ayristirma */
	struct {
		struct kk_sh_common_data cd;
		struct kk_sh_xyz xyz;
	} __attribute__((packed)) dpkt;
	memset(&dpkt, 0, sizeof(dpkt));
	dpkt.cd.hd.tag = KK_SH_TAG_ACCEL;
	dpkt.cd.hd.cmd = KK_SH_CMD_DATA_REQ;
	dpkt.cd.hd.length = (u16)(sizeof(dpkt) - sizeof(dpkt.cd.hd));
	dpkt.cd.cnt = 1;
	dpkt.xyz.x = -120; dpkt.xyz.y = 9810; dpkt.xyz.z = 350;
	s32 x = 0, y = 0, z = 0;
	assert(kk_sh_accel_veri_coz(&dpkt.cd.hd, &x, &y, &z) == 1);
	assert(x == -120 && y == 9810 && z == 350);

	printf("TEST_IOMCU_ACCEL TAMAM (4/4 grup gecti)\n");
	return 0;
}
