#include <sys/hakios_bb_bridge.h>
#include "kernel-annibale_bb_sahara.h"
#include <cassert>
#include <cstdio>
#include <cstring>
struct hakios_bb_runtime{
 hakios_bb_sahara_state sahara;
 uint32_t d97f_remaining,d97f_requests,d97f_chunks,d97f_done,d97f_error;
};
static void
d97f_store32(uint8_t *p, uint32_t x)
{
	for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(x >> (8U * i));
}

static void
d97f_start(hakios_bb_runtime *rt, struct hakios_bb_sahara_out *out)
{
	rt->d97f_remaining = 0;
	hakios_bb_sahara_start(&rt->sahara, out);
	if (out->count == 1 && out->len[0] == 48)
		d97f_store32(out->pkt[0] + 16, 0U);
}

static void
d97f_abandon(hakios_bb_runtime *rt)
{
	if (!rt->d97f_remaining) return;
	rt->d97f_remaining = 0;
	rt->d97f_error++;
	hakios_bb_sahara_init(&rt->sahara, rt->sahara.image_id);
}

static void
d97f_receive(hakios_bb_runtime *rt, const uint8_t *data, uint32_t len,
    struct hakios_bb_sahara_out *out)
{
	struct hakios_bb_sahara_state *st = &rt->sahara;
	out->count = 0;
	if (rt->d97f_remaining) {
		if (!data || !len || len > rt->d97f_remaining ||
		    st->phase != HAKIOS_BB_SAHARA_WAIT_HELLO_RESP) {
			rt->d97f_remaining = 0;
			st->phase = HAKIOS_BB_SAHARA_FAILED;
			rt->d97f_error++;
			return;
		}
		rt->d97f_remaining -= len;
		if (rt->d97f_remaining) return;
		uint8_t *p = out->pkt[0];
		d97f_store32(p, HAKIOS_BB_SAHARA_CMD_END_IMAGE_TX);
		d97f_store32(p + 4, 16U);
		d97f_store32(p + 8, st->image_id);
		d97f_store32(p + 12, 0U);
		out->len[0] = 16U;
		out->count = 1;
		st->phase = HAKIOS_BB_SAHARA_WAIT_DONE;
		rt->d97f_chunks++;
		return;
	}
	const unsigned before = (unsigned)st->phase;
	if (!data || len < 8U || data[6] || data[7] || ((uint32_t)data[4] | ((uint32_t)data[5] << 8)) != len ||
	    (before == HAKIOS_BB_SAHARA_WAIT_DONE && data[0] == HAKIOS_BB_SAHARA_CMD_DONE && len != 8U)) {
		st->phase = HAKIOS_BB_SAHARA_FAILED;
		rt->d97f_error++;
		return;
	}
	(void)hakios_bb_sahara_rx(st, data, len, out);
	if (st->phase == HAKIOS_BB_SAHARA_FAILED) rt->d97f_error++;
	if (before == HAKIOS_BB_SAHARA_WAIT_HELLO_RESP &&
	    st->phase == HAKIOS_BB_SAHARA_WAIT_DONE &&
	    st->host_mode == HAKIOS_BB_SAHARA_MODE_IMG_PENDING) {
		uint8_t *p = out->pkt[0];
		d97f_store32(p, HAKIOS_BB_SAHARA_CMD_READ_DATA);
		d97f_store32(p + 4, 20U);
		d97f_store32(p + 8, st->image_id);
		d97f_store32(p + 12, 0U);
		d97f_store32(p + 16, 4096U);
		out->len[0] = 20U;
		out->count = 1;
		st->phase = HAKIOS_BB_SAHARA_WAIT_HELLO_RESP;
		rt->d97f_remaining = 4096U;
		rt->d97f_requests++;
	}
	if (before == HAKIOS_BB_SAHARA_WAIT_DONE && st->phase == HAKIOS_BB_SAHARA_FINISHED)
		rt->d97f_done++;
}


int main(){
 uint8_t reply[48]={2,0,0,0,48,0,0,0,2,0,0,0,1},done[8]={5,0,0,0,8},buf[4097]={};
 hakios_bb_sahara_state old{};
 hakios_bb_sahara_out out{};
 hakios_bb_sahara_init(&old,21);
 hakios_bb_sahara_start(&old,&out);
 hakios_bb_sahara_rx(&old,reply,48,&out);
 assert(out.count==1&&out.pkt[0][0]==4);
 for(unsigned split=1;split<=4096;split++){
  hakios_bb_runtime x{};
  hakios_bb_sahara_init(&x.sahara,21);
  bbs_dev ref{};bbs_init(&ref);
  uint8_t msg[48]={};
  unsigned n=bbs_hello(msg,48);ref.state=BBS_WAIT_HELLO_RESP;
  d97f_start(&x,&out);
  assert(n==48&&out.count==1&&out.len[0]==n&&!memcmp(msg,out.pkt[0],n));
  auto check=[&](uint8_t *p,unsigned len){
   bbs_result r=bbs_host_write(&ref,p,len,msg,sizeof(msg));
   d97f_receive(&x,p,len,&out);
   assert(out.count==(r.action==BBS_SEND?1u:0u));
   if(out.count)assert(r.len==out.len[0]&&!memcmp(out.pkt[0],msg,r.len));
  };
  check(reply,48);
  assert(x.d97f_requests==1&&x.d97f_remaining==4096);
  check(buf,split);
  if(split<4096){assert(x.d97f_remaining==4096-split&&!x.d97f_chunks);check(buf+split,4096-split);}
  assert(x.d97f_chunks==1&&x.d97f_done==0&&x.sahara.bootstage==1);
  check(done,8);
  assert(x.d97f_done==1&&!x.d97f_error&&x.sahara.bootstage==2&&ref.state==BBS_COMPLETE);
 }
 for(unsigned n=0;n<4096;n++){
  hakios_bb_runtime x{};
  hakios_bb_sahara_init(&x.sahara,21);d97f_start(&x,&out);
  d97f_receive(&x,reply,48,&out);if(n)d97f_receive(&x,buf,n,&out);
  d97f_abandon(&x);d97f_abandon(&x);
  assert(!x.d97f_remaining&&x.d97f_error==1&&x.sahara.phase==HAKIOS_BB_SAHARA_IDLE);
  d97f_start(&x,&out);d97f_receive(&x,reply,48,&out);
  assert(x.d97f_remaining==4096&&out.pkt[0][0]==3);
 }
 for(int trial=0;trial<10;trial++){
  hakios_bb_runtime x{};
  hakios_bb_sahara_init(&x.sahara,21);
  d97f_start(&x,&out);
  uint8_t r[48];memcpy(r,reply,48);
  if(trial==0)r[16]=1;
  if(trial==1)r[4]=36;
  if(trial==2)r[20]=2;
  if(trial==3)r[0]=5;
  if(trial==4)r[4]=49;
  d97f_receive(&x,r,48,&out);
  if(trial==5)d97f_receive(&x,buf,4097,&out);
  if(trial==6)d97f_receive(&x,buf,0,&out);
  if(trial==7)d97f_receive(&x,nullptr,16,&out);
  if(trial==8){d97f_receive(&x,buf,4096,&out);d97f_receive(&x,r,48,&out);}
  if(trial==9){d97f_receive(&x,buf,64,&out);d97f_receive(&x,buf,4096,&out);}
  assert(!out.count&&x.d97f_error==1&&!x.d97f_done&&x.sahara.bootstage!=2);
  d97f_start(&x,&out);assert(x.d97f_remaining==0&&out.count==1);
 }
 puts("PASS V97e omitted READ_DATA; V97f 4096 payload splits byte-identical to K90 for HELLO/READ_DATA/END/DONE, 4096 abandoned transfers restarted, 10 invalid sequences rejected");
}