/*
 * mailbox.h: the card's PCI mailbox (NVIDIA calls it PBI: vendor capability, usually at config 0xb4), which RM asks for the card's UUID.
 *
 * NVIDIA's Linux driver asks once, in its probe and so before the GSP runs (kernel-open/nvidia/nv-pci.c, rm_get_gpu_uuid_raw), and keeps the
 * answer, a failure included, as long as it is bound to the card. Without that call RM asks by itself from rm_init_adapter, with the GSP
 * running. An RTX 3070 then answers after 2 ms but leaves the command's interrupt bit set, and RM polls to its limit: 1300 times, 1.5 to
 * 1.9 s, at every start and so at every wake. It takes the UUID from the GSP after that, as it does here at once.
 *
 * Here: the same call at the same place, and a failed answer is kept for the card's later starts. A UUID is never kept for use: each start
 * gets it anew. No limit of RM's is changed. SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_MAILBOX_H
#define NVCLEAN_MAILBOX_H
#include "nvos.h"

void nvc_mailbox_ask(nv_state_t *nv, const nvc_gpu_desc *desc);     /* before rm_set_rm_firmware_requested, as in NVIDIA's probe */
void nvc_mailbox_told(nv_state_t *nv, const nvc_gpu_desc *desc);    /* after rm_init_adapter: the UUID, and where RM has it from */
NvU8 nvc_mailbox_byte(NvU8 v);                                      /* os.c: every byte and dword read of config space */
NvU32 nvc_mailbox_dword(NvU32 off, NvU32 v);
#endif
