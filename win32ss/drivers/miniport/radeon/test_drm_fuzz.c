/* SPDX-License-Identifier: GPL-2.0-or-later
 * Verdict of the command stream checker on single-change streams, for
 * test_drm_fuzz.py. Reads "stream kind index value" lines and prints
 * "A" (accepted) or "R <first log line>" for each. Submissions complete
 * at once and are not run on the CP model. --snippets lists Snippets[].
 */
#define TEST_DRM_NO_MAIN
#include "test_drm.c"

int
main(int argc, char **argv)
{
    unsigned Stream, Kind, Index, Value, i;
    char *Nl;
    if (argc > 1 && !strcmp(argv[1], "--snippets"))
    {
        for (Index = 0; Index < sizeof(Snippets) / sizeof(Snippets[0]); ++Index)
        {
            printf("%u", Snippets[Index].Stream);
            for (i = 0; i < Snippets[Index].Dwords; ++i)
                printf(" %u", Snippets[Index].Words[i]);
            putchar('\n');
        }
        return 0;
    }
    Vram = calloc(1, VRAM_BYTES);
    CHECK(Vram);
    Fresh();
    RdrmInit(&Dev, &NoGpuOps, NULL, &Aruba, VRAM_VA, HEAP_OFF, VRAM_BYTES, 1);
    while (scanf("%u %u %u %u", &Stream, &Kind, &Index, &Value) == 4)
    {
        ARUBA_CRAFTED C = {(unsigned short)Stream, (unsigned char)Kind, Index, Value};
        CHECK(!(Kind & CRAFT_ACCEPT));
        int r;
        CHECK(Stream < sizeof(ArubaStreams) / sizeof(ArubaStreams[0]));
        r = Craft(&C);
        CHECK(!Dev.Bos);
        if ((Nl = strchr(FirstLog, '\n')))
            *Nl = 0;
        if (r)
            printf("R %d %s\n", r, FirstLog);
        else
            puts("A");
        fflush(stdout);
    }
    return 0;
}
