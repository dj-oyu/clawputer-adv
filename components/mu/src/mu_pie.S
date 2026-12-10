/*
 * PIE inner loops for main/mu_draw.c. RGB565 destinations, 16-byte
 * aligned. Only core 1 of the S31 has PIE; the engine task runs there.
 * In internal RAM (.iram1) like the rest of the drawing code. PIE
 * instructions only take s0-s1 and a0-a5 as scalar registers.
 */
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if SOC_CPU_HAS_PIE

    .section .iram1.mu_pie, "ax"
    .align 4

/* void lvp_fill(uint16_t *dst, const uint16_t *color, int n)
 * n >= 1 blocks of 16 pixels. */
    .global lvp_fill
    .type lvp_fill, @function
lvp_fill:
    esp.vldbc.16.ip q0, a1, 0
    esp.lp.setup    0, a2, 1f
    esp.vst.128.ip  q0, a0, 16
1:  esp.vst.128.ip  q0, a0, 16
    ret
    .size lvp_fill, .-lvp_fill

/* Constants for lvp_mask at a3, 8 x u16 each, in the order MIX8 reads them:
 *   +0 4  +16 1  +32 0x1f  +48 fg blue  +64 0x3f  +80 fg green  +96 0x1f  +112 fg red
 * Per channel, as LVGL's LV_COLOR_MIX_16_TO_16_PREPARED:
 *   m5 = (mask + 4) >> 3;  res = bg + (((fg - bg) * m5) >> 5)   (floor) */

.macro SAR n
    li              a4, \n
    esp.movx.w.sar  a4
.endm

/* One 8-pixel half: bg at a0, its mask (u16 lanes) in \m. Leaves a0 on the next 8. */
.macro MIX8 m
    esp.vld.128.ip  q0, a0, 0           // bg
    /* m5 */
    esp.vld.128.ip  q2, a3, 16          // 4
    esp.vadd.u16    q1, \m, q2
    esp.vld.128.ip  q2, a3, 16          // 1
    SAR             3
    esp.vmul.u16    q1, q1, q2          // (m + 4) >> 3
    SAR             5
    /* blue */
    esp.vld.128.ip  q2, a3, 16          // 0x1f
    esp.andq        q3, q0, q2
    esp.vld.128.ip  q4, a3, 16          // fg blue
    esp.vsub.s16    q4, q4, q3
    esp.vmul.s16    q4, q4, q1
    esp.vadd.s16    q5, q3, q4
    /* green */
    esp.vsr.u32     q3, q0              // bg >> 5
    esp.vld.128.ip  q2, a3, 16          // 0x3f
    esp.andq        q3, q3, q2
    esp.vld.128.ip  q4, a3, 16          // fg green
    esp.vsub.s16    q4, q4, q3
    esp.vmul.s16    q4, q4, q1
    esp.vadd.s16    q3, q3, q4
    esp.vsl.32      q3, q3              // << 5
    esp.orq         q5, q5, q3
    /* red */
    SAR             11
    esp.vsr.u32     q3, q0
    esp.vld.128.ip  q2, a3, 16          // 0x1f
    esp.andq        q3, q3, q2
    esp.vld.128.ip  q4, a3, -112        // fg red, back to the start
    esp.vsub.s16    q4, q4, q3
    SAR             5
    esp.vmul.s16    q4, q4, q1
    esp.vadd.s16    q3, q3, q4
    SAR             11
    esp.vsl.32      q3, q3
    esp.orq         q5, q5, q3
    esp.vst.128.ip  q5, a0, 16
.endm

/* void lvp_mask(uint16_t *dst, const uint8_t *mask, int n, const uint16_t *k)
 * n >= 1 blocks of 16 pixels; the mask may have any alignment (up to 16 bytes
 * past the block are read). Blocks whose mask is all zero are skipped. */
    .global lvp_mask
    .type lvp_mask, @function
lvp_mask:
.Lblock:
    /* 16 mask bytes from any address */
    esp.ld.128.usar.ip q0, a1, 16
    esp.vld.128.ip  q1, a1, 0
    esp.src.q       q2, q0, q1
    /* all zero: nothing to draw */
    esp.movi.32.a   q2, a4, 0
    esp.movi.32.a   q2, a5, 1
    or              a4, a4, a5
    esp.movi.32.a   q2, a5, 2
    or              a4, a4, a5
    esp.movi.32.a   q2, a5, 3
    or              a4, a4, a5
    bnez            a4, .Ldraw
    addi            a0, a0, 32
    j               .Lnext
.Ldraw:
    esp.vext.u8     q6, q7, q2          // 16 x u8 -> 2 x 8 x u16
    MIX8            q6
    MIX8            q7
.Lnext:
    addi            a2, a2, -1
    bnez            a2, .Lblock
    ret
    .size lvp_mask, .-lvp_mask

/* void lvp_swap(uint32_t *p, const uint32_t *mask, int n)
 * Swaps the two bytes of each pixel, n >= 1 blocks of 8 pixels; mask points
 * at 0x00FF00FF. (x & m) << 8 | (x >> 8) & m, four words at a time. */
    .global lvp_swap
    .type lvp_swap, @function
lvp_swap:
    esp.vldbc.32.ip q1, a1, 0
    SAR             8
    esp.lp.setup    0, a2, 1f
    esp.vld.128.ip  q0, a0, 0
    esp.vsr.u32     q2, q0
    esp.andq        q2, q2, q1
    esp.andq        q3, q0, q1
    esp.vsl.32      q3, q3
    esp.orq         q2, q2, q3
1:  esp.vst.128.ip  q2, a0, 16
    ret
    .size lvp_swap, .-lvp_swap

#endif /* SOC_CPU_HAS_PIE */

#if CONFIG_IDF_TARGET_ESP32S3
/* The same on the S3's vector unit (EE). Windowed ABI: p in a2, mask in a3,
 * n in a4. */
    .section .iram1.mu_swap, "ax"
    .align 4
    .global lvp_swap
    .type lvp_swap, @function
lvp_swap:
    entry           a1, 16
    ee.vldbc.32     q1, a3
    movi            a5, 8
    wsr.sar         a5
    loopnez         a4, .Lswap_end
    ee.vld.128.ip   q0, a2, 0
    ee.vsr.32       q2, q0
    ee.andq         q2, q2, q1
    ee.andq         q3, q0, q1
    ee.vsl.32       q3, q3
    ee.orq          q2, q2, q3
    ee.vst.128.ip   q2, a2, 16
.Lswap_end:
    retw
    .size lvp_swap, .-lvp_swap
#endif
