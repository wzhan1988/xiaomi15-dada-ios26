#include <sys/hakios_bb_bridge.h>
#include <mutex>
#include <cassert>
#include <atomic>
#include <vector>
#include <thread>
#include <cstdio>
#include <cstring>
thread_local bool locked;
std::mutex lock;
void IOLockLock(std::mutex*m){assert(!locked);m->lock();locked=true;}
void IOLockUnlock(std::mutex*m){assert(locked);locked=false;m->unlock();}
struct AppleBasebandPCIInterface {std::atomic<unsigned> calls{0};void registerService(){assert(!locked);calls++;}};
struct AppleBaseband {void messageClients(unsigned){assert(!locked);}};
void bb_publish_bootstage(int,bool){assert(!locked);}
#define IOLog(...) (void)nservers
struct hakios_bb_runtime {
 std::mutex *lock;
 bool modem_ready,tx_fn,transport_ctx,published;
 AppleBasebandPCIInterface *svc_ifaces[HAKIOS_BB_CH_COUNT];
 AppleBaseband *svc_bb;
 struct{unsigned in_reset;}ctrl;
 int bootstage;
 hakios_bb_qmux qmux;
 bool                          d97g_wait_qmux, d97g_matched;
	uint32_t                      d97g_early, d97g_bad_svc, d97g_physical, d97g_route;
	uint32_t                      d97g_assigned, d97g_forwarded;
	
} st{},*g_bb=&st;
static bool
d97g_deferred(bool wait, uint32_t idx)
{
	return wait && (idx == HAKIOS_BB_CH_QMUX1 || idx == HAKIOS_BB_CH_QMUX2);
}

static uint32_t
d97g_bit(uint32_t service)
{
	switch (service) {
	case HAKIOS_BB_SVC_DMS: return 1U;
	case HAKIOS_BB_SVC_NAS: return 2U;
	case HAKIOS_BB_SVC_UIM: return 4U;
	case HAKIOS_BB_SVC_WDS: return 8U;
	case HAKIOS_BB_SVC_WDA: return 16U;
	default: return 0U;
	}
}

/* Inspect only the bridge's own control responses. No payloads are logged. */
static void
d97g_result_locked(hakios_bb_runtime *rt, const struct hakios_bb_qmux_result &r,
    const uint8_t *response)
{
	if (!rt->d97g_wait_qmux) return;
	if (r.action == HAKIOS_BB_ACT_TO_MODEM) {
		rt->d97g_route++;
		rt->d97g_forwarded |= d97g_bit(r.service);
		return;
	}
	if (r.action != HAKIOS_BB_ACT_TO_HOST || r.host_count == 0U ||
	    r.host_len[0] < 19U || response[4] != HAKIOS_BB_SVC_CTL ||
	    response[8] != HAKIOS_BB_CTL_GET_CLIENT_ID || response[9] != 0U ||
	    response[12] != 2U || response[13] != 4U || response[14] != 0U) return;
	if (response[15] != 0U) {
		if (response[17] == HAKIOS_BB_QMI_ERR_BAD_SVC && response[18] == 0U)
			rt->d97g_bad_svc++;
	} else if (r.cid != 0U && !hakios_bb_is_local_service(r.service)) {
		rt->d97g_physical++;
		rt->d97g_assigned |= d97g_bit(r.service);
	}
}

static inline void
bb_next_modem_ready_state(bool ready,
    uint8_t *out_in_reset, int32_t *out_bootstage, uint32_t *out_msg)
{
	*out_in_reset = ready ? 0U : 1U;
	*out_bootstage = ready ? HAKIOS_BB_EXEC_AMSS : HAKIOS_BB_EXEC_PBL;
	*out_msg = ready ? HAKIOS_BB_MSG_BB_ALIVE : HAKIOS_BB_MSG_BB_RESET;
}

static uint32_t
bb_count_servers_locked(const struct hakios_bb_qmux *q)
{
	uint32_t n = 0U;
	for (uint32_t i = 0U; i < HAKIOS_BB_MAX_SERVERS; i++) {
		if (q->servers[i].present != 0U) {
			n++;
		}
	}
	return n;
}

extern "C" void
hakios_bb_bridge_set_modem_ready(bool ready)
{
	if (g_bb == nullptr || g_bb->lock == nullptr) {
		return;
	}
	uint8_t next_reset = 0U;
	int32_t next_stage = HAKIOS_BB_EXEC_PBL;
	uint32_t msg_code = HAKIOS_BB_MSG_BB_RESET;
	bb_next_modem_ready_state(ready, &next_reset, &next_stage, &msg_code);

	uint32_t nservers = 0U;
	AppleBaseband *svc_bb = nullptr;

	IOLockLock(g_bb->lock);
	g_bb->modem_ready = ready;
	/* Claim both matches under lock. IOKit may re-enter us on registration.
	 * MPSS invokes this after transport binding and stable QMI/IPA/DPM. */
	AppleBasebandPCIInterface *first = nullptr, *second = nullptr;
	if (ready && g_bb->d97g_wait_qmux && !g_bb->d97g_matched &&
	    g_bb->published && g_bb->tx_fn && g_bb->transport_ctx &&
	    g_bb->svc_ifaces[HAKIOS_BB_CH_QMUX1] && g_bb->svc_ifaces[HAKIOS_BB_CH_QMUX2]) {
		g_bb->d97g_matched = true;
		first = g_bb->svc_ifaces[HAKIOS_BB_CH_QMUX1];
		second = g_bb->svc_ifaces[HAKIOS_BB_CH_QMUX2];
	}
	g_bb->ctrl.in_reset = next_reset;
	g_bb->bootstage = next_stage;
	nservers = bb_count_servers_locked(&g_bb->qmux);
	svc_bb = g_bb->svc_bb;
	IOLockUnlock(g_bb->lock);

	if (first && second) {
		first->registerService();
		second->registerService();
	}
	bb_publish_bootstage(next_stage, true);
	if (svc_bb != nullptr) {
		(void)svc_bb->messageClients(msg_code);
	}
	IOLog("HakiosBaseband: modem_ready=%u in_reset=%u bootstage=%d servers=%u\n",
	    ready ? 1U : 0U, (unsigned)next_reset, next_stage, (unsigned)nservers);
}


unsigned freed=0;
void IOFreeData(void*,unsigned){assert(!locked);freed++;}
constexpr int kIOReturnNotReady=17;
uint8_t o[3][4096];
int sendframe(unsigned ch,uint8_t *p,unsigned len){
 int scratch=0,*stage=&scratch;
 IOLockLock(st.lock);
 if (g_bb->d97g_wait_qmux && (!g_bb->modem_ready || !g_bb->d97g_matched)) {
			g_bb->d97g_early++;
			IOLockUnlock(g_bb->lock);
			IOFreeData(stage, sizeof(*stage));
			return kIOReturnNotReady;
		}
		
 auto r=hakios_bb_qmux_from_host(&st.qmux,ch,p,len,o[0],o[1],4096,o[2],4096);
 d97g_result_locked(&st,r,o[0]);
 IOLockUnlock(st.lock);
 if(r.action==HAKIOS_BB_ACT_TO_MODEM)return -1;
 return r.cid;
}
int request(unsigned ch,uint8_t svc){
 uint8_t p[]={1,15,0,0,0,0,0,1,0x22,0,4,0,1,1,0,svc};return sendframe(ch,p,sizeof p);
}
int main(){
 for(unsigned i=0;i<HAKIOS_BB_CH_COUNT;i++){
  assert(d97g_deferred(true,i)==(i==HAKIOS_BB_CH_QMUX1||i==HAKIOS_BB_CH_QMUX2));
  assert(!d97g_deferred(false,i));
 }
 AppleBasebandPCIInterface a,b;
 st.lock=&lock;st.d97g_wait_qmux=true;
 st.svc_ifaces[HAKIOS_BB_CH_QMUX1]=&a;
 st.svc_ifaces[HAKIOS_BB_CH_QMUX2]=&b;
 hakios_bb_qmux_init(&st.qmux);
 const uint8_t core[]={2,3,11,1,26};
 for(unsigned i=0;i<635;i++)assert(request(i%2,core[i%5])==17);
 assert(st.d97g_early==635&&freed==635&&st.qmux.ctl_reqs==0&&!st.d97g_matched);
 for(unsigned i=0;i<5;i++)assert(hakios_bb_qmux_server_new(&st.qmux,core[i],1,0,93+i));
 for(int i=0;i<7;i++){
  st.published=i&1;st.tx_fn=i&2;st.transport_ctx=i&4;
  hakios_bb_bridge_set_modem_ready(true);assert(!st.d97g_matched&&!a.calls&&!b.calls);
 }
 st.published=st.tx_fn=st.transport_ctx=true;
 hakios_bb_bridge_set_modem_ready(false);assert(!st.d97g_matched);
 std::vector<std::thread> threads;
 for(int i=0;i<16;i++)threads.emplace_back([](){for(int k=0;k<1000;k++)hakios_bb_bridge_set_modem_ready(true);});
 for(auto &t:threads)t.join();
 assert(st.d97g_matched&&a.calls==1&&b.calls==1&&st.modem_ready);
 for(unsigned ch=0;ch<2;ch++){
  for(auto svc:core){
   int id=request(ch,svc);assert(id>0&&id<256);
   if(svc==2||svc==3){
    uint8_t msg[]={1,12,0,0,svc,(uint8_t)id,0,9,0,0x20,0,0,0};assert(sendframe(ch,msg,sizeof msg)==-1);
   }
  }
  assert(request(ch,HAKIOS_BB_SVC_BSP)>0);
  assert(!request(ch,0));
 }
 assert(st.d97g_physical==10&&st.d97g_assigned==31&&st.d97g_bad_svc==2);
 assert(st.d97g_route==4&&st.d97g_forwarded==3);
 hakios_bb_bridge_set_modem_ready(false);assert(request(0,2)==17&&freed==636);
 hakios_bb_bridge_set_modem_ready(true);assert(a.calls==1&&b.calls==1);
 assert(request(0,2)>0&&st.d97g_physical==11);
 puts("PASS 635 simulated premature writes blocked, no control side effects, incomplete transport, 16000 ready calls, one registration per channel, five core services each, DMS/NAS routes, local and BAD_SVC counters, offline/online cycle");
}
