#include "hakios_bb_qmux.c"
#include <assert.h>
#include <stdio.h>
static struct hakios_bb_qmux q;
static uint8_t o[3][4096],cid[256];
static unsigned ch;
static struct hakios_bb_qmux_result send_req(uint8_t service,uint16_t message,const uint8_t *data,unsigned len,int expect){
 uint8_t buf[128]={1,12+len,0,0,service,cid[service],0,7,0,message,message>>8,len,0};
 assert(len<=100);
 if(len)memcpy(buf+13,data,len);
 struct hakios_bb_qmux_result r=hakios_bb_qmux_from_host(&q,ch,buf,len+13,o[0],o[1],4096,o[2],4096);
 if(expect==-2)assert(r.action==HAKIOS_BB_ACT_DROP);
 else if(expect==-1){assert(r.action==HAKIOS_BB_ACT_TO_MODEM); assert(bb_rd16(o[2]+3)==message);}
 else {
  assert(r.action==HAKIOS_BB_ACT_TO_HOST&&r.host_count==1&&r.host_ch[0]==ch);
  assert(o[0][4]==service&&o[0][5]==cid[service]&&bb_rd16(o[0]+7)==7&&bb_rd16(o[0]+9)==message);
  assert(bb_rd16(o[0]+16)==!!expect&&bb_rd16(o[0]+18)==expect);
 }
 return r;
}
int main(void){
 for(ch=0;ch<2;ch++){
  hakios_bb_qmux_init(&q);
  uint8_t services[]={1,2,3,11,34,42};
  for(unsigned i=0;i<sizeof services;i++){
   uint8_t svc=services[i];
   assert(hakios_bb_qmux_server_new(&q,svc,1,0,100+svc));
   int slot=qmux_client_alloc(&q,ch,svc);assert(slot>=0);
   cid[svc]=q.clients[slot].cid;
  }
  int deny=HAKIOS_BB_QMI_ERR_NOT_SUPPORTED;
  uint8_t x[]={1,1,0,1};
  send_req(11,0x38,x,4,deny);send_req(11,0x46,x,4,deny);
  send_req(42,0x4e,x,4,deny);send_req(1,0xc8,x,4,0);send_req(1,0xcd,x,4,deny);
  send_req(11,0x2f,NULL,0,-1);
  for(int id=0x40;id<=0x60;id++)
   send_req(34,id,x,4,(id==0x4b||id==0x4d||id==0x4e||id==0x55||id==0x58)?0:deny);
  uint8_t ext[]={0xa5,1,0,2,0xa4,0,0,0xa6,2,0,1,2};
  send_req(3,0x33,ext,sizeof ext,0);
  for(unsigned i=0xa0;i<=255;i++){
   uint8_t p[]={i,1,0,8,0x31,1,0,2,i,2,0,4,9};
   send_req(3,0x33,p,4,0);
   struct hakios_bb_qmux_result r=send_req(3,0x33,p,sizeof p,-1);
   assert(r.modem_len==11&&bb_rd16(o[2]+5)==4&&!memcmp(o[2]+7,p+4,4));
   /* Consume the response to avoid filling the shared NAS transaction table. */
   uint8_t rsp[]={2,o[2][1],o[2][2],0x33,0,7,0,2,4,0,0,0,0,0};
   struct hakios_bb_qmux_result ret=hakios_bb_qmux_from_modem(&q,r.local_port,0,rsp,sizeof rsp,o[0],o[1],4096);
   assert(ret.action==HAKIOS_BB_ACT_TO_HOST&&ret.host_ch[0]==ch);
   send_req(3,0x33,p,3,-2);
  }
  send_req(3,0x33,x,4,-1);
  for(unsigned i=0;i<=4;i++){
   x[3]=i;
   struct hakios_bb_qmux_result r=send_req(2,0x2e,x,4,-1);
   assert(r.evt_ms_a==i&&o[2][10]==i);
  }
 }
 /* V97j/V97l: activation indication carries accepted slots and identities. */
 {
  struct hakios_bb_qmux aq;
  uint8_t ind[256], iccid[10]={1,2,3,4,5,6,7,8,9,0x10}, imsi[8]={1,2,3,4,5,6,7,8};
  uint16_t tl, vl;
  const uint8_t *v;
  hakios_bb_qmux_init(&aq);
  __atomic_store_n(&g_bb_radio_obs.uim_pres_mask, 0U, __ATOMIC_RELEASE);
  aq.act_registered=1U;aq.act_cid=0x21;
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  assert(ind[6]==HAKIOS_BB_QMI_FLAG_IND&&bb_rd16(ind+9)==0xB00CU&&ind[4]==HAKIOS_BB_SVC_BSP);
  tl=bb_rd16(ind+11);
  assert(qmi_tlv_find(ind+13,tl,0x52U,&vl)==NULL);
  v=qmi_tlv_find(ind+13,tl,0x01U,&vl);assert(v&&vl==1U&&v[0]==0U);
  v=qmi_tlv_find(ind+13,tl,0x4FU,&vl);assert(v&&vl==1U&&v[0]==2U);
  /* 23G90 MCommandDrivers maps the wire value 3 to kCardProvisionedStateProvisioned;
   * wire 2 is kCardProvisionedStateProvisioningFailed. */
  v=qmi_tlv_find(ind+13,tl,0x50U,&vl);assert(v&&vl==1U&&v[0]==3U);
  v=qmi_tlv_find(ind+13,tl,0x56U,&vl);assert(v&&vl==1U&&v[0]==1U);
  v=qmi_tlv_find(ind+13,tl,0x57U,&vl);assert(v&&vl==1U&&v[0]==1U);
  /* 0x53/0x54 accepted、0x58/0x59/0x63/0x64 归零，与 ios-27.2-on-xiaomi15ultra 的
   * cbm_activation 一致（iOS 27.2 的 CommCenter 仍按 mutable TLV 解析）。 */
  v=qmi_tlv_find(ind+13,tl,0x53U,&vl);assert(v&&vl==1U&&v[0]==1U);
  v=qmi_tlv_find(ind+13,tl,0x54U,&vl);assert(v&&vl==1U&&v[0]==1U);
  v=qmi_tlv_find(ind+13,tl,0x58U,&vl);assert(v&&vl==1U&&v[0]==0U);
  v=qmi_tlv_find(ind+13,tl,0x59U,&vl);assert(v&&vl==1U&&v[0]==0U);
  v=qmi_tlv_find(ind+13,tl,0x63U,&vl);assert(v&&vl==1U&&v[0]==0U);
  v=qmi_tlv_find(ind+13,tl,0x64U,&vl);assert(v&&vl==1U&&v[0]==0U);
  assert(qmi_tlv_find(ind+13,tl,0x42U,&vl)==NULL&&qmi_tlv_find(ind+13,tl,0x43U,&vl)==NULL);
  assert(qmi_tlv_find(ind+13,tl,0x51U,&vl)==NULL&&qmi_tlv_find(ind+13,tl,0x46U,&vl)==NULL);
  memcpy(aq.iccid_bcd[0],iccid,10);aq.iccid_valid_mask=1U;
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  tl=bb_rd16(ind+11);v=qmi_tlv_find(ind+13,tl,0x42U,&vl);assert(v&&vl==10U&&!memcmp(v,iccid,10));
  assert(qmi_tlv_find(ind+13,tl,0x43U,&vl)==NULL);
  memcpy(aq.imsi_bcd[0],imsi,8);aq.imsi_valid_mask=1U;
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  tl=bb_rd16(ind+11);v=qmi_tlv_find(ind+13,tl,0x43U,&vl);assert(v&&vl==8U&&!memcmp(v,imsi,8));
  /* Slot 2: E-ICCID present but no EF_IMSI -> 0x51 (wire 3) + 0x46 only. */
  memcpy(aq.iccid_bcd[1],iccid,10);aq.iccid_valid_mask=3U;
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  tl=bb_rd16(ind+11);
  v=qmi_tlv_find(ind+13,tl,0x51U,&vl);assert(v&&vl==1U&&v[0]==3U);
  v=qmi_tlv_find(ind+13,tl,0x46U,&vl);assert(v&&vl==10U&&!memcmp(v,iccid,10));
  assert(qmi_tlv_find(ind+13,tl,0x47U,&vl)==NULL);
  memcpy(aq.imsi_bcd[1],imsi,8);aq.imsi_valid_mask=3U;
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  tl=bb_rd16(ind+11);v=qmi_tlv_find(ind+13,tl,0x47U,&vl);assert(v&&vl==8U&&!memcmp(v,imsi,8));
  /* Ultra cbm_activation: 0x43 is sent whenever slot1 IMSI is known, even without ICCID. */
  aq.iccid_valid_mask=0U;aq.imsi_valid_mask=1U;
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  tl=bb_rd16(ind+11);
  assert(qmi_tlv_find(ind+13,tl,0x42U,&vl)==NULL);
  v=qmi_tlv_find(ind+13,tl,0x43U,&vl);assert(v&&vl==8U&&!memcmp(v,imsi,8));
  assert(qmi_tlv_find(ind+13,tl,0x51U,&vl)==NULL);
  /* Ultra cbm_activation: 0x51 is sent when slot2 is present in the UIM CardStatus mask. */
  aq.iccid_valid_mask=0U;aq.imsi_valid_mask=0U;
  __atomic_store_n(&g_bb_radio_obs.uim_pres_mask, 2U, __ATOMIC_RELEASE);
  assert(hakios_bb_qmux_build_activation_ind(&aq,ind,sizeof ind)>0);
  tl=bb_rd16(ind+11);
  v=qmi_tlv_find(ind+13,tl,0x51U,&vl);assert(v&&vl==1U&&v[0]==3U);
  assert(qmi_tlv_find(ind+13,tl,0x46U,&vl)==NULL&&qmi_tlv_find(ind+13,tl,0x47U,&vl)==NULL);
  __atomic_store_n(&g_bb_radio_obs.uim_pres_mask, 0U, __ATOMIC_RELEASE);
  puts("PASS V97l activation indication (accepted 0x53/0x54, card provisioned wire 3, ICCID/IMSI gated)");
 }

 puts("PASS both channels: preserve subscription, local attach, 33 COEX cases, 96 pure/mixed/malformed NAS extension cases each, response routing, DMS passthrough");
}
