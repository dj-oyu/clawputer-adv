// mu_dma: DMA2D copies from internal RAM into a picture in PSRAM, without the
// IDF driver (see mu_priv.h).
//
// The IDF driver (esp_async_color_convert) took ~30 us of CPU per copy, ~1 ms
// for a full frame of strips: queueing, taking channels and setting them up,
// and syncing the CPU cache. mu_dma keeps one or two channel pairs for itself,
// set up once, and per copy only writes two descriptors and starts the
// channels. Two pairs where the chip has at least three RX channels (S31),
// else one (P4 has two: PPA, JPEG and the DSI panel driver need the other).
//
// The pairs are taken from the IDF's DMA2D pool as a "job" that never starts
// and so never ends: the pool picks free channels and lends them to mu_dma
// for good. The pool says which channels by handle only; mu_dma finds their
// numbers by writing a descriptor address through the pool's API and looking
// for it in the channels' registers. Interrupts stay off: the pool's
// interrupt handler would take the channels back at the first end of copy.
//
// Nobody keeps the CPU cache coherent then, which is fine only because:
//  - the sources (mu's strips) are in internal RAM, which the S31 and the P4
//    do not cache;
//  - the CPU never writes a frame buffer, so the cache holds nothing dirty
//    that could later be written over what DMA2D wrote;
//  - whoever reads a frame buffer with the CPU (debug console "shot") first
//    drops its cached lines (esp_cache_msync M2C).
// Break one of these and the picture gets stale blocks that screenshots may
// not show. The switches below help find that.

#include <stdio.h>
#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mu_priv.h"
#include "soc/soc_caps.h"
#if SOC_DMA2D_SUPPORTED
#include "esp_private/dma2d.h"
#include "hal/dma2d_ll.h"
#include "hal/dma2d_types.h"
#endif

// Debug switches, all 0 (MU_DMA_DIRECT 1) in the product. Set them from the
// build: idf.py -DMU_DMA_CHECK=1 build (see main/CMakeLists.txt).
#ifndef MU_DMA_DIRECT
#define MU_DMA_DIRECT 1  // 0: mu_dma_init fails, so mu copies through the IDF driver
#endif
#ifndef MU_DMA_SYNC
#define MU_DMA_SYNC 0    // 1: before each copy, write back and drop the cache lines
#endif                   //    of the target, as the IDF driver does
#ifndef MU_DMA_TRACE
#define MU_DMA_TRACE 0   // 1: keep the last copies in a ring (debug console "dma trace")
#endif
#ifndef MU_DMA_PAIRS
#define MU_DMA_PAIRS 0   // 1 or 2: hold at most that many channel pairs (1: as on the P4)
#endif
#ifndef MU_DMA_CHECK
#define MU_DMA_CHECK 0   // 1: after each copy, read its first and last pixel back
#endif                   //    from PSRAM and compare them with the source

static int s_nch;  // channel pairs held (0: none, use the IDF driver)
static uint32_t s_copies, s_errors, s_check_bad;

void mu_dma_stats(mu_dma_stats_t *st)
{
    st->direct = s_nch > 0;
    st->channels = s_nch;
    st->sync = MU_DMA_SYNC;
    st->trace = MU_DMA_TRACE;
    st->check = MU_DMA_CHECK;
    st->copies = s_copies;
    st->errors = s_errors;
    st->check_bad = s_check_bad;
}

#if !MU_DMA_DIRECT || !SOC_DMA2D_SUPPORTED

int mu_dma_init(void) { return 0; }
void mu_dma_copy(int c, const uint16_t *src, int src_w, int src_h, uint16_t *dst, int dst_w, int dst_h, int dx,
                 int dy, int w, int h)
{
}
void mu_dma_wait(int c) {}
void mu_dma_trace_dump(void) { printf("OK dma trace off (MU_DMA_DIRECT=0)\n"); }

#else

static const char *TAG = "mu_dma";

#define BURST 32   // bytes, as the IDF driver's default
#if MU_DMA_PAIRS
#define MAX_CH MU_DMA_PAIRS
#else
#define MAX_CH (DMA2D_LL_RX_CHANS_PER_INST >= 3 ? 2 : 1)
#endif

typedef struct {
    volatile bool held;
    dma2d_channel_handle_t tx, rx;  // from the pool
    int tx_id, rx_id;               // their numbers, for the LL calls
} pair_t;
static pair_t s_ch[2];
static dma2d_descriptor_t *s_desc[2][2];  // [channel][0: TX (read), 1: RX (write)], internal RAM
static bool s_inflight[2];
static uint32_t s_pbyte;                  // RGB565 in a descriptor's pbyte field

#if MU_DMA_TRACE || MU_DMA_CHECK
typedef struct {
    const uint16_t *src;
    int src_w;
    uint16_t *dst;
    int dst_w;
    int16_t x, y, w, h;
    uint32_t start_us;
} copy_t;
static copy_t s_cur[2];  // the copy in flight on each channel
#endif
#if MU_DMA_TRACE
#define TRACE_N 256
typedef struct {
    uint16_t *dst;
    uint32_t start_us, done_us;
    int8_t ch;
    int16_t x, y, w, h;
} trace_t;
static trace_t s_trace[TRACE_N];
static uint32_t s_trace_n;
#endif

// The pool lends channels to one job at a time and takes them back when the
// job ends. mu_dma's "job" never starts and so never ends: the channels stay
// with mu_dma, connected for memory-to-memory copies, interrupts off.
static IRAM_ATTR bool hold_channels(uint32_t n, const dma2d_trans_channel_info_t *ch, void *arg)
{
    pair_t *p = arg;
    dma2d_trigger_t trig = {.periph = DMA2D_TRIG_PERIPH_M2M, .periph_sel_id = -1};
    dma2d_transfer_ability_t ab = {
        .desc_burst_en = true,
        .data_burst_length = BURST,
        .access_ext_mem = true,
        .mb_size = DMA2D_MACRO_BLOCK_SIZE_NONE,
    };
    for (uint32_t i = 0; i < n; i++) {
        if (ch[i].dir == DMA2D_CHANNEL_DIRECTION_TX) p->tx = ch[i].chan;
        else p->rx = ch[i].chan;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (dma2d_connect(ch[i].chan, &trig) != ESP_OK) return false;
        dma2d_set_transfer_ability(ch[i].chan, &ab);
    }
    p->held = p->tx && p->rx;
    return false;
}

// The numbers of a held pair: its channels' link address registers are set
// to the pair's descriptors, which no other channel has.
static bool find_ids(pair_t *p, const void *tx_desc, const void *rx_desc)
{
    dma2d_set_desc_addr(p->tx, (intptr_t)tx_desc);
    dma2d_set_desc_addr(p->rx, (intptr_t)rx_desc);
    p->tx_id = p->rx_id = -1;
    for (int i = 0; i < DMA2D_LL_TX_CHANS_PER_INST; i++) {
        if (DMA2D.out_channel[i].out_link_addr.outlink_addr_chn == (uint32_t)tx_desc) p->tx_id = i;
    }
    for (int i = 0; i < DMA2D_LL_RX_CHANS_PER_INST; i++) {
        if (DMA2D.in_channel[i].in_link_addr.inlink_addr_chn == (uint32_t)rx_desc) p->rx_id = i;
    }
    return p->tx_id >= 0 && p->rx_id >= 0;
}

int mu_dma_init(void)
{
    static dma2d_trans_config_t cfg[2];
    static dma2d_pool_handle_t pool;
    dma2d_pool_config_t pc = {.pool_id = 0};
    if (dma2d_acquire_pool(&pc, &pool) != ESP_OK) return 0;
    s_pbyte = dma2d_desc_pixel_format_to_pbyte_value(ESP_COLOR_FOURCC_RGB16);
    for (int c = 0; c < MAX_CH; c++) {
        for (int d = 0; d < 2; d++) {
            s_desc[c][d] = heap_caps_aligned_calloc(DMA2D_LL_DESC_ALIGNMENT, 1, sizeof(dma2d_descriptor_t),
                                                    MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
            if (!s_desc[c][d]) break;
        }
        dma2d_trans_t *hold = heap_caps_calloc(1, dma2d_get_trans_elm_size(), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_desc[c][1] || !hold) break;
        cfg[c] = (dma2d_trans_config_t){
            .tx_channel_num = 1,
            .rx_channel_num = 1,
            .channel_flags = DMA2D_CHANNEL_FUNCTION_FLAG_SIBLING,  // memory to memory needs TX n with RX n
            .on_job_picked = hold_channels,
            .user_config = &s_ch[c],
        };
        esp_err_t err = dma2d_enqueue(pool, &cfg[c], hold);
        if (err == ESP_OK && !s_ch[c].held) dma2d_dequeue(pool, hold);  // channels busy: not now, not later
        if (!s_ch[c].held || !find_ids(&s_ch[c], s_desc[c][0], s_desc[c][1])) {
            ESP_LOGW(TAG, "DMA2D channel pair %d not held (%s)", c, esp_err_to_name(err));
            break;
        }
        s_nch = c + 1;
    }
    if (s_nch) {
        ESP_LOGI(TAG, "DMA2D channels held: %d, %d (-1: none) (sync %d, trace %d, check %d)", s_ch[0].rx_id,
                 s_nch > 1 ? s_ch[1].rx_id : -1, MU_DMA_SYNC, MU_DMA_TRACE, MU_DMA_CHECK);
    }
    return s_nch;
}

static void set_desc(dma2d_descriptor_t *d, const void *buf, int pic_w, int pic_h, int x, int y, int w, int h)
{
    memset(d, 0, sizeof(*d));
    d->owner = DMA2D_DESCRIPTOR_BUFFER_OWNER_DMA;
    d->suc_eof = 1;
    d->dma2d_en = 1;
    d->ha_length = pic_w;
    d->va_size = pic_h;
    d->hb_length = w;
    d->vb_size = h;
    d->x = x;
    d->y = y;
    d->pbyte = s_pbyte;
    d->mode = DMA2D_DESCRIPTOR_BLOCK_RW_MODE_SINGLE;
    d->buffer = (void *)buf;
    d->next = NULL;
}

void mu_dma_copy(int c, const uint16_t *src, int src_w, int src_h, uint16_t *dst, int dst_w, int dst_h, int dx,
                 int dy, int w, int h)
{
    const pair_t *p = &s_ch[c];
#if MU_DMA_SYNC
    esp_cache_msync(dst + (size_t)dy * dst_w + dx, ((size_t)(h - 1) * dst_w + w) * 2,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
#endif
#if MU_DMA_TRACE || MU_DMA_CHECK
    s_cur[c] = (copy_t){src, src_w, dst, dst_w, dx, dy, w, h, (uint32_t)esp_timer_get_time()};
#endif
    set_desc(s_desc[c][0], src, src_w, src_h, 0, 0, w, h);
    set_desc(s_desc[c][1], dst, dst_w, dst_h, dx, dy, w, h);
    dma2d_ll_rx_clear_interrupt_status(&DMA2D, p->rx_id, UINT32_MAX);
    dma2d_ll_tx_clear_interrupt_status(&DMA2D, p->tx_id, UINT32_MAX);
    dma2d_ll_rx_set_desc_addr(&DMA2D, p->rx_id, (uint32_t)s_desc[c][1]);
    dma2d_ll_tx_set_desc_addr(&DMA2D, p->tx_id, (uint32_t)s_desc[c][0]);
    dma2d_ll_rx_start(&DMA2D, p->rx_id);
    dma2d_ll_tx_start(&DMA2D, p->tx_id);
    s_inflight[c] = true;
    s_copies++;
}

#if MU_DMA_CHECK
// One pixel as PSRAM has it (its cache line dropped first).
static uint16_t psram_pixel(const uint16_t *p)
{
    uintptr_t line = (uintptr_t)p & ~(uintptr_t)63;
    esp_cache_msync((void *)line, 64, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    return *(volatile const uint16_t *)p;
}
#endif

void mu_dma_wait(int c)
{
    if (!s_inflight[c]) return;
    const pair_t *p = &s_ch[c];
    const uint32_t end = DMA2D_LL_EVENT_RX_SUC_EOF | DMA2D_LL_EVENT_RX_DESC_ERROR;
    int64_t t0 = esp_timer_get_time();
    uint32_t st;
    while (!((st = DMA2D.in_channel[p->rx_id].in_int_raw.val) & end) || !dma2d_ll_rx_is_fsm_idle(&DMA2D, p->rx_id) ||
           !dma2d_ll_tx_is_fsm_idle(&DMA2D, p->tx_id)) {
        if (esp_timer_get_time() - t0 > 100000) {
            st = DMA2D_LL_EVENT_RX_DESC_ERROR;
            break;
        }
    }
    s_inflight[c] = false;
    if (!(st & DMA2D_LL_EVENT_RX_SUC_EOF)) {
        if (!s_errors++) ESP_LOGE(TAG, "DMA2D RX channel %d: copy failed (status %08lx)", p->rx_id, (unsigned long)st);
        dma2d_ll_rx_stop(&DMA2D, p->rx_id);
        dma2d_ll_tx_stop(&DMA2D, p->tx_id);
    }
#if MU_DMA_TRACE
    const copy_t *cur = &s_cur[c];
    s_trace[s_trace_n++ % TRACE_N] = (trace_t){cur->dst, cur->start_us, (uint32_t)esp_timer_get_time(), (int8_t)c,
                                               cur->x, cur->y, cur->w, cur->h};
#endif
#if MU_DMA_CHECK
    const copy_t *q = &s_cur[c];
    uint16_t want0 = q->src[0], want1 = q->src[(size_t)(q->h - 1) * q->src_w + q->w - 1];
    uint16_t got0 = psram_pixel(q->dst + (size_t)q->y * q->dst_w + q->x);
    uint16_t got1 = psram_pixel(q->dst + (size_t)(q->y + q->h - 1) * q->dst_w + q->x + q->w - 1);
    if ((got0 != want0 || got1 != want1) && !s_check_bad++) {
        ESP_LOGE(TAG, "copy %dx%d to %d,%d: PSRAM has %04x..%04x, source %04x..%04x", q->w, q->h, q->x, q->y, got0,
                 got1, want0, want1);
    }
#endif
}

void mu_dma_trace_dump(void)
{
#if MU_DMA_TRACE
    // the engine task keeps writing; a line may be torn, which is fine here
    uint32_t n = s_trace_n, from = n > TRACE_N ? n - TRACE_N : 0;
    for (uint32_t i = from; i < n; i++) {
        const trace_t *t = &s_trace[i % TRACE_N];
        printf("D %lu dst=%p ch=%d x=%d y=%d w=%d h=%d start=%lu us took=%lu us\n", (unsigned long)i, (void *)t->dst,
               t->ch, t->x, t->y, t->w, t->h, (unsigned long)t->start_us, (unsigned long)(t->done_us - t->start_us));
    }
    printf("OK dma trace %lu\n", (unsigned long)(n - from));
#else
    printf("OK dma trace off (build with MU_DMA_TRACE=1)\n");
#endif
}

#endif  // MU_DMA_DIRECT && SOC_DMA2D_SUPPORTED
