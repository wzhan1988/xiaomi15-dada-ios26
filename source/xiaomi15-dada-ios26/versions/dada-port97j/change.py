from pathlib import Path as P
import difflib

b = P('../dada-port97i')

func = '''hakios_bb_qmux_build_activation_ind(const struct hakios_bb_qmux *q, uint8_t *out, uint32_t room)
{
	/*
	 * 23G90 BSP 0xb00c activation indication (bsp::ActivationState):
	 *   TLV 0x01 ActivationState      = 0 (kActivated)
	 *   TLV 0x4f Service provisioned  = 2 (kProvisioned)
	 *   TLV 0x50 Card provisioned     = 2 (kCardProvisionedStateProvisioned)
	 *   TLV 0x56 Slot 1 SIM-lock OK   = 1
	 *   TLV 0x57 Slot 2 SIM-lock OK   = 1
	 *   TLV 0x52 Activation result    = 0 (CommCenter rejects any other value)
	 *   TLV 0x42/0x43 Slot 1 ICCID (10B) and IMSI (8B), reading-order BCD,
	 *   sent only after CommCenter's own UIM Read Transparent answers
	 *   supplied them. Without them CommCenter reports "BB activated, but
	 *   there is no SIM" and sets up no carrier bundle, APN or data context.
	 */
	uint8_t tlvs[64];
	uint32_t w = 0U;
	uint8_t activated = 0U;     /* bsp::ActivationState::kActivated */
	uint8_t provisioned = 2U;   /* kProvisioned / kCardProvisionedStateProvisioned */
	uint8_t yes = 1U;           /* Slot 1/2 accepted by the SIM lock */
	uint8_t result = 0U;        /* 23G90 activation result (TLV 0x52) */

	if (q == NULL || q->act_registered == 0U || out == NULL) {
		return 0U;
	}
	w += qmi_tlv_put(tlvs + w, (uint32_t)sizeof(tlvs) - w, 0x01U, &activated, 1U);
	w += qmi_tlv_put(tlvs + w, (uint32_t)sizeof(tlvs) - w, 0x4FU, &provisioned, 1U);
	w += qmi_tlv_put(tlvs + w, (uint32_t)sizeof(tlvs) - w, 0x50U, &provisioned, 1U);
	w += qmi_tlv_put(tlvs + w, (uint32_t)sizeof(tlvs) - w, 0x56U, &yes, 1U);
	w += qmi_tlv_put(tlvs + w, (uint32_t)sizeof(tlvs) - w, 0x57U, &yes, 1U);
	w += qmi_tlv_put(tlvs + w, (uint32_t)sizeof(tlvs) - w, 0x52U, &result, 1U);
	if ((q->iccid_valid_mask & 0x01U) != 0U) {
		w += qmi_tlv_put(tlvs + w, (uint32_t)sizeof(tlvs) - w, 0x42U,
		    q->iccid_bcd[0], HAKIOS_BB_ICCID_BCD_LEN);
		if ((q->imsi_valid_mask & 0x01U) != 0U) {
			w += qmi_tlv_put(tlvs + w, (uint32_t)sizeof(tlvs) - w, 0x43U,
			    q->imsi_bcd[0], HAKIOS_BB_IMSI_BCD_LEN);
		}
	}
	uint32_t built = qmux_build_sdu_frame(HAKIOS_BB_QMI_FLAG_IND, 0U, 0xB00CU,
	    HAKIOS_BB_SVC_BSP, q->act_cid, 0U, tlvs, w, out, room);
	qmux_secure_zero(tlvs, sizeof(tlvs));
	return built;
}
'''

f = P('hakios_bb_qmux.c')
src = (b / 'hakios_bb_qmux.c').read_text()
head = 'hakios_bb_qmux_build_activation_ind(const struct hakios_bb_qmux *q, uint8_t *out, uint32_t room)\n{'
i = src.index(head)
j = src.index('\n}\n', i) + 3
out = src[:i] + func + src[j:]
assert out != src
P('orig/hakios_bb_qmux.c').write_text(src)
f.write_text(out, newline='\n')
P('hakios_bb_qmux.c.patch').write_text(''.join(difflib.unified_diff(
    src.splitlines(True), out.splitlines(True),
    'a/hakios_bb_qmux.c', 'b/hakios_bb_qmux.c')), newline='\n')

test = (b / 'test97h.c').read_text()
marker = '\n puts("PASS both channels'
assert test.count(marker) == 1
extra = '''
 /* V97j: 23G90 activation indication carries the result (0x52=0) and identities. */
 {
  struct hakios_bb_qmux aq;
  uint8_t ind[256], iccid[10]={1,2,3,4,5,6,7,8,9,0x10}, imsi[8]={1,2,3,4,5,6,7,8};
  uint16_t tl, vl;
  const uint8_t *v;
  hakios_bb_qmux_init(&aq);
  aq.act_registered=1U;aq.act_cid=0x21;
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  assert(ind[6]==HAKIOS_BB_QMI_FLAG_IND&&bb_rd16(ind+9)==0xB00CU&&ind[4]==HAKIOS_BB_SVC_BSP);
  tl=bb_rd16(ind+11);v=qmi_tlv_find(ind+13,tl,0x52U,&vl);assert(v&&vl==1U&&v[0]==0U);
  v=qmi_tlv_find(ind+13,tl,0x01U,&vl);assert(v&&vl==1U&&v[0]==0U);
  v=qmi_tlv_find(ind+13,tl,0x4FU,&vl);assert(v&&vl==1U&&v[0]==2U);
  v=qmi_tlv_find(ind+13,tl,0x50U,&vl);assert(v&&vl==1U&&v[0]==2U);
  v=qmi_tlv_find(ind+13,tl,0x56U,&vl);assert(v&&vl==1U&&v[0]==1U);
  v=qmi_tlv_find(ind+13,tl,0x57U,&vl);assert(v&&vl==1U&&v[0]==1U);
  assert(qmi_tlv_find(ind+13,tl,0x42U,&vl)==NULL&&qmi_tlv_find(ind+13,tl,0x43U,&vl)==NULL);
  memcpy(aq.iccid_bcd[0],iccid,10);aq.iccid_valid_mask=1U;
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  tl=bb_rd16(ind+11);v=qmi_tlv_find(ind+13,tl,0x42U,&vl);assert(v&&vl==10U&&!memcmp(v,iccid,10));
  assert(qmi_tlv_find(ind+13,tl,0x43U,&vl)==NULL);
  memcpy(aq.imsi_bcd[0],imsi,8);aq.imsi_valid_mask=1U;
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  tl=bb_rd16(ind+11);v=qmi_tlv_find(ind+13,tl,0x43U,&vl);assert(v&&vl==8U&&!memcmp(v,imsi,8));
  puts("PASS V97j activation indication (0x52 result, ICCID/IMSI gated)");
 }
'''
P('test97j.c').write_text(test.replace(marker, extra + marker), newline='\n')
print('V97j source and tests written')
