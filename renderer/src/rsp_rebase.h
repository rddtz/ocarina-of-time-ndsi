#ifndef RSP_REBASE_H
#define RSP_REBASE_H
#include "rsp_decode.h"
/* skeleton seams: the slots of the last G_VTX (pend_lo, pend_n) were loaded under the modelview old[16], replaced
 * right after: re-expressed in the new one */
void rsp_seam(RspState *st, const int32_t old[16]);
#endif
