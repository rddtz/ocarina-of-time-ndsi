#include <assert.h>
#include <stdio.h>
#include "ultra64/gbi.h"

#define OP(g) _SHIFTR((g).words.w0, 24, 8)

int main(void) {
    Gfx dl[] = {
        gsSPVertex(0x06000000, 3, 0),
        gsSP1Triangle(0, 1, 2, 0),
        gsSPEndDisplayList(),
    };
    assert(OP(dl[0]) == G_VTX);
    assert(OP(dl[1]) == G_TRI1);
    assert(OP(dl[2]) == G_ENDDL);
    assert(dl[0].words.w1 == 0x06000000u);
    printf("gbi: ok\n");
    return 0;
}
