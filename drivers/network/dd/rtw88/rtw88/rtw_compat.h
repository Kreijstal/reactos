/*
 * PROJECT:     ReactOS Realtek RTL8821CU Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux kernel primitives for the vendored rtw88 sources
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The files in this directory are Linux rtw88 (drivers/net/wireless/
 * realtek/rtw88, GPL-2.0 OR BSD-3-Clause) with their #include lines swapped
 * for this header and the mac80211-facing functions taken out.  Everything
 * they still need from the kernel -- fixed-width types, bitfield helpers,
 * locks, completions, delays, polling loops, sk_buffs, the few 802.11 header
 * helpers -- is provided here, so the hardware code itself reads the way it
 * does upstream and a future upstream fix can be carried over as a diff.
 *
 * Two backends: the kernel one (ntddk) for the driver, and a libc one for
 * the host test under tool/host, selected by RTW88_HOST_TEST.  The host
 * backend runs single-threaded against a simulated chip, so its locks are
 * no-ops and its clock only moves when the code under test sleeps.
 */

#ifndef _RTW_COMPAT_H_
#define _RTW_COMPAT_H_

#ifdef RTW88_HOST_TEST
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#else
#include <ntddk.h>
#endif

/* ---------------------------------------------------------------------
 * Byte order
 * --------------------------------------------------------------------- */

/* Little-endian only (x86/x64/ARM64).  Linux defines __LITTLE_ENDIAN on
 * such a kernel, and the hardware layer picks the bit order of its
 * bitfield structs with it (main.h: the PHY table conditions, the efuse
 * TX power differences; rtlwifi's PHY status).  The Windows headers do
 * not define it, and without it those structs get their big-endian
 * layout.  (glibc defines it too, which is why the host test never
 * noticed.) */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "rtw_compat.h supports little-endian targets only"
#endif
#ifndef __LITTLE_ENDIAN
#define __LITTLE_ENDIAN 1234
#endif

/* ---------------------------------------------------------------------
 * Types
 * --------------------------------------------------------------------- */

#ifdef RTW88_HOST_TEST
typedef uint8_t     u8;
typedef uint16_t    u16;
typedef uint32_t    u32;
typedef uint64_t    u64;
typedef int8_t      s8;
typedef int16_t     s16;
typedef int32_t     s32;
typedef int64_t     s64;
#else
typedef UINT8       u8;
typedef UINT16      u16;
typedef UINT32      u32;
typedef UINT64      u64;
typedef INT8        s8;
typedef INT16       s16;
typedef INT32       s32;
typedef INT64       s64;
#endif
typedef u16         __le16;
typedef u32         __le32;
typedef u64         __le64;
typedef u16         __be16;
typedef u32         __be32;
typedef unsigned int gfp_t;
typedef u64         dma_addr_t;

#ifndef __cplusplus
#ifndef bool
#define bool        _Bool
#define true        1
#define false       0
#endif
#endif

#define __packed        __attribute__((packed))
#define __aligned(x)    __attribute__((aligned(x)))
#define __nonstring
#define __printf(a, b)  __attribute__((format(printf, a, b)))
#ifndef __always_inline
#define __always_inline inline __attribute__((always_inline))
#endif
#define __must_check
#define __iomem
#define __rcu
#define __maybe_unused  __attribute__((unused))
#define fallthrough     __attribute__((fallthrough))
#define likely(x)       __builtin_expect(!!(x), 1)
#define unlikely(x)     __builtin_expect(!!(x), 0)
#define READ_ONCE(x)    (*(volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))

#define EXPORT_SYMBOL(x)
#define MODULE_FIRMWARE(x)
#define MODULE_AUTHOR(x)
#define MODULE_DESCRIPTION(x)
#define MODULE_LICENSE(x)

/* ---------------------------------------------------------------------
 * Errors
 * --------------------------------------------------------------------- */

#ifndef EPERM
#define EPERM       1
#endif
#ifndef ENOENT
#define ENOENT      2
#endif
#ifndef EINTR
#define EINTR       4
#endif
#ifndef EIO
#define EIO         5
#endif
#ifndef E2BIG
#define E2BIG       7
#endif
#ifndef EAGAIN
#define EAGAIN      11
#endif
#ifndef ENOMEM
#define ENOMEM      12
#endif
#ifndef EFAULT
#define EFAULT      14
#endif
#ifndef EBUSY
#define EBUSY       16
#endif
#ifndef EEXIST
#define EEXIST      17
#endif
#ifndef ENODEV
#define ENODEV      19
#endif
#ifndef EINVAL
#define EINVAL      22
#endif
#ifndef ENOSPC
#define ENOSPC      28
#endif
#ifndef ERANGE
#define ERANGE      34
#endif
#ifndef ENOTSUPP
#define ENOTSUPP    524
#endif
#ifndef EOPNOTSUPP
#define EOPNOTSUPP  95
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT   110
#endif
#ifndef EALREADY
#define EALREADY    114
#endif

/* ---------------------------------------------------------------------
 * Bits, masks, sizes
 * --------------------------------------------------------------------- */

#define BIT(n)              (1UL << (n))
#define BIT_ULL(n)          (1ULL << (n))
#define GENMASK(h, l)       ((u32)(((~0U) << (l)) & (~0U >> (31 - (h)))))
#define GENMASK_ULL(h, l)   (((~0ULL) << (l)) & (~0ULL >> (63 - (h))))
#define ARRAY_SIZE(a)       (sizeof(a) / sizeof((a)[0]))
#define BITS_PER_LONG       (8 * (int)sizeof(long))
#define BITS_PER_BYTE       8
#define BITS_TO_LONGS(n)    (((n) + BITS_PER_LONG - 1) / BITS_PER_LONG)
#define DECLARE_BITMAP(name, bits) unsigned long name[BITS_TO_LONGS(bits)]
#define BUILD_BUG_ON(c)     ((void)sizeof(char[1 - 2 * !!(c)]))
#define static_assert(c, ...) _Static_assert(c, #c)
#define sizeof_field(t, m)  sizeof(((t *)0)->m)
#define struct_size(p, m, n) (sizeof(*(p)) + sizeof((p)->m[0]) * (n))
#define DIV_ROUND_UP(n, d)  (((n) + (d) - 1) / (d))
#define ALIGN(x, a)         (((x) + ((a) - 1)) & ~((__typeof__(x))(a) - 1))
#define round_up(x, y)      ((((x) - 1) | ((__typeof__(x))((y) - 1))) + 1)
#define IS_ALIGNED(x, a)    (((x) & ((__typeof__(x))(a) - 1)) == 0)

#ifndef min
#define min(a, b)           ((a) < (b) ? (a) : (b))
#endif
#ifndef max
#define max(a, b)           ((a) > (b) ? (a) : (b))
#endif
#define min_t(t, a, b)      (((t)(a) < (t)(b)) ? (t)(a) : (t)(b))
#define max_t(t, a, b)      (((t)(a) > (t)(b)) ? (t)(a) : (t)(b))
#define min3(a, b, c)       min(min(a, b), c)
#define max3(a, b, c)       max(max(a, b), c)
#define clamp(v, lo, hi)    min(max(v, lo), hi)
#define clamp_t(t, v, lo, hi) min_t(t, max_t(t, v, lo), hi)
#define clamp_val(v, lo, hi) clamp_t(__typeof__(v), v, lo, hi)
#define abs(x)              ({ __typeof__(x) _a = (x); _a < 0 ? -_a : _a; })
#define abs_diff(a, b)      ({ __typeof__(a) _x = (a); __typeof__(b) _y = (b); \
                               _x > _y ? _x - _y : _y - _x; })
#define swap(a, b) \
    do { __typeof__(a) _t = (a); (a) = (b); (b) = _t; } while (0)
#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))
#ifndef offsetof
#define offsetof(t, m)      __builtin_offsetof(t, m)
#endif
#define upper_32_bits(v)    ((u32)(((u64)(v) >> 32) & 0xffffffffu))
#define lower_32_bits(v)    ((u32)((u64)(v) & 0xffffffffu))

static inline unsigned long __ffs(unsigned long w) { return __builtin_ctzl(w); }
static inline int fls(unsigned int x) { return x ? 32 - __builtin_clz(x) : 0; }
static inline unsigned int hweight8(unsigned int w) { return __builtin_popcount(w & 0xff); }
static inline unsigned int hweight32(unsigned int w) { return __builtin_popcount(w); }
#define ilog2(n)            (fls(n) - 1)
static inline u64 div_u64(u64 a, u32 b) { return a / b; }

/* <linux/bitfield.h>: the mask is always a compile-time constant here. */
#define __bf_shf(x)         __builtin_ctzll(x)
#define FIELD_PREP(m, v)    (((__typeof__(m))(v) << __bf_shf(m)) & (m))
#define FIELD_GET(m, r)     ((__typeof__(m))(((r) & (m)) >> __bf_shf(m)))
#define FIELD_FIT(m, v)     (!((((__typeof__(m))(v)) << __bf_shf(m)) & ~(m)))

#define __RTW_BF_FUNCS(type, base)                                          \
static inline type type##_encode_bits(base v, base field)                   \
{ return (type)((v << __bf_shf(field)) & field); }                          \
static inline base type##_get_bits(type v, base field)                      \
{ return (v & field) >> __bf_shf(field); }                                  \
static inline type type##_replace_bits(type old, base val, base field)      \
{ return (old & ~field) | type##_encode_bits(val, field); }                 \
static inline void type##p_replace_bits(type *p, base val, base field)      \
{ *p = (*p & ~field) | type##_encode_bits(val, field); }
typedef u8  u8_t_;
__RTW_BF_FUNCS(u8, u8)
__RTW_BF_FUNCS(u16, u16)
__RTW_BF_FUNCS(u32, u32)
__RTW_BF_FUNCS(u64, u64)
/* Little-endian only (x86/x64/ARM64): the __le types are host order. */
#define le16_encode_bits(v, f)  u16_encode_bits(v, f)
#define le32_encode_bits(v, f)  u32_encode_bits(v, f)
#define le64_encode_bits(v, f)  u64_encode_bits(v, f)
#define le16_get_bits(v, f)     u16_get_bits(v, f)
#define le32_get_bits(v, f)     u32_get_bits(v, f)
#define le64_get_bits(v, f)     u64_get_bits(v, f)
#define le32p_replace_bits(p, v, f) u32p_replace_bits(p, v, f)
#define le16p_replace_bits(p, v, f) u16p_replace_bits(p, v, f)

#define le16_to_cpu(v)      ((u16)(v))
#define __le16_to_cpu(v)    ((u16)(v))
#define __le32_to_cpu(v)    ((u32)(v))
#define le32_to_cpu(v)      ((u32)(v))
#define le64_to_cpu(v)      ((u64)(v))
#define cpu_to_le16(v)      ((__le16)(v))
#define cpu_to_le32(v)      ((__le32)(v))
#define cpu_to_le64(v)      ((__le64)(v))
#define le32_to_cpus(p)     ((void)(p))
#define cpu_to_be16(v)      ((__be16)__builtin_bswap16(v))
#define be16_to_cpu(v)      ((u16)__builtin_bswap16(v))
#define le16_to_cpup(p)     (*(const u16 *)(p))
#define le32_to_cpup(p)     (*(const u32 *)(p))

static inline u16 get_unaligned_le16(const void *p)
{
    const u8 *b = (const u8 *)p;
    return (u16)(b[0] | (b[1] << 8));
}

static inline u32 get_unaligned_le32(const void *p)
{
    const u8 *b = (const u8 *)p;
    return (u32)b[0] | ((u32)b[1] << 8) | ((u32)b[2] << 16) | ((u32)b[3] << 24);
}

static inline void put_unaligned_le16(u16 v, void *p)
{
    u8 *b = (u8 *)p;
    b[0] = (u8)v;
    b[1] = (u8)(v >> 8);
}

/* ---------------------------------------------------------------------
 * Bitmaps (non-atomic: every user runs on the one chip thread)
 * --------------------------------------------------------------------- */

static inline void set_bit(unsigned int nr, volatile unsigned long *addr)
{ addr[nr / BITS_PER_LONG] |= 1UL << (nr % BITS_PER_LONG); }
static inline void clear_bit(unsigned int nr, volatile unsigned long *addr)
{ addr[nr / BITS_PER_LONG] &= ~(1UL << (nr % BITS_PER_LONG)); }
static inline bool test_bit(unsigned int nr, const volatile unsigned long *addr)
{ return (addr[nr / BITS_PER_LONG] >> (nr % BITS_PER_LONG)) & 1; }
static inline bool test_and_set_bit(unsigned int nr, volatile unsigned long *addr)
{ bool old = test_bit(nr, addr); set_bit(nr, addr); return old; }
static inline bool test_and_clear_bit(unsigned int nr, volatile unsigned long *addr)
{ bool old = test_bit(nr, addr); clear_bit(nr, addr); return old; }
#define __set_bit(nr, a)    set_bit(nr, a)
#define __clear_bit(nr, a)  clear_bit(nr, a)

static inline unsigned long
find_next_bit(const unsigned long *addr, unsigned long size, unsigned long off)
{
    for (; off < size; off++)
        if (test_bit(off, addr))
            return off;
    return size;
}

static inline unsigned long
find_next_zero_bit(const unsigned long *addr, unsigned long size, unsigned long off)
{
    for (; off < size; off++)
        if (!test_bit(off, addr))
            return off;
    return size;
}

#define find_first_bit(a, s)        find_next_bit(a, s, 0)
#define find_first_zero_bit(a, s)   find_next_zero_bit(a, s, 0)
#define for_each_set_bit(bit, addr, size) \
    for ((bit) = find_first_bit(addr, size); (bit) < (size); \
         (bit) = find_next_bit(addr, size, (bit) + 1))
static inline void bitmap_zero(unsigned long *dst, unsigned int nbits)
{ memset(dst, 0, BITS_TO_LONGS(nbits) * sizeof(unsigned long)); }

/* ---------------------------------------------------------------------
 * Diagnostics.  rtw_dbg() is compiled out the way upstream does without
 * CONFIG_RTW88_DEBUG; errors, warnings and the driver's own bring-up
 * trace go to the kernel debugger log.
 * --------------------------------------------------------------------- */

#ifndef RTW_COMPAT_LOG_PREFIX
#define RTW_COMPAT_LOG_PREFIX   "rtw88: "
#endif
int RtwDbgPrint(const char *Format, ...) __attribute__((format(printf, 1, 2)));
struct device;
#define dev_err(d, fmt, ...)    RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "error: " fmt, ##__VA_ARGS__)
#define dev_warn(d, fmt, ...)   RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "warning: " fmt, ##__VA_ARGS__)
#define dev_info(d, fmt, ...)   RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "" fmt, ##__VA_ARGS__)
#define dev_dbg(d, fmt, ...)    ((void)0)
#define dev_dbg_ratelimited(d, fmt, ...) ((void)0)
#define pr_err(fmt, ...)        RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "error: " fmt, ##__VA_ARGS__)

#define WARN(c, fmt, ...) ({ int _w = !!(c); \
    if (_w) RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "WARN %s:%d: " fmt, __FILE__, __LINE__, ##__VA_ARGS__); \
    _w; })
#define WARN_ON(c) ({ int _w = !!(c); \
    if (_w) RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "WARN_ON(%s) %s:%d\n", #c, __FILE__, __LINE__); \
    _w; })
#define WARN_ON_ONCE(c)         WARN_ON(c)
#define WARN_ONCE(c, fmt, ...)  WARN(c, fmt, ##__VA_ARGS__)
#define lockdep_assert_held(l)  ((void)(l))

/* <linux/printk.h>: only reached with RTW_DBG_EFUSE enabled. */
#define KERN_INFO               ""
enum { DUMP_PREFIX_NONE, DUMP_PREFIX_ADDRESS, DUMP_PREFIX_OFFSET };
void print_hex_dump(const char *level, const char *prefix, int prefix_type,
                    int rowsize, int groupsize, const void *buf, size_t len,
                    bool ascii);

/* ---------------------------------------------------------------------
 * Memory
 * --------------------------------------------------------------------- */

#define GFP_KERNEL      0
#define GFP_ATOMIC      1

#ifdef RTW88_HOST_TEST
static inline void *kmalloc(size_t n, gfp_t f) { (void)f; return malloc(n ? n : 1); }
static inline void *kzalloc(size_t n, gfp_t f) { (void)f; return calloc(1, n ? n : 1); }
static inline void kfree(const void *p) { free((void *)p); }
#else
#define RTW_COMPAT_TAG  'w8tR'
static inline void *kmalloc(SIZE_T n, gfp_t f)
{
    UNREFERENCED_PARAMETER(f);
    return ExAllocatePoolWithTag(NonPagedPool, n ? n : 1, RTW_COMPAT_TAG);
}
static inline void *kzalloc(SIZE_T n, gfp_t f)
{
    void *p = kmalloc(n, f);
    if (p)
        RtlZeroMemory(p, n);
    return p;
}
static inline void kfree(const void *p)
{
    if (p)
        ExFreePoolWithTag((void *)p, RTW_COMPAT_TAG);
}
#endif
#define kcalloc(n, s, f)    kzalloc((n) * (s), f)
#define vmalloc(n)          kmalloc(n, GFP_KERNEL)
#define vzalloc(n)          kzalloc(n, GFP_KERNEL)
#define vfree(p)            kfree(p)
static inline void *kmemdup(const void *src, size_t n, gfp_t f)
{
    void *p = kmalloc(n, f);
    if (p)
        memcpy(p, src, n);
    return p;
}

/* ---------------------------------------------------------------------
 * Time, delays and polling
 * --------------------------------------------------------------------- */

#define HZ                  1000
#define jiffies             rtw_compat_jiffies()   /* milliseconds */
#define msecs_to_jiffies(m) ((unsigned long)(m))
#define jiffies_to_msecs(j) ((unsigned int)(j))
#define time_after(a, b)    ((long)((b) - (a)) < 0)
#define time_before(a, b)   time_after(b, a)
#define time_is_before_jiffies(a) time_after(rtw_compat_jiffies(), a)
#define round_jiffies_relative(j) (j)

u64 rtw_compat_now_us(void);
unsigned long rtw_compat_jiffies(void);
void rtw_compat_udelay(u32 us);
void rtw_compat_msleep(u32 ms);

#define udelay(us)              rtw_compat_udelay(us)
#define ndelay(ns)              rtw_compat_udelay(1)
#define mdelay(ms)              rtw_compat_udelay((ms) * 1000)
#define msleep(ms)              rtw_compat_msleep(ms)
/* Short sleeps spin: a ReactOS timer tick is 10-15 ms, and the efuse read
 * alone polls 512 times with a 1 ms sleep. */
#define fsleep(us)              ((us) > 2000 ? rtw_compat_msleep((us) / 1000) \
                                             : rtw_compat_udelay(us))
#define usleep_range(lo, hi)    fsleep(lo)

/*
 * <linux/iopoll.h>.  The timeout is wall-clock, as upstream: on USB a single
 * register read is a control transfer that takes a good fraction of the poll
 * interval by itself, so counting only the sleeps would stretch every
 * timeout several-fold.
 */
#define read_poll_timeout(op, val, cond, sleep_us, timeout_us,             \
                          sleep_before_read, args...)                       \
({                                                                          \
    u64 __deadline = rtw_compat_now_us() + (timeout_us);                    \
    if (sleep_before_read && (sleep_us))                                    \
        fsleep(sleep_us);                                                   \
    for (;;) {                                                              \
        (val) = op(args);                                                   \
        if (cond)                                                           \
            break;                                                          \
        if ((timeout_us) && rtw_compat_now_us() > __deadline) {             \
            (val) = op(args);                                               \
            break;                                                          \
        }                                                                   \
        if (sleep_us)                                                       \
            fsleep(sleep_us);                                               \
    }                                                                       \
    (cond) ? 0 : -ETIMEDOUT;                                                \
})
#define read_poll_timeout_atomic(op, val, cond, delay_us, timeout_us,      \
                                 delay_before_read, args...)                \
    read_poll_timeout(op, val, cond, delay_us, timeout_us,                  \
                      delay_before_read, args)

/* ---------------------------------------------------------------------
 * Locks and completions.  Everything that touches the chip runs on the
 * driver's one chip thread, but the transmit path builds descriptors from
 * NDIS' send handler, so the spinlocks are real in the kernel backend.
 * --------------------------------------------------------------------- */

#ifdef RTW88_HOST_TEST
typedef struct { int unused; } spinlock_t;
struct mutex { int held; };
struct completion { int done; };
#define spin_lock_init(l)                   ((void)(l))
#define spin_lock_irqsave(l, f)             ((void)(l), (f) = 0)
#define spin_unlock_irqrestore(l, f)        ((void)(l), (void)(f))
#define spin_lock_bh(l)                     ((void)(l))
#define spin_unlock_bh(l)                   ((void)(l))
#define spin_lock(l)                        ((void)(l))
#define spin_unlock(l)                      ((void)(l))
#define mutex_init(m)                       ((m)->held = 0)
#define mutex_destroy(m)                    ((void)(m))
#define mutex_lock(m)                       ((m)->held++)
#define mutex_unlock(m)                     ((m)->held--)
#define init_completion(c)                  ((c)->done = 0)
#define reinit_completion(c)                ((c)->done = 0)
#define complete(c)                         ((c)->done = 1)
#define complete_all(c)                     ((c)->done = 1)
#define wait_for_completion(c)              ((void)(c))
#define completion_done(c)                  ((c)->done)
#define wait_for_completion_timeout(c, t)   ((unsigned long)(c)->done)
#else
/* BhIrql: what spin_lock_bh()/spin_lock() raised from, kept in the lock
 * (only its holder touches it) so the unlock restores it -- they may be
 * taken at DISPATCH_LEVEL as well as at PASSIVE_LEVEL. */
typedef struct { KSPIN_LOCK Lock; KIRQL BhIrql; } spinlock_t;
struct mutex { FAST_MUTEX Mutex; };
struct completion { KEVENT Event; };
#define spin_lock_init(l)               KeInitializeSpinLock(&(l)->Lock)
#define spin_lock_irqsave(l, f)         do { KIRQL _i; KeAcquireSpinLock(&(l)->Lock, &_i); (f) = _i; } while (0)
#define spin_unlock_irqrestore(l, f)    KeReleaseSpinLock(&(l)->Lock, (KIRQL)(f))
#define spin_lock_bh(l)                 do { KIRQL _i; KeAcquireSpinLock(&(l)->Lock, &_i); (l)->BhIrql = _i; } while (0)
#define spin_unlock_bh(l)               KeReleaseSpinLock(&(l)->Lock, (l)->BhIrql)
#define spin_lock(l)                    spin_lock_bh(l)
#define spin_unlock(l)                  spin_unlock_bh(l)
#define mutex_init(m)                   ExInitializeFastMutex(&(m)->Mutex)
#define mutex_destroy(m)                ((void)(m))
#define mutex_lock(m)                   ExAcquireFastMutex(&(m)->Mutex)
#define mutex_unlock(m)                 ExReleaseFastMutex(&(m)->Mutex)
#define init_completion(c)              KeInitializeEvent(&(c)->Event, NotificationEvent, FALSE)
#define reinit_completion(c)            KeClearEvent(&(c)->Event)
#define complete(c)                     KeSetEvent(&(c)->Event, IO_NO_INCREMENT, FALSE)
#define complete_all(c)                 complete(c)
#define completion_done(c)              (KeReadStateEvent(&(c)->Event) != 0)
#define wait_for_completion(c)          KeWaitForSingleObject(&(c)->Event, Executive, KernelMode, FALSE, NULL)
unsigned long rtw_compat_wait_completion_timeout(struct completion *c, unsigned long ms);
#define wait_for_completion_timeout(c, t) rtw_compat_wait_completion_timeout(c, t)
#endif

/* Work items and timers are not used: the chip thread polls instead. */
struct work_struct { int unused; };
struct delayed_work { struct work_struct work; };
struct timer_list { int unused; };
struct workqueue_struct;
#define INIT_WORK(w, f)             ((void)(w))
#define INIT_DELAYED_WORK(w, f)     ((void)(w))
#define cancel_work_sync(w)         ((void)(w))
#define cancel_delayed_work_sync(w) ((void)(w))
#define cancel_delayed_work(w)      ((void)(w))

/* ---------------------------------------------------------------------
 * Lists
 * --------------------------------------------------------------------- */

struct list_head { struct list_head *next, *prev; };
#define INIT_LIST_HEAD(l)   do { (l)->next = (l); (l)->prev = (l); } while (0)
static inline void list_add_tail(struct list_head *n, struct list_head *h)
{ n->prev = h->prev; n->next = h; h->prev->next = n; h->prev = n; }
static inline void list_del(struct list_head *e)
{ e->prev->next = e->next; e->next->prev = e->prev; e->next = e->prev = e; }
static inline int list_empty(const struct list_head *h) { return h->next == h; }
#define list_entry(p, t, m) container_of(p, t, m)
#define list_first_entry_or_null(h, t, m) \
    (list_empty(h) ? NULL : list_entry((h)->next, t, m))
#define list_for_each_entry(pos, head, member)                              \
    for (pos = list_entry((head)->next, __typeof__(*pos), member);          \
         &pos->member != (head);                                            \
         pos = list_entry(pos->member.next, __typeof__(*pos), member))
#define list_for_each_entry_safe(pos, n, head, member)                      \
    for (pos = list_entry((head)->next, __typeof__(*pos), member),          \
         n = list_entry(pos->member.next, __typeof__(*pos), member);        \
         &pos->member != (head);                                            \
         pos = n, n = list_entry(n->member.next, __typeof__(*n), member))

/* ---------------------------------------------------------------------
 * <linux/average.h>
 * --------------------------------------------------------------------- */

#define DECLARE_EWMA(name, _precision, _weight_rcp)                         \
    struct ewma_##name { unsigned long internal; };                         \
    static inline void ewma_##name##_init(struct ewma_##name *e)            \
    { e->internal = 0; }                                                    \
    static inline unsigned long ewma_##name##_read(struct ewma_##name *e)   \
    { return e->internal >> (_precision); }                                 \
    static inline void ewma_##name##_add(struct ewma_##name *e,             \
                                         unsigned long val)                 \
    {                                                                       \
        unsigned long internal = READ_ONCE(e->internal);                    \
        unsigned long weight_rcp = ilog2(_weight_rcp);                      \
        unsigned long precision = _precision;                               \
        WRITE_ONCE(e->internal, internal ?                                  \
            (((internal << weight_rcp) - internal) +                        \
             (val << precision)) >> weight_rcp :                            \
            (val << precision));                                            \
    }

/* ---------------------------------------------------------------------
 * sk_buff: just enough for the H2C/reserved-page builders and C2H parsing.
 * --------------------------------------------------------------------- */

struct sk_buff {
    struct sk_buff *next;
    struct sk_buff *prev;
    unsigned char *head;
    unsigned char *data;
    unsigned int len;
    unsigned int truesize;      /* bytes allocated at head */
    u32 priority;
    u16 queue_mapping;
    char cb[48] __aligned(8);
};

struct sk_buff_head {
    struct sk_buff *next;
    struct sk_buff *prev;
    u32 qlen;
    spinlock_t lock;
};

struct sk_buff *alloc_skb(unsigned int size, gfp_t gfp);
void kfree_skb(struct sk_buff *skb);
struct sk_buff *skb_copy(const struct sk_buff *skb, gfp_t gfp);
#define dev_alloc_skb(n)        alloc_skb(n, GFP_ATOMIC)
#define dev_kfree_skb(s)        kfree_skb(s)
#define dev_kfree_skb_any(s)    kfree_skb(s)
#define dev_kfree_skb_irq(s)    kfree_skb(s)

static inline unsigned char *skb_tail_pointer(const struct sk_buff *skb)
{ return skb->data + skb->len; }
static inline unsigned int skb_headroom(const struct sk_buff *skb)
{ return (unsigned int)(skb->data - skb->head); }
static inline unsigned int skb_tailroom(const struct sk_buff *skb)
{ return skb->truesize - skb_headroom(skb) - skb->len; }
static inline void skb_reserve(struct sk_buff *skb, int len)
{ skb->data += len; }
void *skb_put(struct sk_buff *skb, unsigned int len);
void *skb_push(struct sk_buff *skb, unsigned int len);
void *skb_pull(struct sk_buff *skb, unsigned int len);
static inline void *skb_put_zero(struct sk_buff *skb, unsigned int len)
{ void *p = skb_put(skb, len); memset(p, 0, len); return p; }
static inline void *skb_put_data(struct sk_buff *skb, const void *d, unsigned int len)
{ void *p = skb_put(skb, len); memcpy(p, d, len); return p; }
static inline void skb_trim(struct sk_buff *skb, unsigned int len)
{ if (skb->len > len) skb->len = len; }
static inline u16 skb_get_queue_mapping(const struct sk_buff *skb)
{ return skb->queue_mapping; }

void skb_queue_head_init(struct sk_buff_head *list);
void skb_queue_tail(struct sk_buff_head *list, struct sk_buff *skb);
struct sk_buff *skb_dequeue(struct sk_buff_head *list);
void skb_unlink(struct sk_buff *skb, struct sk_buff_head *list);
void skb_queue_purge(struct sk_buff_head *list);
static inline u32 skb_queue_len(const struct sk_buff_head *list) { return list->qlen; }
static inline int skb_queue_empty(const struct sk_buff_head *list)
{ return list->next == (const struct sk_buff *)list; }
#define skb_queue_walk_safe(queue, skb, tmp)                                \
    for (skb = (queue)->next, tmp = skb->next;                              \
         skb != (struct sk_buff *)(queue);                                  \
         skb = tmp, tmp = skb->next)
#define __skb_queue_head_init(l)    skb_queue_head_init(l)
#define __skb_queue_tail(l, s)      skb_queue_tail(l, s)
#define __skb_dequeue(l)            skb_dequeue(l)
#define __skb_unlink(s, l)          skb_unlink(s, l)

/* ---------------------------------------------------------------------
 * Firmware images: the driver reads the file and hands the bytes over.
 * --------------------------------------------------------------------- */

struct firmware {
    size_t size;
    const u8 *data;
};

/* ---------------------------------------------------------------------
 * Ethernet addresses
 * --------------------------------------------------------------------- */

#define ETH_ALEN    6
static inline void ether_addr_copy(u8 *d, const u8 *s) { memcpy(d, s, ETH_ALEN); }
static inline bool ether_addr_equal(const u8 *a, const u8 *b) { return !memcmp(a, b, ETH_ALEN); }
static inline void eth_zero_addr(u8 *a) { memset(a, 0, ETH_ALEN); }
static inline void eth_broadcast_addr(u8 *a) { memset(a, 0xff, ETH_ALEN); }
static inline bool is_zero_ether_addr(const u8 *a)
{ return !(a[0] | a[1] | a[2] | a[3] | a[4] | a[5]); }
static inline bool is_multicast_ether_addr(const u8 *a) { return a[0] & 1; }
static inline bool is_broadcast_ether_addr(const u8 *a)
{ return (a[0] & a[1] & a[2] & a[3] & a[4] & a[5]) == 0xff; }
static inline bool is_valid_ether_addr(const u8 *a)
{ return !is_multicast_ether_addr(a) && !is_zero_ether_addr(a); }

/* ---------------------------------------------------------------------
 * Limits, atomics, wait queues
 * --------------------------------------------------------------------- */

#define U8_MAX                      0xff
#define S8_MAX                      127
#define S8_MIN                      (-128)
#define U16_MAX                     0xffff
#define U32_MAX                     0xffffffffU
static inline unsigned int bcd2bin(u8 v) { return (v & 0x0f) + (v >> 4) * 10; }

typedef struct { volatile long counter; } atomic_t;
#define atomic_set(a, v)        ((a)->counter = (v))
#define atomic_read(a)          ((a)->counter)
#define atomic_inc_return(a)    (++(a)->counter)
typedef struct { int unused; } wait_queue_head_t;
/* Only coex.c waits, for a Bluetooth info reply; there is no Bluetooth on
 * the parts this driver binds, so the wait times out at once. */
#define init_waitqueue_head(w)          ((void)(w))
#define wake_up(w)                      ((void)(w))
#define wait_event_timeout(w, c, t)     ((c) ? 1 : 0)

/* ---------------------------------------------------------------------
 * The slice of mac80211/cfg80211 the retained hardware code names.  None
 * of it is a real mac80211: the miniport's MLME (mlme.c) is the stack.
 * --------------------------------------------------------------------- */

/* A driver whose vendored code needs more of mac80211 than this slice
 * (rtlwifi: drivers/network/dd/rtl8723be) defines RTW_COMPAT_NO_MAC80211
 * and brings its own. */
#ifndef RTW_COMPAT_NO_MAC80211

enum nl80211_band {
    NL80211_BAND_2GHZ,
    NL80211_BAND_5GHZ,
    NL80211_BAND_60GHZ,
    NL80211_BAND_6GHZ,
    NUM_NL80211_BANDS,
};

enum nl80211_chan_width {
    NL80211_CHAN_WIDTH_20_NOHT,
    NL80211_CHAN_WIDTH_20,
    NL80211_CHAN_WIDTH_40,
    NL80211_CHAN_WIDTH_80,
    NL80211_CHAN_WIDTH_80P80,
    NL80211_CHAN_WIDTH_160,
};

enum nl80211_dfs_regions {
    NL80211_DFS_UNSET,
    NL80211_DFS_FCC,
    NL80211_DFS_ETSI,
    NL80211_DFS_JP,
};

#define IEEE80211_NUM_ACS       4
#define IEEE80211_NUM_TIDS      16
#define IEEE80211_AC_VO         0
#define IEEE80211_AC_VI         1
#define IEEE80211_AC_BE         2
#define IEEE80211_AC_BK         3
#define IEEE80211_MAX_MPDU_LEN_VHT_11454 11454
#define IEEE80211_MAX_DATA_LEN      2304
#define IEEE80211_MAX_SSID_LEN      32
#define IEEE80211_HT_MPDU_DENSITY_2 3
#define IEEE80211_VHT_MAX_AMPDU_256K 5
#define FCS_LEN                     4

enum ieee80211_ac_numbers {
    IEEE80211_AC_VO_ = 0,
};

enum led_brightness {
    LED_OFF = 0,
    LED_ON = 1,
    LED_HALF = 127,
    LED_FULL = 255,
};

struct ieee80211_channel {
    enum nl80211_band band;
    u32 center_freq;
    u16 hw_value;
    u32 flags;
};

struct ieee80211_tx_queue_params {
    u16 txop;
    u16 cw_min;
    u16 cw_max;
    u8 aifs;
    bool acm;
    bool uapsd;
};

struct ieee80211_hdr {
    __le16 frame_control;
    __le16 duration_id;
    u8 addr1[ETH_ALEN];
    u8 addr2[ETH_ALEN];
    u8 addr3[ETH_ALEN];
    __le16 seq_ctrl;
    u8 addr4[ETH_ALEN];
} __packed;

#define IEEE80211_FCTL_FTYPE        0x000c
#define IEEE80211_FCTL_STYPE        0x00f0
#define IEEE80211_FCTL_TODS         0x0100
#define IEEE80211_FCTL_FROMDS       0x0200
#define IEEE80211_FCTL_PROTECTED    0x4000
#define IEEE80211_FTYPE_MGMT        0x0000
#define IEEE80211_FTYPE_CTL         0x0004
#define IEEE80211_FTYPE_DATA        0x0008
#define IEEE80211_STYPE_BEACON      0x0080
#define IEEE80211_STYPE_PROBE_RESP  0x0050
#define IEEE80211_STYPE_NULLFUNC    0x0040
#define IEEE80211_STYPE_QOS_NULLFUNC 0x00c0
#define IEEE80211_STYPE_QOS_DATA    0x0080

static inline bool ieee80211_is_mgmt(__le16 fc)
{ return (fc & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_MGMT; }
static inline bool ieee80211_is_ctl(__le16 fc)
{ return (fc & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_CTL; }
static inline bool ieee80211_is_data(__le16 fc)
{ return (fc & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_DATA; }
static inline bool ieee80211_is_beacon(__le16 fc)
{ return (fc & (IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) ==
         (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_BEACON); }
static inline bool ieee80211_is_probe_resp(__le16 fc)
{ return (fc & (IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) ==
         (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_RESP); }
static inline bool ieee80211_has_tods(__le16 fc) { return !!(fc & IEEE80211_FCTL_TODS); }
static inline bool ieee80211_has_fromds(__le16 fc) { return !!(fc & IEEE80211_FCTL_FROMDS); }
static inline bool ieee80211_has_protected(__le16 fc) { return !!(fc & IEEE80211_FCTL_PROTECTED); }

static inline int ieee80211_channel_to_frequency(int chan, enum nl80211_band band)
{
    if (band == NL80211_BAND_2GHZ)
    {
        if (chan == 14)
            return 2484;
        if (chan < 14)
            return 2407 + chan * 5;
        return 0;
    }
    if (band == NL80211_BAND_5GHZ)
        return 5000 + chan * 5;
    return 0;
}

/* The receive status rtw_rx_query_rx_desc() fills: kept field-for-field
 * with what the retained code writes, read back by the miniport. */
enum mac80211_rx_encoding {
    RX_ENC_LEGACY = 0,
    RX_ENC_HT,
    RX_ENC_VHT,
    RX_ENC_HE,
};

#define RX_FLAG_MACTIME_START       BIT(2)
#define RX_FLAG_DECRYPTED           BIT(4)
#define RX_FLAG_FAILED_FCS_CRC      BIT(8)
#define RX_FLAG_NO_SIGNAL_VAL       BIT(12)
#define RX_FLAG_NO_PSDU             BIT(13)
#define RX_ENC_FLAG_SHORT_GI        BIT(2)
#define RATE_INFO_BW_20             0
#define RATE_INFO_BW_40             1
#define RATE_INFO_BW_80             2

struct ieee80211_rx_status {
    u64 mactime;
    u32 flag;
    u16 freq;
    u8 enc_flags;
    u8 encoding;
    u8 bw;
    u8 rate_idx;
    u8 nss;
    u8 band;
    u8 antenna;
    s8 signal;
    u8 chains;
    s8 chain_signal[4];
};


struct rate_info {
    u16 flags;
    u16 legacy;
    u8 mcs;
    u8 nss;
    u8 bw;
};

struct cfg80211_sched_scan_plan {
    u32 interval;
    u32 iterations;
};

/* The hardware object: only the queue count and configuration flags are
 * read by retained code. */
#define IEEE80211_CONF_IDLE         BIT(2)
struct ieee80211_vif;
struct ieee80211_sta;
struct ieee80211_hw {
    void *priv;
    u16 queues;
    struct {
        u32 flags;
        struct {
            struct ieee80211_channel *chan;
        } chandef;
    } conf;
    /* This driver's one interface and its one peer (the AP), for the
     * iterators upstream runs over every vif/station: see glue.c. */
    struct ieee80211_vif *vif;
    struct ieee80211_sta *sta;
};

/* A station: its address, plus the driver's per-station data. */
struct ieee80211_sta {
    u8 addr[ETH_ALEN];
    u16 aid;
    u8 drv_priv[] __aligned(sizeof(void *));
};

struct ieee80211_bss_conf {
    const u8 *bssid;
    u8 dtim_period;
    u16 aid;
};

enum nl80211_iftype {
    NL80211_IFTYPE_UNSPECIFIED,
    NL80211_IFTYPE_ADHOC,
    NL80211_IFTYPE_STATION,
    NL80211_IFTYPE_AP,
};

struct ieee80211_vif {
    enum nl80211_iftype type;
    u8 addr[ETH_ALEN];
    struct ieee80211_bss_conf bss_conf;
    u8 drv_priv[] __aligned(sizeof(void *));
};

#define IEEE80211_IFACE_ITER_NORMAL 0
#define ieee80211_queue_work(hw, w)             ((void)(w))
#define ieee80211_queue_delayed_work(hw, w, d)  ((void)(w))

/* A key, as the security CAM writer reads it. */
#define IEEE80211_KEY_FLAG_PAIRWISE BIT(3)
struct ieee80211_key_conf {
    u32 cipher;
    u32 flags;
    u8 hw_key_idx;
    s8 keyidx;
    u8 keylen;
    u8 key[32];
};

/* Opaque mac80211 objects some retained prototypes still name. */
struct ieee80211_tx_control;
struct ieee80211_scan_request;
struct cfg80211_sar_specs;
struct ieee80211_txq;
struct ieee80211_tx_info;
struct ieee80211_scan_ies;
struct cfg80211_scan_request;
struct cfg80211_bitrate_mask;
struct cfg80211_chan_def;
struct cfg80211_wowlan;
struct ieee80211_bss_conf;
struct led_classdev { int unused; };
struct seq_file;
struct rtw_debugfs;

#endif /* !RTW_COMPAT_NO_MAC80211 */

#endif /* _RTW_COMPAT_H_ */
