/*
 * liblapse - Reference Integration Adapter: Low-End ARMv7 Smartphones (Cortex-A7 + NEON)
 *   - Qualcomm MSM8905 (Snapdragon 205, Dual Cortex-A7 @ 1.1 GHz, KaiOS / Linux TinyALSA)
 *   - MediaTek MT6572   (Dual Cortex-A7 @ 1.2 GHz, Android AudioHAL / TinyALSA)
 *
 * Demonstrates zero-malloc static allocation combining:
 *   - Standard TX (100% wire-compatible with MT6261M / SC6531E RTOS counterparts)
 *   - Tier-2C Neural RX decoder (lapse_t2c_rx_process_wb_20ms, NEON int8x8 -> int32x4)
 *
 * Compile example (arm-linux-gnueabihf / Android NDK clang):
 *   gcc -std=c99 -O2 -mcpu=cortex-a7 -mfpu=neon -mfloat-abi=hard \
 *       -DLAPSE_TARGET_ARMV7_SMARTPHONE -Iliblapse/include \
 *       liblapse/port/port_armv7_smartphone.c build/liblapse_t2c.a build/liblapse.a -lpthread -o lapse_sm
 */

#ifdef LAPSE_TARGET_ARMV7_SMARTPHONE

#include "lapse.h"
#include "lapse_t2c.h"
#include <pthread.h>
#include <string.h>
#include <tinyalsa/asoundlib.h>

/* All runtime state statically allocated (7,376 B session + 728 B Tier-2C, 0 malloc) */
static lapse_session_t g_lapse_sess;
static lapse_t2c_t     g_lapse_t2c;

static struct pcm *g_pcm_mic  = NULL;
static struct pcm *g_pcm_tx   = NULL;
static struct pcm *g_pcm_rx   = NULL;
static struct pcm *g_pcm_spk  = NULL;

static pthread_t        g_tx_thread;
static pthread_t        g_rx_thread;
static pthread_mutex_t  g_sess_mtx = PTHREAD_MUTEX_INITIALIZER;
static volatile int     g_call_active = 0;

/* TX thread (~8.5 MIPS on Cortex-A7, < 1% of one 1.1 GHz MSM8905 / 1.2 GHz MT6572 core) */
static void *armv7_tx_worker(void *arg)
{
    (void)arg;
    int16_t mic_pcm[LAPSE_FRAME_SAMPLES];
    int16_t line_tx_pcm[LAPSE_FRAME_SAMPLES];

    while (g_call_active) {
        if (pcm_read(g_pcm_mic, mic_pcm, sizeof(mic_pcm)) != 0) {
            memset(mic_pcm, 0, sizeof(mic_pcm));
        }
        pthread_mutex_lock(&g_sess_mtx);
        lapse_tx_process_20ms(&g_lapse_sess, mic_pcm, line_tx_pcm);
        pthread_mutex_unlock(&g_sess_mtx);

        if (pcm_write(g_pcm_tx, line_tx_pcm, sizeof(line_tx_pcm)) != 0) {
            break;
        }
    }
    return NULL;
}

/* RX thread (~15-18 MMAC/s Tier-2C v4 16 kHz WB NEON + OLA MBE synthesis) */
static void *armv7_rx_worker(void *arg)
{
    (void)arg;
    int16_t line_rx_pcm[LAPSE_FRAME_SAMPLES];
    int16_t spk_pcm[LAPSE_T2C_WB_FRAME_SAMPLES];

    while (g_call_active) {
        if (pcm_read(g_pcm_rx, line_rx_pcm, sizeof(line_rx_pcm)) != 0) {
            memset(line_rx_pcm, 0, sizeof(line_rx_pcm));
        }
        pthread_mutex_lock(&g_sess_mtx);
        lapse_t2c_rx_process_wb_20ms(&g_lapse_sess, &g_lapse_t2c, line_rx_pcm, spk_pcm);
        pthread_mutex_unlock(&g_sess_mtx);

        if (pcm_write(g_pcm_spk, spk_pcm, sizeof(spk_pcm)) != 0) {
            break;
        }
    }
    return NULL;
}

int lapse_armv7_start_call(
    const lapse_config_t *cfg,
    unsigned int card,
    unsigned int mic_dev,
    unsigned int tx_dev,
    unsigned int rx_dev,
    unsigned int spk_dev,
    uint8_t enable_t2c)
{
    struct pcm_config pcfg;
    memset(&pcfg, 0, sizeof(pcfg));
    pcfg.channels = 1U;
    pcfg.rate = LAPSE_FS_HZ;
    pcfg.period_size = LAPSE_FRAME_SAMPLES;
    pcfg.period_count = 4U;
    pcfg.format = PCM_FORMAT_S16_LE;

    struct pcm_config spk_pcfg = pcfg;
    spk_pcfg.rate = LAPSE_T2C_WB_FS_HZ;
    spk_pcfg.period_size = LAPSE_T2C_WB_FRAME_SAMPLES;

    /* Note: Disable AudioHAL/mixer uplink NS/AGC/EC on MSM8905/MT6572 voice path before TX (LAPSE v2.1: 266.7/500/1200 bps SFIM-4/DF-SFIM-5) */
    lapse_session_init(&g_lapse_sess, cfg);
    lapse_t2c_init(&g_lapse_t2c);
    lapse_t2c_set_enabled(&g_lapse_t2c, enable_t2c);

    g_pcm_mic = pcm_open(card, mic_dev, PCM_IN,  &pcfg);
    g_pcm_tx  = pcm_open(card, tx_dev,  PCM_OUT, &pcfg);
    g_pcm_rx  = pcm_open(card, rx_dev,  PCM_IN,  &pcfg);
    g_pcm_spk = pcm_open(card, spk_dev, PCM_OUT, &spk_pcfg);
    if (!pcm_is_ready(g_pcm_mic) || !pcm_is_ready(g_pcm_tx) ||
        !pcm_is_ready(g_pcm_rx)  || !pcm_is_ready(g_pcm_spk)) {
        return -1;
    }

    g_call_active = 1;
    pthread_create(&g_tx_thread, NULL, armv7_tx_worker, NULL);
    pthread_create(&g_rx_thread, NULL, armv7_rx_worker, NULL);
    return 0;
}

void lapse_armv7_stop_call(void)
{
    g_call_active = 0;
    pthread_join(g_tx_thread, NULL);
    pthread_join(g_rx_thread, NULL);
    if (g_pcm_mic) { pcm_close(g_pcm_mic); g_pcm_mic = NULL; }
    if (g_pcm_tx)  { pcm_close(g_pcm_tx);  g_pcm_tx  = NULL; }
    if (g_pcm_rx)  { pcm_close(g_pcm_rx);  g_pcm_rx  = NULL; }
    if (g_pcm_spk) { pcm_close(g_pcm_spk); g_pcm_spk = NULL; }
    lapse_memzero(&g_lapse_sess, sizeof(g_lapse_sess));
    lapse_memzero(&g_lapse_t2c,  sizeof(g_lapse_t2c));
}

#else
/* Empty translation unit guard when building on non-smartphone hosts */
typedef int lapse_port_armv7_smartphone_placeholder_t;
#endif
