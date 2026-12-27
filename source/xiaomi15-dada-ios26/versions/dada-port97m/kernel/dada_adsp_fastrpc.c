/*
 * Xiaomi 15 (dada, SM8750) ADSP FastRPC sensorspd/rootpd reverse-RPC listener
 * (sscrpcd / adsprpcd role) over redwood_adsp.c's "fastrpcglink-apps-dsp" channel.
 *
 * Adapted from hackios-redmi-k90-annibale's annibale_adsp_fastrpc*.inc +
 * annibale_adsp_apps_std.inc to plug cleanly into xnu-dada-v97i's existing
 * redwood_adsp_fastrpc_*() and redwood_adsp_qrtr_find() APIs!
 *
 * Verified against Xiaomi 15 phone_os4050.dts:
 *   - qcom,fastrpc (label = "adsp"): qcom,glink-channels = "fastrpcglink-apps-dsp",
 *     qcom,vmids = <0x16 0x25>, memory-region = <0x89> (adsp_heap_region: 12 MiB, 4 MiB align, <4 GiB)
 *   - compute-cb@2: pd-type = <3> (SENSORS_PD), reg = <4>,
 *     iommus = <&apps_smmu 0x1004 0x80 &apps_smmu 0x1044 0x20>
 *   - apps_smmu@15000000: qcom,handoff-smrs = <0x800 0x02>
 *
 * Data-volume sensor registry paths (mounted on iOS /private/var):
 *   - /mnt/vendor/persist/ -> /private/var/dada/persist/  (RW, fallback /private/var/annibale/persist/)
 *   - /vendor/             -> /private/var/dada/vendor/   (RO, fallback /private/var/annibale/vendor/)
 *   - /odm/                -> /private/var/dada/odm/      (RO, fallback /private/var/annibale/odm/)
 *
 * lowdma carveout (coordinated with dada_imu.py's d96f_wifi_ceiling_mb update):
 *   - With mpss_probe=5/6 and lowdma_mb=128:
 *       [low+0..4M)     audio + ADSP DTB + modem MDT/SCM staging
 *       [low+4..80M)    Wi-Fi ath12k (76 MiB)
 *       [low+80..96M)   ADSP FastRPC: 12 MiB adsp_mem_heap (4 MiB aligned) + 128 KiB staging
 *       [low+96..124M)  Modem DHMS memshare arena (~27.94 MiB)
 *       [low+124..128M) Modem RMTFS (4 MiB + 64 KiB guard)
 *   - With mpss_probe=0 and lowdma_mb=128:
 *       [low+4..112M)   Wi-Fi ath12k (108 MiB)
 *       [low+112..128M) ADSP FastRPC (16 MiB window)
 *
 * Boot-arg:
 *   dada_fastrpc=0  disables FastRPC sensorspd listener
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <vm/memory_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/dirent.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>

#include "hakios_soc.h"
#include "dada_sensors.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern void ml_io_unmap(vm_offset_t addr, vm_size_t sz);
extern uint64_t kvtophys(vm_offset_t va);
extern lck_mtx_t redwood_smmu_lock;
extern vnode_t rootvnode;
extern int unlink1(vfs_context_t, vnode_t, user_addr_t, enum uio_seg, int);

typedef void (*redwood_adsp_fastrpc_rx_t)(const uint8_t *data, uint32_t length);
extern bool redwood_adsp_fastrpc_is_open(void);
extern int  redwood_adsp_fastrpc_send(const void *data, uint32_t length);
extern void redwood_adsp_fastrpc_set_rx(redwood_adsp_fastrpc_rx_t cb);
extern bool redwood_adsp_qrtr_find(uint32_t service, uint32_t *node_out, uint32_t *port_out);

extern void redwood_tl(const char *format, ...) __printflike(1, 2);
#define say(...) redwood_tl("dada-fastrpc: " __VA_ARGS__)

static uint64_t
fastrpc_now_us(void)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_USEC;
}

static void
fastrpc_cache_clean(uint64_t va, uint32_t size)
{
	uint64_t end = va + size;
	for (uint64_t p = va & ~63ULL; p < end; p += 64ULL) {
		__asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
	}
	__builtin_arm_dsb(0xf);
}

/* ---- 1. TrustZone SCM_ASSIGN_MEM (VMIDs 0x16, 0x25 for adsp_mem_heap) ----------------------- */

#define SCM_SIP_64              0x42000000ULL
#define SCM_ASSIGN_MEM_FN       (SCM_SIP_64 | (0x0cULL << 8) | 0x16ULL)
#define SCM_ASSIGN_ARGS         0x1117ULL
#define VMID_HLOS               3u
#define ADSP_FASTRPC_VMID_LPASS 0x16u
#define ADSP_FASTRPC_VMID_HEAP  0x25u
#define ADSP_FASTRPC_PERM_RW    6u
#define ADSP_FASTRPC_PERM_RWX   7u

static int64_t
dada_tz_assign_mem_perms(uint64_t region_pa, uint64_t region_sz,
    const uint32_t *dst_vmids, const uint32_t *dst_perms, uint32_t dst_cnt, uint64_t *res1_out)
{
	vm_offset_t page = 0;
	struct hakios_scm_res res = { ~0ULL, 0ULL, 0ULL };

	if (dst_cnt == 0 || dst_cnt > 4u) {
		return -EINVAL;
	}
	if (kmem_alloc(kernel_map, &page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return -ENOMEM;
	}
	uint64_t base = kvtophys(page);
	*(uint32_t *)(page + 0) = VMID_HLOS;
	*(uint64_t *)(page + 64) = region_pa;
	*(uint64_t *)(page + 72) = region_sz;
	for (uint32_t i = 0; i < dst_cnt; i++) {
		/* struct qcom_scm_vmperm: { uint64_t vmid; uint64_t perm; } or packed u32+u32+u64?
		 * Matches redwood_adsp.c mpss_assign() / SM8750 QTEE ABI: 24-byte entries per VMID or 8B+8B?
		 * SM8750 hyp_assign_phys uses struct qcom_scm_vmperm { __le64 vmid; __le64 perm; } = 16 bytes
		 * OR 24 bytes (vmid32, perm32, ctx64, ctx_sz64)? Let's match redwood_adsp.c line 5552:
		 * redwood_adsp.c writes: +128 = vmid (u32), +132 = perm (u32), size = 24 per entry! */
		uint8_t *ent = (uint8_t *)(page + 128 + (size_t)i * 24u);
		*(uint32_t *)(ent + 0) = dst_vmids[i];
		*(uint32_t *)(ent + 4) = dst_perms[i];
		*(uint64_t *)(ent + 8) = 0;
		*(uint64_t *)(ent + 16) = 0;
	}
	/* Extended args in x5 buffer: src_sz=4, dst_pa=base+128, dst_sz=dst_cnt*24, spare=0 */
	*(uint64_t *)(page + 256) = 4ULL;
	*(uint64_t *)(page + 264) = base + 128ULL;
	*(uint64_t *)(page + 272) = (uint64_t)dst_cnt * 24ULL;
	*(uint64_t *)(page + 280) = 0ULL;
	fastrpc_cache_clean((uint64_t)page, PAGE_SIZE);

	int32_t rc = hakios_scm_call_ex(SCM_ASSIGN_MEM_FN, SCM_ASSIGN_ARGS,
	    base + 64ULL, 16ULL, base, base + 256ULL, false, &res);
	if (res1_out != NULL) {
		*res1_out = res.a1;
	}
	kmem_free(kernel_map, page, PAGE_SIZE);
	return (int64_t)rc;
}

/* ---- 2. apps_smmu@15000000 Stage-1 bypass for compute-cb@2 (0x1004/0x80, 0x1044/0x20) ------- */

#define ADSP_APPS_SMMU_PHYS          0x15000000UL
#define ADSP_APPS_SMMU_SIZE          0x00100000UL
#define ADSP_SMMU_IDR0               0x0020u
#define ADSP_SMMU_IDR1               0x0024u
#define ADSP_SMMU_SMR(n)             (0x0800u + 4u * (n))
#define ADSP_SMMU_S2CR(n)            (0x0c00u + 4u * (n))
#define ADSP_SMMU_CBAR(pg_sz, b)     ((pg_sz) + 4u * (b))
#define ADSP_SMMU_CBA2R(pg_sz, b)    ((pg_sz) + 0x0800u + 4u * (b))
#define ADSP_SMMU_CB_SCTLR(pages, pg_sz, b) (((pages) + (b)) * (pg_sz))

#define ADSP_SMMU_SMR_VALID          (1u << 31)
#define ADSP_SMMU_SMR_ID_MASK        0x7fffu
#define ADSP_SMMU_S2CR_TYPE_MASK     3u
#define ADSP_SMMU_S2CR_TYPE_SHIFT    16u
#define ADSP_SMMU_S2CR_TYPE_TRANS    0u
#define ADSP_SMMU_CBAR_S1_BYPASS     0x10000u
#define ADSP_SMMU_CBA2R_VA64         1u

#define ADSP_HANDOFF_SMR_SID         0x0800u
#define ADSP_HANDOFF_SMR_MASK        0x0002u

#define ADSP_FASTRPC_COMPUTE_SID     4u
#define ADSP_FASTRPC_SID_HI          ((uint64_t)ADSP_FASTRPC_COMPUTE_SID << 32)
#define ADSP_FASTRPC_STREAM_COUNT    2u

static const struct {
	uint16_t sid;
	uint16_t mask;
} fastrpc_streams[ADSP_FASTRPC_STREAM_COUNT] = {
	{ 0x1004u, 0x0080u },
	{ 0x1044u, 0x0020u },
};

static vm_offset_t fastrpc_smmu_vbase;
static bool fastrpc_smmu_ready;
static bool fastrpc_smmu_bank_owned;
static uint32_t fastrpc_smmu_bank, fastrpc_smmu_pg_sz, fastrpc_smmu_pages;
static int32_t fastrpc_smmu_slots[ADSP_FASTRPC_STREAM_COUNT] = { -1, -1 };
static bool fastrpc_smmu_slot_owned[ADSP_FASTRPC_STREAM_COUNT];

static uint32_t
smmu_rd(uint32_t off)
{
	uint32_t val;
	__asm__ volatile("ldr %w0, [%1]" : "=r"(val) : "r"(fastrpc_smmu_vbase + off) : "memory");
	return val;
}

static void
smmu_wr(uint32_t off, uint32_t val)
{
	__asm__ volatile("str %w0, [%1]" : : "r"(val), "r"(fastrpc_smmu_vbase + off) : "memory");
	__builtin_arm_dsb(0xf);
}

static bool
smmu_streams_overlap(uint16_t sid_a, uint16_t mask_a, uint16_t sid_b, uint16_t mask_b)
{
	return ((sid_a ^ sid_b) & ADSP_SMMU_SMR_ID_MASK & ~(mask_a | mask_b)) == 0;
}

static bool
fastrpc_smmu_configure_locked(void)
{
	uint32_t idr0 = smmu_rd(ADSP_SMMU_IDR0);
	uint32_t idr1 = smmu_rd(ADSP_SMMU_IDR1);
	uint32_t smr_count = MIN(idr0 & 0xffu, 128u);
	uint32_t banks = MIN(idr1 & 0xffu, 128u);
	uint32_t first_s1 = (idr1 >> 16) & 0xffu;
	uint32_t pages = 1u << (((idr1 >> 28) & 7u) + 1u);
	uint32_t pg_sz = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;

	if (smr_count == 0 || banks < 2u || first_s1 >= banks - 1u ||
	    (uint64_t)(pages + banks) * pg_sz > ADSP_APPS_SMMU_SIZE) {
		say("invalid apps_smmu geometry smr=%u banks=%u first_s1=%u\n", smr_count, banks, first_s1);
		return false;
	}

	bool bank_used[128];
	memset(bank_used, 0, sizeof(bank_used));
	for (uint32_t b = 0; b < banks; b++) {
		if (smmu_rd(ADSP_SMMU_CBAR(pg_sz, b)) != 0 || smmu_rd(ADSP_SMMU_CBA2R(pg_sz, b)) != 0) {
			bank_used[b] = true;
		}
	}
	for (uint32_t i = 0; i < smr_count; i++) {
		uint32_t smr = smmu_rd(ADSP_SMMU_SMR(i));
		if ((smr & ADSP_SMMU_SMR_VALID) == 0) continue;
		uint32_t s2cr = smmu_rd(ADSP_SMMU_S2CR(i));
		if (((s2cr >> ADSP_SMMU_S2CR_TYPE_SHIFT) & ADSP_SMMU_S2CR_TYPE_MASK) == ADSP_SMMU_S2CR_TYPE_TRANS &&
		    (s2cr & 0xffu) < banks) {
			bank_used[s2cr & 0xffu] = true;
		}
	}

	int32_t matched_slot[ADSP_FASTRPC_STREAM_COUNT];
	uint32_t matched_bank[ADSP_FASTRPC_STREAM_COUNT];
	bool all_reused = true;

	for (uint32_t k = 0; k < ADSP_FASTRPC_STREAM_COUNT; k++) {
		uint16_t want_sid = fastrpc_streams[k].sid;
		uint16_t want_mask = fastrpc_streams[k].mask;
		matched_slot[k] = -1;
		matched_bank[k] = 0;
		if (smmu_streams_overlap(want_sid, want_mask, ADSP_HANDOFF_SMR_SID, ADSP_HANDOFF_SMR_MASK)) {
			return false;
		}
		for (uint32_t i = 0; i < smr_count; i++) {
			uint32_t smr = smmu_rd(ADSP_SMMU_SMR(i));
			if ((smr & ADSP_SMMU_SMR_VALID) == 0) continue;
			uint16_t cur_sid = (uint16_t)(smr & ADSP_SMMU_SMR_ID_MASK);
			uint16_t cur_mask = (uint16_t)((smr >> 16) & ADSP_SMMU_SMR_ID_MASK);
			if (!smmu_streams_overlap(want_sid, want_mask, cur_sid, cur_mask)) continue;
			uint32_t s2cr = smmu_rd(ADSP_SMMU_S2CR(i));
			uint32_t stype = (s2cr >> ADSP_SMMU_S2CR_TYPE_SHIFT) & ADSP_SMMU_S2CR_TYPE_MASK;
			uint32_t cbndx = s2cr & 0xffu;
			if (cur_sid == want_sid && cur_mask == want_mask &&
			    stype == ADSP_SMMU_S2CR_TYPE_TRANS && cbndx < banks &&
			    (smmu_rd(ADSP_SMMU_CBAR(pg_sz, cbndx)) & ~0xffu) == ADSP_SMMU_CBAR_S1_BYPASS &&
			    smmu_rd(ADSP_SMMU_CBA2R(pg_sz, cbndx)) == ADSP_SMMU_CBA2R_VA64 &&
			    (smmu_rd(ADSP_SMMU_CB_SCTLR(pages, pg_sz, cbndx)) & 1u) == 0) {
				matched_slot[k] = (int32_t)i;
				matched_bank[k] = cbndx;
				break;
			}
			say("SMMU conflict slot %u smr=%#x s2cr=%#x for %#x/%#x\n", i, smr, s2cr, want_sid, want_mask);
			return false;
		}
		if (matched_slot[k] < 0) all_reused = false;
	}

	uint32_t chosen_bank = banks;
	if (!all_reused) {
		/* Leave banks-1 for audio/IR shared bypass; pick a free bank below it. */
		for (uint32_t b = banks - 1u; b > first_s1; b--) {
			if (!bank_used[b - 1u]) {
				chosen_bank = b - 1u;
				break;
			}
		}
		if (chosen_bank >= banks) {
			say("no free apps_smmu context bank in [%u,%u)\n", first_s1, banks - 1u);
			return false;
		}
	}

	int32_t free_slots[ADSP_FASTRPC_STREAM_COUNT];
	for (uint32_t k = 0; k < ADSP_FASTRPC_STREAM_COUNT; k++) {
		free_slots[k] = matched_slot[k];
		if (free_slots[k] >= 0) continue;
		for (uint32_t i = 0; i < smr_count; i++) {
			if ((smmu_rd(ADSP_SMMU_SMR(i)) & ADSP_SMMU_SMR_VALID) != 0) continue;
			bool taken = false;
			for (uint32_t prev = 0; prev < k; prev++) {
				if (free_slots[prev] == (int32_t)i) { taken = true; break; }
			}
			if (!taken) { free_slots[k] = (int32_t)i; break; }
		}
		if (free_slots[k] < 0) {
			say("no free apps_smmu SMR slot for sid %#x\n", fastrpc_streams[k].sid);
			return false;
		}
	}

	if (!all_reused) {
		smmu_wr(ADSP_SMMU_CBA2R(pg_sz, chosen_bank), ADSP_SMMU_CBA2R_VA64);
		smmu_wr(ADSP_SMMU_CBAR(pg_sz, chosen_bank), ADSP_SMMU_CBAR_S1_BYPASS);
		smmu_wr(ADSP_SMMU_CB_SCTLR(pages, pg_sz, chosen_bank), 0u);
		fastrpc_smmu_bank = chosen_bank;
		fastrpc_smmu_bank_owned = true;
	} else {
		fastrpc_smmu_bank = matched_bank[0];
		fastrpc_smmu_bank_owned = false;
	}
	fastrpc_smmu_pg_sz = pg_sz;
	fastrpc_smmu_pages = pages;

	for (uint32_t k = 0; k < ADSP_FASTRPC_STREAM_COUNT; k++) {
		uint32_t slot = (uint32_t)free_slots[k];
		fastrpc_smmu_slots[k] = free_slots[k];
		if (matched_slot[k] < 0) {
			uint32_t smr_val = ADSP_SMMU_SMR_VALID |
			    (((uint32_t)fastrpc_streams[k].mask & ADSP_SMMU_SMR_ID_MASK) << 16) |
			    ((uint32_t)fastrpc_streams[k].sid & ADSP_SMMU_SMR_ID_MASK);
			smmu_wr(ADSP_SMMU_S2CR(slot), chosen_bank);
			smmu_wr(ADSP_SMMU_SMR(slot), smr_val);
			fastrpc_smmu_slot_owned[k] = true;
		} else {
			fastrpc_smmu_slot_owned[k] = false;
		}
	}

	fastrpc_smmu_ready = true;
	say("apps_smmu compute-cb@2 bank=%u slots=(%d,%d) sids=(0x1004/0x80,0x1044/0x20)\n",
	    fastrpc_smmu_bank, fastrpc_smmu_slots[0], fastrpc_smmu_slots[1]);
	return true;
}

static bool
fastrpc_smmu_configure(void)
{
	if (fastrpc_smmu_ready) return true;
	if (fastrpc_smmu_vbase == 0) {
		fastrpc_smmu_vbase = ml_io_map(ADSP_APPS_SMMU_PHYS, ADSP_APPS_SMMU_SIZE);
		if (fastrpc_smmu_vbase == 0) return false;
	}
	lck_mtx_lock(&redwood_smmu_lock);
	bool ok = fastrpc_smmu_configure_locked();
	lck_mtx_unlock(&redwood_smmu_lock);
	return ok;
}

static void
fastrpc_smmu_teardown_lockless(void)
{
	if (!fastrpc_smmu_ready || fastrpc_smmu_vbase == 0) return;
	for (uint32_t k = 0; k < ADSP_FASTRPC_STREAM_COUNT; k++) {
		if (fastrpc_smmu_slot_owned[k] && fastrpc_smmu_slots[k] >= 0) {
			uint32_t slot = (uint32_t)fastrpc_smmu_slots[k];
			smmu_wr(ADSP_SMMU_SMR(slot), 0u);
			smmu_wr(ADSP_SMMU_S2CR(slot), 0u);
		}
		fastrpc_smmu_slots[k] = -1;
		fastrpc_smmu_slot_owned[k] = false;
	}
	if (fastrpc_smmu_bank_owned && fastrpc_smmu_pg_sz != 0) {
		smmu_wr(ADSP_SMMU_CB_SCTLR(fastrpc_smmu_pages, fastrpc_smmu_pg_sz, fastrpc_smmu_bank), 0u);
		smmu_wr(ADSP_SMMU_CBA2R(fastrpc_smmu_pg_sz, fastrpc_smmu_bank), 0u);
		smmu_wr(ADSP_SMMU_CBAR(fastrpc_smmu_pg_sz, fastrpc_smmu_bank), 0u);
	}
	fastrpc_smmu_bank_owned = false;
	fastrpc_smmu_ready = false;
}

/* ---- 3. FastRPC wire ABI, lowdma carving, and reverse-RPC apps_std VFS server --------------- */

#define ADSP_FASTRPC_ALIGN          128u
#define ADSP_FASTRPC_PAGE_SIZE      4096u
#define ADSP_FASTRPC_PAGE_MASK      4095ULL
#define ADSP_FASTRPC_FDLIST_MAX     16u
#define ADSP_FASTRPC_CRCLIST_MAX    64u

#define ADSP_FASTRPC_REMOTECTL_HANDLE 0u
#define ADSP_FASTRPC_INIT_HANDLE    1u
#define ADSP_FASTRPC_LISTENER_HANDLE 3u
#define ADSP_FASTRPC_REV_REMOTECTL  0u
#define ADSP_FASTRPC_REV_APPS_STD   0x10u
#define ADSP_FASTRPC_REV_ADSPMSGD   0x11u

#define ADSP_FASTRPC_RMID_INIT_ATTACH      0u
#define ADSP_FASTRPC_REMOTECTL_OPEN        0u
#define ADSP_FASTRPC_LISTENER_REGISTER     2u
#define ADSP_FASTRPC_LISTENER_INIT2        3u
#define ADSP_FASTRPC_LISTENER_NEXT2        4u

#define ADSP_FASTRPC_LISTENER_MOD \
	"file:///libadsp_default_listener1_skel.so?adsp_default_listener1_skel_handle_invoke&_modver=1.0"
#define ADSP_FASTRPC_DLERR_MAX      128u

#define ADSP_FASTRPC_CLIENT_ID      1
#define ADSP_FASTRPC_SNS_CLIENT_ID  2
#define ADSP_FASTRPC_ROOT_PD        0u
#define ADSP_FASTRPC_SENSORS_PD     2u

#define ADSP_FASTRPC_HEAP_SIZE      0x00c00000u /* 12 MiB */
#define ADSP_FASTRPC_INVOKE_BUF_SZ  0x00010000u /* 64 KiB per session */
#define ADSP_FASTRPC_STAGING_SZ     (2u * ADSP_FASTRPC_INVOKE_BUF_SZ)
#define ADSP_FASTRPC_IO_MAX_BYTES   (ADSP_FASTRPC_INVOKE_BUF_SZ / 2u)
#define ADSP_FASTRPC_SNS_CLIENT_SVC 400u

#define ADSP_FASTRPC_SCALARS(method, in, out) \
	((((uint32_t)(method) & 0x1fu) << 24) | (((uint32_t)(in) & 0xffu) << 16) | (((uint32_t)(out) & 0xffu) << 8))
#define ADSP_SC_METHOD(sc)          (((sc) >> 24) & 0x1fu)
#define ADSP_SC_INBUFS(sc)          (((sc) >> 16) & 0xffu)
#define ADSP_SC_OUTBUFS(sc)         (((sc) >> 8) & 0xffu)
#define ADSP_SC_INHANDLES(sc)       (((sc) >> 4) & 0x0fu)
#define ADSP_SC_OUTHANDLES(sc)      ((sc) & 0x0fu)
#define ADSP_FASTRPC_MAX_ARGS       16u

struct fastrpc_wire_msg {
	int32_t  client_id;
	int32_t  tid;
	uint64_t ctx;
	uint32_t handle;
	uint32_t sc;
	uint64_t addr;
	uint64_t size;
};

struct fastrpc_wire_rsp {
	uint64_t ctx;
	int32_t  retval;
	uint32_t pad;
};

struct fastrpc_remote_buf { uint64_t pv; uint64_t len; };
struct fastrpc_invoke_buf { uint32_t num; uint32_t pgidx; };
struct fastrpc_phy_page   { uint64_t addr; uint64_t size; };

struct apps_std_stat_wire {
	uint64_t tsz, dev, ino;
	uint32_t mode, nlink;
	uint64_t rdev, size;
	int64_t  atime, atimensec, mtime, mtimensec, ctime, ctimensec;
};

_Static_assert(sizeof(struct fastrpc_wire_msg) == 40, "fastrpc_wire_msg");
_Static_assert(sizeof(struct fastrpc_wire_rsp) == 16, "fastrpc_wire_rsp");
_Static_assert(sizeof(struct apps_std_stat_wire) == 96, "apps_std_stat_wire");

struct fastrpc_host_arg { const void *in_data; void *out_ptr; uint32_t len; };
struct fastrpc_rev_arg  { uint8_t *pv; uint32_t len; };

enum fastrpc_stage {
	FASTRPC_STAGE_IDLE = 0,
	FASTRPC_STAGE_WAIT_INIT,
	FASTRPC_STAGE_WAIT_OPEN,
	FASTRPC_STAGE_WAIT_REG,
	FASTRPC_STAGE_WAIT_INIT2,
	FASTRPC_STAGE_WAIT_NEXT2,
	FASTRPC_STAGE_FAILED,
};

struct fastrpc_sess {
	const char *name;
	uint32_t pd;
	int32_t  client_id;
	enum fastrpc_stage stage;
	uint64_t inflight_ctx;
	uint64_t inflight_sent_us;
	uint32_t init_attempts;
	uint64_t next_attempt_us;
	uint64_t buf_va, buf_pa;
	bool     buf_ready;
	uint32_t open_out_off, open_err_off, mod_handle;
	uint32_t next2_out0_off, next2_out1_off, next2_out1_cap;
	uint32_t prev_rev_ctx;
	int32_t  prev_rev_rc;
	uint32_t prev_outbufs_len;
	uint8_t  prev_outbufs[ADSP_FASTRPC_IO_MAX_BYTES];
};

static struct fastrpc_sess sess_root = { .name = "root", .pd = ADSP_FASTRPC_ROOT_PD, .client_id = ADSP_FASTRPC_CLIENT_ID };
static struct fastrpc_sess sess_sns  = { .name = "sensors", .pd = ADSP_FASTRPC_SENSORS_PD, .client_id = ADSP_FASTRPC_SNS_CLIENT_ID };
static bool heap_ready;
static uint32_t ctx_seq;

/*
 * Pick Dada's dedicated 16 MiB FastRPC window inside [lowdma, lowdma + lowdma_mb MiB):
 *   - mpss_probe in {5, 6} (modem DHMS+RMTFS active at top 32 MiB): [low+80M, low+96M)
 *     (coordinated with dada_imu.py lowering Wi-Fi ceiling from 96 MiB to 80 MiB).
 *   - mpss_probe == 4 (4 MiB RMTFS at top): [low+mb-21M, low+mb-5M)
 *   - mpss_probe == 0 (no modem): [low+mb-16M, low+mb)
 * Inside any 16 MiB window, a 4 MiB-aligned 12 MiB heap plus 128 KiB staging always fits.
 */
static bool
dada_fastrpc_lowdma_pick(uint64_t *heap_pa_out, uint64_t *staging_pa_out)
{
	uint64_t low = 0, mb = 0;
	uint32_t mpss_mode = 0;

	if (!PE_parse_boot_argn("lowdma", &low, sizeof(low)) ||
	    !PE_parse_boot_argn("lowdma_mb", &mb, sizeof(mb)) ||
	    low == 0 || mb < 96 || mb > 1024 || low + (mb << 20) > 0x100000000ULL) {
		return false;
	}
	(void)PE_parse_boot_argn("mpss_probe", &mpss_mode, sizeof(mpss_mode));

	uint64_t win_base, win_end;
	if (mpss_mode == 5u || mpss_mode == 6u) {
		if (mb < 120u) {
			return false;
		}
		win_base = low + (80ULL << 20);
		win_end  = low + (96ULL << 20);
	} else if (mpss_mode == 4u) {
		win_end  = low + ((mb - 5u) << 20);
		win_base = win_end - (16ULL << 20);
	} else {
		win_end  = low + (mb << 20);
		win_base = win_end - (16ULL << 20);
	}

	uint64_t heap_pa = (win_base + 0x3fffffULL) & ~0x3fffffULL;
	if (heap_pa + ADSP_FASTRPC_HEAP_SIZE > win_end) {
		return false;
	}
	uint64_t staging_pa;
	if (heap_pa + ADSP_FASTRPC_HEAP_SIZE + ADSP_FASTRPC_STAGING_SZ <= win_end) {
		staging_pa = heap_pa + ADSP_FASTRPC_HEAP_SIZE;
	} else if (heap_pa >= win_base + ADSP_FASTRPC_STAGING_SZ) {
		staging_pa = heap_pa - ADSP_FASTRPC_STAGING_SZ;
	} else {
		return false;
	}
	*heap_pa_out = heap_pa;
	*staging_pa_out = staging_pa;
	return true;
}

static bool
fastrpc_ensure_mem(struct fastrpc_sess *s)
{
	uint64_t heap_pa = 0, staging_pa = 0;

	if (!dada_fastrpc_lowdma_pick(&heap_pa, &staging_pa)) {
		say("cannot carve 16 MiB FastRPC window from lowdma (need lowdma_mb>=128)\n");
		return false;
	}
	if (!heap_ready) {
		vm_offset_t kva = ml_io_map_unmappable((vm_offset_t)heap_pa, ADSP_FASTRPC_HEAP_SIZE, VM_WIMG_DEFAULT);
		if (kva != 0) {
			bzero((void *)kva, ADSP_FASTRPC_HEAP_SIZE);
			fastrpc_cache_clean((uint64_t)kva, ADSP_FASTRPC_HEAP_SIZE);
			ml_io_unmap(kva, ADSP_FASTRPC_HEAP_SIZE);
		}
		static const struct { uint32_t vmids[2], perms[2], cnt; } cands[] = {
			{ { ADSP_FASTRPC_VMID_LPASS, ADSP_FASTRPC_VMID_HEAP }, { ADSP_FASTRPC_PERM_RWX, ADSP_FASTRPC_PERM_RWX }, 2u },
			{ { ADSP_FASTRPC_VMID_LPASS, ADSP_FASTRPC_VMID_HEAP }, { ADSP_FASTRPC_PERM_RW, ADSP_FASTRPC_PERM_RW }, 2u },
			{ { ADSP_FASTRPC_VMID_HEAP, 0u }, { ADSP_FASTRPC_PERM_RWX, 0u }, 1u },
			{ { ADSP_FASTRPC_VMID_LPASS, 0u }, { ADSP_FASTRPC_PERM_RWX, 0u }, 1u },
		};
		for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
			uint64_t res1 = 0;
			int64_t rc = dada_tz_assign_mem_perms(heap_pa, ADSP_FASTRPC_HEAP_SIZE,
			    cands[i].vmids, cands[i].perms, cands[i].cnt, &res1);
			say("adsp_mem_heap pa=%#llx sz=%#x cnt=%u vmids=%#x,%#x perm=%u -> (%lld,%#llx)\n",
			    (unsigned long long)heap_pa, ADSP_FASTRPC_HEAP_SIZE, cands[i].cnt,
			    cands[i].vmids[0], cands[i].vmids[1], cands[i].perms[0],
			    (long long)rc, (unsigned long long)res1);
			if (rc == 0 && res1 == 0) break;
		}
		heap_ready = true;
	}
	if (!s->buf_ready) {
		uint64_t pa = staging_pa + (s == &sess_sns ? ADSP_FASTRPC_INVOKE_BUF_SZ : 0ULL);
		vm_offset_t kva = ml_io_map_unmappable((vm_offset_t)pa, ADSP_FASTRPC_INVOKE_BUF_SZ, VM_WIMG_DEFAULT);
		if (kva == 0) {
			say("failed to map %s staging buffer at %#llx\n", s->name, (unsigned long long)pa);
			return false;
		}
		bzero((void *)kva, ADSP_FASTRPC_INVOKE_BUF_SZ);
		fastrpc_cache_clean((uint64_t)kva, ADSP_FASTRPC_INVOKE_BUF_SZ);
		s->buf_va = (uint64_t)kva;
		s->buf_pa = pa;
		s->buf_ready = true;
	}
	return true;
}

/* ---- apps_std reverse-RPC VFS handler ------------------------------------------------------- */

#define APPS_STD_OP_FOPEN           0u
#define APPS_STD_OP_FFLUSH          2u
#define APPS_STD_OP_FCLOSE          3u
#define APPS_STD_OP_FREAD           4u
#define APPS_STD_OP_FWRITE          5u
#define APPS_STD_OP_FTELL           8u
#define APPS_STD_OP_FSEEK           9u
#define APPS_STD_OP_FLEN            10u
#define APPS_STD_OP_REWIND          11u
#define APPS_STD_OP_FEOF            12u
#define APPS_STD_OP_FERROR          13u
#define APPS_STD_OP_CLEARERR        14u
#define APPS_STD_OP_PRINT_STRING    15u
#define APPS_STD_OP_GETENV          16u
#define APPS_STD_OP_FOPEN_WITH_ENV  19u
#define APPS_STD_OP_FILE_EXISTS     22u
#define APPS_STD_OP_FSYNC           23u
#define APPS_STD_OP_FREMOVE         24u
#define APPS_STD_OP_OPENDIR         26u
#define APPS_STD_OP_CLOSEDIR        27u
#define APPS_STD_OP_READDIR         28u
#define APPS_STD_OP_MKDIR           29u
#define APPS_STD_OP_EXT             31u
#define APPS_STD_EXT_STAT           31u
#define APPS_STD_EXT_FOPEN_ENV_FD   36u

#define APPS_STD_SEARCH_PATH        ";/vendor/lib/rfsa/adsp;/vendor/dsp;"
#define APPS_STD_SUBSYSTEM          "adsp"
#define APPS_STD_AEE_EBADPARM       ((int32_t)0x8000040e)
#define APPS_STD_PATH_MAX           256u
#define APPS_STD_READ_MAX           0x01000000ULL
#define APPS_STD_WRITE_MAX          0x00100000u
#define APPS_STD_DIRENT_SIZE        264u
#define APPS_STD_DIR_BASE           0x5d000000ULL
#define APPS_STD_MAX_FDS            16u
#define APPS_STD_FD_BASE            100
#define APPS_STD_MAX_DIRS           4u

struct apps_std_fd {
	bool used, writable, append, eof;
	uint8_t *data;
	uint64_t size, pos, cap;
	char local[APPS_STD_PATH_MAX];
};
struct apps_std_dir { bool used; uint8_t *blob; uint32_t len, at; };

static struct apps_std_fd std_fds[APPS_STD_MAX_FDS];
static struct apps_std_dir std_dirs[APPS_STD_MAX_DIRS];
static char std_store_root[32] = "/private/var/dada";
static uint32_t std_open_logs, std_missing_logs;
static struct vnode_attr std_va;
static struct {
	char abs[APPS_STD_PATH_MAX];
	char local[APPS_STD_PATH_MAX];
	char cand[APPS_STD_PATH_MAX];
	char list[sizeof(APPS_STD_SEARCH_PATH)];
	struct apps_std_stat_wire st;
} std_buf;

static bool
apps_std_store_ready(void)
{
	static const char *const roots[] = { "/private/var/dada", "/private/var/annibale" };
	vfs_context_t ctx = vfs_context_kernel();

	if (rootvnode == NULLVP) return false;
	for (unsigned i = 0; i < 2u; i++) {
		vnode_t vp = NULLVP;
		if (vnode_lookup(roots[i], 0, &vp, ctx) == 0) {
			bool ok = vnode_isdir(vp) && vnode_mount(vp) != vnode_mount(rootvnode);
			vnode_put(vp);
			if (ok) {
				strlcpy(std_store_root, roots[i], sizeof(std_store_root));
				return true;
			}
		}
	}
	return false;
}

static int
apps_std_map(const char *name, char *local, size_t local_sz, bool *writable)
{
	static const struct { const char *android, *sub; bool wr; } trees[] = {
		{ "/mnt/vendor/persist/", "persist/", true },
		{ "/vendor/", "vendor/", false },
		{ "/odm/", "odm/", false },
	};
	char *abs = std_buf.abs;
	int n = snprintf(abs, APPS_STD_PATH_MAX, "%s%s", name[0] == '/' ? "" : "/", name);
	if (n <= 0 || (size_t)n >= APPS_STD_PATH_MAX) return ENAMETOOLONG;
	for (const char *p = abs; *p != '\0'; p++) {
		if (p[0] == '/' && p[1] == '.' && p[2] == '.' && (p[3] == '/' || p[3] == '\0')) {
			return EACCES;
		}
	}
	for (unsigned i = 0; i < 3u; i++) {
		size_t plen = strlen(trees[i].android);
		if (strncmp(abs, trees[i].android, plen) == 0) {
			n = snprintf(local, local_sz, "%s/%s%s", std_store_root, trees[i].sub, abs + plen);
			if (n <= 0 || (size_t)n >= local_sz) return ENAMETOOLONG;
			if (!trees[i].wr) {
				vnode_t probe = NULLVP;
				if (vnode_lookup(local, 0, &probe, vfs_context_kernel()) == 0) {
					vnode_put(probe);
				} else {
					int rn = snprintf(local, local_sz, "/redwood/sensors/%s%s",
					    trees[i].sub, abs + plen);
					if (rn <= 0 || (size_t)rn >= local_sz) return ENAMETOOLONG;
				}
			}
			*writable = trees[i].wr;
			return 0;
		}
	}
	return ENOENT;
}

static int
apps_std_vfs_load(const char *local, uint8_t **data_out, uint64_t *size_out)
{
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t vp = NULLVP;
	uint8_t *buf = NULL;
	int resid = 0, err;

	if ((err = vnode_lookup(local, 0, &vp, ctx)) != 0) return err;
	bzero(&std_va, sizeof(std_va));
	VATTR_INIT(&std_va);
	VATTR_WANTED(&std_va, va_data_size);
	if ((err = vnode_getattr(vp, &std_va, ctx)) == 0) {
		if (vnode_isdir(vp)) err = EISDIR;
		else if (!vnode_isreg(vp) || std_va.va_data_size > APPS_STD_READ_MAX) err = EFBIG;
	}
	if (err == 0 && std_va.va_data_size > 0) {
		buf = (uint8_t *)kalloc_data((size_t)std_va.va_data_size, Z_WAITOK);
		err = buf == NULL ? ENOMEM : vn_rdwr(UIO_READ, vp, (caddr_t)buf, (int)std_va.va_data_size, 0,
		    UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
		if (err == 0 && resid != 0) err = EIO;
	}
	vnode_put(vp);
	if (err != 0) {
		if (buf != NULL) kfree_data(buf, (size_t)std_va.va_data_size);
		return err;
	}
	*data_out = buf;
	*size_out = buf != NULL ? std_va.va_data_size : 0;
	return 0;
}

static int
apps_std_vfs_write(const char *local, const uint8_t *data, uint64_t len, uint64_t off, bool app, bool cr, bool tr)
{
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t vp = NULLVP;
	int fmode = FWRITE | (cr ? O_CREAT : 0) | (tr ? O_TRUNC : 0), resid = 0, err;

	if ((err = vnode_open(local, fmode, S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH, 0, &vp, ctx)) != 0) return err;
	if (len > 0) {
		err = vn_rdwr(UIO_WRITE, vp, (caddr_t)(uintptr_t)data, (int)len, (off_t)off, UIO_SYSSPACE,
		    (app ? IO_APPEND : 0) | IO_SYNC, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
		if (err == 0 && resid != 0) err = EIO;
	}
	int cerr = vnode_close(vp, FWRITE, ctx);
	return err != 0 ? err : cerr;
}

static int
apps_std_vfs_stat(const char *local, struct apps_std_stat_wire *st)
{
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t vp = NULLVP;
	int err;

	if ((err = vnode_lookup(local, 0, &vp, ctx)) != 0) return err;
	bzero(&std_va, sizeof(std_va));
	VATTR_INIT(&std_va);
	VATTR_WANTED(&std_va, va_fsid); VATTR_WANTED(&std_va, va_fileid);
	VATTR_WANTED(&std_va, va_mode); VATTR_WANTED(&std_va, va_nlink);
	VATTR_WANTED(&std_va, va_data_size); VATTR_WANTED(&std_va, va_access_time);
	VATTR_WANTED(&std_va, va_modify_time); VATTR_WANTED(&std_va, va_change_time);
	err = vnode_getattr(vp, &std_va, ctx);
	if (err == 0) {
		st->dev = std_va.va_fsid; st->ino = std_va.va_fileid;
		st->mode = (uint32_t)(std_va.va_mode & ALLPERMS) | (vnode_isdir(vp) ? S_IFDIR : S_IFREG);
		st->nlink = (uint32_t)std_va.va_nlink; st->size = std_va.va_data_size;
		st->atime = std_va.va_access_time.tv_sec; st->atimensec = std_va.va_access_time.tv_nsec;
		st->mtime = std_va.va_modify_time.tv_sec; st->mtimensec = std_va.va_modify_time.tv_nsec;
		st->ctime = std_va.va_change_time.tv_sec; st->ctimensec = std_va.va_change_time.tv_nsec;
	}
	vnode_put(vp);
	return err;
}

static int
apps_std_vfs_listdir(const char *local, uint8_t **blob_out, uint32_t *len_out)
{
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t vp = NULLVP;
	uint8_t *dbuf = NULL, *blob = NULL;
	uint32_t blen = 0, bcap = 0;
	off_t off = 0;
	int eof = 0, err;

	if ((err = vnode_open(local, FREAD, 0, 0, &vp, ctx)) != 0) return err;
	if (!vnode_isdir(vp)) { (void)vnode_close(vp, FREAD, ctx); return ENOTDIR; }
	dbuf = (uint8_t *)kalloc_data(PAGE_SIZE, Z_WAITOK);
	err = dbuf == NULL ? ENOMEM : 0;
	while (err == 0 && !eof) {
		uio_t uio = uio_create(1, off, UIO_SYSSPACE, UIO_READ);
		int numdirent = 0;
		if (uio == NULL) { err = ENOMEM; break; }
		uio_addiov(uio, CAST_USER_ADDR_T(dbuf), PAGE_SIZE);
		err = VNOP_READDIR(vp, uio, 0, &eof, &numdirent, ctx);
		size_t got = PAGE_SIZE - (size_t)uio_resid(uio);
		off = uio_offset(uio);
		uio_free(uio);
		if (err != 0 || got == 0) break;
		for (size_t at = 0; at + offsetof(struct dirent, d_name) <= got;) {
			const struct dirent *de = (const struct dirent *)(const void *)(dbuf + at);
			if (de->d_reclen == 0 || at + de->d_reclen > got) break;
			at += de->d_reclen;
			if (de->d_ino == 0) continue;
			uint32_t need = 6u + (uint32_t)de->d_namlen;
			if (blen + need > bcap) {
				uint32_t ncap = bcap == 0 ? 4096u : bcap * 2u;
				uint8_t *nb = (uint8_t *)kalloc_data(ncap, Z_WAITOK);
				if (nb == NULL) { err = ENOMEM; break; }
				if (blob != NULL) { memcpy(nb, blob, blen); kfree_data(blob, bcap); }
				blob = nb; bcap = ncap;
			}
			uint32_t ino = (uint32_t)de->d_ino;
			memcpy(blob + blen, &ino, 4u);
			blob[blen + 4u] = (uint8_t)de->d_namlen;
			memcpy(blob + blen + 5u, de->d_name, de->d_namlen);
			blob[blen + 5u + de->d_namlen] = '\0';
			blen += need;
		}
	}
	if (dbuf != NULL) kfree_data(dbuf, PAGE_SIZE);
	(void)vnode_close(vp, FREAD, ctx);
	if (err != 0) { if (blob != NULL) kfree_data(blob, bcap); return err; }
	*blob_out = NULL;
	if (blen > 0) {
		*blob_out = (uint8_t *)kalloc_data(blen, Z_WAITOK);
		if (*blob_out == NULL) { kfree_data(blob, bcap); return ENOMEM; }
		memcpy(*blob_out, blob, blen);
		kfree_data(blob, bcap);
	}
	*len_out = blen;
	return 0;
}

static struct apps_std_fd *
fd_get(int32_t fd)
{
	if (fd < APPS_STD_FD_BASE || fd >= (int32_t)(APPS_STD_FD_BASE + APPS_STD_MAX_FDS)) return NULL;
	struct apps_std_fd *s = &std_fds[fd - APPS_STD_FD_BASE];
	return s->used ? s : NULL;
}

static const char *
sbuf_str(const struct fastrpc_rev_arg *pra, uint32_t i, uint32_t w)
{
	uint32_t len = 0;
	if (pra[0].len < (w + 1u) * 4u) return NULL;
	memcpy(&len, pra[0].pv + w * 4u, 4u);
	return (len > 0 && len <= pra[i].len && pra[i].pv != NULL && pra[i].pv[len - 1u] == '\0')
	    ? (const char *)pra[i].pv : NULL;
}

static int32_t
std_fopen1(const char *name, const char *mode, int32_t *fd_out)
{
	bool writable = false, wr = (mode[0] == 'w' || mode[0] == 'a');
	uint32_t i;

	/* Virtual Xiaomi 15 panel_info so ADSP TCS3720 under-display ALS initializes cleanly. */
	if (!wr && strcmp(name, "/sys/class/mi_display/disp-DSI-0/panel_info") == 0) {
		static const char panel_str[] = "panel_name=mdss_dsi_o3_42_0d_0a_dsc_cmd\n";
		for (i = 0; i < APPS_STD_MAX_FDS && std_fds[i].used; i++) {}
		if (i == APPS_STD_MAX_FDS) return EMFILE;
		struct apps_std_fd *slot = &std_fds[i];
		uint8_t *buf = (uint8_t *)kalloc_data(sizeof(panel_str) - 1u, Z_WAITOK);
		if (buf == NULL) return ENOMEM;
		memcpy(buf, panel_str, sizeof(panel_str) - 1u);
		slot->used = true; slot->writable = false; slot->append = false; slot->eof = false;
		slot->data = buf; slot->size = sizeof(panel_str) - 1u; slot->cap = sizeof(panel_str) - 1u;
		slot->pos = 0;
		strlcpy(slot->local, name, sizeof(slot->local));
		*fd_out = (int32_t)(APPS_STD_FD_BASE + i);
		if (std_open_logs < 64u) {
			std_open_logs++;
			say("apps_std open #%u '%s' (virtual) size=%llu fd=%d\n", std_open_logs, name,
			    (unsigned long long)slot->size, *fd_out);
		}
		return 0;
	}

	int32_t err = apps_std_map(name, std_buf.local, APPS_STD_PATH_MAX, &writable);

	if (err != 0) return err;
	if (mode[0] != 'r' && !wr) return EINVAL;
	for (i = 0; i < APPS_STD_MAX_FDS && std_fds[i].used; i++) {}
	if (i == APPS_STD_MAX_FDS) return EMFILE;
	struct apps_std_fd *slot = &std_fds[i];
	if (wr) {
		if (!writable) return EROFS;
		err = apps_std_vfs_write(std_buf.local, NULL, 0, 0, false, true, mode[0] == 'w');
	} else {
		err = apps_std_vfs_load(std_buf.local, &slot->data, &slot->size);
		slot->cap = slot->data != NULL ? slot->size : 0;
	}
	if (err != 0) return err;
	slot->used = true; slot->writable = wr; slot->append = (mode[0] == 'a');
	strlcpy(slot->local, std_buf.local, sizeof(slot->local));
	*fd_out = (int32_t)(APPS_STD_FD_BASE + i);
	if (std_open_logs < 64u) {
		std_open_logs++;
		say("apps_std open #%u '%s' %s size=%llu fd=%d\n", std_open_logs, name, mode,
		    (unsigned long long)slot->size, *fd_out);
	}
	return 0;
}

static int32_t
std_fopen_env(const char *env, const char *delim, const char *name, const char *mode, int32_t *fd_out)
{
	size_t dlen = strlen(delim);
	int32_t err = ENOENT;
	if ((strncmp(env, "ADSP_LIBRARY_PATH", 17) != 0 && strncmp(env, "DSP_LIBRARY_PATH", 16) != 0) || dlen == 0) {
		return APPS_STD_AEE_EBADPARM;
	}
	memcpy(std_buf.list, APPS_STD_SEARCH_PATH, sizeof(APPS_STD_SEARCH_PATH));
	for (char *dir = std_buf.list; dir != NULL;) {
		char *pos = strnstr(dir, delim, strlen(dir) + 1);
		if (pos != NULL) *pos = '\0';
		for (uint32_t pass = 0; pass < 2u; pass++) {
			int n = dir[0] == '\0' ? snprintf(std_buf.cand, APPS_STD_PATH_MAX, "%s", name) :
			    (pass == 0 ? snprintf(std_buf.cand, APPS_STD_PATH_MAX, "%s/%s/%s", dir, APPS_STD_SUBSYSTEM, name) :
			    snprintf(std_buf.cand, APPS_STD_PATH_MAX, "%s/%s", dir, name));
			err = (n <= 0 || (size_t)n >= APPS_STD_PATH_MAX) ? ENAMETOOLONG : std_fopen1(std_buf.cand, mode, fd_out);
			if (err == 0) return 0;
		}
		dir = pos != NULL ? pos + dlen : NULL;
	}
	return err;
}

static int32_t
std_stat_search(const char *name, struct apps_std_stat_wire *st)
{
	bool writable = false;
	int32_t err = ENOENT;
	memset(st, 0, sizeof(*st));
	memcpy(std_buf.list, APPS_STD_SEARCH_PATH, sizeof(APPS_STD_SEARCH_PATH));
	for (char *dir = std_buf.list; dir != NULL && err != 0;) {
		char *pos = strchr(dir, ';');
		if (pos != NULL) *pos = '\0';
		for (uint32_t pass = 0; pass < 2u && err != 0; pass++) {
			int n = dir[0] == '\0' ? snprintf(std_buf.cand, APPS_STD_PATH_MAX, "%s", name) :
			    (pass == 0 ? snprintf(std_buf.cand, APPS_STD_PATH_MAX, "%s/%s/%s", dir, APPS_STD_SUBSYSTEM, name) :
			    snprintf(std_buf.cand, APPS_STD_PATH_MAX, "%s/%s", dir, name));
			err = (n <= 0 || (size_t)n >= APPS_STD_PATH_MAX) ? ENAMETOOLONG :
			    apps_std_map(std_buf.cand, std_buf.local, APPS_STD_PATH_MAX, &writable);
			if (err == 0) err = apps_std_vfs_stat(std_buf.local, st);
		}
		dir = pos != NULL ? pos + 1 : NULL;
	}
	return err;
}

static int32_t
std_flush(struct apps_std_fd *s)
{
	int32_t err = 0;
	if (s->writable && s->size > 0) {
		uint64_t off = s->append ? 0 : s->pos - s->size;
		err = apps_std_vfs_write(s->local, s->data, s->size, off, s->append, false, false);
		if (err == 0 || s->append) s->size = 0;
	}
	return err;
}

static int32_t
handle_apps_std(uint32_t sc, struct fastrpc_rev_arg *pra)
{
	uint32_t nin = ADSP_SC_INBUFS(sc), nout = ADSP_SC_OUTBUFS(sc), op = ADSP_SC_METHOD(sc), mid = op;
	if (op == APPS_STD_OP_EXT && nin >= 1u && pra[0].len >= 4u) memcpy(&mid, pra[0].pv, 4u);

	if (op == APPS_STD_OP_FOPEN || op == APPS_STD_OP_FOPEN_WITH_ENV) {
		bool env = (op == APPS_STD_OP_FOPEN_WITH_ENV);
		const char *name = sbuf_str(pra, env ? 3u : 1u, env ? 2u : 0u);
		const char *mode = sbuf_str(pra, env ? 4u : 2u, env ? 3u : 1u);
		const char *var = env ? sbuf_str(pra, 1u, 0u) : "";
		const char *delim = env ? sbuf_str(pra, 2u, 1u) : "";
		int32_t fd = -1, err;
		if (nin != (env ? 5u : 3u) || nout != 1u || pra[nin].len < 4u || !name || !mode || !var || !delim) return EINVAL;
		err = env ? std_fopen_env(var, delim, name, mode, &fd) : std_fopen1(name, mode, &fd);
		if (err != 0) {
			if (std_missing_logs < 64u) { std_missing_logs++; say("apps_std open '%s' -> %d\n", name, err); }
			return err;
		}
		memcpy(pra[nin].pv, &fd, 4u);
		return 0;
	}
	if (op == APPS_STD_OP_OPENDIR || op == APPS_STD_OP_CLOSEDIR || op == APPS_STD_OP_READDIR) {
		if (op == APPS_STD_OP_OPENDIR) {
			const char *name = sbuf_str(pra, 1u, 0u);
			bool wr = false; uint32_t i;
			if (!name || pra[nin].len < 8u) return EINVAL;
			for (i = 0; i < APPS_STD_MAX_DIRS && std_dirs[i].used; i++) {}
			int32_t err = i == APPS_STD_MAX_DIRS ? EMFILE : apps_std_map(name, std_buf.local, APPS_STD_PATH_MAX, &wr);
			if (err == 0) err = apps_std_vfs_listdir(std_buf.local, &std_dirs[i].blob, &std_dirs[i].len);
			if (err != 0) return err;
			std_dirs[i].used = true; std_dirs[i].at = 0;
			uint64_t h = APPS_STD_DIR_BASE + i;
			memcpy(pra[nin].pv, &h, 8u);
			return 0;
		}
		uint64_t h = 0;
		if (pra[0].len < 8u) return EINVAL;
		memcpy(&h, pra[0].pv, 8u);
		if (h < APPS_STD_DIR_BASE || h >= APPS_STD_DIR_BASE + APPS_STD_MAX_DIRS || !std_dirs[h - APPS_STD_DIR_BASE].used) return EINVAL;
		struct apps_std_dir *d = &std_dirs[h - APPS_STD_DIR_BASE];
		if (op == APPS_STD_OP_CLOSEDIR) {
			if (d->blob) kfree_data(d->blob, d->len);
			memset(d, 0, sizeof(*d));
			return 0;
		}
		if (pra[nin].len < APPS_STD_DIRENT_SIZE) return EINVAL;
		int32_t b_eof = 1;
		if (d->at + 6u <= d->len) {
			uint8_t nl = d->blob[d->at + 4u];
			memcpy(pra[nin].pv, d->blob + d->at, 4u);
			memcpy(pra[nin].pv + 4u, d->blob + d->at + 5u, nl < 254u ? nl : 254u);
			d->at += 6u + nl;
			b_eof = 0;
		}
		memcpy(pra[nin].pv + 260u, &b_eof, 4u);
		return 0;
	}
	if (op == APPS_STD_OP_EXT) {
		if (mid == APPS_STD_EXT_STAT && nin == 2u && nout == 1u && pra[nin].len >= sizeof(std_buf.st)) {
			const char *name = sbuf_str(pra, 1u, 1u);
			if (!name) return EINVAL;
			int32_t err = std_stat_search(name, &std_buf.st);
			if (err == 0) memcpy(pra[nin].pv, &std_buf.st, sizeof(std_buf.st));
			return err;
		}
		if (mid == APPS_STD_EXT_FOPEN_ENV_FD && nin == 5u && nout == 1u) {
			const char *name = sbuf_str(pra, 3u, 3u);
			int32_t err = name ? std_stat_search(name, &std_buf.st) : EINVAL;
			return err == 0 ? ENOSYS : err;
		}
		return ENOSYS;
	}
	if (op == APPS_STD_OP_FILE_EXISTS || op == APPS_STD_OP_FREMOVE || op == APPS_STD_OP_MKDIR) {
		const char *name = sbuf_str(pra, 1u, 0u);
		bool wr = false;
		if (!name || nin != 2u) return EINVAL;
		int32_t err = apps_std_map(name, std_buf.local, APPS_STD_PATH_MAX, &wr);
		if (op == APPS_STD_OP_FILE_EXISTS) {
			if (nout != 1u || pra[nin].len < 1u) return EINVAL;
			pra[nin].pv[0] = (err == 0 && apps_std_vfs_stat(std_buf.local, &std_buf.st) == 0) ? 1u : 0u;
			return 0;
		}
		if (err == 0 && !wr) return EROFS;
		if (err == 0 && op == APPS_STD_OP_FREMOVE) {
			return unlink1(vfs_context_kernel(), NULLVP, CAST_USER_ADDR_T(std_buf.local), UIO_SYSSPACE, 0);
		}
		if (err == 0) return apps_std_vfs_stat(std_buf.local, &std_buf.st) == 0 ? EEXIST : ENOTSUP;
		return err;
	}
	if (op == APPS_STD_OP_PRINT_STRING) return 0;
	if (op == APPS_STD_OP_GETENV) return -1;

	/* File-descriptor operations */
	if (nin < 1u || pra[0].len < 4u) return EINVAL;
	int32_t fd = 0;
	memcpy(&fd, pra[0].pv, 4u);
	struct apps_std_fd *s = fd_get(fd);
	if (s == NULL) return EBADF;

	switch (op) {
	case APPS_STD_OP_FCLOSE: {
		int32_t err = std_flush(s);
		if (s->data && s->cap) kfree_data(s->data, (size_t)s->cap);
		memset(s, 0, sizeof(*s));
		return err;
	}
	case APPS_STD_OP_FFLUSH:
	case APPS_STD_OP_FSYNC:
		return std_flush(s);
	case APPS_STD_OP_FREAD: {
		if (nin != 1u || nout != 2u || pra[nin].len < 8u) return EINVAL;
		uint32_t want = pra[nin + 1u].len;
		uint64_t avail = s->pos < s->size ? s->size - s->pos : 0;
		uint32_t got = (uint32_t)(want < avail ? want : avail);
		if (got > 0 && s->data) memcpy(pra[nin + 1u].pv, s->data + s->pos, got);
		s->pos += got;
		int32_t beof = (got < want) ? 1 : 0;
		if (beof) s->eof = true;
		memcpy(pra[nin].pv, &got, 4u);
		memcpy(pra[nin].pv + 4u, &beof, 4u);
		return 0;
	}
	case APPS_STD_OP_FWRITE: {
		if (nin != 2u || nout != 1u || pra[nin].len < 8u || !s->writable) return s->writable ? EINVAL : EBADF;
		uint32_t wlen = pra[1].len;
		if (s->size + wlen > s->cap) {
			uint64_t ncap = s->cap == 0 ? 4096u : s->cap;
			while (ncap < s->size + wlen) ncap *= 2u;
			if (ncap > APPS_STD_WRITE_MAX) {
				int32_t err = std_flush(s);
				if (err != 0 || wlen > APPS_STD_WRITE_MAX) return err ? err : EFBIG;
				ncap = APPS_STD_WRITE_MAX;
			}
			if (ncap != s->cap) {
				uint8_t *nb = (uint8_t *)kalloc_data((size_t)ncap, Z_WAITOK);
				if (!nb) return ENOMEM;
				if (s->data) { memcpy(nb, s->data, (size_t)s->size); kfree_data(s->data, (size_t)s->cap); }
				s->data = nb; s->cap = ncap;
			}
		}
		if (wlen > 0) memcpy(s->data + s->size, pra[1].pv, wlen);
		s->size += wlen; s->pos += wlen;
		int32_t beof = 0;
		memcpy(pra[nin].pv, &wlen, 4u);
		memcpy(pra[nin].pv + 4u, &beof, 4u);
		return 0;
	}
	case APPS_STD_OP_FTELL:
		if (nout != 1u || pra[nin].len < 4u) return EINVAL;
		{ int32_t p = (int32_t)s->pos; memcpy(pra[nin].pv, &p, 4u); }
		return 0;
	case APPS_STD_OP_FLEN:
		if (nout != 1u || pra[nin].len < 8u) return EINVAL;
		memcpy(pra[nin].pv, &s->size, 8u);
		return 0;
	case APPS_STD_OP_REWIND:
		s->pos = 0; s->eof = false;
		return 0;
	case APPS_STD_OP_FEOF:
		if (nout != 1u || pra[nin].len < 4u) return EINVAL;
		{ int32_t e = s->eof ? 1 : 0; memcpy(pra[nin].pv, &e, 4u); }
		return 0;
	case APPS_STD_OP_FERROR:
		if (nout != 1u || pra[nin].len < 4u) return EINVAL;
		{ int32_t z = 0; memcpy(pra[nin].pv, &z, 4u); }
		return 0;
	case APPS_STD_OP_CLEARERR:
		s->eof = false;
		return 0;
	case APPS_STD_OP_FSEEK: {
		if (pra[0].len < 12u) return EINVAL;
		int32_t off = 0, whence = 0;
		memcpy(&off, pra[0].pv + 4u, 4u);
		memcpy(&whence, pra[0].pv + 8u, 4u);
		int64_t base = whence == 0 ? 0 : whence == 1 ? (int64_t)s->pos : whence == 2 ? (int64_t)s->size : -1;
		if (base < 0 || base + off < 0) return EINVAL;
		s->pos = (uint64_t)(base + off); s->eof = false;
		return 0;
	}
	default:
		return ENOSYS;
	}
}

/* ---- 4. Invoke packing, reverse-RPC dispatch, and FastRPC worker thread --------------------- */

static uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); }

static bool
build_invoke(struct fastrpc_sess *s, uint32_t sc, const struct fastrpc_host_arg *args,
    uint32_t *out_offs, uint32_t *pkt_sz_out)
{
	uint32_t nscalars = ADSP_SC_INBUFS(sc) + ADSP_SC_OUTBUFS(sc) + ADSP_SC_INHANDLES(sc) + ADSP_SC_OUTHANDLES(sc);
	uint32_t nbufs = ADSP_SC_INBUFS(sc) + ADSP_SC_OUTBUFS(sc);
	if (!s->buf_ready || nscalars > ADSP_FASTRPC_MAX_ARGS || nbufs > nscalars) return false;

	uint32_t metalen = nscalars * (uint32_t)(sizeof(struct fastrpc_remote_buf) + sizeof(struct fastrpc_invoke_buf) +
	    sizeof(struct fastrpc_phy_page)) + ADSP_FASTRPC_FDLIST_MAX * 8u + ADSP_FASTRPC_CRCLIST_MAX * 4u + 4u;
	uint32_t cursor = align_up(metalen, ADSP_FASTRPC_ALIGN), total = cursor;
	for (uint32_t i = 0; i < nbufs; i++) {
		if (args[i].len > 0) {
			total = align_up(total, ADSP_FASTRPC_ALIGN);
			if (total + args[i].len > ADSP_FASTRPC_INVOKE_BUF_SZ) return false;
			total += args[i].len;
		}
	}
	uint32_t aligned_pkt = align_up(total, ADSP_FASTRPC_PAGE_SIZE);
	if (aligned_pkt > ADSP_FASTRPC_INVOKE_BUF_SZ) return false;

	uint8_t *base = (uint8_t *)(uintptr_t)s->buf_va;
	memset(base, 0, aligned_pkt);
	struct fastrpc_remote_buf *rpra = (struct fastrpc_remote_buf *)(uintptr_t)s->buf_va;
	struct fastrpc_invoke_buf *list = (struct fastrpc_invoke_buf *)(void *)(rpra + nscalars);
	struct fastrpc_phy_page *pages = (struct fastrpc_phy_page *)(void *)(list + nscalars);

	for (uint32_t i = 0; i < nbufs; i++) {
		uint32_t len = args[i].len;
		rpra[i].len = len;
		list[i].num = len > 0 ? 1u : 0u;
		list[i].pgidx = i;
		if (out_offs) out_offs[i] = 0;
		if (len == 0) continue;
		cursor = align_up(cursor, ADSP_FASTRPC_ALIGN);
		uint64_t dma = ADSP_FASTRPC_SID_HI | (s->buf_pa + cursor);
		rpra[i].pv = dma;
		pages[i].addr = dma & ~ADSP_FASTRPC_PAGE_MASK;
		pages[i].size = (((dma & ADSP_FASTRPC_PAGE_MASK) + len + ADSP_FASTRPC_PAGE_MASK) & ~ADSP_FASTRPC_PAGE_MASK);
		if (i < ADSP_SC_INBUFS(sc) && args[i].in_data) memcpy(base + cursor, args[i].in_data, len);
		if (out_offs) out_offs[i] = cursor;
		cursor += len;
	}
	fastrpc_cache_clean(s->buf_va, aligned_pkt);
	*pkt_sz_out = total;
	return true;
}

static uint32_t tx_log_cnt, rx_log_cnt;

static bool
send_invoke(struct fastrpc_sess *s, uint32_t handle, uint32_t sc, uint32_t pkt_sz, bool kernel_msg)
{
	struct fastrpc_wire_msg msg;
	uint64_t seq = ++ctx_seq;
	uint64_t ctx = (seq << 16) | 0x0100ULL | (uint64_t)(s->pd & 0xffu);

	memset(&msg, 0, sizeof(msg));
	msg.client_id = kernel_msg ? 0 : s->client_id;
	msg.tid = 1;
	msg.ctx = ctx;
	msg.handle = handle;
	msg.sc = sc;
	msg.addr = ADSP_FASTRPC_SID_HI | s->buf_pa;
	msg.size = align_up(pkt_sz, ADSP_FASTRPC_PAGE_SIZE);
	int rc = redwood_adsp_fastrpc_send(&msg, sizeof(msg));
	if (rc != 0 || tx_log_cnt < 12u) {
		tx_log_cnt++;
		say("tx #%u %s h=%u sc=%#x ctx=%#llx addr=%#llx sz=%llu rc=%d\n",
		    tx_log_cnt, s->name, handle, sc, (unsigned long long)ctx,
		    (unsigned long long)msg.addr, (unsigned long long)msg.size, rc);
	}
	if (rc != 0) return false;
	s->inflight_ctx = ctx;
	s->inflight_sent_us = fastrpc_now_us();
	return true;
}

static bool send_attach(struct fastrpc_sess *s)
{
	int32_t pid_a = s->client_id;
	struct fastrpc_host_arg a = { &pid_a, NULL, sizeof(pid_a) };
	uint32_t sc = ADSP_FASTRPC_SCALARS(ADSP_FASTRPC_RMID_INIT_ATTACH, 1, 0), sz = 0;
	if (!build_invoke(s, sc, &a, NULL, &sz) || !send_invoke(s, ADSP_FASTRPC_INIT_HANDLE, sc, sz, s->pd != ADSP_FASTRPC_ROOT_PD)) {
		return false;
	}
	s->init_attempts++;
	s->stage = FASTRPC_STAGE_WAIT_INIT;
	return true;
}

static bool send_open(struct fastrpc_sess *s)
{
	static const char mod[] = ADSP_FASTRPC_LISTENER_MOD;
	uint32_t pin[2] = { (uint32_t)sizeof(mod), ADSP_FASTRPC_DLERR_MAX }, offs[4] = { 0 }, sz = 0;
	struct fastrpc_host_arg a[4] = {
		{ pin, NULL, sizeof(pin) }, { mod, NULL, sizeof(mod) },
		{ NULL, NULL, 8u }, { NULL, NULL, ADSP_FASTRPC_DLERR_MAX },
	};
	uint32_t sc = ADSP_FASTRPC_SCALARS(ADSP_FASTRPC_REMOTECTL_OPEN, 2, 2);
	if (!build_invoke(s, sc, a, offs, &sz)) return false;
	s->open_out_off = offs[2]; s->open_err_off = offs[3];
	if (!send_invoke(s, ADSP_FASTRPC_REMOTECTL_HANDLE, sc, sz, false)) return false;
	s->stage = FASTRPC_STAGE_WAIT_OPEN;
	return true;
}

static bool send_reg(struct fastrpc_sess *s)
{
	uint32_t sc = ADSP_FASTRPC_SCALARS(ADSP_FASTRPC_LISTENER_REGISTER, 0, 0), sz = 0;
	if (!s->mod_handle || !build_invoke(s, sc, NULL, NULL, &sz) || !send_invoke(s, s->mod_handle, sc, sz, false)) return false;
	s->stage = FASTRPC_STAGE_WAIT_REG;
	return true;
}

static bool send_init2(struct fastrpc_sess *s)
{
	uint32_t sc = ADSP_FASTRPC_SCALARS(ADSP_FASTRPC_LISTENER_INIT2, 0, 0), sz = 0;
	if (!build_invoke(s, sc, NULL, NULL, &sz) || !send_invoke(s, ADSP_FASTRPC_LISTENER_HANDLE, sc, sz, false)) return false;
	s->stage = FASTRPC_STAGE_WAIT_INIT2;
	return true;
}

static bool send_next2(struct fastrpc_sess *s)
{
	uint32_t cap = ADSP_FASTRPC_IO_MAX_BYTES, offs[4] = { 0 }, sz = 0;
	uint32_t pin[4] = { s->prev_rev_ctx, (uint32_t)s->prev_rev_rc, s->prev_outbufs_len, cap };
	struct fastrpc_host_arg a[4] = {
		{ pin, NULL, sizeof(pin) }, { s->prev_outbufs, NULL, s->prev_outbufs_len },
		{ NULL, NULL, 16u }, { NULL, NULL, cap },
	};
	uint32_t sc = ADSP_FASTRPC_SCALARS(ADSP_FASTRPC_LISTENER_NEXT2, 2, 2);
	if (!build_invoke(s, sc, a, offs, &sz)) return false;
	s->next2_out0_off = offs[2]; s->next2_out1_off = offs[3]; s->next2_out1_cap = cap;
	if (!send_invoke(s, ADSP_FASTRPC_LISTENER_HANDLE, sc, sz, false)) return false;
	s->stage = FASTRPC_STAGE_WAIT_NEXT2;
	return true;
}

static int32_t
dispatch_rev(uint32_t handle, uint32_t sc, const uint8_t *inbufs, uint32_t in_len,
    uint8_t *outbufs, uint32_t out_cap, uint32_t *out_used)
{
	struct fastrpc_rev_arg pra[ADSP_FASTRPC_MAX_ARGS];
	uint32_t nin = ADSP_SC_INBUFS(sc), nout = ADSP_SC_OUTBUFS(sc), pos = 0, out_pos = 0;
	*out_used = 0;
	memset(pra, 0, sizeof(pra));
	if (nin + nout > ADSP_FASTRPC_MAX_ARGS || ADSP_SC_INHANDLES(sc) || ADSP_SC_OUTHANDLES(sc)) return EINVAL;

	for (uint32_t i = 0; i < nin; i++) {
		if (pos + 4u > in_len) return EINVAL;
		uint32_t l = 0; memcpy(&l, inbufs + pos, 4u); pos += 4u;
		pra[i].len = l;
		if (l > 0) {
			pos = (pos + 7u) & ~7u;
			if (pos > in_len || l > in_len - pos) return EINVAL;
			pra[i].pv = (uint8_t *)(uintptr_t)(inbufs + pos);
			pos += l;
		}
	}
	for (uint32_t i = 0; i < nout; i++) {
		if (pos + 4u > in_len) return EINVAL;
		uint32_t l = 0; memcpy(&l, inbufs + pos, 4u); pos += 4u;
		if (l > ADSP_FASTRPC_IO_MAX_BYTES) return EINVAL;
		pra[nin + i].len = l;
		if (out_pos + 4u > out_cap) return ENOMEM;
		memcpy(outbufs + out_pos, &l, 4u); out_pos += 4u;
		if (l > 0) {
			out_pos = (out_pos + 7u) & ~7u;
			if (out_pos > out_cap || l > out_cap - out_pos) return ENOMEM;
			pra[nin + i].pv = outbufs + out_pos;
			memset(pra[nin + i].pv, 0, l);
			out_pos += l;
		}
	}
	*out_used = out_pos;

	if (handle == ADSP_FASTRPC_REV_REMOTECTL) {
		uint32_t op = ADSP_SC_METHOD(sc);
		if (op == 0u && nin == 2u && nout == 2u && pra[nin].len >= 8u) {
			const char *uri = sbuf_str(pra, 1u, 0u);
			if (!uri) return EINVAL;
			int32_t h = 0, err = 0;
			if (strnstr(uri, "apps_std", strlen(uri)) != NULL) h = ADSP_FASTRPC_REV_APPS_STD;
			else if (strnstr(uri, "adspmsgd_apps", strlen(uri)) != NULL) h = ADSP_FASTRPC_REV_ADSPMSGD;
			else err = ENOENT;
			memcpy(pra[nin].pv, &h, 4u);
			memcpy(pra[nin].pv + 4u, &err, 4u);
			return 0;
		}
		if (op == 1u && nin == 1u && nout == 2u && pra[nin].len >= 4u) {
			int32_t z = 0; memcpy(pra[nin].pv, &z, 4u); return 0;
		}
		return ENOSYS;
	}
	if (handle == ADSP_FASTRPC_REV_APPS_STD) return handle_apps_std(sc, pra);
	if (handle == ADSP_FASTRPC_REV_ADSPMSGD) return 0;
	return ENOENT;
}

/* RX ring from redwood_adsp.c GLINK thread -> dada-fastrpc worker thread */
static LCK_GRP_DECLARE(fastrpc_lck_grp, "dada-fastrpc");
static LCK_MTX_DECLARE(fastrpc_rx_lock, &fastrpc_lck_grp);
static struct fastrpc_wire_rsp rx_ring[8];
static uint32_t rx_head, rx_tail;
static int fastrpc_wake_ev;
static volatile bool fastrpc_quiesced;

static void
fastrpc_glink_rx(const uint8_t *data, uint32_t length)
{
	if (fastrpc_quiesced || data == NULL) return;
	if (rx_log_cnt < 16u) {
		uint32_t w[4] = { 0, 0, 0, 0 };
		uint32_t n = length < sizeof(w) ? length : (uint32_t)sizeof(w);
		memcpy(w, data, n);
		rx_log_cnt++;
		say("rx #%u len=%u hdr=%#x %#x %#x %#x\n", rx_log_cnt, length, w[0], w[1], w[2], w[3]);
	}
	if (length < 12u) return;
	lck_mtx_lock(&fastrpc_rx_lock);
	uint32_t next = (rx_tail + 1u) % 8u;
	if (next != rx_head) {
		memset(&rx_ring[rx_tail], 0, sizeof(struct fastrpc_wire_rsp));
		memcpy(&rx_ring[rx_tail], data,
		    length < sizeof(struct fastrpc_wire_rsp) ? length : sizeof(struct fastrpc_wire_rsp));
		rx_tail = next;
	}
	lck_mtx_unlock(&fastrpc_rx_lock);
	thread_wakeup((event_t)&fastrpc_wake_ev);
}

static void
handle_rsp(const struct fastrpc_wire_rsp *rsp)
{
	struct fastrpc_sess *s = rsp->ctx == sess_root.inflight_ctx ? &sess_root :
	    rsp->ctx == sess_sns.inflight_ctx ? &sess_sns : NULL;
	if (s == NULL || rsp->ctx == 0) return;
	s->inflight_ctx = 0;

	if (s->stage == FASTRPC_STAGE_WAIT_INIT) {
		say("INIT_ATTACH(%s) -> retval=%d (%#x)\n", s->name, rsp->retval, (uint32_t)rsp->retval);
		if (rsp->retval == 0) {
			if (!send_open(s)) s->stage = FASTRPC_STAGE_FAILED;
		} else if (s->pd == ADSP_FASTRPC_SENSORS_PD && s->init_attempts < 10u) {
			s->stage = FASTRPC_STAGE_IDLE;
			s->next_attempt_us = fastrpc_now_us() + 2000000ULL;
		} else {
			s->stage = FASTRPC_STAGE_FAILED;
		}
	} else if (s->stage == FASTRPC_STAGE_WAIT_OPEN) {
		uint8_t *base = (uint8_t *)(uintptr_t)s->buf_va;
		uint32_t out0[2] = { 0, 0 };
		fastrpc_cache_clean(s->buf_va, ADSP_FASTRPC_INVOKE_BUF_SZ);
		memcpy(out0, base + s->open_out_off, sizeof(out0));
		say("%s remotectl_open -> retval=%d handle=%#x dlerr=%d\n",
		    s->name, rsp->retval, out0[0], (int32_t)out0[1]);
		if (rsp->retval == 0 && out0[1] == 0 && out0[0] != 0) {
			s->mod_handle = out0[0];
			if (!send_reg(s)) s->stage = FASTRPC_STAGE_FAILED;
		} else {
			s->stage = FASTRPC_STAGE_FAILED;
		}
	} else if (s->stage == FASTRPC_STAGE_WAIT_REG) {
		say("%s listener_register -> retval=%d\n", s->name, rsp->retval);
		if (rsp->retval == 0) {
			if (!send_init2(s)) s->stage = FASTRPC_STAGE_FAILED;
		} else {
			s->stage = FASTRPC_STAGE_FAILED;
		}
	} else if (s->stage == FASTRPC_STAGE_WAIT_INIT2) {
		say("%s listener_init2 -> retval=%d (SSCRPCD UP!)\n", s->name, rsp->retval);
		if (rsp->retval == 0) {
			s->prev_rev_ctx = 0; s->prev_rev_rc = 0; s->prev_outbufs_len = 0;
			if (!send_next2(s)) s->stage = FASTRPC_STAGE_FAILED;
		} else {
			s->stage = FASTRPC_STAGE_FAILED;
		}
	} else if (s->stage == FASTRPC_STAGE_WAIT_NEXT2) {
		if (rsp->retval != 0) {
			say("%s listener_next2 -> retval=%d\n", s->name, rsp->retval);
			s->stage = FASTRPC_STAGE_FAILED;
			return;
		}
		fastrpc_cache_clean(s->buf_va, ADSP_FASTRPC_INVOKE_BUF_SZ);
		const uint8_t *base = (const uint8_t *)(uintptr_t)s->buf_va;
		uint32_t out0[4] = { 0 };
		memcpy(out0, base + s->next2_out0_off, 16u);
		uint32_t out_used = 0;
		int32_t rc = out0[3] <= s->next2_out1_cap ?
		    dispatch_rev(out0[1], out0[2], base + s->next2_out1_off, out0[3],
		        s->prev_outbufs, sizeof(s->prev_outbufs), &out_used) : ENOMEM;
		s->prev_rev_ctx = out0[0];
		s->prev_rev_rc = rc;
		s->prev_outbufs_len = rc == 0 ? out_used : 0u;
		if (!send_next2(s)) s->stage = FASTRPC_STAGE_FAILED;
	}
}

static void
fastrpc_thread(__unused void *arg, __unused wait_result_t wr)
{
	bool store_logged = false;

	redwood_adsp_fastrpc_set_rx(fastrpc_glink_rx);
	while (!fastrpc_quiesced) {
		/* Drain any incoming FastRPC replies */
		for (;;) {
			struct fastrpc_wire_rsp rsp;
			bool have = false;
			lck_mtx_lock(&fastrpc_rx_lock);
			if (rx_head != rx_tail) {
				rsp = rx_ring[rx_head];
				rx_head = (rx_head + 1u) % 8u;
				have = true;
			}
			lck_mtx_unlock(&fastrpc_rx_lock);
			if (!have) break;
			handle_rsp(&rsp);
		}

		if (redwood_adsp_fastrpc_is_open()) {
			uint64_t now = fastrpc_now_us();

			/* Root PD attach once channel is open */
			if (sess_root.stage == FASTRPC_STAGE_IDLE && now >= sess_root.next_attempt_us) {
				if (fastrpc_smmu_configure() && fastrpc_ensure_mem(&sess_root)) {
					if (!send_attach(&sess_root)) {
						sess_root.next_attempt_us = now + 2000000ULL;
					}
				} else {
					sess_root.stage = FASTRPC_STAGE_FAILED;
				}
			}

			/* Sensors PD attach once SNS_CLIENT (400) is advertised AND /private/var/{dada,annibale} is mounted */
			if (sess_sns.stage == FASTRPC_STAGE_IDLE && now >= sess_sns.next_attempt_us) {
				uint32_t sn = 0, sp = 0;
				if (redwood_adsp_qrtr_find(ADSP_FASTRPC_SNS_CLIENT_SVC, &sn, &sp) && apps_std_store_ready()) {
					if (!store_logged) {
						store_logged = true;
						say("sensors PD online (SNS_CLIENT %u:%u), store root=%s\n", sn, sp, std_store_root);
					}
					if (fastrpc_smmu_configure() && fastrpc_ensure_mem(&sess_sns)) {
						if (!send_attach(&sess_sns)) {
							sess_sns.next_attempt_us = now + 2000000ULL;
						}
					} else {
						sess_sns.stage = FASTRPC_STAGE_FAILED;
					}
				}
			}

			/* Handle init timeouts (re-sample clock after sends to prevent unsigned underflow!) */
			uint64_t now_chk = fastrpc_now_us();
			struct fastrpc_sess *ss[2] = { &sess_root, &sess_sns };
			for (unsigned i = 0; i < 2u; i++) {
				if (ss[i]->inflight_ctx != 0 && ss[i]->stage != FASTRPC_STAGE_WAIT_NEXT2 &&
				    now_chk > ss[i]->inflight_sent_us &&
				    now_chk - ss[i]->inflight_sent_us >= 2000000ULL) {
					say("%s timeout stage=%d attempt=%u ctx=%#llx\n",
					    ss[i]->name, (int)ss[i]->stage, ss[i]->init_attempts,
					    (unsigned long long)ss[i]->inflight_ctx);
					ss[i]->inflight_ctx = 0;
					if (ss[i]->stage == FASTRPC_STAGE_WAIT_INIT && ss[i]->init_attempts < 10u) {
						ss[i]->stage = FASTRPC_STAGE_IDLE;
						ss[i]->next_attempt_us = now + 2000000ULL;
					} else {
						ss[i]->stage = FASTRPC_STAGE_FAILED;
					}
				}
			}
		}

		/* Sleep 100 ms or until GLINK RX wakes us */
		assert_wait_timeout((event_t)&fastrpc_wake_ev, THREAD_UNINT, 100, 1000 * NSEC_PER_USEC);
		thread_block(THREAD_CONTINUE_NULL);
	}
}

void
dada_adsp_fastrpc_init(void)
{
	static bool started;
	int enabled = 1;
	thread_t th = THREAD_NULL;

	(void)PE_parse_boot_argn("dada_fastrpc", &enabled, sizeof(enabled));
	if (enabled == 0 || started) {
		return;
	}
	started = true;
	if (kernel_thread_start(fastrpc_thread, NULL, &th) == KERN_SUCCESS) {
		thread_set_thread_name(th, "dada-fastrpc");
		thread_deallocate(th);
		say("FastRPC sensorspd listener started\n");
	}
}

void
dada_adsp_fastrpc_quiesce(void)
{
	fastrpc_quiesced = true;
	redwood_adsp_fastrpc_set_rx(NULL);
	fastrpc_smmu_teardown_lockless();
}
