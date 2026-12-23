#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <atomic>
using IOReturn=int;
using io_user_reference_t=uint64_t;
using OSAsyncReference64=uint64_t[8];
constexpr unsigned kOSAsyncRef64Count=8,HAKIOS_BB_CH_SAHARA=1,MACH_PORT_NULL=0;
constexpr int kIOReturnSuccess=0,kIOReturnOverrun=4;
struct IOExternalMethodArguments {unsigned asyncWakePort;uint64_t*asyncReference;unsigned asyncReferenceCount;uint64_t*scalarInput;unsigned scalarInputCount;};
unsigned releases=0, deliveries=0;
int result=0;
struct IOUserClient {static void releaseAsyncReference64(uint64_t *r){assert(r[0]==7);++releases;}};
struct HakiosBBAsyncHelper {static int deliver(uint64_t*r,int, uint64_t*ptr,unsigned count){assert(r[0]==7&&((count==0&&!ptr)||(count==1&&ptr)));++deliveries;return result;}};
thread_local bool locked=false;
struct AppleBasebandPCIInterface {std::atomic<unsigned> n{0};void registerService(){assert(!locked);n++;}};
struct state {unsigned d97e_sync,d97e_starts[3],d97e_sent,d97e_errors;bool d97e_registered; AppleBasebandPCIInterface*svc_ifaces[2];std::mutex lock;} st{},*g_bb=&st;
void IOLockLock(std::mutex& l){l.lock();locked=true;}
void IOLockUnlock(std::mutex& l){locked=false;l.unlock();}
struct mockmem {unsigned wrote=0,done=0,freed=0;unsigned writeBytes(unsigned,const uint8_t*,unsigned n){return wrote=n;}void complete(){done++;}void release(){freed++;}};
struct bb_pending_read {unsigned max_len;mockmem*mem;OSAsyncReference64 ref;};
static bool
bb_is_async(const IOExternalMethodArguments *args)
{
	return args != nullptr && args->asyncWakePort != MACH_PORT_NULL && args->asyncReference != nullptr;
}

static void
bb_copy_async_ref(OSAsyncReference64 dst, const IOExternalMethodArguments *args)
{
	memset(dst, 0, sizeof(OSAsyncReference64));
	if (args == nullptr || args->asyncReference == nullptr) {
		return;
	}
	uint32_t n = args->asyncReferenceCount;
	if (n > kOSAsyncRef64Count) {
		n = kOSAsyncRef64Count;
	}
	memcpy(dst, args->asyncReference, sizeof(io_user_reference_t) * n);
}

static IOReturn
bb_reply_async(const IOExternalMethodArguments *args, IOReturn res,
    uint32_t count, uint64_t a0 = 0ULL, uint64_t a1 = 0ULL)
{
	OSAsyncReference64 ref;
	bb_copy_async_ref(ref, args);
	if (count == 0U) {
		return HakiosBBAsyncHelper::deliver(ref, res, nullptr, 0U);
	}
	io_user_reference_t vals[2] = { a0, a1 };
	if (count > 2U) {
		count = 2U;
	}
	return HakiosBBAsyncHelper::deliver(ref, res, vals, count);
}

static IOReturn
d97e_start(uint32_t channel, IOExternalMethodArguments *args)
{
	bool track = channel == HAKIOS_BB_CH_SAHARA;
	if (!bb_is_async(args)) {
		if (track) (void)__atomic_fetch_add(&g_bb->d97e_sync, 1U, __ATOMIC_RELAXED);
		return kIOReturnSuccess;
	}
	if (track) {
		unsigned dir = (args->scalarInputCount && args->scalarInput && args->scalarInput[0] <= 1ULL)
		    ? (unsigned)args->scalarInput[0] : 2U;
		(void)__atomic_fetch_add(&g_bb->d97e_starts[dir], 1U, __ATOMIC_RELAXED);
	}
	IOReturn sent = bb_reply_async(args, kIOReturnSuccess, 0U);
	if (sent == kIOReturnSuccess) {
		IOUserClient::releaseAsyncReference64(args->asyncReference);
		if (track) (void)__atomic_fetch_add(&g_bb->d97e_sent, 1U, __ATOMIC_RELAXED);
	} else if (track) {
		(void)__atomic_fetch_add(&g_bb->d97e_errors, 1U, __ATOMIC_RELAXED);
	}
	return sent;
}

static void
d97e_publish_sahara(void)
{
	AppleBasebandPCIInterface *svc = nullptr;
	IOLockLock(g_bb->lock);
	if (!g_bb->d97e_registered && g_bb->svc_ifaces[HAKIOS_BB_CH_SAHARA]) {
		g_bb->d97e_registered = true;
		svc = g_bb->svc_ifaces[HAKIOS_BB_CH_SAHARA];
	}
	IOLockUnlock(g_bb->lock);
	if (svc) svc->registerService();
}

static void
bb_finish_read(bb_pending_read *rd, IOReturn res, const uint8_t *data, uint32_t len)
{
	io_user_reference_t args[1] = { 0ULL };
	if (data != nullptr && rd->mem != nullptr) {
		uint32_t n = (len < rd->max_len) ? len : rd->max_len;
		args[0] = (io_user_reference_t)rd->mem->writeBytes(0, data, n);
		if (len > rd->max_len) {
			res = kIOReturnOverrun;
		}
	}
	if (rd->mem != nullptr) {
		rd->mem->complete();
		rd->mem->release();
		rd->mem = nullptr;
	}
	(void)HakiosBBAsyncHelper::deliver(rd->ref, res, args, 1U);
	/* Accepted asynchronous reads own their send right, including on abort. */
	IOUserClient::releaseAsyncReference64(rd->ref);
}

namespace old {
static bool
legacy_bb_is_async(const IOExternalMethodArguments *args)
{
	return args != nullptr && args->asyncWakePort != MACH_PORT_NULL && args->asyncReference != nullptr;
}

static void
legacy_bb_copy_async_ref(OSAsyncReference64 dst, const IOExternalMethodArguments *args)
{
	memset(dst, 0, sizeof(OSAsyncReference64));
	if (args == nullptr || args->asyncReference == nullptr) {
		return;
	}
	uint32_t n = args->asyncReferenceCount;
	if (n > kOSAsyncRef64Count) {
		n = kOSAsyncRef64Count;
	}
	memcpy(dst, args->asyncReference, sizeof(io_user_reference_t) * n);
}

static void
legacy_bb_reply_async(const IOExternalMethodArguments *args, IOReturn res,
    uint32_t count, uint64_t a0 = 0ULL, uint64_t a1 = 0ULL)
{
	OSAsyncReference64 ref;
	legacy_bb_copy_async_ref(ref, args);
	if (count == 0U) {
		(void)HakiosBBAsyncHelper::deliver(ref, res, nullptr, 0U);
		return;
	}
	io_user_reference_t vals[2] = { a0, a1 };
	if (count > 2U) {
		count = 2U;
	}
	(void)HakiosBBAsyncHelper::deliver(ref, res, vals, count);
}

int start(IOExternalMethodArguments *args){switch(7U){case 7U:  /* startChannelAsync(dir): MUST send 0-arg async completion (prevents th::init 5s timeout!) */
	case 8U:  /* mapMemory */
	case 9U:  /* mapMemoryWithClientData */
	case 10U: /* unmapMemory */
	case 12U: /* deregisterTimeEvent */
		if (legacy_bb_is_async(args)) {
			legacy_bb_reply_async(args, kIOReturnSuccess, 0U);
		}
		return kIOReturnSuccess;

	default: return -1;}}}
int main(){
 AppleBasebandPCIInterface service;
 d97e_publish_sahara();assert(!st.d97e_registered);
 st.svc_ifaces[1]=&service;
 std::vector<std::thread> threads;
 for(int i=0;i<16;i++)threads.emplace_back([](){for(int j=0;j<1000;j++)d97e_publish_sahara();});
 for(auto &t:threads)t.join();
 assert(service.n==1);
 OSAsyncReference64 ref={7,1,2};uint64_t dir=0;
 IOExternalMethodArguments a{7,ref,3,&dir,1};
 result=77;assert(old::start(&a)==0&&deliveries==1&&releases==0);
 assert(d97e_start(1,&a)==77&&st.d97e_errors==1&&releases==0);
 for(int channel=0;channel<18;channel++)for(int r=0;r<4;r++)for(dir=0;dir<3;dir++)
 for(unsigned count=1;count<=8;count++){
  result=r;a.asyncReferenceCount=count;
  unsigned rel=releases,sent=deliveries;
  assert(d97e_start(channel,&a)==r);
  assert(releases==rel+unsigned(r==0)&&deliveries==sent+1);
 }
 assert(st.d97e_sent==24&&st.d97e_errors==73&&st.d97e_starts[0]==33&&st.d97e_starts[1]==32);
 a.asyncWakePort=0;unsigned prev=releases;
 assert(d97e_start(1,&a)==0&&releases==prev&&st.d97e_sync==1);
 for(int abort=0;abort<=1;abort++)for(int r=0;r<2;r++){
  result=r;mockmem m{};bb_pending_read rd{4,&m,{7,1,2}};
  uint8_t data[8]={};prev=releases;
  bb_finish_read(&rd,abort?1:0,abort?nullptr:data,abort?0:8);
  assert(m.done==1&&m.freed==1&&!rd.mem&&releases==prev+1);
 }
 puts("PASS old masked failure, 1728 completion paths, one release per accepted read, 16000 publication attempts/one match");
}