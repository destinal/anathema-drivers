/* SPDX-License-Identifier: MIT */
/*
 * The tables of cez_bios.c, run by AMD's own interpreter (atom.c, with atom_shim.h in place of the kernel) against the model: pipe 1 is programmed
 * by hand, the clock, the PHY and DIG1's end by the tables, the rest by what dcn10_link_encoder.c and dcn10_stream_encoder.c write.
 */
#include "atom_shim.h"
#include "atom.c"
#include "cez.h"
#include "cez_regs.h"
#undef cpu_to_le32

const void *cez_vfct_hdmi(uint32_t *len);
static struct cez *chip;
static struct atom_context *bios;
static uint64_t now = 5000000000ull;
static unsigned int errs, checks, bad;
static char last[300];
static uint8_t vram[CEZ_VRAM];

int amdgpu_atom_debug;
void shim_wait(unsigned int us) { now += us * 1000ull; }
unsigned long shim_jiffies(void) { return ((unsigned long)(now / 1000000)); }
static int t_dma(void *x, uint64_t pa, void *b, unsigned int n, int w) { return (-1); }
static void t_irq(void *x) { }
static void t_error(void *x, const char *t) { errs++; snprintf(last, sizeof(last), "%s", t); }
static void t_note(void *x, const char *t) { }
static uint64_t t_now(void *x) { return (now); }
static uint32_t rd(uint32_t r) { return (cez_mmio_read(chip, r * 4)); }
static void wr(uint32_t r, uint32_t v) { cez_mmio_write(chip, r * 4, v); }
static uint32_t card_read(struct card_info *i, uint32_t r) { return (rd(r)); }
static void card_write(struct card_info *i, uint32_t r, uint32_t v) { wr(r, v); }

static void
check_(int ok, const char *what, int line)
{
	checks++;
	if (!ok)
		bad++, printf("  WRONG, line %d: %s (%s)\n", line, what, last);
}
#define CHECK(x) check_(!!(x), #x, __LINE__)

static int
says(const char *what)
{
	char t[1600];

	cez_panel_text(chip, t, sizeof(t));
	if (strstr(t, what) == NULL)
		printf("  not \"%s\" but%s\n", what, strstr(t, " pipe1=") ? strstr(t, " pipe1=") : t);
	return (strstr(t, what) != NULL);
}

/* set_pixel_clock_parameter_v1_7 */
static int
clock_(uint32_t hz100, uint8_t pll, uint8_t mode, uint8_t pipe)
{
	struct set_pixel_clock_parameter_v1_7 p = { .pixclk_100hz = hz100, .pll_id = pll, .encoderobjid = 0x1e, .encoder_mode = mode, .crtc_id = pipe };

	return (amdgpu_atom_execute_table(bios, 12, (uint32_t *)&p, sizeof(p)));
}

static int
phy(uint8_t id, uint8_t action, uint8_t mode, uint8_t lanes)
{
	struct dig_transmitter_control_parameters_v1_6 p = { .phyid = id, .action = action, .mode_laneset.digmode = mode, .lanenum = lanes, .symclk_10khz = 14850, .hpdsel = 2, .digfe_sel = 2, .connobj_id = 0x0c };

	return (amdgpu_atom_execute_table(bios, 76, (uint32_t *)&p, sizeof(p)));
}

static int
stream(uint8_t id, uint8_t mode)
{
	struct dig_encoder_stream_setup_parameters_v1_5 p = { .digid = id, .action = 15, .digmode = mode, .lanenum = 4, .pclk_10khz = 14850, .bitpercolor = 2 };

	return (amdgpu_atom_execute_table(bios, 4, (uint32_t *)&p, sizeof(p)));
}

/* what the driver writes itself, in its order around the tables */
static void
whole(uint32_t hz100, uint8_t mode)
{
	CHECK(clock_(hz100, 21, mode, 1) == 0);
	wr(DCN_PHYPLLB_PIXCLK_RESYNC_CNTL, rd(DCN_PHYPLLB_PIXCLK_RESYNC_CNTL) & ~0x230u);
	wr(DCN_DIG1_DIG_BE_CNTL, (rd(DCN_DIG1_DIG_BE_CNTL) & ~0x7ff00u) | (uint32_t)mode << 16 | 2 << 8);
	wr(DCN_DIG1_DIG_CLOCK_PATTERN, 0x1f);
	CHECK(stream(1, mode) == 0);
	wr(DCN_DIG1_HDMI_CONTROL, hz100 > 3400000 ? 6 : 0);
	wr(DCN_DIG1_DIG_FE_CNTL, 1);
	CHECK(phy(1, 1, mode, 4) == 0);
	now += 40000000;
}

int
main(void)
{
	static const struct cez_ops ops = { t_dma, t_irq, t_error, t_irq, t_now, t_note };
	static const struct { uint32_t reg, v; } up[] = {	/* 1920x1080, 2200x1125 with blanks */
		{ DCN_DC_IP_REQUEST_CNTL, 1 }, { DCN_DOMAIN3_PG_CONFIG, 0 }, { DCN_DOMAIN2_PG_CONFIG, 0 }, { DCN_DC_IP_REQUEST_CNTL, 0 }, { DCN_OPP_PIPE1_OPP_PIPE_CONTROL, 1 },
		{ DCN_ODM1_OPTC_DATA_SOURCE_SELECT, 0x100 }, { DCN_ODM1_OPTC_INPUT_CLOCK_CONTROL, 3 }, { DCN_OTG1_OTG_CLOCK_CONTROL, 3 }, { DCN_OTG1_OTG_H_TOTAL, 2199 },
		{ DCN_OTG1_OTG_V_TOTAL, 1124 }, { DCN_OTG1_OTG_H_BLANK_START_END, 192 << 16 | 2112 }, { DCN_OTG1_OTG_V_BLANK_START_END, 41 << 16 | 1121 }, { DCN_OTG1_OTG_V_SYNC_A, 5 << 16 },
		{ DCN_OTG1_OTG_VSTARTUP_PARAM, 30 }, { DCN_OTG1_OTG_VUPDATE_PARAM, 200 << 16 | 100 }, { DCN_VTG1_CONTROL, 1u << 31 }, { DCN_OTG1_OTG_CONTROL, 1 }, { DCN_HUBP1_HUBP_CLK_CNTL, 1 },
		{ DCN_DPP_TOP1_DPP_CONTROL, 0x10 }, { DCN_MPCC1_MPCC_BOT_SEL, 15 }, { DCN_MPCC1_MPCC_TOP_SEL, 1 }, { DCN_MPCC1_MPCC_OPP_ID, 1 }, { DCN_MPC_OUT1_MUX, 1 },
		{ DCN_HUBP1_DCSURF_SURFACE_CONFIG, 8 }, { DCN_HUBP1_DCSURF_PRI_VIEWPORT_DIMENSION, 1080 << 16 | 1920 }, { DCN_HUBPREQ1_DCSURF_SURFACE_PITCH, 1919 },
		{ DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, 0xf4 }, { DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS, 0x4000000 }, { DCN_HUBP1_DCHUBP_CNTL, 1 << 4 } };
	static const struct { uint32_t hz100; const char *text; } clocks[] = {
		{ 1485000, "hdmiclk=148500000 " }, { 1483516, "hdmiclk=148351600 " }, { 251750, "hdmiclk=25175000 " }, { 270000, "hdmiclk=27000000 " }, { 742500, "hdmiclk=74250000 " },
		{ 1012345, "hdmiclk=101234500 " }, { 2415000, "hdmiclk=241500000 " }, { 3400000, "hdmiclk=340000000 " }, { 5940000, "hdmiclk=594000000 " }, { 6000000, "hdmiclk=600000000 " } };
	static struct card_info card = { .reg_read = card_read, .reg_write = card_write, .mc_read = card_read, .mc_write = card_write, .pll_read = card_read, .pll_write = card_write };
	uint8_t frev, crev, *image, sum = 0;
	uint16_t size, start;
	uint32_t len, i;

	chip = cez_new(&ops, NULL, vram, 0x80000000ull);
	image = (uint8_t *)(uintptr_t)cez_vfct_hdmi(&len) + 0x4c + 28;
	for (i = 0; i < 4096; i++)
		sum = (uint8_t)(sum + image[i]);
	CHECK(sum == 0);
	bios = amdgpu_atom_parse(&card, image);
	CHECK(bios != NULL);
	mutex_init(&bios->mutex);
	CHECK(amdgpu_atom_parse_cmd_header(bios, 12, &frev, &crev) && frev == 1 && crev == 7);
	CHECK(amdgpu_atom_parse_cmd_header(bios, 76, &frev, &crev) && frev == 1 && crev == 6);
	CHECK(amdgpu_atom_parse_cmd_header(bios, 4, &frev, &crev) && frev == 1 && crev == 5);

	/* the connectors */
	CHECK(amdgpu_atom_parse_data_header(bios, 22, &size, &frev, &crev, &start) && frev == 1 && crev == 4);
	{
		struct display_object_info_table_v1_4 *o = (void *)(image + start);
		struct atom_i2c_record *r = (void *)(image + start + o->display_path[1].disp_recordoffset);
		struct atom_hpd_int_record *h = (void *)(r + 1);

		CHECK(o->number_of_path == 2 && o->display_path[1].display_objid == 0x310c && o->display_path[1].encoderobjid == 0x221e && (o->supporteddevices & o->display_path[1].device_tag));
		CHECK(r->record_header.record_type == ATOM_I2C_RECORD_TYPE && r->i2c_id == 0x91 && h->record_header.record_type == ATOM_HPD_INT_RECORD_TYPE && h->pin_id == 2 && ((uint8_t *)(h + 1))[0] == ATOM_RECORD_END_TYPE);
		CHECK((uint8_t *)(h + 1) + 2 == image + start + size);
	}
	CHECK(amdgpu_atom_parse_data_header(bios, 12, &size, &frev, &crev, &start) && frev == 2 && crev == 1 && size == 36);

	CHECK(cez_panel_set(chip, "two=1,screens=0,hpd1=1,edid=1 pipe=1 screens=0x4000000:0x800000:3") == 0);
	for (i = 0; i < sizeof(up) / sizeof(up[0]); i++)
		wr(up[i].reg, up[i].v);
	CHECK(errs == 0 && says("hdmi=dark:phy-reset "));
	for (i = 0; i < sizeof(clocks) / sizeof(clocks[0]); i++) {
		whole(clocks[i].hz100, 3);
		CHECK(errs == 0 && says(clocks[i].text) && says(clocks[i].hz100 > 3400000 ? "hdmi=dark:monitor-rate" : "hdmi=lit"));
	}
	/* on and off again */
	whole(1485000, 3);
	CHECK(says("pipe1=lit") && says("hdmi=lit hdmimode=hdmi "));
	CHECK(phy(1, 0, 3, 4) == 0 && says("pipe1=lit") && says("hdmi=dark:dig-off "));
	CHECK(clock_(0, 21, 3, 1) == 0 && says("pipe1=dark:pixel-clock ") && says("hdmi=dark:pll-off "));
	whole(1485000, 2);
	CHECK(says("hdmi=lit hdmimode=dvi ") && errs == 0);
	/* the PLL that never locks ends the table, not the driver; so does the lane that never answers */
	CHECK(cez_panel_set(chip, "plllock=-1") == 0);
	whole(1485000, 3);
	CHECK(says("hdmi=dark:pll-unlocked ") && errs == 0 && cez_panel_set(chip, "plllock=0,lanedeaf=2") == 0);
	whole(1485000, 3);
	CHECK(says("hdmi=dark:phy-lanes ") && errs == 0 && cez_panel_set(chip, "lanedeaf=0") == 0);
	whole(1485000, 3);
	CHECK(says("hdmi=lit") && errs == 0);

	/* the panel's own calls change nothing */
	CHECK(clock_(1485000, 20, 0, 0) == 0 && phy(0, 1, 0, 4) == 0 && stream(0, 0) == 0 && phy(1, 7, 3, 4) == 0 && phy(1, 13, 3, 4) == 0 && errs == 0 && says("hdmi=lit"));
	/* parameters that are not HDMI's on pipe 1 */
#define NO(text, x) do { errs = 0, last[0] = 0; x; CHECK(errs == 1 && strstr(last, text)); } while (0)
	NO("setpixelclock: parameter byte 4 is 0x14", clock_(1485000, 20, 3, 1));
	NO("setpixelclock: parameter byte 8 is 0", clock_(1485000, 21, 3, 0));
	NO("setpixelclock: parameter byte 8 is 0x2", clock_(1485000, 22, 3, 2));
	NO("setpixelclock: parameter byte 6 is 0", clock_(1485000, 21, 0, 1));
	NO("setpixelclock: parameter byte 0", clock_(6000001, 21, 3, 1));
	NO("dig1transmittercontrol: parameter byte 0 is 0x2", phy(2, 1, 3, 4));
	NO("dig1transmittercontrol: parameter byte 2 is 0", phy(1, 1, 0, 4));
	NO("dig1transmittercontrol: parameter byte 3 is 0x2", phy(1, 1, 3, 2));
	NO("digxencodercontrol: parameter byte 0 is 0x2", stream(2, 3));
	NO("digxencodercontrol: parameter byte 2 is 0x5", stream(1, 5));
	printf("BIOS tables: %u checks, %u wrong\n", checks, bad);
	return (bad != 0);
}
