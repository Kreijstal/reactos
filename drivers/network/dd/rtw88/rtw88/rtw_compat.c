/*
 * PROJECT:     ReactOS Realtek RTL8821CU Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Out-of-line Linux primitives for the vendored rtw88 sources
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * sk_buffs for both backends; the clock, sleeps and completion waits for
 * the kernel one (the host test supplies a simulated clock instead).
 */

#include "rtw_compat.h"

/* ---------------------------------------------------------------------
 * printk
 * --------------------------------------------------------------------- */

void print_hex_dump(const char *level, const char *prefix, int prefix_type,
                    int rowsize, int groupsize, const void *buf, size_t len,
                    bool ascii)
{
    const unsigned char *p = buf;
    size_t i, j;

    for (i = 0; i < len; i += 16)
    {
        char line[16 * 3 + 1];

        for (j = 0; j < 16 && i + j < len; j++)
        {
            static const char hex[] = "0123456789abcdef";

            line[j * 3] = hex[p[i + j] >> 4];
            line[j * 3 + 1] = hex[p[i + j] & 15];
            line[j * 3 + 2] = ' ';
        }
        line[j * 3] = 0;
        RtwDbgPrint("%s%s%08x: %s\n", level, prefix, (unsigned int)i, line);
    }
}

/* ---------------------------------------------------------------------
 * sk_buff
 * --------------------------------------------------------------------- */

struct sk_buff *alloc_skb(unsigned int size, gfp_t gfp)
{
    struct sk_buff *skb = kzalloc(sizeof(*skb) + size, gfp);

    if (!skb)
        return NULL;
    skb->head = (unsigned char *)(skb + 1);
    skb->data = skb->head;
    skb->truesize = size;
    return skb;
}

void kfree_skb(struct sk_buff *skb)
{
    kfree(skb);
}

struct sk_buff *skb_copy(const struct sk_buff *skb, gfp_t gfp)
{
    struct sk_buff *n = alloc_skb(skb->truesize, gfp);

    if (!n)
        return NULL;
    skb_reserve(n, skb_headroom(skb));
    memcpy(skb_put(n, skb->len), skb->data, skb->len);
    memcpy(n->cb, skb->cb, sizeof(n->cb));
    n->priority = skb->priority;
    n->queue_mapping = skb->queue_mapping;
    return n;
}

void *skb_put(struct sk_buff *skb, unsigned int len)
{
    unsigned char *tail = skb_tail_pointer(skb);

    if (len > skb_tailroom(skb))
    {
        RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "skb_put overflow: %u > %u\n", len, skb_tailroom(skb));
#ifdef RTW88_HOST_TEST
        abort();
#else
        KeBugCheckEx(DRIVER_OVERRAN_STACK_BUFFER, (ULONG_PTR)skb, len, 0, 0);
#endif
    }
    skb->len += len;
    return tail;
}

void *skb_push(struct sk_buff *skb, unsigned int len)
{
    if (len > skb_headroom(skb))
    {
        RtwDbgPrint(RTW_COMPAT_LOG_PREFIX "skb_push underflow: %u > %u\n", len, skb_headroom(skb));
#ifdef RTW88_HOST_TEST
        abort();
#else
        KeBugCheckEx(DRIVER_OVERRAN_STACK_BUFFER, (ULONG_PTR)skb, len, 1, 0);
#endif
    }
    skb->data -= len;
    skb->len += len;
    return skb->data;
}

void *skb_pull(struct sk_buff *skb, unsigned int len)
{
    if (len > skb->len)
        return NULL;
    skb->data += len;
    skb->len -= len;
    return skb->data;
}

void skb_queue_head_init(struct sk_buff_head *list)
{
    spin_lock_init(&list->lock);
    list->next = list->prev = (struct sk_buff *)list;
    list->qlen = 0;
}

void skb_queue_tail(struct sk_buff_head *list, struct sk_buff *skb)
{
    unsigned long flags;

    spin_lock_irqsave(&list->lock, flags);
    skb->next = (struct sk_buff *)list;
    skb->prev = list->prev;
    list->prev->next = skb;
    list->prev = skb;
    list->qlen++;
    spin_unlock_irqrestore(&list->lock, flags);
}

static void __skb_unlink_locked(struct sk_buff *skb, struct sk_buff_head *list)
{
    skb->prev->next = skb->next;
    skb->next->prev = skb->prev;
    skb->next = skb->prev = NULL;
    list->qlen--;
}

struct sk_buff *skb_dequeue(struct sk_buff_head *list)
{
    struct sk_buff *skb = NULL;
    unsigned long flags;

    spin_lock_irqsave(&list->lock, flags);
    if (list->next != (struct sk_buff *)list)
    {
        skb = list->next;
        __skb_unlink_locked(skb, list);
    }
    spin_unlock_irqrestore(&list->lock, flags);
    return skb;
}

void skb_unlink(struct sk_buff *skb, struct sk_buff_head *list)
{
    unsigned long flags;

    spin_lock_irqsave(&list->lock, flags);
    __skb_unlink_locked(skb, list);
    spin_unlock_irqrestore(&list->lock, flags);
}

void skb_queue_purge(struct sk_buff_head *list)
{
    struct sk_buff *skb;

    while ((skb = skb_dequeue(list)) != NULL)
        kfree_skb(skb);
}

/* ---------------------------------------------------------------------
 * Clock, delays, completions (kernel backend)
 * --------------------------------------------------------------------- */

#ifndef RTW88_HOST_TEST

u64 rtw_compat_now_us(void)
{
    return KeQueryInterruptTime() / 10;
}

unsigned long rtw_compat_jiffies(void)
{
    return (unsigned long)(KeQueryInterruptTime() / 10000);
}

void rtw_compat_udelay(u32 us)
{
    /* KeStallExecutionProcessor is meant for short waits; break long ones
     * up so each stall stays within what the HAL calibrates for. */
    while (us > 1000)
    {
        KeStallExecutionProcessor(1000);
        us -= 1000;
    }
    if (us)
        KeStallExecutionProcessor(us);
}

void rtw_compat_msleep(u32 ms)
{
    LARGE_INTEGER Interval;

    if (KeGetCurrentIrql() > PASSIVE_LEVEL)
    {
        rtw_compat_udelay(ms * 1000);
        return;
    }
    Interval.QuadPart = -10000LL * (LONGLONG)ms;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

unsigned long rtw_compat_wait_completion_timeout(struct completion *c,
                                                 unsigned long ms)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    Timeout.QuadPart = -10000LL * (LONGLONG)ms;
    Status = KeWaitForSingleObject(&c->Event, Executive, KernelMode, FALSE,
                                   &Timeout);
    return Status == STATUS_SUCCESS ? 1 : 0;
}

#endif /* !RTW88_HOST_TEST */
