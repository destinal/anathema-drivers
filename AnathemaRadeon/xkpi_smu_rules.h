/* SPDX-License-Identifier: MIT */
/* The only messages that may reach the power controller (SMU), each with the reason why the start needs it. Everything else,
 * above all what sets clocks, limits, voltages, fans, power tables or gives power hints, is answered "done" without being sent
 * (xkpi_trace.c, amdgpu_device_wreg). Numbers: rv_ppsmc.h (SMU 10) and smu_v12_0_ppsmc.h (SMU 12), which agree on all of these but
 * the last. A chip without a list (the 860M and 880M so far) is not filtered: whoever has one writes its list.
 * Plain C without kernel headers: tests/smu_rules.c runs it on the host. */
#ifndef XKPI_SMU_RULES_H
#define XKPI_SMU_RULES_H

struct xkpi_smu_rule {
	unsigned short msg;	/* 0 ends the list */
	const char *why;
};

#define XKPI_SMU_COMMON \
	{ 0x01, "TestMessage: is the controller there" }, \
	{ 0x02, "GetSmuVersion: checked at start, and picks Raven's RLC firmware" }, \
	{ 0x03, "GetDriverIfVersion: the layout of the table below" }, \
	{ 0x06, "PowerUpGfx: graphics has to have power before its registers are touched" }, \
	{ 0x08, "DisableGfxOff: it must not lose power while we use it" }, \
	{ 0x0e, "PowerUpSdma: the copy engine is without power after the BIOS" }, \
	{ 0x1a, "SetDriverDramAddrHigh: where the controller puts what it is asked for" }, \
	{ 0x1b, "SetDriverDramAddrLow: the same" }, \
	{ 0x1c, "TransferTableSmu2Dram: it hands out its clock list and readings; nothing goes in" }, \
	{ 0x2a, "GetGfxclkFrequency: reads" }, \
	{ 0x2b, "GetFclkFrequency: reads" }, \
	{ 0x2c, "GetMinGfxclkFrequency: reads" }, \
	{ 0x2d, "GetMaxGfxclkFrequency: reads" }

static const struct xkpi_smu_rule xkpi_smu12_rules[] = { XKPI_SMU_COMMON, { 0, 0 } };
/* 0x3d is PowerGateAtHub on SMU 12 */
static const struct xkpi_smu_rule xkpi_smu10_rules[] = { XKPI_SMU_COMMON, { 0x3d, "GetGfxBusy: reads" }, { 0, 0 } };

/* MP1 13.0.0. IDs from AMD's MIT-licensed smu_v13_0_0_ppsmc.h at
 * drm-kmod a6dd136. The C8 desktop has no fan, power, tuning, feature
 * mask, reset or table upload policy. The display mailbox is separate. */
static const struct xkpi_smu_rule xkpi_navi31_rules[] = {
	{ 0x01, "TestMessage: start-up handshake" },
	{ 0x02, "GetSmuVersion: identify the running firmware" },
	{ 0x03, "GetDriverIfVersion: check the driver interface" },
	{ 0x0c, "GetRunningSmuFeaturesLow: read active features" },
	{ 0x0d, "GetRunningSmuFeaturesHigh: read active features" },
	{ 0x0e, "SetDriverDramAddrHigh: driver-owned table readback buffer" },
	{ 0x0f, "SetDriverDramAddrLow: same buffer" },
	{ 0x12, "TransferTableSmu2Dram: read back firmware data" },
	{ 0x1d, "GetMinDpmFreq: read the clock range" },
	{ 0x1e, "GetMaxDpmFreq: read the clock range" },
	{ 0x1f, "GetDpmFreqByIndex: enumerate the available levels" },
	{ 0x27, "GetDcModeMaxDpmFreq: read the DC range" },
	{ 0x29, "DisallowGfxOff: keep graphics powered while the queues run" },
	{ 0x33, "GetPptLimit: read the power limit" },
	{ 0, 0 }
};

/* MP1 13.0.5 shares the processor's power controller. The message
 * numbers are decimal in AMD's MIT smu_v13_0_5_ppsmc.h (a6dd136).
 * No reset, table upload, frequency changes or video power commands. */
static const struct xkpi_smu_rule xkpi_granite_rules[] = {
	{ 1, "TestMessage: start-up handshake" },
	{ 2, "GetSmuVersion: identify the firmware" },
	{ 4, "DisableGfxOff: keep graphics powered during initialization" },
	{ 11, "SetDriverDramAddrHigh: driver-owned readback buffer" },
	{ 12, "SetDriverDramAddrLow: same buffer" },
	{ 13, "TransferTableSmu2Dram: read the firmware tables" },
	{ 15, "GetGfxclkFrequency: query the graphics clock" },
	{ 16, "GetEnabledSmuFeatures: query the feature mask" },
	{ 23, "DisallowGfxOff: keep the queues powered" },
	{ 25, "GetDriverIfVersion: check the driver interface" },
	{ 0, 0 }
};

static inline int
xkpi_smu_allowed(const struct xkpi_smu_rule *r, unsigned int msg)
{
	if (r == 0)
		return (1);
	for (; r->msg != 0; r++)
		if (r->msg == msg)
			return (1);
	return (0);
}

/* The mailbox as amdgpu uses it on both: response := 0, argument, message, then wait for a response other than 0. A message that
 * is held back leaves the response register alone and is answered 1 (done) from here until the next exchange begins. */
struct xkpi_smu_box {
	unsigned int msg_reg, resp_reg, arg_reg;	/* 0: not known yet */
	int held;
	unsigned long long logged[4];	/* one line for each message number */
};

/* MP1 13.0.5 uses C2PMSG 2/33/34 rather than SMN 66/90/82. Offsets in
 * dwords relative to MP1 segment 0, from AMD's MIT smu_v13_0_5_ppt.c. */
static inline void
xkpi_granite_mailbox(struct xkpi_smu_box *b, unsigned int base)
{
	b->msg_reg = base + 0xbee142 + 0xb00000 / 4;
	b->resp_reg = base + 0xbee261 + 0xb00000 / 4;
	b->arg_reg = base + 0xbee262 + 0xb00000 / 4;
}

/* before a register write; 0: do not write. *first: this message is held back for the first time */
static inline int
xkpi_smu_write(struct xkpi_smu_box *b, const struct xkpi_smu_rule *r, unsigned int reg, unsigned int v, int *first)
{
	unsigned int n = v & 0xff;

	*first = 0;
	if (b->msg_reg == 0)
		return (1);
	if (reg == b->resp_reg)
		b->held = 0;
	if (reg != b->msg_reg || xkpi_smu_allowed(r, v))
		return (1);
	b->held = 1;
	*first = !(b->logged[n / 64] >> n % 64 & 1);
	b->logged[n / 64] |= 1ull << n % 64;
	return (0);
}

/* before a register read; 1: *v is the answer */
static inline int
xkpi_smu_read(const struct xkpi_smu_box *b, unsigned int reg, unsigned int *v)
{
	if (b->msg_reg == 0 || !b->held || reg != b->resp_reg)
		return (0);
	*v = 1;
	return (1);
}
#endif
