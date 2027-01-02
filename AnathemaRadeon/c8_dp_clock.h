/* SPDX-License-Identifier: MIT */
/* One firmware DisplayPort stream on the XFX Navi 31. DC is intentionally
 * absent from the render driver. After SMU startup the display still needs
 * a display count and minimum clocks, even when no link is being set up.
 * AMD's MIT-licensed dcn32_clk_mgr.c, dcn32_clk_mgr_smu_msg.c, dalsmc.h
 * and dcn32_smu13_driver_if.h specify the DAL protocol and clock indices.
 * This is separate from the graphics SMU mailbox. */
#ifndef ANATHEMA_C8_DP_CLOCK_H
#define ANATHEMA_C8_DP_CLOCK_H

struct c8_dp_io {
    void *ctx;
    uint32_t (*read)(void *, uint32_t);
    void (*write)(void *, uint32_t, uint32_t);
    void (*delay)(uint32_t);
};

struct c8_dp_result {
    uint32_t fw, wanted, reply, status, last_msg, last_arg;
    uint32_t before[3], after[3], actual[3], minimum[3], maximum[3];
};

enum { C8_DAL_RESPONSE = 0x16274, C8_DAL_PARAM = 0x16273, C8_DAL_MESSAGE = 0x1628a };
enum { C8_DCF = 11, C8_DPP = 9, C8_DISP = 8 };

static inline uint32_t
c8_dp_get(const struct c8_dp_io *io, uint32_t dw)
{
    return io->read(io->ctx, dw);
}

/* CLK1, 4300 MHz VCO. Dividers are expressed in quarters. */
static inline uint32_t
c8_dp_khz(uint32_t did)
{
    if (did < 8 || did > 127)
        return 0;
    const uint32_t q = did < 64 ? did : did < 96 ? 64 + (did - 64) * 2 :
        did < 126 ? 128 + (did - 96) * 4 : did == 126 ? 248 : 512;
    return 17200000u / q;
}

static inline int
c8_dp_sample(const struct c8_dp_io *io, uint32_t *clocks)
{
    clocks[0] = c8_dp_khz(c8_dp_get(io, 0x16e72));
    clocks[1] = c8_dp_khz(c8_dp_get(io, 0x16e6c));
    clocks[2] = c8_dp_khz(c8_dp_get(io, 0x16e69));
    return clocks[0] && clocks[1] && clocks[2];
}

/* This profile keeps the firmware timing, DP link, routing and voltage
 * policy. The 1080p plane is scaled by the firmware to a 1440p60 sink. */
static inline int
c8_dp_owns_timing(const struct c8_dp_io *io)
{
    const uint32_t dc = 0x34c0;
    uint32_t n;
    for (n = 0; n < 4; n++) {
        const uint32_t otg = c8_dp_get(io, dc + 0x1b41 + n * 0x80);
        if (otg == 0xffffffffu || (otg & 0x10001u) != (n ? 0u : 0x10001u))
            return 0;
    }
    const uint32_t hubp = c8_dp_get(io, dc + 0x5f3);
    const uint32_t stream = c8_dp_get(io, dc + 0x210c);
    const uint32_t be = c8_dp_get(io, dc + 0x20b1);
    const uint32_t hpd = c8_dp_get(io, dc + 0x1f14 + 3 * 8);
    return !(hubp & 0xf1) && stream != 0xffffffffu && (stream & 0x10001) == 0x10001 &&
        (be & 0x70077f00) == 0x30000100 && hpd != 0xffffffffu && (hpd & 2) &&
        c8_dp_get(io, dc + 0x214f) == 0x0a0005a0 && c8_dp_get(io, dc + 0x214c) == 0x0aa005c9 &&
        c8_dp_get(io, 0xc0 + 0x81) == 241500000 && c8_dp_get(io, 0xc0 + 0x82) == 716666667 &&
        c8_dp_get(io, 0x16e37) == 43 && c8_dp_get(io, 0x16e6f) == 24;
}

/* No command until the previous one has completed. Never retry a command
 * whose outcome is unknown. Stop on firmware rejection. */
static inline int
c8_dp_msg(const struct c8_dp_io *io, struct c8_dp_result *r, uint32_t msg, uint32_t param, uint32_t *value)
{
    uint32_t n;
    r->last_msg = msg;
    r->last_arg = param;
    r->reply = c8_dp_get(io, C8_DAL_RESPONSE);
    if (r->reply != 1)
        return 0;
    io->write(io->ctx, C8_DAL_RESPONSE, 0);
    io->write(io->ctx, C8_DAL_PARAM, param);
    io->write(io->ctx, C8_DAL_MESSAGE, msg);
    for (n = 0; n < 2000; n++) {
        r->reply = c8_dp_get(io, C8_DAL_RESPONSE);
        if (r->reply != 0)
            break;
        io->delay(25);
    }
    if (r->reply != 1)
        return 0;
    *value = c8_dp_get(io, C8_DAL_PARAM);
    return *value != 0xffffffffu;
}

static inline int
c8_dp_limits(const struct c8_dp_io *io, struct c8_dp_result *r, uint32_t clock, unsigned index)
{
    uint32_t levels, last, low, high;
    if (!c8_dp_msg(io, r, 0x0b, (clock << 16) | 0xff, &levels))
        return 0;
    levels = (levels & 0x80000000u) ? 2u : (levels & 255u);
    if (levels == 0 || levels > 32)
        return 0;
    last = levels - 1;
    if (!c8_dp_msg(io, r, 0x0b, clock << 16, &low) ||
        !c8_dp_msg(io, r, 0x0b, (clock << 16) | last, &high))
        return 0;
    r->minimum[index] = low & 0xffff;
    r->maximum[index] = high & 0xffff;
    return r->minimum[index] > 0 && r->minimum[index] <= r->maximum[index];
}

static inline int
c8_dp_clocks(const struct c8_dp_io *io, struct c8_dp_result *r)
{
    const uint32_t clock[3] = { C8_DCF, C8_DPP, C8_DISP };
    const uint32_t fulfilled[3] = { 8, 2, 1 };
    uint32_t i, n, tmp;
    if (!c8_dp_owns_timing(io) || !c8_dp_sample(io, r->before))
        return -1;
    if (!c8_dp_msg(io, r, 2, 0, &r->fw) || (r->fw & 0xffffffu) != 0x4e8700)
        return -2;
    /* First representable divider at least 5% above the pixel rate.
     * PMFW accepts a whole MHz floor for the selected preset. */
    r->wanted = c8_dp_khz(65) / 1000;
    for (i = 0; i < 3; i++)
        if (!c8_dp_limits(io, r, clock[i], i) || r->wanted > r->maximum[i])
            return -3;
    if (!c8_dp_owns_timing(io) || !c8_dp_msg(io, r, 0x0e, 1, &tmp))
        return -4;
    for (i = 0; i < 3; i++) {
        const uint32_t want = r->wanted < r->minimum[i] ? r->minimum[i] : r->wanted;
        if (!c8_dp_owns_timing(io) || !c8_dp_msg(io, r, 9, (clock[i] << 16) | want, &r->actual[i]))
            return -5;
        for (n = 0; n < 500; n++) {
            if (!c8_dp_msg(io, r, 0x15, 0, &r->status))
                return -6;
            if ((r->status & (fulfilled[i] | 4)) == (fulfilled[i] | 4))
                break;
            io->delay(100);
        }
        if (n == 500)
            return -7;
    }
    return c8_dp_owns_timing(io) && c8_dp_sample(io, r->after) &&
        r->after[1] >= 241500 && r->after[2] >= 241500 ? 0 : -8;
}
#endif
