/*
 * PROJECT:     ReactOS Native WiFi - WPA3-Personal
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Simultaneous Authentication of Equals (SAE) protocol engine
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * IEEE 802.11-2020 12.4: SAE with ECC group 19 (NIST P-256), the password
 * element derived by hunting-and-pecking (12.4.4.2.2) or hash-to-element
 * (12.4.4.2.3), anti-clogging tokens in both encodings, and the KCK/PMK/PMKID
 * key schedule.  The group arithmetic (PWE, commit, shared secret) is
 * SymCrypt's 802.11 SAE implementation; this file is the protocol around it.
 *
 * The engine works on Authentication frame bodies (starting with the
 * Authentication Algorithm Number) so it fits any MAC: whoever owns the
 * radio transmits what Build/Rx produce and feeds back what arrives.  It is
 * symmetric, so the same code also serves as the AP side in tests.
 *
 * The caller must link SymCrypt and provide its environment and the
 * SymCryptCallbackAlloc/Free/Random callbacks.
 */

#ifndef _RSNA_SAE_H_
#define _RSNA_SAE_H_

#include "rsna_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RSNA_SAE_GROUP          19
#define RSNA_SAE_SCALAR_LEN     32
#define RSNA_SAE_ELEMENT_LEN    64
#define RSNA_SAE_KCK_LEN        32
#define RSNA_SAE_PMK_LEN        32
#define RSNA_SAE_PMKID_LEN      16
#define RSNA_SAE_PT_LEN         64
#define RSNA_SAE_MAX_TOKEN      256
#define RSNA_SAE_PASSWORD_MAX   256

/* Authentication frame fields */
#define RSNA_SAE_AUTH_ALG           3
#define RSNA_SAE_SEQ_COMMIT         1
#define RSNA_SAE_SEQ_CONFIRM        2

/* Status codes (IEEE 802.11-2020 Table 9-50) */
#define RSNA_SAE_STATUS_SUCCESS                 0
#define RSNA_SAE_STATUS_UNSPECIFIED             1
#define RSNA_SAE_STATUS_ANTI_CLOGGING_REQUIRED  76
#define RSNA_SAE_STATUS_UNSUPPORTED_GROUP       77
#define RSNA_SAE_STATUS_UNKNOWN_PASSWORD_ID     123
#define RSNA_SAE_STATUS_HASH_TO_ELEMENT         126

/* Largest body Build/Rx can produce: header 6, group 2, token, scalar,
 * element, token container element. */
#define RSNA_SAE_MAX_FRAME  (6 + 2 + RSNA_SAE_MAX_TOKEN + RSNA_SAE_SCALAR_LEN + \
                             RSNA_SAE_ELEMENT_LEN + 3 + RSNA_SAE_MAX_TOKEN)

typedef enum _RSNA_SAE_STATE
{
    RSNA_SAE_NOTHING = 0,   /* initialised, nothing sent                  */
    RSNA_SAE_COMMITTED,     /* own commit sent, waiting for the peer's    */
    RSNA_SAE_CONFIRMED,     /* keys derived, own confirm sent             */
    RSNA_SAE_ACCEPTED,      /* peer's confirm verified: PMK is valid      */
    RSNA_SAE_FAILED
} RSNA_SAE_STATE;

typedef enum _RSNA_SAE_RESULT
{
    RSNA_SAE_OK = 0,        /* frame consumed; *outLen bytes to transmit  */
    RSNA_SAE_IGNORED,       /* silently discarded (spec: "discard")       */
    RSNA_SAE_ERR_PARAM,
    RSNA_SAE_ERR_CRYPTO,    /* SymCrypt failure or invalid peer values    */
    RSNA_SAE_ERR_REJECTED,  /* peer refused (status in RsnaSaeLastStatus) */
    RSNA_SAE_ERR_CONFIRM    /* peer's confirm did not verify              */
} RSNA_SAE_RESULT;

typedef struct _RSNA_SAE_CTX
{
    RSNA_SAE_STATE state;
    int      h2e;
    rsna_u8  ownMac[6];
    rsna_u8  peerMac[6];

    void    *symState;          /* SYMCRYPT_802_11_SAE_CUSTOM_STATE       */

    rsna_u8  ownScalar[RSNA_SAE_SCALAR_LEN];
    rsna_u8  ownElement[RSNA_SAE_ELEMENT_LEN];
    rsna_u8  peerScalar[RSNA_SAE_SCALAR_LEN];
    rsna_u8  peerElement[RSNA_SAE_ELEMENT_LEN];

    rsna_u8  token[RSNA_SAE_MAX_TOKEN];
    rsna_size tokenLen;

    rsna_u16 sendConfirm;
    rsna_u16 lastStatus;        /* status of the last refusal seen        */

    rsna_u8  kck[RSNA_SAE_KCK_LEN];
    rsna_u8  pmk[RSNA_SAE_PMK_LEN];
    rsna_u8  pmkid[RSNA_SAE_PMKID_LEN];
} RSNA_SAE_CTX;

/*
 * Hash-to-element secret PT for an SSID and password (and optional password
 * identifier).  Expensive; may be computed once per network and reused.
 */
RSNA_SAE_RESULT RsnaSaeDerivePt(const rsna_u8 *ssid, rsna_size ssidLen,
                                const rsna_u8 *password, rsna_size passwordLen,
                                const rsna_u8 *passwordId, rsna_size passwordIdLen,
                                rsna_u8 pt[RSNA_SAE_PT_LEN]);

/*
 * Start a session.  With pt != NULL the password element comes from
 * hash-to-element (and our commits say status 126), otherwise from
 * hunting-and-pecking over 'password'.  rand/mask may be NULL (random) or
 * point at 32-byte big-endian values (tests only).
 */
RSNA_SAE_RESULT RsnaSaeInit(RSNA_SAE_CTX *ctx,
                            const rsna_u8 ownMac[6], const rsna_u8 peerMac[6],
                            const rsna_u8 *password, rsna_size passwordLen,
                            const rsna_u8 *pt,
                            const rsna_u8 *rand, const rsna_u8 *mask);

/* Free the SymCrypt state and wipe everything secret. */
void RsnaSaeClear(RSNA_SAE_CTX *ctx);

/*
 * Our Commit (Authentication transaction 1), including the anti-clogging
 * token the peer asked for, if any.  Moves NOTHING to COMMITTED; may be
 * called again to retransmit.
 */
RSNA_SAE_RESULT RsnaSaeBuildCommit(RSNA_SAE_CTX *ctx,
                                   rsna_u8 *out, rsna_size *outLen);

/* Our Confirm (transaction 2); valid in CONFIRMED and ACCEPTED.  Each call
 * bumps the send-confirm counter, as a retransmission must. */
RSNA_SAE_RESULT RsnaSaeBuildConfirm(RSNA_SAE_CTX *ctx,
                                    rsna_u8 *out, rsna_size *outLen);

/*
 * Feed an Authentication frame body from the peer.  On return *outLen (in:
 * capacity of out) is the length of the reply to transmit, 0 for none.
 * The engine follows the 12.4.8.6 state machine of a station that sent the
 * first commit: an anti-clogging request is answered with a new commit
 * carrying the token, the peer's commit with our confirm, and the peer's
 * confirm moves the session to ACCEPTED.
 */
RSNA_SAE_RESULT RsnaSaeRxFrame(RSNA_SAE_CTX *ctx,
                               const rsna_u8 *body, rsna_size bodyLen,
                               rsna_u8 *out, rsna_size *outLen);

RSNA_SAE_STATE RsnaSaeGetState(const RSNA_SAE_CTX *ctx);

/* Valid once ACCEPTED. */
RSNA_SAE_RESULT RsnaSaeGetPmk(const RSNA_SAE_CTX *ctx,
                              rsna_u8 pmk[RSNA_SAE_PMK_LEN],
                              rsna_u8 pmkid[RSNA_SAE_PMKID_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* _RSNA_SAE_H_ */
