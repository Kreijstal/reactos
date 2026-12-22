/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cast.h"
#include "demux.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static CAST_DECODER *decoder;
static unsigned pictures, blocks;
static CAST_DECODER *lossy;
static unsigned recovered;
static int loseNext;

static int Recovery(void *unused, const uint32_t *pixels)
{
    (void)unused;
    assert(pixels);
    ++recovered;
    return 1;
}

static int Ignore(void *unused, const int16_t *samples)
{
    (void)unused;
    (void)samples;
    return 1;
}

static int Picture(void *unused, const uint32_t *pixels)
{
    (void)unused;
    assert(pixels[20] != pixels[100]);
    ++pictures;
    return 1;
}

static int Sound(void *unused, const int16_t *samples)
{
    unsigned i;
    (void)unused;
    for (i = 0; i < 960; ++i)
        assert(samples[i] == (int16_t)(i * 73 + blocks));
    ++blocks;
    return 1;
}

static int Collect(void *context, const uint8_t *data, size_t length)
{
    static uint16_t sequence = 65534;
    size_t i;
    assert(length > 12 && length <= 1328 && (length - 12) % 188 == 0);
    assert(data[0] == 0x80 && data[1] == 33);
    assert((data[2] * 256 + data[3]) == sequence);
    ++sequence;
    assert(CastReceive(decoder, data, length));
    assert(CastReceive(decoder, data, length)); /* duplicate */
    if (!loseNext)
        assert(CastReceive(lossy, data, length));
    loseNext = 0;
    for (i = 12; i < length; i += 188)
        assert(data[i] == 0x47);
    return fwrite(data + 12, 1, length - 12, context) == length - 12;
}

int main(int argc, char **argv)
{
    static uint8_t rgb[WFD_WIDTH * WFD_HEIGHT * 4], small[VDP_WIDTH * VDP_HEIGHT * 3 / 2];
    static uint8_t picture[VDP_BYTES], raw[WFD_WIDTH * WFD_HEIGHT * 3 / 2 + 15];
    uint8_t *yuv = (void *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
    CAST_MUX mux = {Collect, NULL, 0x12345678, 65534, 0, 0, 0, 1, 0};
    CAST_ENCODER *enc = CastCreateEncoder();
    FILE *h263;
    unsigned i, j;
    assert(enc && argc == 3);
    decoder = CastDecoder(Picture, Sound, NULL);
    lossy = CastDecoder(Recovery, Ignore, NULL);
    assert(decoder && lossy);
    h263 = fopen(argv[1], "wb");
    mux.context = fopen(argv[2], "wb");
    assert(h263 && mux.context);
    for (i = 0; i < 60; ++i)
    {
        uint8_t *data;
        int16_t samples[960];
        int n;
        size_t bytes;
        for (j = 0; j < VDP_WIDTH * VDP_HEIGHT * 4; ++j)
            rgb[j] = i == 0 ? 0 : (uint8_t)rand();
        CastConvert(small, rgb, VDP_WIDTH, VDP_HEIGHT);
        bytes = VdpEncode(picture, small, (uint8_t)(6*i));
        assert(bytes <= VDP_BYTES && bytes > 600);
        assert(fwrite(picture, 1, bytes, h263) == bytes);

        memset(rgb, 0, sizeof(rgb));
        for (j = 0; j < WFD_WIDTH * WFD_HEIGHT; ++j)
            rgb[4 * j + (j % WFD_WIDTH + i * 6) / 80 % 3] = 255;
        CastConvert(yuv, rgb, WFD_WIDTH, WFD_HEIGHT);
        n = CastEncode(enc, yuv, i == 33, &data);
        loseNext = i == 9;
        assert(n > 0 && CastMux(&mux, data, n, i * 3003));
        for (j = 0; j < 960; ++j)
            samples[j] = (int16_t)(j * 73 + i);
        assert(CastMuxAudio(&mux, samples, i * 3003));
    }
    CastFreeEncoder(enc);
    assert(CastFlush(decoder) && pictures == 60 && blocks == 60);
    assert(CastFlush(lossy) && recovered >= 27 && recovered < 60);
    CastFreeDecoder(lossy);
    CastFreeDecoder(decoder);
    assert(!fclose(h263) && !fclose(mux.context));
    puts("PASS 60 QCIF pictures and 60 multiplexed AVC access units");
    return 0;
}
