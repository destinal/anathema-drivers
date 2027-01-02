/* SPDX-License-Identifier: MIT */
/* what atom.c needs of the kernel, for cez_bios_test.c */
#ifndef ATOM_SHIM_H
#define ATOM_SHIM_H
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint16_t __le16;
typedef uint32_t __le32;
struct mutex { int held; };
struct drm_device;
#define __packed __attribute__((packed))
#define mutex_init(m) ((m)->held = 0)
#define mutex_lock(m) ((m)->held++)
#define mutex_unlock(m) ((m)->held--)
#define EXPORT_SYMBOL(x)
#define __counted_by(x)
#define str_yes_no(x) ((x) ? "yes" : "no")
#define GFP_KERNEL 0
#define kzalloc(n, f) calloc(1, n)
#define kcalloc(n, s, f) calloc(n, s)
#define kfree free
#define KERN_DEBUG ""
#define KERN_CONT ""
#define printk printf
#define pr_info(...) (strncmp(shim_first(__VA_ARGS__), "ATOM BIOS:", 10) ? (printf("  WRONG: atom.c: " __VA_ARGS__), exit(1)) : (void)0)	/* the rest are complaints */
#define shim_first(...) shim_first_(__VA_ARGS__, 0)
#define shim_first_(a, ...) a
#define DRM_ERROR(...) pr_info(__VA_ARGS__)
#define pr_err(...) pr_info(__VA_ARGS__)
#define cpu_to_le32(x) (x)
#define le32_to_cpu(x) (x)
#define cpu_to_le16(x) (x)
#define le16_to_cpu(x) (x)
#define lower_32_bits(x) ((uint32_t)(x))
#define upper_32_bits(x) ((uint32_t)((uint64_t)(x) >> 32))
#define do_div(n, d) ({ uint32_t r_ = (uint32_t)((n) % (d)); (n) /= (d); r_; })
#define time_after(a, b) ((long)((b) - (a)) < 0)
#define jiffies_to_msecs(j) (j)
#define jiffies shim_jiffies()
#define drm_can_sleep() 1
#define udelay(n) shim_wait(n)
#define mdelay(n) shim_wait((n) * 1000)
#define msleep(n) shim_wait((n) * 1000)
#define min(a, b) ((a) < (b) ? (a) : (b))
static inline uint32_t get_unaligned_le32(const void *p) { uint32_t v; memcpy(&v, p, 4); return (v); }
static inline size_t shim_strscpy(char *d, const char *s, size_t n) { return ((size_t)snprintf(d, n, "%s", s)); }
#define strscpy shim_strscpy
void shim_wait(unsigned int us);
unsigned long shim_jiffies(void);
#endif
