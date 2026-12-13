#include "report.h"

#include "raise.h"

uint8_t report_build(uint8_t *out, uint8_t type, const uint8_t p[5])
{
    uint8_t d[6] = {type, p[0], p[1], p[2], p[3], p[4]};
    return raise_build(out, RAISE_HDR_FC, RPT_CMD, d, 6);
}
