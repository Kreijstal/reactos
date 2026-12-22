/*
 * PROJECT:     ReactOS Native WiFi - RSNA supplicant
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Management frame protection (IEEE 802.11w) in software:
 *              CCMP-128 for individually addressed robust management frames
 *              and BIP-CMAC-128 for group addressed ones
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * Frames are complete MPDUs without FCS, starting with a 24-byte header
 * (three addresses, no QoS/HT control: what management frames carry).
 */

#ifndef _RSNA_MFP_H_
#define _RSNA_MFP_H_

#include "rsna_types.h"

#define RSNA_MGMT_HDR_LEN       24
#define RSNA_CCMP_HDR_LEN       8
#define RSNA_CCMP_MIC_LEN       8
#define RSNA_MMIE_LEN           18      /* element id, length, 16 bytes   */
#define RSNA_PN_LEN             6

/*
 * Decrypt and verify a protected management frame.  'plain' receives the
 * frame body (frameLen - 24 - 8 - 8 bytes); 'pn' the packet number, most
 * significant byte first, for the caller's replay check.  Returns 0 on
 * success, -1 if the frame is malformed or does not verify.
 */
int RsnaCcmpDecryptMgmt(const rsna_u8 tk[16],
                        const rsna_u8 *frame, rsna_size frameLen,
                        rsna_u8 *plain, rsna_size *plainLen,
                        rsna_u8 pn[RSNA_PN_LEN]);

/*
 * Encrypt a management frame: 'frame' is header + body; 'out' receives
 * header (Protected bit set) + CCMP header + ciphertext + MIC, i.e.
 * frameLen + 16 bytes.  pn is most significant byte first; keyId 0..3.
 */
int RsnaCcmpEncryptMgmt(const rsna_u8 tk[16],
                        const rsna_u8 *frame, rsna_size frameLen,
                        const rsna_u8 pn[RSNA_PN_LEN], int keyId,
                        rsna_u8 *out);

/*
 * Check the MMIE that ends a group addressed management frame.  On success
 * returns 0 and gives its key ID and IPN (most significant byte first).
 */
int RsnaBipVerify(const rsna_u8 igtk[16],
                  const rsna_u8 *frame, rsna_size frameLen,
                  rsna_u16 *keyId, rsna_u8 ipn[RSNA_PN_LEN]);

/*
 * Append an MMIE to 'frame' (header + body), writing frameLen + 18 bytes to
 * 'out'.  ipn is most significant byte first.
 */
int RsnaBipProtect(const rsna_u8 igtk[16], rsna_u16 keyId,
                   const rsna_u8 ipn[RSNA_PN_LEN],
                   const rsna_u8 *frame, rsna_size frameLen,
                   rsna_u8 *out);

#endif /* _RSNA_MFP_H_ */
