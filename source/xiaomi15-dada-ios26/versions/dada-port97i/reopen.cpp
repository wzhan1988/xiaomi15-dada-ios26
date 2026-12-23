#include <sys/hakios_bb_bridge.h>
#include <cassert>
#include <cstdio>
#include <cstring>
struct bb_channel_queue {void *owner;unsigned opens;};
struct state {
 int lock,bootstage; uint64_t d97e_open_ms;
 bool fake_boot,pbl_image_sent,modem_ready;
 uint32_t d97f_remaining; unsigned d97d_success_mask,d97d_reopens,d97d_hellos;
 hakios_bb_sahara_state sahara;
 bb_channel_queue ch[HAKIOS_BB_CH_COUNT];
} store,*g_bb=&store;
static unsigned frames=0; uint64_t bb_now_ms(){return 123;}
void IOLockLock(int& l){assert(l++==0);}
void IOLockUnlock(int& l){assert(--l==0);}
void bb_ch_flush_locked(int c){assert(store.lock&&c==1);frames=0;}
void bb_ch_push_unlocked(int c,const uint8_t*p,uint32_t n){assert(!store.lock&&c==1&&n==48&&p[0]==1);++frames;}
void d97f_start(state *rt,hakios_bb_sahara_out *out){rt->d97f_remaining=0;hakios_bb_sahara_start(&rt->sahara,out);}
void bb_publish_bootstage(int s,bool){assert(!store.lock&&s==store.bootstage);}
static inline bool
d97d_retry_hello(bool fresh, bool ready, int32_t stage, unsigned phase)
{
	return fresh && !ready && stage == HAKIOS_BB_EXEC_SBL &&
	    phase == HAKIOS_BB_SAHARA_WAIT_HELLO_RESP;
}

struct client {unsigned fChannel=1;
bool after() {
bool ok = false;
		int32_t new_stage = HAKIOS_BB_EXEC_INVALID;
		int32_t cur_stage = HAKIOS_BB_EXEC_INVALID;
		struct hakios_bb_sahara_out sahara_out;
		memset(&sahara_out, 0, sizeof(sahara_out));

		IOLockLock(g_bb->lock);
		bb_channel_queue *ch = &g_bb->ch[fChannel];
		if (ch->owner == nullptr || ch->owner == this) {
			bool retry = !g_bb->d97f_remaining && d97d_retry_hello(ch->owner == nullptr, g_bb->modem_ready,
			    g_bb->bootstage, (unsigned)g_bb->sahara.phase);
			if (!ch->owner && fChannel == HAKIOS_BB_CH_SAHARA)
				g_bb->d97e_open_ms = bb_now_ms();
			ch->owner = this;
			if (fChannel < 32U) g_bb->d97d_success_mask |= 1U << fChannel;
			ch->opens++;
			ok = true;
			if (fChannel == (uint32_t)HAKIOS_BB_CH_SAHARA && !g_bb->fake_boot &&
			    (g_bb->pbl_image_sent || g_bb->sahara.phase == HAKIOS_BB_SAHARA_IDLE || retry)) {
				if (retry && !g_bb->pbl_image_sent) {
					g_bb->d97d_reopens++;
					hakios_bb_sahara_init(&g_bb->sahara, g_bb->sahara.image_id);
				}
				g_bb->d97d_hellos++;
				g_bb->pbl_image_sent = false;
				bb_ch_flush_locked(HAKIOS_BB_CH_SAHARA);
				d97f_start(g_bb, &sahara_out);
				if (g_bb->bootstage != g_bb->sahara.bootstage) {
					g_bb->bootstage = g_bb->sahara.bootstage;
					new_stage = g_bb->bootstage;
				}
			}
		}
		cur_stage = g_bb->bootstage;
		IOLockUnlock(g_bb->lock);

		for (uint32_t i = 0U; i < sahara_out.count && i < HAKIOS_BB_SAHARA_MAX_OUT; i++) {
			if (sahara_out.len[i] > 0U) {
				bb_ch_push_unlocked(HAKIOS_BB_CH_SAHARA,
				    sahara_out.pkt[i], sahara_out.len[i]);
			}
		}
		if (new_stage >= HAKIOS_BB_EXEC_PBL) {
			bb_publish_bootstage(new_stage, true);
		}
		(void)cur_stage;return ok;
}bool before() {
bool ok = false;
		int32_t new_stage = HAKIOS_BB_EXEC_INVALID;
		int32_t cur_stage = HAKIOS_BB_EXEC_INVALID;
		struct hakios_bb_sahara_out sahara_out;
		memset(&sahara_out, 0, sizeof(sahara_out));

		IOLockLock(g_bb->lock);
		bb_channel_queue *ch = &g_bb->ch[fChannel];
		if (ch->owner == nullptr || ch->owner == this) {
			ch->owner = this;
			ch->opens++;
			ok = true;
			if (fChannel == (uint32_t)HAKIOS_BB_CH_SAHARA && !g_bb->fake_boot &&
			    (g_bb->pbl_image_sent || g_bb->sahara.phase == HAKIOS_BB_SAHARA_IDLE)) {
				g_bb->pbl_image_sent = false;
				bb_ch_flush_locked(HAKIOS_BB_CH_SAHARA);
				hakios_bb_sahara_start(&g_bb->sahara, &sahara_out);
				if (g_bb->bootstage != g_bb->sahara.bootstage) {
					g_bb->bootstage = g_bb->sahara.bootstage;
					new_stage = g_bb->bootstage;
				}
			}
		}
		cur_stage = g_bb->bootstage;
		IOLockUnlock(g_bb->lock);

		for (uint32_t i = 0U; i < sahara_out.count && i < HAKIOS_BB_SAHARA_MAX_OUT; i++) {
			if (sahara_out.len[i] > 0U) {
				bb_ch_push_unlocked(HAKIOS_BB_CH_SAHARA,
				    sahara_out.pkt[i], sahara_out.len[i]);
			}
		}
		if (new_stage >= HAKIOS_BB_EXEC_PBL) {
			bb_publish_bootstage(new_stage, true);
		}
		(void)cur_stage;return ok;
}};
int main(){
 client a,b;
 for(int old=1;old>=0;old--){
  store={};frames=0;
  assert(old?a.before():a.after());assert(frames==1);
  assert(!(old?b.before():b.after()));
  frames=0;store.ch[1].owner=nullptr;
  assert(old?b.before():b.after());
  assert(frames==(old?0U:1U));
 }
 assert(store.d97d_reopens==1&&store.d97d_hellos==2);
 uint8_t reply[24]={2,0,0,0,24};hakios_bb_sahara_out out={};
 hakios_bb_sahara_rx(&store.sahara,reply,sizeof reply,&out);
 assert(store.sahara.phase==HAKIOS_BB_SAHARA_WAIT_DONE);
 unsigned count=0,diff=0;
 for(int owner=0;owner<3;++owner)for(int stage=-1;stage<=2;++stage)
 for(int phase=0;phase<6;++phase)for(unsigned flags=0;flags<16;++flags)
 for(unsigned c=0;c<HAKIOS_BB_CH_COUNT;++c){
  a.fChannel=c;
  store={};store.ch[c].owner=owner==0?nullptr:owner==1?&a:&b;
  store.bootstage=stage;store.sahara.phase=(hakios_bb_sahara_phase)phase;
  store.modem_ready=flags&1;store.fake_boot=flags&2;store.pbl_image_sent=flags&4;
  state prior=store;frames=flags>>3;
  bool prev=a.before();unsigned old_frames=frames;
  store=prior;frames=flags>>3;
  bool cur=a.after();assert(prev==cur);
  bool changed=owner==0&&stage==1&&phase==1&&!(flags&7)&&c==1;
  assert(store.d97d_reopens==unsigned(changed));
  if(changed){assert(frames==1);++diff;}else assert(frames==old_frames);
  assert(store.d97d_success_mask==(cur?(1U<<c):0));++count;
 }
 printf("PASS old missed HELLO, new resend, accepted response, %u cases, %u retry cases, no duplicate on owner reuse\n",count,diff);
}
