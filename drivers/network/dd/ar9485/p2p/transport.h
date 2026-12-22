/* SPDX-License-Identifier: BSD-3-Clause
 * Private AR9485 <-> userspace MLME contract. No pointers or native words.
 * One open file owns one radio until cleanup. Reads dequeue one event.
 */
#ifndef AR9485_P2P_TRANSPORT_H
#define AR9485_P2P_TRANSPORT_H

#define ARP2P_CONTROL CTL_CODE(FILE_DEVICE_NETWORK, 0x891, METHOD_BUFFERED, \
                                FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define ARP2P_VERSION 1
#define ARP2P_MAX 2352
#define ARP2P_QUEUE 32

enum ar_operation {
    AR_OPEN = 1, AR_TUNE, AR_BEACON, AR_TRANSMIT, AR_KEY, AR_PORT, AR_POLL,
    AR_RX, AR_TX_RESULT, AR_GET_SEQUENCE, AR_LEASE_REQUEST, AR_LEASE_REPLY
};

enum ar_role { AR_DEVICE = 1, AR_CLIENT, AR_OWNER };

struct ar_message {
    unsigned int version, op, role, freq, size;
    unsigned int id;    /* key slot (0 is pairwise), beacon TU or TX cookie */
    int value;          /* port open, RSSI, or ACK */
    unsigned char peer[6];
    unsigned char sequence[6]; /* CCMP receive or transmit counter, LSB first */
    unsigned char bytes[ARP2P_MAX];
};
#define ARP2P_HEADER (sizeof(struct ar_message) - ARP2P_MAX)

#endif
