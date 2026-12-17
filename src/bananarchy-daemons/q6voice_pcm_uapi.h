/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef BANANARCHY_Q6VOICE_PCM_UAPI_H
#define BANANARCHY_Q6VOICE_PCM_UAPI_H

#include <stdint.h>
#include <sys/ioctl.h>

#define Q6VOICE_PCM_DEV_PATH "/dev/q6voice_pcm"

#define Q6VOICE_PCM_MODE_RX_TAP      1U
#define Q6VOICE_PCM_MODE_FULL_DUPLEX 2U

#define Q6VOICE_DIR_RX 0U
#define Q6VOICE_DIR_TX 1U

#define Q6VOICE_PCM_MAX_SAMPLES 320U

struct q6voice_pcm_cfg {
  uint32_t mode;
  uint32_t tx_rate;
  uint32_t rx_rate;
  uint32_t bypass_ecns;
};

struct q6voice_pcm_status {
  uint32_t version;
  uint32_t call_active;
  uint32_t ivpcm_active;
  uint32_t mode;
  uint32_t bypass_ecns;
  uint32_t tx_notify_cnt;
  uint32_t rx_notify_cnt;
  uint32_t err_notify_cnt;
  uint32_t tx_underrun_cnt;
  uint32_t rx_underrun_cnt;
  uint32_t cap_overrun_cnt;
  int32_t last_err;
};

struct q6voice_pcm_frame {
  uint32_t dir;
  uint32_t seq;
  uint16_t bytes;
  uint16_t rate;
  int16_t samples[Q6VOICE_PCM_MAX_SAMPLES];
};

#define Q6VOICE_PCM_IOC_GET_STATUS _IOR('Q', 1, struct q6voice_pcm_status)
#define Q6VOICE_PCM_IOC_START      _IOW('Q', 2, struct q6voice_pcm_cfg)
#define Q6VOICE_PCM_IOC_STOP       _IO('Q', 3)
#define Q6VOICE_PCM_IOC_SET_BYPASS _IOW('Q', 4, uint32_t)

#endif /* BANANARCHY_Q6VOICE_PCM_UAPI_H */
