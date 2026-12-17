#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/* Bananarchy event-driven IMS / VoLTE / VoWiFi / MBN orchestration daemon. */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common.h"
#include "ims_mbn.h"
#include "ims_qrtr.h"

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_reload = 0;
static volatile sig_atomic_t g_chld_pending = 0;
static int g_sig_pipe[2] = {-1, -1};

static struct ims_config g_cfg;
static struct ims_runtime_state g_state;
static struct ims_qrtr_ep g_qrtr;
static int g_qrtr_ready = 0;
static struct ims_qrtr_ep g_imsdcm;
static int g_imsdcm_ready = 0;
static uint16_t g_txn_id = 1;

static pid_t g_vowifi_pid = -1;
static char g_vowifi_running_mode[16] = "";
static char g_vowifi_running_ip[64] = "";
static char g_vowifi_running_pcscf[64] = "";
static int g_bearer_up = 0;
static int g_baseband_ims_set = 0;
static int g_ims_bound = 0;
static int g_imsa_bound = 0;
static int g_imsa_ind_reg = 0;
static int g_imsa_reg_state = 0;
static uint8_t g_imsdcm_pdp_id = 0;
static uint8_t g_imsdcm_next_pdp_id = 1;
static uint32_t g_pdc_token = 1;
static int64_t g_baseband_try_since_ms = 0;
static char g_pdc_loaded_id[64] = "";
static char g_dsd_apn_applied[64] = "";
static char g_auto_match_tried_plmn[24] = "";
static int g_volte_check_retries = 0;
static int g_vowifi_sync_retries = 0;
static int g_state_written_once = 0;
static int64_t g_pdc_settle_until_ms = 0;
static void close_qrtr(void);

static int64_t pdc_settle_ms(void) {
  const char *env = getenv("BANANARCHY_PDC_SETTLE_MS");
  if (env && *env) {
    int v = atoi(env);
    if (v < 0) v = 0;
    if (v > 10000) v = 10000;
    return (int64_t)v;
  }
  return 1200;
}

static void schedule_pdc_settle(void) {
  close_qrtr();
  g_baseband_ims_set = 0;
  g_volte_check_retries = 0;
  int64_t delay = pdc_settle_ms();
  g_pdc_settle_until_ms = (int64_t)now_ms() + delay;
}

static void wake_sig_pipe(void) {
  if (g_sig_pipe[1] >= 0) {
    char b = 1;
    ssize_t w = write(g_sig_pipe[1], &b, 1);
    (void)w;
  }
}

static void on_term_sig(int sig) {
  (void)sig;
  g_stop = 1;
  wake_sig_pipe();
}

static void on_hup_sig(int sig) {
  (void)sig;
  g_reload = 1;
  wake_sig_pipe();
}

static void on_chld_sig(int sig) {
  (void)sig;
  g_chld_pending = 1;
  wake_sig_pipe();
}

static uint16_t reserve_txns(uint16_t count) {
  if (count == 0U) {
    count = 1U;
  }
  if ((uint32_t)g_txn_id + (uint32_t)count > 65535U || g_txn_id == 0U) {
    g_txn_id = 1U;
  }
  uint16_t base = g_txn_id;
  g_txn_id = (uint16_t)(g_txn_id + count);
  if (g_txn_id == 0U) {
    g_txn_id = 1U;
  }
  return base;
}

static uint16_t next_txn(void) {
  return reserve_txns(1U);
}

static const char *ims_bearer_script(void) {
  const char *p = getenv("BANANARCHY_IMS_BEARER_SH");
  return (p && *p) ? p : "/usr/bin/bananarchy-ims-bearer.sh";
}

static const char *ims_vowifi_bin(void) {
  const char *p = getenv("BANANARCHY_VOWIFI_BIN");
  return (p && *p) ? p : "/usr/bin/bananarchy-vowifi";
}

static int run_bearer_cmd(const char *action, const char *apn, const char *ip_family,
                          uint32_t wds_profile, char *out_iface, size_t iface_cap,
                          char *out_ip, size_t ip_cap, int *out_ip_family,
                          char *out_pcscf, size_t pcscf_cap) {
  if (out_iface && iface_cap) out_iface[0] = '\0';
  if (out_ip && ip_cap) out_ip[0] = '\0';
  if (out_ip_family) *out_ip_family = 0;
  if (out_pcscf && pcscf_cap) out_pcscf[0] = '\0';
  const char *script = ims_bearer_script();
  if (access(script, X_OK) != 0) {
    return -1;
  }
  int pfd[2];
  if (pipe2(pfd, O_CLOEXEC) != 0) {
    return -1;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(pfd[0]);
    close(pfd[1]);
    return -1;
  }
  if (pid == 0) {
    close(pfd[0]);
    dup2(pfd[1], STDOUT_FILENO);
    close(pfd[1]);
    int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      if (devnull > 2) close(devnull);
    }
    const char *apn_arg = (apn && *apn) ? apn : "ims";
    const char *fam_arg = (ip_family && *ip_family) ? ip_family : "auto";
    char prof_buf[16];
    if (wds_profile > 0U) {
      snprintf(prof_buf, sizeof(prof_buf), "%u", (unsigned)wds_profile);
      execl(script, script, action, apn_arg, fam_arg, prof_buf, (char *)NULL);
    } else {
      execl(script, script, action, apn_arg, fam_arg, (char *)NULL);
    }
    _exit(127);
  }
  close(pfd[1]);
  char buf[1024];
  size_t off = 0;
  while (off + 1 < sizeof(buf)) {
    ssize_t r = read(pfd[0], buf + off, sizeof(buf) - 1 - off);
    if (r <= 0) {
      if (r < 0 && errno == EINTR) continue;
      break;
    }
    off += (size_t)r;
  }
  buf[off] = '\0';
  close(pfd[0]);

  int status = 0;
  if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    return -1;
  }

  int saw_fam = 0;
  char *line = buf;
  while (line && *line) {
    char *nl = strchr(line, '\n');
    if (nl) *nl = '\0';
    if (strncmp(line, "IFACE=", 6) == 0 && out_iface) {
      ims_str_copy(out_iface, iface_cap, line + 6);
    } else if (strncmp(line, "IP=", 3) == 0 && out_ip) {
      ims_str_copy(out_ip, ip_cap, line + 3);
    } else if (strncmp(line, "IP_FAMILY=", 10) == 0 && out_ip_family) {
      const char *fv = line + 10;
      *out_ip_family = (strcmp(fv, "6") == 0 || strcmp(fv, "ipv6") == 0) ? 1 : 0;
      saw_fam = 1;
    } else if (strncmp(line, "PCSCF=", 6) == 0 && out_pcscf) {
      ims_str_copy(out_pcscf, pcscf_cap, line + 6);
    }
    line = nl ? nl + 1 : NULL;
  }
  if (!saw_fam && out_ip_family && out_ip && strchr(out_ip, ':') != NULL) {
    *out_ip_family = 1;
  }
  return 0;
}

static void notify_ui_hooks(void) {
  if (getenv("BANANARCHY_IMS_NO_UI_NOTIFY")) {
    return;
  }
  if (access("/usr/share/sxmo/default_hooks/sxmo_hook_statusbar.sh", X_OK) == 0) {
    pid_t pid = fork();
    if (pid == 0) {
      int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
      if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > 2) close(devnull);
      }
      execl("/bin/sh", "sh", "-c",
            "PATH=\"$HOME/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:$PATH\" "
            "sxmo_hook_statusbar.sh modem >/dev/null 2>&1 || true",
            (char *)NULL);
      _exit(0);
    }
  }
}

static void clear_vowifi_running_meta(void) {
  g_vowifi_running_mode[0] = '\0';
  g_vowifi_running_ip[0] = '\0';
  g_vowifi_running_pcscf[0] = '\0';
}

static void stop_vowifi_child(void) {
  if (g_vowifi_pid <= 0) {
    return;
  }
  kill(g_vowifi_pid, SIGTERM);
  for (int i = 0; i < 20; i++) {
    int st = 0;
    pid_t w = waitpid(g_vowifi_pid, &st, WNOHANG);
    if (w == g_vowifi_pid || (w < 0 && errno == ECHILD)) {
      g_vowifi_pid = -1;
      clear_vowifi_running_meta();
      return;
    }
    usleep(50000);
  }
  kill(g_vowifi_pid, SIGKILL);
  (void)waitpid(g_vowifi_pid, NULL, 0);
  g_vowifi_pid = -1;
  clear_vowifi_running_meta();
}

static int start_vowifi_child(const char *mode, const char *iface, const char *local_ip,
                              const char *pcscf) {
  const char *bin = ims_vowifi_bin();
  if (access(bin, X_OK) != 0) {
    ims_str_copy(g_state.last_error, sizeof(g_state.last_error),
                 "bananarchy-vowifi binary missing");
    return -1;
  }
  const char *eff_ip = local_ip ? local_ip : "";
  const char *eff_pcscf = (pcscf && *pcscf) ? pcscf : g_cfg.pcscf_override;
  if (!eff_pcscf) {
    eff_pcscf = "";
  }
  if (g_vowifi_pid > 0) {
    if (strcmp(g_vowifi_running_mode, mode) == 0 &&
        strcmp(g_vowifi_running_ip, eff_ip) == 0 &&
        strcmp(g_vowifi_running_pcscf, eff_pcscf) == 0 &&
        kill(g_vowifi_pid, 0) == 0) {
      return 0;
    }
    stop_vowifi_child();
  }

  pid_t pid = fork();
  if (pid < 0) {
    return -1;
  }
  if (pid == 0) {
    char arg_mode[32];
    snprintf(arg_mode, sizeof(arg_mode), "--mode=%s", mode);
    if (iface && *iface) {
      setenv("BANANARCHY_IMS_NET_IFACE", iface, 1);
    }
    if (eff_ip[0]) {
      setenv("BANANARCHY_IMS_NET_IP", eff_ip, 1);
    }
    if (eff_pcscf[0]) {
      setenv("BANANARCHY_VOLTE_PCSCF", eff_pcscf, 1);
    }
    execl(bin, bin, arg_mode, (char *)NULL);
    _exit(127);
  }
  g_vowifi_pid = pid;
  g_vowifi_sync_retries = 0;
  ims_str_copy(g_vowifi_running_mode, sizeof(g_vowifi_running_mode), mode);
  ims_str_copy(g_vowifi_running_ip, sizeof(g_vowifi_running_ip), eff_ip);
  ims_str_copy(g_vowifi_running_pcscf, sizeof(g_vowifi_running_pcscf), eff_pcscf);
  return 0;
}

static void sync_vowifi_child_status(void) {
  if (g_vowifi_pid <= 0) {
    return;
  }
  char sock_path[PATH_MAX];
  ims_state_file_path(sock_path, sizeof(sock_path), "vowifi.sock");
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return;
  }
  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  if (strlen(sock_path) >= sizeof(addr.sun_path)) {
    close(fd);
    return;
  }
  memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1);
  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    close(fd);
    return;
  }
  const char *q = "STATUS\n";
  if (write(fd, q, strlen(q)) <= 0) {
    close(fd);
    return;
  }
  struct pollfd pfd;
  pfd.fd = fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  char rsp[512];
  rsp[0] = '\0';
  if (poll(&pfd, 1, 250) > 0) {
    ssize_t n = read(fd, rsp, sizeof(rsp) - 1);
    if (n > 0) {
      rsp[n] = '\0';
      const char *reg = strstr(rsp, "registered=");
      const char *ipv6 = strstr(rsp, "ipv6=");
      const char *pcscf = strstr(rsp, "pcscf=");
      const char *tun = strstr(rsp, "tun_ip=");
      const char *epdg = strstr(rsp, "epdg=");
      int is_reg = reg ? atoi(reg + 11) : 0;
      if (strcmp(g_vowifi_running_mode, "vowifi") == 0) {
        g_state.vowifi_registered = is_reg;
        if (ipv6) g_state.vowifi_ipv6_epdg = atoi(ipv6 + 5);
      } else if (strcmp(g_vowifi_running_mode, "volte") == 0) {
        g_state.volte_registered = is_reg;
      }
      if (pcscf) {
        char tmp[64];
        size_t i = 0;
        while (pcscf[6 + i] && !isspace((unsigned char)pcscf[6 + i]) && i + 1 < sizeof(tmp)) {
          tmp[i] = pcscf[6 + i];
          i++;
        }
        tmp[i] = '\0';
        ims_str_copy(g_state.pcscf_addr, sizeof(g_state.pcscf_addr), tmp);
      }
      if (tun) {
        char tmp[64];
        size_t i = 0;
        while (tun[7 + i] && !isspace((unsigned char)tun[7 + i]) && i + 1 < sizeof(tmp)) {
          tmp[i] = tun[7 + i];
          i++;
        }
        tmp[i] = '\0';
        ims_str_copy(g_state.tun_ip, sizeof(g_state.tun_ip), tmp);
      }
      if (epdg) {
        char tmp[128];
        size_t i = 0;
        while (epdg[5 + i] && !isspace((unsigned char)epdg[5 + i]) && i + 1 < sizeof(tmp)) {
          tmp[i] = epdg[5 + i];
          i++;
        }
        tmp[i] = '\0';
        ims_str_copy(g_state.epdg_host, sizeof(g_state.epdg_host), tmp);
      }
    }
  }
  close(fd);
}

static int ensure_qrtr(void) {
  if (!g_qrtr_ready || g_qrtr.fd < 0) {
    if (ims_qrtr_open(&g_qrtr) != 0) {
      g_qrtr_ready = 0;
      return -1;
    }
    g_qrtr_ready = 1;
  }
  return 0;
}

static void close_qrtr(void) {
  if (g_qrtr_ready || g_qrtr.fd >= 0) {
    ims_qrtr_close(&g_qrtr);
    g_qrtr_ready = 0;
  }
  g_ims_bound = 0;
  g_imsa_bound = 0;
  g_imsa_ind_reg = 0;
}

static void ensure_ims_bound(void) {
  if (!g_ims_bound && ensure_qrtr() == 0) {
    /* QMI_IMS_BIND (0x0098) requires binding=0 on MSM8909 IMSS; 1/2 give InvalidOperation. */
    if (ims_qmi_ims_bind(&g_qrtr, next_txn(), 0U) == 0) {
      g_ims_bound = 1;
    }
  }
}

static void ensure_imsa_bound(void) {
  if (ensure_qrtr() != 0) {
    return;
  }
  if (!g_imsa_bound) {
    if (ims_qmi_imsa_bind(&g_qrtr, reserve_txns(2U), 0U) == 0) {
      g_imsa_bound = 1;
    }
  }
  if (!g_imsa_ind_reg) {
    if (ims_qmi_imsa_register_ind(&g_qrtr, next_txn(), 1, 1) == 0) {
      g_imsa_ind_reg = 1;
    }
  }
}

static int is_wifi_rat_parked(void) {
  const char *rdir = getenv("BANANARCHY_POWER_RUNDIR");
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "%s/rat_parked",
           (rdir && *rdir) ? rdir : "/run/bananarchy-power-policy");
  return access(path, F_OK) == 0;
}

static int ims_state_equal(const struct ims_runtime_state *a,
                           const struct ims_runtime_state *b) {
  return strcmp(a->volte_mode, b->volte_mode) == 0 &&
         strcmp(a->volte_backend, b->volte_backend) == 0 &&
         a->volte_active == b->volte_active &&
         a->volte_registered == b->volte_registered &&
         a->volte_capable == b->volte_capable &&
         a->network_4g_only == b->network_4g_only &&
         strcmp(a->access_tech, b->access_tech) == 0 &&
         strcmp(a->vowifi_mode, b->vowifi_mode) == 0 &&
         a->vowifi_active == b->vowifi_active &&
         a->vowifi_registered == b->vowifi_registered &&
         a->vowifi_ipv6_epdg == b->vowifi_ipv6_epdg &&
         a->vowifi_sim == b->vowifi_sim &&
         strcmp(a->active_mbn, b->active_mbn) == 0 &&
         strcmp(a->mbn_description, b->mbn_description) == 0 &&
         strcmp(a->mbn_version, b->mbn_version) == 0 &&
         strcmp(a->epdg_host, b->epdg_host) == 0 &&
         strcmp(a->pcscf_addr, b->pcscf_addr) == 0 &&
         strcmp(a->tun_ip, b->tun_ip) == 0 &&
         strcmp(a->tun_iface, b->tun_iface) == 0 &&
         strcmp(a->ims_apn_iface, b->ims_apn_iface) == 0 &&
         strcmp(a->ims_apn_ip, b->ims_apn_ip) == 0 &&
         strcmp(a->mcc, b->mcc) == 0 &&
         strcmp(a->mnc, b->mnc) == 0 &&
         strcmp(a->last_error, b->last_error) == 0;
}

static void ensure_imsdcm(void) {
  if (!g_imsdcm_ready || g_imsdcm.fd < 0) {
    if (ims_qrtr_open(&g_imsdcm) == 0) {
      g_imsdcm_ready = 1;
      (void)ims_qrtr_register_server(&g_imsdcm, IMS_QMI_SVC_IMSDCM, 1);
    }
  }
}

static void close_imsdcm(void) {
  if (g_imsdcm_ready || g_imsdcm.fd >= 0) {
    ims_qrtr_close(&g_imsdcm);
    g_imsdcm_ready = 0;
  }
}

static int is_wifi_connected(void) {
  const char *mock_wifi = getenv("BANANARCHY_VOWIFI_WIFI_UP");
  if (mock_wifi && *mock_wifi) {
    return (strcmp(mock_wifi, "1") == 0) ? 1 : 0;
  }
  char opstate[32] = "";
  if (read_first_line("/sys/class/net/wlan0/operstate", opstate, sizeof(opstate)) == 0 &&
      strncmp(opstate, "up", 2) == 0) {
    return 1;
  }
  return 0;
}

static void detect_network_state(int *out_4g_only, char *out_tech, size_t tech_cap,
                                 char *out_mcc, char *out_mnc) {
  *out_4g_only = 0;
  ims_str_copy(out_tech, tech_cap, "unknown");
  out_mcc[0] = '\0';
  out_mnc[0] = '\0';

  const char *mock_tech = getenv("BANANARCHY_MOCK_ACCESS_TECH");
  if (mock_tech && *mock_tech) {
    ims_str_copy(out_tech, tech_cap, mock_tech);
    if (strcmp(mock_tech, "lte-only") == 0 || strcmp(mock_tech, "lte") == 0) {
      *out_4g_only = 1;
    }
    const char *mmcc = getenv("BANANARCHY_MOCK_MCC");
    const char *mmnc = getenv("BANANARCHY_MOCK_MNC");
    if (mmcc) ims_str_copy(out_mcc, 8, mmcc);
    if (mmnc) ims_str_copy(out_mnc, 8, mmnc);
    return;
  }

  if (ensure_qrtr() == 0) {
    int reg = 0, lte_only = 0, has_cs = 0;
    if (ims_qmi_nas_get_serving(&g_qrtr, reserve_txns(2U), &reg, &lte_only, &has_cs,
                                out_tech, tech_cap, out_mcc, out_mnc) == 0) {
      *out_4g_only = lte_only;
      return;
    }
  }
}

static int pdc_lock_acquire(int *out_fd) {
  if (out_fd) *out_fd = -1;
  (void)ims_mkdir_p(ims_state_dir(), 0755);
  char lock_path[PATH_MAX];
  ims_state_file_path(lock_path, sizeof(lock_path), "pdc.lock");
  int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
  if (fd < 0) {
    return -1;
  }
  while (flock(fd, LOCK_EX) < 0) {
    if (errno == EINTR) continue;
    close(fd);
    return -1;
  }
  if (out_fd) *out_fd = fd;
  return 0;
}

static void pdc_lock_release(int fd) {
  if (fd >= 0) {
    (void)flock(fd, LOCK_UN);
    close(fd);
  }
}

static int pdc_open_ep(struct ims_qrtr_ep *ep, struct ims_qrtr_addr *pdc_addr, int timeout_ms) {
  memset(ep, 0, sizeof(*ep));
  ep->fd = -1;
  if (ims_qrtr_open(ep) != 0) {
    return -1;
  }
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_PDC, 0, timeout_ms, pdc_addr) != 0) {
    ims_qrtr_close(ep);
    return -1;
  }
  return 0;
}

static int pdc_wait_ind_ok_ex(struct ims_qrtr_ep *ep, const struct ims_qrtr_addr *pdc_addr,
                              uint16_t msg_id, uint32_t expected_token, int have_token,
                              int timeout_ms, int require_ind, uint8_t *out_frame_reset,
                              char *out_active_id, size_t active_cap, uint16_t *out_err) {
  if (out_frame_reset) {
    *out_frame_reset = 0;
  }
  if (out_active_id && active_cap) {
    out_active_id[0] = '\0';
  }
  if (out_err) {
    *out_err = 0U;
  }
  int64_t deadline = (int64_t)now_ms() + (int64_t)(timeout_ms > 0 ? timeout_ms : 0);
  for (int tries = 0; tries < 16; tries++) {
    int64_t rem64 = deadline - (int64_t)now_ms();
    int rem = (rem64 > 0) ? (int)rem64 : 0;
    if (rem <= 0 && tries > 0) {
      break;
    }
    uint8_t ind[512];
    size_t ilen = 0;
    if (ims_qmi_wait_ind_from(ep, pdc_addr, msg_id, rem, ind, sizeof(ind), &ilen) != 0 ||
        ilen < 7) {
      return require_ind ? -1 : 0;
    }
    uint16_t tlen = ims_qmi_get_le16(ind + 5);
    if (7U + (size_t)tlen > ilen) {
      return -1;
    }
    const uint8_t *tlvs = ind + 7;
    if (have_token) {
      uint16_t tl = 0;
      const uint8_t *tv = ims_qmi_tlv_find(tlvs, tlen, 0x10U, &tl);
      if (tv && tl >= 4 && ims_qmi_get_le32(tv) != expected_token) {
        continue;
      }
    }
    uint16_t fl = 0;
    const uint8_t *fr = ims_qmi_tlv_find(tlvs, tlen, 0x13U, &fl);
    if (fr && fl >= 1 && out_frame_reset) {
      *out_frame_reset = fr[0];
    }
    if (out_active_id && active_cap > 1) {
      uint16_t al = 0;
      const uint8_t *av = ims_qmi_tlv_find(tlvs, tlen, 0x11U, &al);
      if (av && al >= 2) {
        size_t idlen = av[0];
        if (1U + idlen <= (size_t)al) {
          if (idlen >= active_cap) idlen = active_cap - 1U;
          memcpy(out_active_id, av + 1, idlen);
          out_active_id[idlen] = '\0';
        }
      }
    }
    uint16_t rl = 0;
    const uint8_t *rv = ims_qmi_tlv_find(tlvs, tlen, 0x01U, &rl);
    if (rv && rl >= 2) {
      uint16_t err = ims_qmi_get_le16(rv);
      if (out_err) *out_err = err;
      if (err != 0U) {
        return -1;
      }
    }
    return 0;
  }
  return require_ind ? -1 : 0;
}

static void pdc_get_selected(struct ims_qrtr_ep *ep, const struct ims_qrtr_addr *pdc_addr,
                             char *out_active, size_t active_cap,
                             int *out_has_active, int *out_known) {
  if (out_active && active_cap) out_active[0] = '\0';
  if (out_has_active) *out_has_active = 0;
  if (out_known) *out_known = 0;
  if (!ep || ep->fd < 0 || !pdc_addr) {
    return;
  }
  uint8_t tlv[32];
  size_t toff = 0;
  uint8_t ctype[4], tok[4];
  uint32_t tok_val = g_pdc_token++;
  ims_qmi_put_le32(ctype, 1U); /* QMI_PDC_CONFIGURATION_TYPE_SOFTWARE */
  ims_qmi_put_le32(tok, tok_val);
  (void)ims_qmi_tlv_add(tlv, sizeof(tlv), &toff, 0x01U, ctype, 4);
  (void)ims_qmi_tlv_add(tlv, sizeof(tlv), &toff, 0x10U, tok, 4);

  uint8_t rsp[512];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, pdc_addr, next_txn(), IMS_QMI_PDC_GET_SELECTED_CONFIG,
                       tlv, toff, 250, rsp, sizeof(rsp), &rlen) != 0 ||
      ims_qmi_check_result(rsp, rlen, NULL) != 0) {
    return;
  }
  char act_id[65] = "";
  uint16_t ind_err = 0U;
  int irc = pdc_wait_ind_ok_ex(ep, pdc_addr, IMS_QMI_PDC_GET_SELECTED_CONFIG,
                               tok_val, 1, 250, 1, NULL, act_id, sizeof(act_id), &ind_err);
  if (irc == 0) {
    if (out_known) *out_known = 1;
    if (act_id[0]) {
      if (out_has_active) *out_has_active = 1;
      if (out_active && active_cap) ims_str_copy(out_active, active_cap, act_id);
    }
  } else if (ind_err != 0U) {
    /* Modem responded with empty/unprovisioned active selection. */
    if (out_known) *out_known = 1;
    if (out_has_active) *out_has_active = 0;
  }
}

static void pdc_deactivate_active(struct ims_qrtr_ep *ep, const struct ims_qrtr_addr *pdc_addr) {
  if (!ep || ep->fd < 0 || !pdc_addr) {
    return;
  }
  uint8_t tlvs[32];
  size_t toff = 0;
  uint8_t ctype[4], tok[4];
  uint32_t tok_val = g_pdc_token++;
  ims_qmi_put_le32(ctype, 1U);
  ims_qmi_put_le32(tok, tok_val);
  (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &toff, 0x01U, ctype, 4);
  (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &toff, 0x10U, tok, 4);
  uint8_t rsp[512];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, pdc_addr, next_txn(), IMS_QMI_PDC_DEACTIVATE_CONFIG,
                       tlvs, toff, 800, rsp, sizeof(rsp), &rlen) == 0 &&
      ims_qmi_check_result(rsp, rlen, NULL) == 0) {
    (void)pdc_wait_ind_ok_ex(ep, pdc_addr, IMS_QMI_PDC_DEACTIVATE_CONFIG,
                             tok_val, 1, 800, 0, NULL, NULL, 0, NULL);
  }
}

static int pdc_select_and_activate(struct ims_qrtr_ep *ep, const struct ims_qrtr_addr *pdc_addr,
                                   const char *id, int *out_did_activate) {
  if (out_did_activate) *out_did_activate = 0;
  if (!ep || ep->fd < 0 || !pdc_addr || !id || !*id) {
    return -1;
  }
  char cur_active[65] = "";
  int has_active = 0, known = 0;
  pdc_get_selected(ep, pdc_addr, cur_active, sizeof(cur_active), &has_active, &known);
  if (known && has_active && strcmp(cur_active, id) == 0) {
    ims_str_copy(g_pdc_loaded_id, sizeof(g_pdc_loaded_id), id);
    return 0;
  }
  if (known && has_active && strcmp(cur_active, id) != 0) {
    pdc_deactivate_active(ep, pdc_addr);
  }

  uint8_t tlv[128];
  size_t toff = 0;
  /* QMI_PDC_SET_SELECTED_CONFIG TLV 0x01 (Type With Id v2): u32 config_type + u8 id_len + id */
  uint8_t sel[96];
  size_t idlen = strlen(id);
  if (idlen > 64) idlen = 64;
  ims_qmi_put_le32(sel, 1U); /* QMI_PDC_CONFIGURATION_TYPE_SOFTWARE */
  sel[4] = (uint8_t)idlen;
  memcpy(sel + 5, id, idlen);
  (void)ims_qmi_tlv_add(tlv, sizeof(tlv), &toff, 0x01U, sel, (uint16_t)(5U + idlen));
  uint8_t tok[4];
  uint32_t sel_tok = g_pdc_token++;
  ims_qmi_put_le32(tok, sel_tok);
  (void)ims_qmi_tlv_add(tlv, sizeof(tlv), &toff, 0x10U, tok, 4);

  uint8_t rsp[512];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, pdc_addr, next_txn(), IMS_QMI_PDC_SET_SELECTED_CONFIG,
                       tlv, toff, 1200, rsp, sizeof(rsp), &rlen) != 0 ||
      ims_qmi_check_result(rsp, rlen, NULL) != 0 ||
      pdc_wait_ind_ok_ex(ep, pdc_addr, IMS_QMI_PDC_SET_SELECTED_CONFIG,
                         sel_tok, 1, 1200, 0, NULL, NULL, 0, NULL) != 0) {
    return -1;
  }

  uint8_t act_tlv[32];
  size_t aoff = 0;
  uint8_t ctype[4];
  uint32_t act_tok = g_pdc_token++;
  ims_qmi_put_le32(ctype, 1U); /* SOFTWARE */
  (void)ims_qmi_tlv_add(act_tlv, sizeof(act_tlv), &aoff, 0x01U, ctype, 4);
  ims_qmi_put_le32(tok, act_tok);
  (void)ims_qmi_tlv_add(act_tlv, sizeof(act_tlv), &aoff, 0x10U, tok, 4);
  if (ims_qmi_transact(ep, pdc_addr, next_txn(), IMS_QMI_PDC_ACTIVATE_CONFIG,
                       act_tlv, aoff, 1500, rsp, sizeof(rsp), &rlen) != 0 ||
      ims_qmi_check_result(rsp, rlen, NULL) != 0 ||
      pdc_wait_ind_ok_ex(ep, pdc_addr, IMS_QMI_PDC_ACTIVATE_CONFIG,
                         act_tok, 1, 1500, 0, NULL, NULL, 0, NULL) != 0) {
    return -1;
  }
  if (out_did_activate) *out_did_activate = 1;
  return 0;
}

static int pdc_send_load_and_select(const struct ims_mbn_info *info, int activate_now,
                                    int *out_did_activate) {
  if (out_did_activate) *out_did_activate = 0;
  if (!info || !info->valid || !info->is_sw_config) {
    return -1;
  }

  int lock_fd = -1;
  (void)pdc_lock_acquire(&lock_fd);

  struct ims_qrtr_ep pdc_ep;
  struct ims_qrtr_addr pdc_addr;
  if (pdc_open_ep(&pdc_ep, &pdc_addr, 400) != 0) {
    pdc_lock_release(lock_fd);
    return -1;
  }

  if (activate_now) {
    char cur_active[65] = "";
    int has_active = 0, known = 0;
    pdc_get_selected(&pdc_ep, &pdc_addr, cur_active, sizeof(cur_active), &has_active, &known);
    if (known && has_active && strcmp(cur_active, info->id) == 0) {
      ims_str_copy(g_pdc_loaded_id, sizeof(g_pdc_loaded_id), info->id);
      ims_qrtr_close(&pdc_ep);
      pdc_lock_release(lock_fd);
      return 0;
    }
  }

  int fd = open(info->path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    ims_qrtr_close(&pdc_ep);
    pdc_lock_release(lock_fd);
    return -1;
  }
  uint8_t *file_buf = (uint8_t *)malloc(info->file_size);
  if (!file_buf) {
    close(fd);
    ims_qrtr_close(&pdc_ep);
    pdc_lock_release(lock_fd);
    return -1;
  }
  size_t off = 0;
  while (off < info->file_size) {
    ssize_t r = read(fd, file_buf + off, info->file_size - off);
    if (r <= 0) {
      if (r < 0 && errno == EINTR) continue;
      break;
    }
    off += (size_t)r;
  }
  close(fd);
  if (off != info->file_size) {
    free(file_buf);
    ims_qrtr_close(&pdc_ep);
    pdc_lock_release(lock_fd);
    return -1;
  }

  /* Stream in 1024-byte QMI_PDC_LOAD_CONFIG (0x0026) chunks using libqmi single TLV 0x01. */
  const size_t chunk_sz = 1024;
  size_t sent = 0;
  int rc = 0;
  int reset_used = 0;
  size_t idlen = strlen(info->id);
  if (idlen > 64) idlen = 64;
  while (sent < off) {
    size_t n = off - sent;
    if (n > chunk_sz) n = chunk_sz;

    uint8_t tlv[1280];
    size_t toff = 0;
    /* TLV 0x01 Config Chunk: u32 config_type + u8 id_len + id + u32 total_size + u16 chunk_len + data */
    uint8_t chunk_val[1152];
    size_t coff = 0;
    ims_qmi_put_le32(chunk_val + coff, 1U); /* QMI_PDC_CONFIGURATION_TYPE_SOFTWARE */
    coff += 4U;
    chunk_val[coff++] = (uint8_t)idlen;
    memcpy(chunk_val + coff, info->id, idlen);
    coff += idlen;
    ims_qmi_put_le32(chunk_val + coff, (uint32_t)off);
    coff += 4U;
    ims_qmi_put_le16(chunk_val + coff, (uint16_t)n);
    coff += 2U;
    memcpy(chunk_val + coff, file_buf + sent, n);
    coff += n;
    (void)ims_qmi_tlv_add(tlv, sizeof(tlv), &toff, 0x01U, chunk_val, (uint16_t)coff);

    uint8_t tok[4];
    uint32_t load_tok = g_pdc_token++;
    ims_qmi_put_le32(tok, load_tok);
    (void)ims_qmi_tlv_add(tlv, sizeof(tlv), &toff, 0x10U, tok, 4);

    uint8_t rsp[512];
    size_t rlen = 0;
    uint8_t frame_reset = 0;
    if (ims_qmi_transact(&pdc_ep, &pdc_addr, next_txn(), IMS_QMI_PDC_LOAD_CONFIG,
                         tlv, toff, 1500, rsp, sizeof(rsp), &rlen) != 0 ||
        ims_qmi_check_result(rsp, rlen, NULL) != 0) {
      rc = -1;
      break;
    }
    if (pdc_wait_ind_ok_ex(&pdc_ep, &pdc_addr, IMS_QMI_PDC_LOAD_CONFIG,
                           load_tok, 1, 2000, 1, &frame_reset, NULL, 0, NULL) != 0) {
      if (frame_reset && !reset_used) {
        sent = 0;
        reset_used = 1;
        continue;
      }
      rc = -1;
      break;
    }
    if (frame_reset && !reset_used && sent + n < off) {
      sent = 0;
      reset_used = 1;
      continue;
    }
    sent += n;
  }
  free(file_buf);
  if (rc != 0) {
    ims_qrtr_close(&pdc_ep);
    pdc_lock_release(lock_fd);
    return -1;
  }
  ims_str_copy(g_pdc_loaded_id, sizeof(g_pdc_loaded_id), info->id);

  if (!activate_now) {
    ims_qrtr_close(&pdc_ep);
    pdc_lock_release(lock_fd);
    return 0;
  }
  int s_rc = pdc_select_and_activate(&pdc_ep, &pdc_addr, info->id, out_did_activate);
  ims_qrtr_close(&pdc_ep);
  pdc_lock_release(lock_fd);
  return s_rc;
}

static int pdc_select_only(const char *id, int *out_did_activate) {
  if (out_did_activate) *out_did_activate = 0;
  if (!id || !*id) {
    return -1;
  }
  int lock_fd = -1;
  (void)pdc_lock_acquire(&lock_fd);
  struct ims_qrtr_ep pdc_ep;
  struct ims_qrtr_addr pdc_addr;
  if (pdc_open_ep(&pdc_ep, &pdc_addr, 400) != 0) {
    pdc_lock_release(lock_fd);
    return -1;
  }
  int rc = pdc_select_and_activate(&pdc_ep, &pdc_addr, id, out_did_activate);
  ims_qrtr_close(&pdc_ep);
  pdc_lock_release(lock_fd);
  return rc;
}

static void pdc_delete_or_reset(const char *id, int is_reset) {
  int lock_fd = -1;
  (void)pdc_lock_acquire(&lock_fd);
  struct ims_qrtr_ep pdc_ep;
  struct ims_qrtr_addr pdc_addr;
  if (pdc_open_ep(&pdc_ep, &pdc_addr, 300) != 0) {
    pdc_lock_release(lock_fd);
    return;
  }
  uint8_t rsp[512];
  size_t rlen = 0;
  if (is_reset) {
    pdc_deactivate_active(&pdc_ep, &pdc_addr);
    (void)ims_qmi_transact(&pdc_ep, &pdc_addr, next_txn(), IMS_QMI_PDC_RESET,
                           NULL, 0, 800, rsp, sizeof(rsp), &rlen);
  } else if (id && *id) {
    uint8_t tlvs[128];
    size_t toff = 0;
    uint8_t ctype[4], tok[4], idbuf[80];
    uint32_t del_tok = g_pdc_token++;
    size_t idlen = strlen(id);
    if (idlen > 64) idlen = 64;
    ims_qmi_put_le32(ctype, 1U);
    ims_qmi_put_le32(tok, del_tok);
    idbuf[0] = (uint8_t)idlen;
    memcpy(idbuf + 1, id, idlen);
    (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &toff, 0x01U, ctype, 4);
    (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &toff, 0x10U, tok, 4);
    (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &toff, 0x11U, idbuf, (uint16_t)(1U + idlen));
    if (ims_qmi_transact(&pdc_ep, &pdc_addr, next_txn(), IMS_QMI_PDC_DELETE_CONFIG,
                         tlvs, toff, 800, rsp, sizeof(rsp), &rlen) == 0 &&
        ims_qmi_check_result(rsp, rlen, NULL) == 0) {
      (void)pdc_wait_ind_ok_ex(&pdc_ep, &pdc_addr, IMS_QMI_PDC_DELETE_CONFIG,
                               del_tok, 1, 800, 0, NULL, NULL, 0, NULL);
    }
  }
  ims_qrtr_close(&pdc_ep);
  pdc_lock_release(lock_fd);
}

static void sync_mbn_metadata(void) {
  if (!g_cfg.active_mbn[0]) {
    g_state.active_mbn[0] = '\0';
    g_state.mbn_description[0] = '\0';
    g_state.mbn_version[0] = '\0';
    return;
  }
  ims_str_copy(g_state.active_mbn, sizeof(g_state.active_mbn), g_cfg.active_mbn);
  char p[PATH_MAX];
  snprintf(p, sizeof(p), "%s/%s.mbn", ims_profiles_dir(), g_cfg.active_mbn);
  struct ims_mbn_info info;
  if (ims_mbn_inspect_file(p, &info) == 0 && info.valid) {
    ims_str_copy(g_state.mbn_description, sizeof(g_state.mbn_description), info.description);
    ims_str_copy(g_state.mbn_version, sizeof(g_state.mbn_version), info.version_str);
  }
}

static int is_airplane_mode(void) {
  return access("/run/bananarchy/airplane-mode", F_OK) == 0;
}

static int is_cell_off_mode(void) {
  return access("/run/bananarchy/cell-off", F_OK) == 0;
}

static void reconcile_all(int is_wlan_net_event) {
  struct ims_runtime_state prev = g_state;
  ims_config_load(&g_cfg, NULL);
  ims_str_copy(g_state.volte_mode, sizeof(g_state.volte_mode), g_cfg.volte_mode);
  ims_str_copy(g_state.vowifi_mode, sizeof(g_state.vowifi_mode), g_cfg.vowifi_mode);
  g_state.vowifi_sim = g_cfg.ims_sim_slot;

  int airplane_on = is_airplane_mode();
  int cell_off = airplane_on || is_cell_off_mode();
  int both_off = airplane_on ||
                 (strcmp(g_cfg.volte_mode, "off") == 0 &&
                  strcmp(g_cfg.vowifi_mode, "off") == 0);
  int both_auto_idle = (!cell_off) &&
                        strcmp(g_cfg.volte_mode, "auto") == 0 &&
                        strcmp(g_cfg.vowifi_mode, "auto") == 0 &&
                        !g_state.volte_active && !g_state.vowifi_active &&
                        (is_wlan_net_event || is_wifi_rat_parked());

  int network_4g_only = 0;
  char tech[32], mcc[8], mnc[8];
  mcc[0] = '\0';
  mnc[0] = '\0';
  if (airplane_on) {
    ims_str_copy(tech, sizeof(tech), "airplane");
  } else if (cell_off) {
    ims_str_copy(tech, sizeof(tech), "cell-off");
  } else if (both_off) {
    ims_str_copy(tech, sizeof(tech), "idle");
  } else if (both_auto_idle) {
    if (is_wifi_rat_parked()) {
      ims_str_copy(tech, sizeof(tech), "gsm");
    } else if (g_state.access_tech[0]) {
      ims_str_copy(tech, sizeof(tech), g_state.access_tech);
    } else {
      ims_str_copy(tech, sizeof(tech), "unknown");
    }
  } else {
    detect_network_state(&network_4g_only, tech, sizeof(tech), mcc, mnc);
  }
  if (!network_4g_only && strstr(tech, "lte") != NULL &&
      ims_plmn_list_matches(g_cfg.volte_auto_plmns, mcc, mnc)) {
    network_4g_only = 1;
  }
  g_state.network_4g_only = network_4g_only;
  ims_str_copy(g_state.access_tech, sizeof(g_state.access_tech), tech);
  if (mcc[0]) ims_str_copy(g_state.mcc, sizeof(g_state.mcc), mcc);
  if (mnc[0]) ims_str_copy(g_state.mnc, sizeof(g_state.mnc), mnc);

  /* Effective activation policy: disabled by default UNLESS 4G-only. */
  int effective_volte = (!cell_off) &&
                        ((strcmp(g_cfg.volte_mode, "on") == 0) ||
                         (strcmp(g_cfg.volte_mode, "auto") == 0 && network_4g_only == 1));
  int effective_vowifi = (!airplane_on) &&
                         ((strcmp(g_cfg.vowifi_mode, "on") == 0) ||
                          (strcmp(g_cfg.vowifi_mode, "auto") == 0 &&
                           (!cell_off ? network_4g_only == 1 : 0)));

  /* Auto-match/install SW MBN only when IMS will actually be active, cached per PLMN/IMSI. */
  if ((effective_volte || effective_vowifi) && !cell_off &&
      g_cfg.auto_install_mbn && !g_cfg.active_mbn[0]) {
    struct ims_mbn_info matched;
    int got_match = 0;
    if (mcc[0] && mnc[0]) {
      char cache_key[24];
      snprintf(cache_key, sizeof(cache_key), "%s-%s", mcc, mnc);
      if (strcmp(g_auto_match_tried_plmn, cache_key) != 0) {
        ims_str_copy(g_auto_match_tried_plmn, sizeof(g_auto_match_tried_plmn), cache_key);
        got_match = ims_profile_auto_match_or_install(mcc, mnc, 1, &matched, NULL);
      }
    } else if (ensure_qrtr() == 0) {
      char imsi[32] = "";
      if (ims_qmi_dms_get_imsi(&g_qrtr, next_txn(), imsi, sizeof(imsi)) == 0 && imsi[0]) {
        char cache_key[24];
        snprintf(cache_key, sizeof(cache_key), "imsi:%.6s", imsi);
        if (strcmp(g_auto_match_tried_plmn, cache_key) != 0) {
          ims_str_copy(g_auto_match_tried_plmn, sizeof(g_auto_match_tried_plmn), cache_key);
          char imsi_mcc[8] = "";
          char imsi_mnc[8] = "";
          got_match = ims_profile_auto_match_imsi(imsi, 1, &matched, imsi_mcc, imsi_mnc, NULL);
          if (got_match) {
            if (!g_state.mcc[0] && imsi_mcc[0]) ims_str_copy(g_state.mcc, sizeof(g_state.mcc), imsi_mcc);
            if (!g_state.mnc[0] && imsi_mnc[0]) ims_str_copy(g_state.mnc, sizeof(g_state.mnc), imsi_mnc);
          }
        }
      }
    }
    if (got_match) {
      ims_str_copy(g_cfg.active_mbn, sizeof(g_cfg.active_mbn), matched.id);
      (void)ims_config_save(&g_cfg, NULL);
      int did_act = 0;
      if (strcmp(g_pdc_loaded_id, matched.id) == 0) {
        if (pdc_select_only(matched.id, &did_act) != 0) {
          (void)pdc_send_load_and_select(&matched, 1, &did_act);
        }
      } else {
        (void)pdc_send_load_and_select(&matched, 1, &did_act);
      }
      if (did_act) {
        schedule_pdc_settle();
      } else {
        g_baseband_ims_set = 0;
      }
    }
  }
  sync_mbn_metadata();

  if (g_pdc_settle_until_ms > 0 && (int64_t)now_ms() < g_pdc_settle_until_ms) {
    if (!ims_state_equal(&prev, &g_state) || !g_state_written_once) {
      if (ims_state_write(&g_state) == 0) {
        g_state_written_once = 1;
      }
    }
    return;
  }
  g_pdc_settle_until_ms = 0;

  int qrtr_ok = 0;
  int has_ims = 0;
  int has_imsa = 0;
  int has_dsd = 0;
  if (effective_volte || effective_vowifi) {
    qrtr_ok = (ensure_qrtr() == 0);
    struct ims_qrtr_addr tmp_addr;
    has_ims = qrtr_ok && (ims_qrtr_lookup(&g_qrtr, IMS_QMI_SVC_IMS, 0, 200, &tmp_addr) == 0);
    has_imsa = qrtr_ok && (ims_qrtr_lookup(&g_qrtr, IMS_QMI_SVC_IMSA, 0, 200, &tmp_addr) == 0);
    has_dsd = qrtr_ok && (ims_qrtr_lookup(&g_qrtr, IMS_QMI_SVC_DSD, 0, 200, &tmp_addr) == 0);
  }
  g_state.volte_capable = (has_ims || has_imsa || access(ims_vowifi_bin(), X_OK) == 0) ? 1 : 0;

  int wifi_up = (effective_volte || effective_vowifi) ? is_wifi_connected() : 0;
  int want_vowifi = (effective_vowifi && wifi_up) ? 1 : 0;
  int want_userspace_volte = 0;

  /* 1. Reconcile VoLTE */
  if (!effective_volte) {
    g_state.volte_active = 0;
    if (strcmp(g_vowifi_running_mode, "volte") == 0) {
      stop_vowifi_child();
    }
    if (g_baseband_ims_set && ensure_qrtr() == 0) {
      struct ims_qrtr_addr ims_addr;
      if (ims_qrtr_lookup(&g_qrtr, IMS_QMI_SVC_IMS, 0, 200, &ims_addr) == 0) {
        ensure_ims_bound();
        (void)ims_qmi_ims_set_services(&g_qrtr, reserve_txns(3U), 0, 0, 0);
      }
      g_baseband_ims_set = 0;
    }
    if (g_bearer_up) {
      char dummy_if[32], dummy_ip[64];
      (void)run_bearer_cmd("down", g_cfg.ims_apn, "auto", 0U,
                           dummy_if, sizeof(dummy_if),
                           dummy_ip, sizeof(dummy_ip), NULL, NULL, 0);
      g_bearer_up = 0;
      g_imsdcm_pdp_id = 0;
      g_state.ims_apn_iface[0] = '\0';
      g_state.ims_apn_ip[0] = '\0';
      if (!want_vowifi) {
        g_state.pcscf_addr[0] = '\0';
      }
    }
    close_imsdcm();
    g_dsd_apn_applied[0] = '\0';
    g_volte_check_retries = 0;
    g_imsa_reg_state = 0;
    g_state.volte_registered = 0;
    g_baseband_try_since_ms = 0;
    ims_str_copy(g_state.volte_backend, sizeof(g_state.volte_backend), "none");
  } else {
    g_state.volte_active = 1;
    if (qrtr_ok) {
      ensure_imsdcm();
    }
    if (has_dsd && strcmp(g_dsd_apn_applied, g_cfg.ims_apn) != 0) {
      if (ims_qmi_dsd_set_ims_apn(&g_qrtr, next_txn(), g_cfg.ims_apn) == 0) {
        ims_str_copy(g_dsd_apn_applied, sizeof(g_dsd_apn_applied), g_cfg.ims_apn);
      }
    }

    int force_userspace = (strcmp(g_cfg.volte_backend, "userspace") == 0);
    int force_baseband = (strcmp(g_cfg.volte_backend, "baseband") == 0);

    if (!force_userspace && has_ims && has_imsa) {
      ims_str_copy(g_state.volte_backend, sizeof(g_state.volte_backend), "baseband");
      ensure_ims_bound();
      if (!g_baseband_ims_set) {
        (void)ims_qmi_ims_set_services(&g_qrtr, reserve_txns(3U), 1, 0, 1);
        g_baseband_ims_set = 1;
        g_baseband_try_since_ms = now_ms();
      }
      ensure_imsa_bound();
      int imsa_reg = 0, imsa_reg_state = 0, imsa_volte = 0, imsa_vowifi = 0;
      uint16_t imsa_err_code = 0;
      char imsa_err_msg[96];
      imsa_err_msg[0] = '\0';
      if (ims_qmi_imsa_get_status_ex(&g_qrtr, reserve_txns(2U), &imsa_reg, &imsa_reg_state,
                                     &imsa_volte, &imsa_vowifi, &imsa_err_code,
                                     imsa_err_msg, sizeof(imsa_err_msg)) == 0) {
        g_imsa_reg_state = imsa_reg_state;
      } else {
        g_imsa_reg_state = 0;
      }
      if (imsa_reg && imsa_volte) {
        g_state.volte_registered = 1;
        g_state.last_error[0] = '\0';
      } else {
        g_state.volte_registered = 0;
        if (imsa_err_code != 0U || imsa_err_msg[0] != '\0') {
          snprintf(g_state.last_error, sizeof(g_state.last_error),
                   "IMSA err %u%s%s", (unsigned)imsa_err_code,
                   imsa_err_msg[0] ? ": " : "", imsa_err_msg);
        }
        /* In auto mode, avoid premature fallback while IMSA is REGISTERING or bearer just came up. */
        int registering_active = (g_imsa_reg_state == 1) || (g_imsdcm_pdp_id != 0U && g_bearer_up);
        int64_t grace_ms = registering_active ? 25000LL : 20000LL;
        if (!force_baseband && g_baseband_try_since_ms > 0 &&
            (now_ms() - g_baseband_try_since_ms) > grace_ms &&
            g_imsa_reg_state != 1 && !want_vowifi && strstr(tech, "lte") != NULL) {
          want_userspace_volte = 1;
        }
      }
    } else if (!force_baseband) {
      want_userspace_volte = (!want_vowifi && strstr(tech, "lte") != NULL) ? 1 : 0;
      ims_str_copy(g_state.volte_backend, sizeof(g_state.volte_backend), "userspace");
    } else {
      ims_str_copy(g_state.volte_backend, sizeof(g_state.volte_backend), "baseband");
      g_state.volte_registered = 0;
      ims_str_copy(g_state.last_error, sizeof(g_state.last_error),
                   "Baseband QMI_IMS/IMSA unavailable");
    }
  }

  /* 2. Reconcile VoWiFi vs Userspace VoLTE worker process */
  if (want_vowifi) {
    g_state.vowifi_active = 1;
    ims_str_copy(g_state.tun_iface, sizeof(g_state.tun_iface), "tun_ims");
    if (start_vowifi_child("vowifi", NULL, NULL, NULL) == 0) {
      sync_vowifi_child_status();
    }
  } else if (want_userspace_volte) {
    g_state.vowifi_active = 0;
    g_state.vowifi_registered = 0;
    ims_str_copy(g_state.volte_backend, sizeof(g_state.volte_backend), "userspace");
    if (!g_bearer_up) {
      uint32_t ensured_prof = 0U;
      if (ensure_qrtr() == 0) {
        (void)ims_qmi_wds_ensure_ims_profile(&g_qrtr, reserve_txns(32U), g_cfg.ims_sim_slot,
                                             g_cfg.ims_apn, 0U, IMS_QMI_WDS_PDP_TYPE_IPV6,
                                             &ensured_prof, NULL);
      }
      if (run_bearer_cmd("up", g_cfg.ims_apn, "auto", ensured_prof,
                         g_state.ims_apn_iface, sizeof(g_state.ims_apn_iface),
                         g_state.ims_apn_ip, sizeof(g_state.ims_apn_ip), NULL,
                         g_state.pcscf_addr, sizeof(g_state.pcscf_addr)) == 0 &&
          g_state.ims_apn_ip[0] != '\0') {
        g_bearer_up = 1;
        if (g_state.pcscf_addr[0] == '\0' && ensure_qrtr() == 0) {
          struct ims_wds_runtime_info rt;
          uint8_t fam = (strchr(g_state.ims_apn_ip, ':') != NULL) ? 6U : 4U;
          if (ims_qmi_wds_get_runtime_pcscf(&g_qrtr, reserve_txns(8U), g_cfg.ims_sim_slot,
                                            IMS_QMI_SIO_PORT_A2_MUX_RMNET2, fam, &rt) == 0) {
            const char *pc = rt.pcscf_v6[0] ? rt.pcscf_v6
                                            : (rt.pcscf_v4[0] ? rt.pcscf_v4 : rt.pcscf_domain);
            if (pc && *pc) {
              ims_str_copy(g_state.pcscf_addr, sizeof(g_state.pcscf_addr), pc);
            }
          }
        }
      }
    }
    if (g_bearer_up && g_state.ims_apn_ip[0] != '\0') {
      const char *pc = g_state.pcscf_addr[0] ? g_state.pcscf_addr : g_cfg.pcscf_override;
      if (start_vowifi_child("volte", g_state.ims_apn_iface, g_state.ims_apn_ip, pc) == 0) {
        sync_vowifi_child_status();
      }
    } else if (strcmp(g_vowifi_running_mode, "volte") == 0) {
      stop_vowifi_child();
    }
  } else {
    g_state.vowifi_active = 0;
    g_state.vowifi_registered = 0;
    g_state.vowifi_ipv6_epdg = 0;
    g_state.tun_ip[0] = '\0';
    g_state.tun_iface[0] = '\0';
    g_vowifi_sync_retries = 0;
    if (!want_userspace_volte) {
      stop_vowifi_child();
    }
  }

  if (!effective_volte && !effective_vowifi) {
    close_qrtr();
  }

  if (!g_state_written_once || !ims_state_equal(&prev, &g_state)) {
    if (ims_state_write(&g_state) == 0) {
      g_state_written_once = 1;
    }
  }

  if (prev.volte_active != g_state.volte_active ||
      prev.volte_registered != g_state.volte_registered ||
      prev.vowifi_active != g_state.vowifi_active ||
      prev.vowifi_registered != g_state.vowifi_registered ||
      prev.network_4g_only != g_state.network_4g_only) {
    notify_ui_hooks();
  }
}

static void handle_imsdcm_qrtr_packet(void) {
  struct ims_qrtr_addr src;
  uint8_t buf[2048];
  ssize_t n = ims_qrtr_recv(&g_imsdcm, &src, buf, sizeof(buf), 0);
  if (n < 7) {
    return;
  }
  uint8_t flags = buf[0];
  uint16_t txn = ims_qmi_get_le16(buf + 1);
  uint16_t msg_id = ims_qmi_get_le16(buf + 3);
  uint16_t tlen = ims_qmi_get_le16(buf + 5);
  if (7U + (size_t)tlen > (size_t)n) {
    return;
  }

  if (flags == IMS_QMI_FLAG_IND) {
    /* IMSA / NAS indication: reconcile state immediately. */
    g_volte_check_retries = 0;
    reconcile_all(0);
    return;
  }
  if (flags != IMS_QMI_FLAG_REQ) {
    return;
  }

  const uint8_t *tlvs = buf + 7;
  uint8_t le_buf[4];

  if (msg_id == IMS_QMI_IMSDCM_PDP_ACTIVATE) {
    char apn[64];
    ims_str_copy(apn, sizeof(apn), g_cfg.ims_apn);
    int has_ip_family = 0;
    uint32_t req_ip_family = 0;
    uint32_t wds_profile = 0;
    uint16_t clen = 0;
    const uint8_t *cv = ims_qmi_tlv_find(tlvs, tlen, 0x01U, &clen);
    if (cv && clen >= 1) {
      size_t slen = cv[0];
      size_t pos = 1U + slen;
      if (pos <= clen) {
        if (slen > 0 && slen < sizeof(apn)) {
          memcpy(apn, cv + 1, slen);
          apn[slen] = '\0';
        }
        /* libqmi Connection Parameters: apn, u32 apn_type, u32 rat_type, u32 ip_family, u32 profile */
        if (pos + 12U <= clen) {
          req_ip_family = ims_qmi_get_le32(cv + pos + 8U);
          has_ip_family = 1;
        }
        if (pos + 16U <= clen) {
          wds_profile = ims_qmi_get_le32(cv + pos + 12U);
        }
      }
    } else {
      uint16_t al = 0;
      const uint8_t *av = ims_qmi_tlv_find(tlvs, tlen, 0x03U, &al);
      if (av && al >= 2) {
        size_t slen = av[0];
        if (slen > 0 && slen < al && slen < sizeof(apn)) {
          memcpy(apn, av + 1, slen);
          apn[slen] = '\0';
        }
      }
    }

    int has_seq = 0;
    uint32_t seq_num = 0;
    uint16_t seql = 0;
    const uint8_t *seqv = ims_qmi_tlv_find(tlvs, tlen, 0x10U, &seql);
    if (seqv && seql >= 4) {
      seq_num = ims_qmi_get_le32(seqv);
      has_seq = 1;
    }
    int has_inst = 0;
    uint32_t inst_id = 0;
    uint16_t instl = 0;
    const uint8_t *instv = ims_qmi_tlv_find(tlvs, tlen, 0x13U, &instl);
    if (instv && instl >= 4) {
      inst_id = ims_qmi_get_le32(instv);
      has_inst = 1;
    }

    uint8_t pdp_id = g_imsdcm_next_pdp_id++;
    if (g_imsdcm_next_pdp_id == 0U) {
      g_imsdcm_next_pdp_id = 1U;
    }

    /* Send immediate PDP_ACTIVATE RSP before bearer bring-up per libqmi IMSDCM wire spec. */
    uint8_t rsp_tlvs[64];
    size_t rsp_off = 0;
    ims_qmi_put_le32(le_buf, 0U); /* QMI_RESULT_SUCCESS */
    (void)ims_qmi_tlv_add(rsp_tlvs, sizeof(rsp_tlvs), &rsp_off, 0x02U, le_buf, 4);
    (void)ims_qmi_tlv_add(rsp_tlvs, sizeof(rsp_tlvs), &rsp_off, 0x10U, &pdp_id, 1);
    if (has_seq) {
      ims_qmi_put_le32(le_buf, seq_num);
      (void)ims_qmi_tlv_add(rsp_tlvs, sizeof(rsp_tlvs), &rsp_off, 0x11U, le_buf, 4);
    }
    if (has_inst) {
      ims_qmi_put_le32(le_buf, inst_id);
      (void)ims_qmi_tlv_add(rsp_tlvs, sizeof(rsp_tlvs), &rsp_off, 0x12U, le_buf, 4);
    }
    uint8_t rsp[512];
    size_t rsp_len = ims_qmi_pack_msg(rsp, sizeof(rsp), IMS_QMI_FLAG_RSP, txn, msg_id,
                                      rsp_tlvs, rsp_off);
    if (rsp_len > 0) {
      (void)ims_qrtr_send(&g_imsdcm, &src, rsp, rsp_len);
    }

    const char *ip_fam_arg = has_ip_family ? ((req_ip_family == 1U) ? "ipv6" : "ipv4") : "auto";
    int actual_ip_family = has_ip_family ? (int)(req_ip_family == 1U) : 0;
    int want_v6 = has_ip_family ? (req_ip_family == 1U) : 1;
    int cur_is_v6 = (strchr(g_state.ims_apn_ip, ':') != NULL);
    int can_reuse_bearer = g_bearer_up && (g_state.ims_apn_ip[0] != '\0') &&
                           (strcmp(g_cfg.volte_backend, "userspace") == 0) &&
                           (!has_ip_family || (cur_is_v6 == want_v6));
    uint32_t ind_res = 0U;
    if (can_reuse_bearer) {
      actual_ip_family = cur_is_v6 ? 1 : 0;
      g_imsdcm_pdp_id = pdp_id;
    } else {
      uint32_t ensured_profile = wds_profile;
      if (ensure_qrtr() == 0) {
        uint32_t found_prof = 0U;
        uint8_t req_pdp = (has_ip_family && req_ip_family == 1U)
                            ? IMS_QMI_WDS_PDP_TYPE_IPV6
                            : IMS_QMI_WDS_PDP_TYPE_IPV4V6;
        if (ims_qmi_wds_ensure_ims_profile(&g_qrtr, reserve_txns(32U), g_cfg.ims_sim_slot,
                                           apn, wds_profile, req_pdp,
                                           &found_prof, NULL) == 0 &&
            found_prof > 0U && ensured_profile == 0U) {
          ensured_profile = found_prof;
        }
      }
      if (run_bearer_cmd("up", apn, ip_fam_arg, ensured_profile,
                         g_state.ims_apn_iface, sizeof(g_state.ims_apn_iface),
                         g_state.ims_apn_ip, sizeof(g_state.ims_apn_ip),
                         &actual_ip_family,
                         g_state.pcscf_addr, sizeof(g_state.pcscf_addr)) == 0 &&
          g_state.ims_apn_ip[0] != '\0') {
        g_bearer_up = 1;
        g_imsdcm_pdp_id = pdp_id;
        g_baseband_try_since_ms = now_ms();
        g_volte_check_retries = 0;
        if (g_state.pcscf_addr[0] == '\0' && ensure_qrtr() == 0) {
          struct ims_wds_runtime_info rt;
          if (ims_qmi_wds_get_runtime_pcscf(&g_qrtr, reserve_txns(8U), g_cfg.ims_sim_slot,
                                            IMS_QMI_SIO_PORT_A2_MUX_RMNET2,
                                            actual_ip_family ? 6U : 4U, &rt) == 0) {
            const char *pc = rt.pcscf_v6[0] ? rt.pcscf_v6
                                            : (rt.pcscf_v4[0] ? rt.pcscf_v4 : rt.pcscf_domain);
            if (pc && *pc) {
              ims_str_copy(g_state.pcscf_addr, sizeof(g_state.pcscf_addr), pc);
            }
          }
        }
        (void)ims_state_write(&g_state);
      } else {
        ind_res = 0x000E0001U; /* QMI_RESULT_FAILURE + CALL_FAILED */
      }
    }

    uint8_t ind_tlvs[160];
    size_t ind_off = 0;
    (void)ims_qmi_tlv_add(ind_tlvs, sizeof(ind_tlvs), &ind_off, 0x01U, &pdp_id, 1);
    ims_qmi_put_le32(le_buf, ind_res);
    (void)ims_qmi_tlv_add(ind_tlvs, sizeof(ind_tlvs), &ind_off, 0x02U, le_buf, 4);
    if (has_seq) {
      ims_qmi_put_le32(le_buf, seq_num);
      (void)ims_qmi_tlv_add(ind_tlvs, sizeof(ind_tlvs), &ind_off, 0x10U, le_buf, 4);
    }
    if (ind_res == 0U && g_state.ims_apn_ip[0] != '\0') {
      /* Address Info TLV 0x11: u32 ip_family (0=V4, 1=V6) + u8 addr_len + ASCII IP */
      uint8_t addr_info[80];
      size_t iplen = strlen(g_state.ims_apn_ip);
      if (iplen > 63U) iplen = 63U;
      ims_qmi_put_le32(addr_info, actual_ip_family ? 1U : 0U);
      addr_info[4] = (uint8_t)iplen;
      memcpy(addr_info + 5, g_state.ims_apn_ip, iplen);
      (void)ims_qmi_tlv_add(ind_tlvs, sizeof(ind_tlvs), &ind_off, 0x11U,
                            addr_info, (uint16_t)(5U + iplen));
    }
    if (has_inst) {
      ims_qmi_put_le32(le_buf, inst_id);
      (void)ims_qmi_tlv_add(ind_tlvs, sizeof(ind_tlvs), &ind_off, 0x12U, le_buf, 4);
    }
    uint8_t ind[512];
    size_t ind_len = ims_qmi_pack_msg(ind, sizeof(ind), IMS_QMI_FLAG_IND, next_txn(), msg_id,
                                      ind_tlvs, ind_off);
    if (ind_len > 0) {
      (void)ims_qrtr_send(&g_imsdcm, &src, ind, ind_len);
    }
    return;
  }

  if (msg_id == IMS_QMI_IMSDCM_PDP_DEACTIVATE) {
    uint8_t pdp_id = g_imsdcm_pdp_id ? g_imsdcm_pdp_id : 1U;
    uint16_t pl = 0;
    const uint8_t *pv = ims_qmi_tlv_find(tlvs, tlen, 0x01U, &pl);
    if (pv && pl >= 1) {
      pdp_id = pv[0];
    }
    int has_inst = 0;
    uint32_t inst_id = 0;
    uint16_t instl = 0;
    const uint8_t *instv = ims_qmi_tlv_find(tlvs, tlen, 0x10U, &instl);
    if (instv && instl >= 4) {
      inst_id = ims_qmi_get_le32(instv);
      has_inst = 1;
    }

    char dummy_if[32], dummy_ip[64];
    (void)run_bearer_cmd("down", g_cfg.ims_apn, "auto", 0U,
                         dummy_if, sizeof(dummy_if),
                         dummy_ip, sizeof(dummy_ip), NULL, NULL, 0);
    g_bearer_up = 0;
    g_imsdcm_pdp_id = 0;
    g_state.ims_apn_iface[0] = '\0';
    g_state.ims_apn_ip[0] = '\0';
    g_state.pcscf_addr[0] = '\0';
    (void)ims_state_write(&g_state);

    uint8_t r_tlvs[64];
    size_t roff = 0;
    ims_qmi_put_le32(le_buf, 0U); /* QMI_RESULT_SUCCESS */
    (void)ims_qmi_tlv_add(r_tlvs, sizeof(r_tlvs), &roff, 0x02U, le_buf, 4);
    (void)ims_qmi_tlv_add(r_tlvs, sizeof(r_tlvs), &roff, 0x10U, &pdp_id, 1);
    if (has_inst) {
      ims_qmi_put_le32(le_buf, inst_id);
      (void)ims_qmi_tlv_add(r_tlvs, sizeof(r_tlvs), &roff, 0x11U, le_buf, 4);
    }
    uint8_t rsp[512];
    size_t rsp_len = ims_qmi_pack_msg(rsp, sizeof(rsp), IMS_QMI_FLAG_RSP, txn, msg_id,
                                      r_tlvs, roff);
    if (rsp_len > 0) {
      (void)ims_qrtr_send(&g_imsdcm, &src, rsp, rsp_len);
    }
    return;
  }

  uint8_t r_tlvs[32];
  size_t roff = 0;
  ims_qmi_put_le32(le_buf, 0U);
  (void)ims_qmi_tlv_add(r_tlvs, sizeof(r_tlvs), &roff, 0x02U, le_buf, 4);
  uint8_t rsp[512];
  size_t rsp_len = ims_qmi_pack_msg(rsp, sizeof(rsp), IMS_QMI_FLAG_RSP, txn, msg_id,
                                    r_tlvs, roff);
  if (rsp_len > 0) {
    (void)ims_qrtr_send(&g_imsdcm, &src, rsp, rsp_len);
  }
}

static void handle_client_qrtr_packet(void) {
  struct ims_qrtr_addr src;
  uint8_t buf[2048];
  ssize_t n = ims_qrtr_recv(&g_qrtr, &src, buf, sizeof(buf), 0);
  if (n == 0 && g_qrtr.is_mock) {
    close_qrtr();
    return;
  }
  if (n < 7) {
    return;
  }
  if ((buf[0] & 0x06U) == IMS_QMI_FLAG_IND) {
    g_volte_check_retries = 0;
    reconcile_all(0);
  }
}

static int client_is_authorized_mutation(int cfd) {
  const char *allow = getenv("BANANARCHY_IMS_ALLOW_NONROOT");
  if (allow && strcmp(allow, "1") == 0) {
    return 1;
  }
  struct ucred uc;
  socklen_t ulen = sizeof(uc);
  if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &uc, &ulen) == 0) {
    return (uc.uid == 0 || uc.uid == geteuid());
  }
  return 0;
}

static void reply_client(int cfd, const char *text) {
  size_t len = strlen(text);
  size_t off = 0;
  while (off < len) {
    ssize_t w = write(cfd, text + off, len - off);
    if (w < 0) {
      if (errno == EINTR) continue;
      break;
    }
    off += (size_t)w;
  }
}

static void handle_ctl_client(int srv_fd) {
  int cfd = accept4(srv_fd, NULL, NULL, SOCK_CLOEXEC);
  if (cfd < 0) {
    return;
  }
  char line[512];
  ssize_t n = read(cfd, line, sizeof(line) - 1);
  if (n <= 0) {
    close(cfd);
    return;
  }
  line[n] = '\0';
  ims_trim_ascii(line);

  if (strcmp(line, "STATUS") == 0) {
    char rsp[1024];
    snprintf(rsp, sizeof(rsp),
             "OK volte_active=%d volte_reg=%d vowifi_active=%d vowifi_reg=%d "
             "4g_only=%d tech=%s backend=%s\n",
             g_state.volte_active, g_state.volte_registered,
             g_state.vowifi_active, g_state.vowifi_registered,
             g_state.network_4g_only, g_state.access_tech, g_state.volte_backend);
    reply_client(cfd, rsp);
  } else if (strcmp(line, "REFRESH") == 0 || strncmp(line, "NET_EVENT ", 10) == 0) {
    int is_wlan = (strncmp(line, "NET_EVENT wlan", 14) == 0);
    if (!is_wlan) {
      g_volte_check_retries = 0;
      g_vowifi_sync_retries = 0;
    }
    reconcile_all(is_wlan);
    reply_client(cfd, "OK\n");
  } else if (strcmp(line, "AUTO_MATCH") == 0) {
    if (!client_is_authorized_mutation(cfd)) {
      reply_client(cfd, "ERR unauthorized\n");
    } else {
      g_auto_match_tried_plmn[0] = '\0';
      int net4g = 0;
      char tech[32], mcc[8], mnc[8];
      detect_network_state(&net4g, tech, sizeof(tech), mcc, mnc);
      struct ims_mbn_info m;
      int got_match = 0;
      if (mcc[0] && mnc[0]) {
        got_match = ims_profile_auto_match_or_install(mcc, mnc, 1, &m, NULL);
      } else if (ensure_qrtr() == 0) {
        char imsi[32] = "";
        if (ims_qmi_dms_get_imsi(&g_qrtr, next_txn(), imsi, sizeof(imsi)) == 0 && imsi[0]) {
          got_match = ims_profile_auto_match_imsi(imsi, 1, &m, mcc, mnc, NULL);
        }
      }
      if (got_match) {
        ims_str_copy(g_cfg.active_mbn, sizeof(g_cfg.active_mbn), m.id);
        (void)ims_config_save(&g_cfg, NULL);
        int did_act = 0;
        (void)pdc_send_load_and_select(&m, 1, &did_act);
        if (did_act) {
          schedule_pdc_settle();
        } else {
          g_baseband_ims_set = 0;
          g_volte_check_retries = 0;
          reconcile_all(0);
        }
        char rsp[256];
        snprintf(rsp, sizeof(rsp), "OK MATCHED=%s PLMN=%s-%s\n", m.id, mcc, mnc);
        reply_client(cfd, rsp);
      } else {
        reply_client(cfd, "ERR no matching profile\n");
      }
    }
  } else if (strncmp(line, "PDC_LOAD ", 9) == 0 || strncmp(line, "PDC_SELECT ", 11) == 0) {
    if (!client_is_authorized_mutation(cfd)) {
      reply_client(cfd, "ERR unauthorized\n");
    } else {
      int activate = (strncmp(line, "PDC_SELECT ", 11) == 0);
      const char *id = activate ? line + 11 : line + 9;
      char p[PATH_MAX];
      snprintf(p, sizeof(p), "%s/%s.mbn", ims_profiles_dir(), id);
      struct ims_mbn_info info;
      if (ims_mbn_inspect_file(p, &info) == 0 && info.is_sw_config) {
        int did_act = 0;
        int rc;
        if (!activate) {
          rc = pdc_send_load_and_select(&info, 0, &did_act);
        } else if (strcmp(g_pdc_loaded_id, info.id) == 0) {
          rc = pdc_select_only(info.id, &did_act);
          if (rc != 0) {
            rc = pdc_send_load_and_select(&info, 1, &did_act);
          }
        } else {
          rc = pdc_send_load_and_select(&info, 1, &did_act);
          if (rc != 0) {
            rc = pdc_select_only(info.id, &did_act);
          }
        }
        if (activate) {
          if (did_act) {
            schedule_pdc_settle();
          } else {
            g_volte_check_retries = 0;
            reconcile_all(0);
          }
        }
        reply_client(cfd, rc == 0 ? "OK\n" : "OK stored_offline\n");
      } else {
        reply_client(cfd, "ERR invalid profile\n");
      }
    }
  } else if (strncmp(line, "PDC_DELETE ", 11) == 0) {
    if (!client_is_authorized_mutation(cfd)) {
      reply_client(cfd, "ERR unauthorized\n");
    } else {
      int was_loaded = (strcmp(g_pdc_loaded_id, line + 11) == 0);
      pdc_delete_or_reset(line + 11, 0);
      if (was_loaded) {
        g_pdc_loaded_id[0] = '\0';
      }
      g_auto_match_tried_plmn[0] = '\0';
      schedule_pdc_settle();
      reply_client(cfd, "OK\n");
    }
  } else if (strcmp(line, "PDC_RESET") == 0) {
    if (!client_is_authorized_mutation(cfd)) {
      reply_client(cfd, "ERR unauthorized\n");
    } else {
      pdc_delete_or_reset(NULL, 1);
      g_pdc_loaded_id[0] = '\0';
      g_auto_match_tried_plmn[0] = '\0';
      schedule_pdc_settle();
      reply_client(cfd, "OK\n");
    }
  } else if (strcmp(line, "STOP") == 0) {
    if (!client_is_authorized_mutation(cfd)) {
      reply_client(cfd, "ERR unauthorized\n");
    } else {
      reply_client(cfd, "OK\n");
      g_stop = 1;
    }
  } else {
    reply_client(cfd, "ERR unknown command\n");
  }
  close(cfd);
}

static int open_ctl_socket(void) {
  if (ims_mkdir_p(ims_state_dir(), 0755) != 0) {
    return -1;
  }
  char sock_path[PATH_MAX];
  ims_state_file_path(sock_path, sizeof(sock_path), "imsd.sock");
  unlink(sock_path);

  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return -1;
  }
  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  if (strlen(sock_path) >= sizeof(addr.sun_path)) {
    close(fd);
    return -1;
  }
  memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1);
  if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
      listen(fd, 8) != 0) {
    close(fd);
    return -1;
  }
  chmod(sock_path, 0666);
  return fd;
}

int main(void) {
  if (ims_mkdir_p(ims_state_dir(), 0755) != 0) {
    fprintf(stderr, "bananarchy-imsd: failed creating state dir\n");
    return 1;
  }
  char lock_path[PATH_MAX];
  ims_state_file_path(lock_path, sizeof(lock_path), "imsd.lock");
  if (lock_singleton(lock_path) < 0) {
    fprintf(stderr, "bananarchy-imsd: already running\n");
    return 0;
  }

  if (pipe2(g_sig_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
    return 1;
  }

  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = on_term_sig;
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  sa.sa_handler = on_hup_sig;
  sigaction(SIGHUP, &sa, NULL);
  sa.sa_handler = on_chld_sig;
  sa.sa_flags = SA_RESTART;
  sigaction(SIGCHLD, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);

  int srv_fd = open_ctl_socket();
  if (srv_fd < 0) {
    fprintf(stderr, "bananarchy-imsd: cannot bind imsd.sock: %s\n", strerror(errno));
    return 1;
  }

  ims_state_defaults(&g_state);
  reconcile_all(0);

  while (!g_stop) {
    struct pollfd pfds[5];
    nfds_t nfds = 0;

    int sig_idx = (int)nfds;
    pfds[nfds].fd = g_sig_pipe[0];
    pfds[nfds].events = POLLIN;
    pfds[nfds].revents = 0;
    nfds++;

    int srv_idx = (int)nfds;
    pfds[nfds].fd = srv_fd;
    pfds[nfds].events = POLLIN;
    pfds[nfds].revents = 0;
    nfds++;

    int imsdcm_idx = -1;
    if (g_imsdcm_ready && g_imsdcm.fd >= 0) {
      imsdcm_idx = (int)nfds;
      pfds[nfds].fd = g_imsdcm.fd;
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      nfds++;
    }

    int qrtr_idx = -1;
    if (g_qrtr_ready && g_qrtr.fd >= 0) {
      qrtr_idx = (int)nfds;
      pfds[nfds].fd = g_qrtr.fd;
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      nfds++;
    }

    int need_vowifi_sync = (g_vowifi_pid > 0) &&
                           ((strcmp(g_vowifi_running_mode, "vowifi") == 0 && !g_state.vowifi_registered) ||
                            (strcmp(g_vowifi_running_mode, "volte") == 0 && !g_state.volte_registered)) &&
                           (g_vowifi_sync_retries < 4);
    int need_volte_check = (g_state.volte_active && !g_state.volte_registered &&
                            strcmp(g_state.volte_backend, "baseband") == 0 &&
                            g_volte_check_retries < 8);
    int settle_ms = -1;
    if (g_pdc_settle_until_ms > 0) {
      int64_t rem = g_pdc_settle_until_ms - (int64_t)now_ms();
      settle_ms = (rem > 0) ? (int)rem : 0;
    }

    /* Idle at 0% CPU (poll -1) except for bounded startup/PDC settle checks. */
    int timeout_ms = need_vowifi_sync ? 500 : (need_volte_check ? 3000 : -1);
    if (settle_ms >= 0 && (timeout_ms < 0 || settle_ms < timeout_ms)) {
      timeout_ms = settle_ms;
    }
    int prc = poll(pfds, nfds, timeout_ms);
    if (prc < 0) {
      if (errno == EINTR) continue;
      break;
    }

    if (pfds[sig_idx].revents & POLLIN) {
      char drain[64];
      while (read(g_sig_pipe[0], drain, sizeof(drain)) > 0) {}
    }

    if (imsdcm_idx >= 0 && (pfds[imsdcm_idx].revents & POLLIN)) {
      handle_imsdcm_qrtr_packet();
    }

    if (qrtr_idx >= 0 && (pfds[qrtr_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
      handle_client_qrtr_packet();
    }

    if (g_chld_pending) {
      g_chld_pending = 0;
      int cst = 0;
      pid_t w;
      while ((w = waitpid(-1, &cst, WNOHANG)) > 0) {
        if (w == g_vowifi_pid) {
          g_vowifi_pid = -1;
          clear_vowifi_running_meta();
        }
      }
      reconcile_all(0);
    }

    if (g_reload) {
      g_reload = 0;
      g_auto_match_tried_plmn[0] = '\0';
      g_volte_check_retries = 0;
      g_vowifi_sync_retries = 0;
      reconcile_all(0);
    }

    if (prc == 0) {
      if (g_pdc_settle_until_ms > 0 && (int64_t)now_ms() >= g_pdc_settle_until_ms) {
        g_pdc_settle_until_ms = 0;
      } else if (need_vowifi_sync) {
        g_vowifi_sync_retries++;
      } else if (need_volte_check) {
        g_volte_check_retries++;
      }
      reconcile_all(0);
      continue;
    }

    if (pfds[srv_idx].revents & POLLIN) {
      handle_ctl_client(srv_fd);
    }
  }

  stop_vowifi_child();
  if (g_bearer_up) {
    char d_if[32], d_ip[64];
    (void)run_bearer_cmd("down", g_cfg.ims_apn, "auto", 0U,
                         d_if, sizeof(d_if), d_ip, sizeof(d_ip), NULL, NULL, 0);
  }
  if (g_imsdcm_ready) {
    ims_qrtr_close(&g_imsdcm);
  }
  if (g_qrtr_ready) {
    ims_qrtr_close(&g_qrtr);
  }
  close(srv_fd);
  char sock_path[PATH_MAX];
  ims_state_file_path(sock_path, sizeof(sock_path), "imsd.sock");
  unlink(sock_path);
  return 0;
}
