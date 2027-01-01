/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host check of drivers/DitingPower/PongFwPack.h against a pack written by fwpack.py:
 *   cc -I../../drivers/DitingPower test_pack.c -lz -o test_pack && ./test_pack PACK NAME... */
#include "PongFwPack.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <zlib.h>

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb"); if (!f) return 2;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *pack = malloc((size_t)n); if (!pack || fread(pack, 1, (size_t)n, f) != (size_t)n) return 2;
    fclose(f);
    struct PongFwPackItem it;
    for (int i = 2; i < argc; ++i) {
        assert(pong_fwpack_find(pack, (size_t)n, argv[i], &it));
        uLongf raw = it.bytes; uint8_t *out = malloc(raw);
        assert(uncompress(out, &raw, it.packed, it.packed_bytes) == Z_OK && raw == it.bytes);
        printf("%s %u\n", argv[i], it.bytes); free(out);
    }
    assert(!pong_fwpack_find(pack, (size_t)n, "missing.bin", &it));
    assert(!pong_fwpack_find(pack, 15, argv[2], &it));               /* truncated header */
    assert(!pong_fwpack_find(pack, (size_t)n - 1, argv[2], &it));    /* total beyond the range */
    pack[0] = 'X'; assert(!pong_fwpack_find(pack, (size_t)n, argv[2], &it));
    puts("test_pack: PASS");
    return 0;
}
