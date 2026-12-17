/*
 * liblapse - Reference RTOS Integration Adapter: Unisoc SC6531E (MOCOR / ThreadX RTOS)
 *
 * Demonstrates zero-malloc static allocation, VB_PCM synchronous 20 ms callback decoupled
 * to a ThreadX DSP task, with uplink ANS/AGC bypassed via AUD_EnableVoiceProcessConfig.
 *
 * Compile with -DLAPSE_TARGET_SC6531 against the MOCOR SDK headers.
 */

#ifdef LAPSE_TARGET_SC6531

#include "lapse.h"
#include "tx_api.h"
#include "aud_gen.h"
#include <string.h>

/* All runtime state statically allocated in BSS (7,376 B session, zero dynamic heap) */
static lapse_session_t g_lapse_sess;
static int16_t          g_ul_in[LAPSE_FRAME_SAMPLES];
static int16_t          g_ul_out[LAPSE_FRAME_SAMPLES];
static int16_t          g_dl_in[LAPSE_FRAME_SAMPLES];
static int16_t          g_dl_out[LAPSE_FRAME_SAMPLES];
static TX_SEMAPHORE     g_lapse_sem;
static volatile uint8_t g_lapse_active = 0U;

/* VB_PCM 20 ms ISR callback: swap 160-sample buffers and wake ThreadX DSP worker */
static void sc6531_vbpcm_isr_cb(int16_t *mic_in, int16_t *tx_line,
                                int16_t *rx_line, int16_t *spk_out)
{
    if (!g_lapse_active) return;

    memcpy(g_ul_in, mic_in,  sizeof(g_ul_in));
    memcpy(g_dl_in, rx_line, sizeof(g_dl_in));
    memcpy(tx_line, g_ul_out, sizeof(g_ul_out));
    memcpy(spk_out, g_dl_out, sizeof(g_dl_out));

    tx_semaphore_put(&g_lapse_sem);
}

/* ThreadX high-priority DSP task (~8.5 MIPS -> ~4.1% of 208 MHz ARM926EJ-S; Gear 1/2 SFIM-4 & Gear 3 DF-SFIM-5 1200 bps) */
void lapse_sc6531_thread_entry(ULONG thread_input)
{
    (void)thread_input;
    for (;;) {
        tx_semaphore_get(&g_lapse_sem, TX_WAIT_FOREVER);
        if (!g_lapse_active) continue;

        lapse_tx_process_20ms(&g_lapse_sess, g_ul_in, g_ul_out);
        lapse_rx_process_20ms(&g_lapse_sess, g_dl_in, g_dl_out);
    }
}

void lapse_sc6531_start_call(const lapse_config_t *cfg)
{
    lapse_session_init(&g_lapse_sess, cfg);
    memset(g_ul_out, 0, sizeof(g_ul_out));
    memset(g_dl_out, 0, sizeof(g_dl_out));

    /* Bypass local uplink ANS/AGC voice processing */
    AUD_EnableVoiceProcessConfig(SCI_FALSE, SCI_FALSE);
    g_lapse_active = 1U;
    VB_PCM_RegisterCallback(sc6531_vbpcm_isr_cb);
}

void lapse_sc6531_stop_call(void)
{
    g_lapse_active = 0U;
    VB_PCM_UnregisterCallback();
    AUD_EnableVoiceProcessConfig(SCI_TRUE, SCI_TRUE);
    lapse_memzero(&g_lapse_sess, sizeof(g_lapse_sess));
}

#else
typedef int lapse_port_sc6531_placeholder_t;
#endif
