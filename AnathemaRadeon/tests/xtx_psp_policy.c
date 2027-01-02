/* SPDX-License-Identifier: MIT */
/* Compare the linked PSP 13 software policy with the offline decoder.
 * Use a fresh synthetic directory for each call. Refuse the first BO
 * after the lookups. No firmware, device, training command or hw_init. */
#include "amdgpu.h"
#include "psp_v13_0.h"
#include "xtx_psp_policy.h"

int xkpi_init(int);
#define CHECK(c) do { if (!(c)) { printf("PSP policy failed at %d: %s\n", __LINE__, #c); return 1; } } while (0)

static struct amdgpu_device gpu;
static struct device dev;
static unsigned reads, wanted, attempts, released;
static bool reading, finalizing;
static const u8 *db;
static u8 original[532];

static void policy_stop(const char *operation)
{
	printf("PSP policy unexpected %s after %u reads\n", operation, reads);
	__builtin_abort();
}

void __wrap_amdgpu_device_vram_access(struct amdgpu_device *adev, loff_t pos, void *data, size_t n, bool write)
{
	/* The linked driver gets 24,560 MiB. Independently expect the
	 * directory 1 MiB below that limit, including on a replay. */
	static const struct { unsigned offset, size; } plan[] = {
		{0, 4}, {4, 516}, {520, 4}, {0, 4}, {4, 516}, {524, 8}
	};
	if (!reading || attempts || adev != &gpu || write || !data || reads >= wanted ||
	    pos != 0x5fef00000ULL + plan[reads].offset || n != plan[reads].size)
		policy_stop("runtime lookup");
	memcpy(data, db + plan[reads].offset, n);
	if (memcmp(data, original + plan[reads].offset, n)) policy_stop("runtime reply");
	++reads;
}

u32 __wrap_amdgpu_device_rreg(struct amdgpu_device *adev, u32 reg, u32 flags)
{
	policy_stop("register read");
	return 0;
}

void __wrap_amdgpu_device_wreg(struct amdgpu_device *adev, u32 reg, u32 value, u32 flags)
{
	policy_stop("register write");
}

int __wrap_xb_firmware(const char *name, const void **data, size_t *size)
{
	policy_stop("firmware request");
	return -1;
}

int __wrap_amdgpu_bo_create_kernel(struct amdgpu_device *adev, unsigned long size, int align,
                                  u32 domain, struct amdgpu_bo **bo, u64 *va, void **ptr)
{
	struct psp_context *p = &gpu.psp;
	if (!reading || reads != wanted || attempts++ || adev != &gpu ||
	    size != PSP_1_MEG || align != PSP_1_MEG || domain != AMDGPU_GEM_DOMAIN_GTT ||
	    bo != &p->fw_pri_bo || va != &p->fw_pri_mc_addr || ptr != &p->fw_pri_buf ||
	    *bo || *va || *ptr) policy_stop("buffer allocation");
	return -ENOMEM;
}

/* Even on first-allocation failure sw_fini visits all ten empty slots. */
void __wrap_amdgpu_bo_free_kernel(struct amdgpu_bo **bo, u64 *va, void **ptr)
{
	struct psp_context *p = &gpu.psp;
	struct ta_mem_context *ta[] = {
		&p->xgmi_context.context.mem_context, &p->ras_context.context.mem_context,
		&p->hdcp_context.context.mem_context, &p->dtm_context.context.mem_context,
		&p->rap_context.context.mem_context, &p->securedisplay_context.context.mem_context
	};
	unsigned slot = 10;
	if (bo == &p->fw_pri_bo && va == &p->fw_pri_mc_addr && ptr == &p->fw_pri_buf) slot = 0;
	if (bo == &p->fence_buf_bo && va == &p->fence_buf_mc_addr && ptr == &p->fence_buf) slot = 1;
	if (bo == &p->cmd_buf_bo && va == &p->cmd_buf_mc_addr && ptr == (void **)&p->cmd_buf_mem) slot = 2;
	if (bo == &p->tmr_bo && va == &p->tmr_mc_addr && !ptr) slot = 3;
	for (unsigned i = 0; i < ARRAY_SIZE(ta); ++i)
		if (bo == &ta[i]->shared_bo && va == &ta[i]->shared_mc_addr && ptr == &ta[i]->shared_buf)
			slot = 4 + i;
	if (!finalizing || slot >= 10 || (released & (1u << slot)) || *bo || *va || (ptr && *ptr))
		policy_stop("buffer cleanup");
	released |= 1u << slot;
}

int xtx_sample_policy(const void *data, size_t size, struct xtx_policy_sample *sample)
{
	struct amdgpu_ip_block *block = &gpu.ip_blocks[0];
	struct psp_context *p = &gpu.psp;
	CHECK(data && sample && (size == 524 || size == 532));
	if (!gpu.dev) {
		CHECK(!xkpi_init(0));
		gpu.dev = &dev;
		gpu.gmc.mc_vram_size = 24560ULL << 20;
		gpu.firmware.load_type = AMDGPU_FW_LOAD_PSP;
		gpu.ip_versions[MP0_HWIP][0] = IP_VERSION(13, 0, 0);
		block->adev = &gpu;
		block->version = &psp_v13_0_ip_block;
		p->adev = &gpu;
		psp_v13_0_set_psp_funcs(p);
	}
	/* Reset test counters only. Keep the linked policy fields intact. */
	CHECK(!reading && !finalizing && !p->cmd && !p->mem_train_ctx.sys_cache);
	reads = attempts = released = 0;
	db = data;
	memcpy(original, db, size);
	wanted = size == 524 ? 5 : 6;
	const struct amd_ip_funcs *ops = block->version->funcs;
	CHECK(ops && ops->sw_init && ops->sw_fini);
	sample->before_mask = p->boot_cfg_bitmask;
	sample->before_training = !!p->mem_train_ctx.enable_mem_training;
	reading = true;
	int rc = ops->sw_init(block);
	reading = false;
	sample->status = gpu.scpm_status;
	sample->mask = p->boot_cfg_bitmask;
	sample->enabled = !!gpu.scpm_enabled;
	sample->training = !!p->mem_train_ctx.enable_mem_training;
	sample->reads = reads;
	bool stopped = rc == -ENOMEM && attempts == 1 && reads == wanted &&
	    p->cmd && !p->mem_train_ctx.sys_cache;
	finalizing = true;
	int fini = ops->sw_fini(block);
	finalizing = false;
	p->cmd = NULL; /* sw_fini freed the command through its local pointer. */
	CHECK(!memcmp(db, original, size) && !p->mem_train_ctx.sys_cache);
	db = NULL;
	CHECK(stopped && !fini && released == 0x3ff && !gpu.num_rings && !block->status.hw);
	return 0;
}
