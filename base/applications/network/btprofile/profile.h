/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>
#include <stddef.h>

/* The byte stream callbacks must transfer exactly length bytes. */
typedef struct
{
    void *context;
    int (*read)(void *context, uint8_t *bytes, size_t length);
    int (*write)(void *context, const uint8_t *bytes, size_t length);
} BT_STREAM;

enum
{
    BT_SPP = 0x1101,
    BT_OPP = 0x1105,
    BT_FTP = 0x1106,
    BT_HSP_AG = 0x1112,
    BT_HFP_AG = 0x111f,
    BT_SAP = 0x112d,
    BT_PBAP = 0x112f,
    BT_MAP = 0x1132
};

#define OBEX_LIMIT 4096
typedef struct
{
    BT_STREAM stream;
    uint8_t data[OBEX_LIMIT];
    size_t length, mtu;
    uint8_t id[4];
    int have_id;
    uint8_t response;
} OBEX;

int ObexConnect(OBEX *session, const BT_STREAM *stream, uint16_t service);
int ObexSetPath(OBEX *session, const uint16_t *name);
int ObexGet(OBEX *session, const uint16_t *name, const char *type,
            const uint8_t *params, size_t nparams, const BT_STREAM *dest);
int ObexPut(OBEX *session, const uint16_t *name, const char *type,
            const uint8_t *params, size_t nparams, const BT_STREAM *src, uint32_t size);
int ObexDisconnect(OBEX *session);

enum BT_CALL { BT_STATUS, BT_ANSWER, BT_HANGUP, BT_BUTTON };
int BtCall(const BT_STREAM *stream, uint16_t service, enum BT_CALL command,
           void (*report)(const char *line));
int BtSapStatus(const BT_STREAM *stream, uint8_t *status);
int BtAddress(const uint16_t *text, uint64_t *address);
int BtBassAdd(uint8_t out[21], uint64_t address, unsigned type, unsigned sid, uint32_t broadcast);
int BtMeshSend(const BT_STREAM *bearer, unsigned type, const uint8_t *pdu, size_t length);

typedef struct
{
    unsigned type;
    size_t length;
    uint8_t data[65];
} BT_MESH_RX;

int BtMeshReceive(BT_MESH_RX *message, const uint8_t *value, size_t length);
