/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host unit test for receive duplicate detection (rxdup.h).
 *
 * Not built by CMake.  Build and run on the host:
 *     gcc -std=c99 -Wall -Wextra -o test_rxdup test_rxdup.c && ./test_rxdup
 *
 * Add -DRXDUP_PRE_FIX to run the same checks against the driver as it was
 * before rxdup.h: every received copy delivered.  That build must fail,
 * or the checks prove nothing.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "rxdup.h"

#ifdef RXDUP_PRE_FIX
#define IsDup(D, F, L) ((void)(D), (void)(F), (void)(L), 0)
#else
#define IsDup(D, F, L) AR9485RxDupIsDuplicate((D), (F), (L))
#endif

static int g_pass = 0;
static int g_fail = 0;

static void Check(const char *name, int ok)
{
    if (ok) { ++g_pass; printf("  PASS  %s\n", name); }
    else    { ++g_fail; printf("  FAIL  %s\n", name); }
}

static const unsigned char Sta[6]  = { 0x6c, 0x71, 0xd9, 0x68, 0x9c, 0x6d };
static const unsigned char Ap[6]   = { 0x3c, 0xa6, 0x2f, 0x11, 0x22, 0x33 };
static const unsigned char Bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

#define T_DATA      0x08
#define T_QOS       0x88
#define T_NULL      0x48
#define T_QOSNULL   0xc8
#define T_MGMT_ACT  0xd0
#define T_ACK       0xd4

/* Build a FromDS frame AP -> STA (or to Da).  Returns its length. */
static unsigned long Mk(unsigned char *F, unsigned char Fc0, int Retry,
                        unsigned Seq, unsigned Frag, int Tid,
                        const unsigned char *Da)
{
    unsigned short Sc = (unsigned short)((Seq << 4) | (Frag & 0xf));
    unsigned long Len = 24;

    memset(F, 0, 64);
    F[0] = Fc0;
    F[1] = (unsigned char)(((Fc0 & 0x0c) == 0x08 ? 0x02 : 0x00) |
                           (Retry ? 0x08 : 0x00) | 0x40);
    memcpy(F + 4, Da ? Da : Sta, 6);
    memcpy(F + 10, Ap, 6);
    memcpy(F + 16, Ap, 6);
    F[22] = (unsigned char)(Sc & 0xff);
    F[23] = (unsigned char)(Sc >> 8);
    if ((Fc0 & 0x8c) == 0x88)
    {
        F[24] = (unsigned char)Tid;
        Len = 26;
    }
    return Len + 16;    /* some payload */
}

static int Deliver(AR9485_RXDUP *D, unsigned char Fc0, int Retry, unsigned Seq,
                   unsigned Frag, int Tid, const unsigned char *Da)
{
    unsigned char F[64];
    unsigned long L = Mk(F, Fc0, Retry, Seq, Frag, Tid, Da);
    return !IsDup(D, F, L);
}

static void TestBasics(void)
{
    AR9485_RXDUP D;
    int n;

    printf("basics\n");
    memset(&D, 0x5a, sizeof(D));
    AR9485RxDupReset(&D);

    Check("first copy delivered", Deliver(&D, T_DATA, 0, 100, 0, 0, NULL));
    Check("retry of the same MPDU dropped", !Deliver(&D, T_DATA, 1, 100, 0, 0, NULL));
    Check("second retry of the same MPDU dropped", !Deliver(&D, T_DATA, 1, 100, 0, 0, NULL));
    Check("next sequence delivered", Deliver(&D, T_DATA, 0, 101, 0, 0, NULL));
    Check("retry whose first copy we missed delivered",
          Deliver(&D, T_DATA, 1, 102, 0, 0, NULL));
    Check("its further retry dropped", !Deliver(&D, T_DATA, 1, 102, 0, 0, NULL));
    Check("same SeqCtrl without Retry delivered (not a retransmission)",
          Deliver(&D, T_DATA, 0, 102, 0, 0, NULL));

    /* Fragments of one MSDU share the sequence number. */
    Check("fragment 0 delivered", Deliver(&D, T_DATA, 0, 200, 0, 0, NULL));
    Check("fragment 1 delivered", Deliver(&D, T_DATA, 0, 200, 1, 0, NULL));
    Check("retry of fragment 1 dropped", !Deliver(&D, T_DATA, 1, 200, 1, 0, NULL));

    /* Group-addressed: never acknowledged, never checked. */
    Check("broadcast delivered", Deliver(&D, T_DATA, 0, 300, 0, 0, Bcast));
    Check("broadcast with Retry + same seq still delivered",
          Deliver(&D, T_DATA, 1, 300, 0, 0, Bcast));

    /* Null data neither checked nor remembered. */
    Check("data 400 delivered", Deliver(&D, T_DATA, 0, 400, 0, 0, NULL));
    Check("null-data retry passes", Deliver(&D, T_NULL, 1, 401, 0, 0, NULL));
    Check("QoS null retry passes", Deliver(&D, T_QOSNULL, 1, 401, 0, 0, NULL));
    Check("retry of data 400 still dropped (null did not overwrite)",
          !Deliver(&D, T_DATA, 1, 400, 0, 0, NULL));

    /* Control frames have no Sequence Control at all. */
    {
        unsigned char F[64];
        unsigned long L = Mk(F, T_ACK, 1, 400, 0, 0, NULL);
        Check("control frame never a duplicate", !IsDup(&D, F, L));
    }

    /* Non-QoS data and management share one slot (one AP counter). */
    Check("action frame 500 delivered", Deliver(&D, T_MGMT_ACT, 0, 500, 0, 0, NULL));
    Check("action frame retry dropped", !Deliver(&D, T_MGMT_ACT, 1, 500, 0, 0, NULL));

    /* QoS: per-TID caches. */
    Check("TID 0 seq 10 delivered", Deliver(&D, T_QOS, 0, 10, 0, 0, NULL));
    Check("TID 5 seq 10 delivered", Deliver(&D, T_QOS, 1, 10, 0, 5, NULL));
    Check("TID 0 seq 10 retry dropped", !Deliver(&D, T_QOS, 1, 10, 0, 0, NULL));
    Check("TID 5 seq 10 retry dropped", !Deliver(&D, T_QOS, 1, 10, 0, 5, NULL));
    Check("non-QoS slot untouched by QoS (seq 10 retry delivered)",
          Deliver(&D, T_DATA, 1, 10, 0, 0, NULL));

    /* Reset forgets the old association. */
    AR9485RxDupReset(&D);
    Check("after reset, retry of a seen SeqCtrl delivered",
          Deliver(&D, T_DATA, 1, 10, 0, 0, NULL));

    /* Short frames are not judged. */
    {
        unsigned char F[64];
        Mk(F, T_DATA, 1, 10, 0, 0, NULL);
        n = IsDup(&D, F, 20);
        Check("short frame never a duplicate", !n);
    }
}

/*
 * The boot-64 soak, modelled: 11936 echo requests from the AP, five a second,
 * each lost-ACK'd with ~3% probability and then retried one to three more
 * times (the capture saw up to four replies to one request).  Every request
 * the stack sees is answered, so delivered copies = replies the host counts.
 */
static void TestSoak(void)
{
    AR9485_RXDUP D;
    unsigned long Delivered = 0, Sent = 0, Retries = 0;
    unsigned Seq = 0;
    int i, r;

    printf("soak model\n");
    srand(64);
    AR9485RxDupReset(&D);
    for (i = 0; i < 11936; i++)
    {
        int Copies = 1;

        if (rand() % 100 < 3)
            Copies += 1 + rand() % 3;
        /* Some other unicast traffic between the pings advances the AP's
         * sequence counter. */
        if (rand() % 4 == 0)
        {
            (void)Deliver(&D, T_DATA, 0, Seq, 0, 0, NULL);
            Seq = (Seq + 1) & 0xfff;
        }
        for (r = 0; r < Copies; r++)
        {
            if (Deliver(&D, T_DATA, r > 0, Seq, 0, 0, NULL))
                Delivered++;
        }
        Retries += Copies - 1;
        Sent++;
        Seq = (Seq + 1) & 0xfff;
    }
    printf("  requests %lu, retransmissions %lu, delivered %lu\n",
           Sent, Retries, Delivered);
    Check("soak: retransmissions happened (oracle can fail)", Retries > 0);
    Check("soak: every request delivered exactly once", Delivered == Sent);
}

int main(void)
{
    TestBasics();
    TestSoak();
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
