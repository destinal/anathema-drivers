/* SPDX-License-Identifier: MIT */
/* Single WideLab provider. Kernel context remains attached until this guest shuts down. */
#ifndef ANATHEMA_C8_H
#define ANATHEMA_C8_H
enum { C8_COPIES_PER_RING = 256 };
struct xkpi_c8_device {
	void *xb;
	unsigned major[2], minor[2], revision[2], bases[2], reg0[2];
	unsigned files, version, feature, bytes, image_bytes;
	unsigned callbacks, copy_dw, scheds, rings;
	unsigned fb_base, fb_top, fb_offset, vram_mb;
	unsigned wb_slots, backing, ring_bytes[2], db[2], hw_mask, ring_hub[2];
	unsigned long long gtt_base, wb_addr, ring_addr[2];
	unsigned sos_bytes, ta_bytes, psp_parts, smu_version, payloads, staged, ptes, emitted;
	unsigned idle, runtime_seen, reads, db_error, scpm, training, psp_sw, vram_ranges, vram_bos, gtt_bos;
	unsigned long long table_addr;
	const volatile unsigned *runtime;
	unsigned local_opt, lsdma, ls_base[2], seed, bad, primed, attempts, before, after, command, copied;
	unsigned long long ls_src, ls_dst;
	unsigned table_opt, table_bos, table_sealed, page_checks, table_attempts, table_primed;
	unsigned table_bytes, table_bad, table_matches, table_guards, verified_zeros;
	unsigned table_before, table_after, table_cmd;
	unsigned root_opt, root_blocks, initial[15], sampled, hdp_active, hdp_flush_issued;
	unsigned root_attempts, root_match, root_restored, hub_rollback, root_lo, root_hi;
	unsigned nb[3], mm[2], hdp[2];
	unsigned tlb_opt, tlb_sem, tlb_req, tlb_acked, tlb_release, tlb_priv, tlb_bad, tlb_restore;
	unsigned tlb_before, tlb_after, tlb_reads, tlb_raw, tlb_edge;
	unsigned vm_opt, vm_dummy, vm_prepared, vm_changed, vm_samples, vm_disabled, vm_restored;
	unsigned vm_ctx, vm_l1, vm_l2, vm_mismatch, vm_got, vm_expected, vm_fault;
	unsigned fw_local, fw_objects, fw_checks;
	unsigned long long fw_addr[5];
	unsigned km_opt, mp_bases, mp[3], mp_before, mp_addr, mp_ver, mp_tick, mp_ready, mp_parts, km_clear;
	unsigned signed_opt, mp_pending, mp_steps, mp_done, mp_status, mp_page;
	unsigned sos_a, sos_b, sos_version, km_status, km_created, km_match, km_stop, km_stopped;
	unsigned warm, live, toc_opt, toc_issued, toc_wp, toc_fence, toc_seq, toc_status, toc_size, toc_frame,
	    toc_pinned;
	unsigned long long toc_addr;
	unsigned post_pm, pm_opt, pm_initial, pm_before, pm_after, pm_load, pm_wp, pm_fence, pm_status,
	    pm_frame;
	unsigned pm_asked, pm_if, pm_ver, pm_msg, pm_arg, pm_resp, pm_ok;
	unsigned region_opt, region_enter, region_open, region_exit, region_pending, region_count,
	    region_done;
	unsigned region_status[4], region_fence, region_wp, region_frames, region_mask, region_meta;
	unsigned long long ip_return[2];
	unsigned gc_opt, gc[3], gc_found, gc_bytes, gc_items, gc_sent, gc_done, gc_fence, gc_wp, gc_type,
	    gc_status;
	unsigned gc_before, gc_after, gc_cp, gc_boot, gc_wait, gc_pending, gc_tag;
	unsigned sd_status[2], sd_f32[2], sd_ctrl[2], sd_rptr[2], sd_wptr[2];
	unsigned long long gc_addr;
	unsigned board_opt, board_set, board_msg, board_arg, board_resp, board_fresh, board_match,
	    board_guard;
	unsigned board_summary[12];
	unsigned long long board_addr;
	unsigned power_opt, board_diff, board_first, board_last, board_stale, board_repeat, btc, features,
	    pm_last, pm_reply;
	unsigned long long enabled;
	unsigned ring_opt, queues_live, ring_started, ring_pass, ring_copy, ring_halted, ring_fault;
	unsigned ring_bad[2], ring_ctl[2], ring_rp[2], ring_wp[2], ring_stat[2], ring_f32[2];
	unsigned ring_done[2], ring_sequence[2];
	unsigned surface_opt, surface_fill, surface_blit, surface_bad[2], ib_seq[2], ib_dw[2];
	int sw_error;
	const char *stage;
};
int xkpi_c8_start(void *);
#endif
