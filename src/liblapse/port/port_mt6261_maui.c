/*
 * liblapse - Reference RTOS Integration Adapter: MediaTek MT6261M (MAUI / Nucleus RTOS)
 *
 * Demonstrates zero-malloc static allocation, PCM2WAY ISR -> Nucleus RTOS task decoupling,
 * and mandatory L1SP_Enhancement(KAL_FALSE) local ANS/AGC bypass.
 *
 * Compile with -DLAPSE_TARGET_MT6261 against the MAUI SDK headers.
 */

#ifdef LAPSE_TARGET_MT6261

#include "lapse.h"
#include "kal_public_api.h"
#include "l1audio.h"
#include <string.h>

/* All state statically allocated in BSS (7,376 B session, zero dynamic heap) */
static lapse_session_t g_lapse_sess;
static int16_t          g_isr_ul_in[LAPSE_FRAME_SAMPLES];
static int16_t          g_isr_ul_out[LAPSE_FRAME_SAMPLES];
static int16_t          g_isr_dl_in[LAPSE_FRAME_SAMPLES];
static int16_t          g_isr_dl_out[LAPSE_FRAME_SAMPLES];
static kal_eventgrpid   g_lapse_evt;
static volatile uint8_t g_lapse_active = 0U;

#define LAPSE_EVT_FRAME_READY  (1UL << 0)

/*
 * L1Audio PCM2WAY HISR/ISR callback (20 ms cadence, 160 samples @ 8 kHz).
 * NEVER run DSP/FEC/vocoder inside L1 interrupt context — copy buffers and signal task.
 */
static void mt6261_pcm2way_hisr(void)
{
    if (!g_lapse_active) return;

    PCM2WAY_GetFromMic((kal_uint16 *)g_isr_ul_in);
    PCM2WAY_GetFromSD((kal_uint16 *)g_isr_dl_in);

    PCM2WAY_PutToSE((const kal_uint16 *)g_isr_ul_out);
    PCM2WAY_PutToSpk((const kal_uint16 *)g_isr_dl_out);

    kal_set_eg_events(g_lapse_evt, LAPSE_EVT_FRAME_READY, KAL_OR);
}

/* High-priority Nucleus RTOS DSP task entry */
void lapse_mt6261_task_main(void *arg)
{
    (void)arg;
    kal_uint32 retrieved = 0;

    for (;;) {
        kal_retrieve_eg_events(g_lapse_evt, LAPSE_EVT_FRAME_READY,
                               KAL_OR_CONSUME, &retrieved, KAL_SUSPEND);
        if (!g_lapse_active) continue;

        /* Full-duplex 20 ms tick (~8.5 MIPS -> ~3.3% of 260 MHz ARM7EJ-S) */
        lapse_tx_process_20ms(&g_lapse_sess, g_isr_ul_in, g_isr_ul_out);
        lapse_rx_process_20ms(&g_lapse_sess, g_isr_dl_in, g_isr_dl_out);
    }
}

void lapse_mt6261_start_call(const lapse_config_t *cfg)
{
    lapse_session_init(&g_lapse_sess, cfg);
    memset(g_isr_ul_out, 0, sizeof(g_isr_ul_out));
    memset(g_isr_dl_out, 0, sizeof(g_isr_dl_out));

    /* CRITICAL: Disable handset local mic NS/AGC/CNG so outbound LAPSE v2.1 voiceband waveform (SFIM-4 / DF-SFIM-5) is not distorted */
    L1SP_Enhancement(KAL_FALSE);
    g_lapse_active = 1U;
    PCM2WAY_Start(mt6261_pcm2way_hisr, P2W_APP_TYPE_UNDER_CALL);
}

void lapse_mt6261_stop_call(void)
{
    g_lapse_active = 0U;
    PCM2WAY_Stop(P2W_APP_TYPE_UNDER_CALL);
    L1SP_Enhancement(KAL_TRUE);
    lapse_memzero(&g_lapse_sess, sizeof(g_lapse_sess));
}

#else
/* Empty translation unit guard when building on non-MT6261 hosts */
typedef int lapse_port_mt6261_placeholder_t;
#endif
