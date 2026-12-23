/*
 * V97j 激活指示二进制补丁体。
 *
 * 与 versions/dada-port97j/hakios_bb_qmux.c 中
 * hakios_bb_qmux_build_activation_ind() 输出逐字节一致，但把
 * qmi_tlv_put / qmux_build_sdu_frame / qmux_secure_zero 全部展开为
 * 自包含代码：不调用外部函数、不引用外部常量，因此可以直接替换
 * V97i 内核 __TEXT_EXEC,__text 中同地址的旧函数（568 字节空间）。
 *
 * 23G90 BSP 0xb00c 激活指示：
 *   0x01 ActivationState=0, 0x4f 服务预配=2, 0x50 卡预配=2,
 *   0x56/0x57 SIM 锁接受=1, 0x52 激活结果=0；
 *   仅在已抓到卡 1 ICCID 时发 0x42(10B)，ICCID+IMSI 都抓到才再发 0x43(8B)。
 */
#include <stdint.h>
#include <stddef.h>
#include "sys/hakios_bb_bridge.h"

uint32_t
hakios_bb_qmux_build_activation_ind(const struct hakios_bb_qmux *q, uint8_t *out, uint32_t room)
{
	uint32_t iccid, imsi, w, total, qlen;
	uint8_t *t;

	if (q == NULL || q->act_registered == 0U || out == NULL) {
		return 0U;
	}
	iccid = (q->iccid_valid_mask & 0x01U) != 0U ? 1U : 0U;
	imsi = (iccid != 0U && (q->imsi_valid_mask & 0x01U) != 0U) ? 1U : 0U;
	w = 24U + (iccid != 0U ? 13U : 0U) + (imsi != 0U ? 11U : 0U);
	total = 13U + w;
	if (total > room || total > 0xFFFFU) {
		return 0U;
	}
	qlen = total - 1U;
	out[0] = HAKIOS_BB_QMUX_IF_TYPE;
	out[1] = (uint8_t)qlen;
	out[2] = (uint8_t)(qlen >> 8);
	out[3] = HAKIOS_BB_QMUX_FLAG_SVC;
	out[4] = HAKIOS_BB_SVC_BSP;
	out[5] = q->act_cid;
	out[6] = HAKIOS_BB_QMI_FLAG_IND;
	out[7] = 0U;
	out[8] = 0U;
	out[9] = 0x0CU;
	out[10] = 0xB0U;
	out[11] = (uint8_t)w;
	out[12] = (uint8_t)(w >> 8);
	t = out + 13U;
	t[0] = 0x01U; t[1] = 1U; t[2] = 0U; t[3] = 0U; t += 4U;
	t[0] = 0x4FU; t[1] = 1U; t[2] = 0U; t[3] = 2U; t += 4U;
	t[0] = 0x50U; t[1] = 1U; t[2] = 0U; t[3] = 2U; t += 4U;
	t[0] = 0x56U; t[1] = 1U; t[2] = 0U; t[3] = 1U; t += 4U;
	t[0] = 0x57U; t[1] = 1U; t[2] = 0U; t[3] = 1U; t += 4U;
	t[0] = 0x52U; t[1] = 1U; t[2] = 0U; t[3] = 0U; t += 4U;
	if (iccid != 0U) {
		t[0] = 0x42U; t[1] = 10U; t[2] = 0U; t += 3U;
		for (uint32_t i = 0U; i < 10U; i++) {
			t[i] = q->iccid_bcd[0][i];
		}
		t += 10U;
		if (imsi != 0U) {
			t[0] = 0x43U; t[1] = 8U; t[2] = 0U; t += 3U;
			for (uint32_t i = 0U; i < 8U; i++) {
				t[i] = q->imsi_bcd[0][i];
			}
		}
	}
	return total;
}
