/*
 * PROJECT:     ReactOS Native WiFi - RSNA supplicant
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     AES-128-CMAC (RFC 4493): EAPOL-Key MIC for AKMs 6 and 8, BIP
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#ifndef _RSNA_CMAC_H_
#define _RSNA_CMAC_H_

#include "rsna_types.h"

#define RSNA_CMAC_LEN   16

/* AES-128-CMAC over the concatenation of numElem buffers. */
void RsnaAesCmacVector(const rsna_u8 key[16],
                       rsna_size numElem,
                       const rsna_u8 *const *addr, const rsna_size *len,
                       rsna_u8 mac[RSNA_CMAC_LEN]);
void RsnaAesCmac(const rsna_u8 key[16],
                 const rsna_u8 *data, rsna_size dataLen,
                 rsna_u8 mac[RSNA_CMAC_LEN]);

#endif /* _RSNA_CMAC_H_ */
