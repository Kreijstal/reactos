/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <string.h>
#include "payload.h"

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
#define SEND(x) UvcPayload(&Stream, x, sizeof(x))

static unsigned int Count;
static int LastStill;
static size_t LastSize;
static uint8_t Last[4];

static void
Deliver(void *Context, const uint8_t *Data, size_t Size, int Still)
{
    (void)Context;
    ++Count;
    LastStill = Still;
    LastSize = Size;
    memcpy(Last, Data, Size);
}

int main(void)
{
    const uint8_t First[] = {2,0,1,2};
    const uint8_t End[] = {3,2,0,3,4};
    const uint8_t Still[] = {2,0x23,5};
    const uint8_t Broken[] = {2,0x42,1};
    const uint8_t Short[] = {2,3,1};
    const uint8_t TooLong[] = {2,2,1,2,3,4,5};
    const uint8_t BadHeader[] = {5,2,1};
    UVC_STREAM Stream = {0};
    uint8_t Buffer[4];

    Stream.Buffer = Buffer;
    Stream.Capacity = sizeof(Buffer);
    Stream.FixedSize = 1;
    Stream.Deliver = Deliver;

    SEND(First);
    SEND(End);
    SEND(End);
    CHECK(Count == 1 && LastSize == 4 && !LastStill && !memcmp(Last, "\1\2\3\4", 4));
    SEND(Still);
    CHECK(Count == 2 && LastSize == 1 && LastStill && Last[0] == 5);
    SEND(Broken);
    SEND(Short);
    SEND(TooLong);
    CHECK(Stream.Dropped == 3 && Count == 2);

    Stream.FixedSize = 0;
    SEND(Still);
    SEND(First);
    SEND(BadHeader);
    SEND(End);
    CHECK(Stream.Dropped == 4 && Count == 3);
    SEND(Still);
    SEND(First);
    SEND(Short); /* FID change closes a frame with no EOF. */
    CHECK(Count == 6 && LastSize == 1 && Last[0] == 1);
    SEND(First);
    UvcPayload(&Stream, NULL, 0);
    SEND(End);
    CHECK(Stream.Dropped == 5 && Count == 6);
    return 0;
}
