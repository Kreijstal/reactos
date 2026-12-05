/*
 * PROJECT:     ReactOS Atheros AR9485 Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     What the hardware layer tells the miniport about the chip
 *              once the context is initialised.  Plain C types only, so both
 *              the NDIS side (ar9485.h) and the ath9k side (hw_min.h) can
 *              include it.
 */

#ifndef _AR9485_ATH9K_HW_INFO_H_
#define _AR9485_ATH9K_HW_INFO_H_

typedef struct _AR9485_HW_INFO
{
    unsigned char  MacAddress[6];
    unsigned char  MacAddressValid;
    unsigned char  EepromValid;
    unsigned short EepromVersion;       /* major */
    unsigned short EepromRevision;      /* minor */
    unsigned char  TxChainMask;
    unsigned char  RxChainMask;
    unsigned short PhyRevision;         /* AR_PHY_CHIP_ID */
    unsigned short RadioRevision;
} AR9485_HW_INFO, *PAR9485_HW_INFO;

#endif /* _AR9485_ATH9K_HW_INFO_H_ */
