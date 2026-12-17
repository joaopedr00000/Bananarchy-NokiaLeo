#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/* Bananarchy IMS / VoLTE / VoWiFi control utility and MBN profile manager. */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "ims_mbn.h"
#include "ims_qrtr.h"

static int ims_is_duress(void) {
  const char *p = getenv("BANANARCHY_DURESS_FLAG_PATH");
  if (!p || !*p) {
    p = "/tmp/bananarchy_duress_mode";
  }
  return access(p, F_OK) == 0;
}

static int ims_sock_cmd(const char *sock_name, const char *cmd, char *rsp,
                        size_t rsp_cap, int timeout_ms) {
  if (rsp && rsp_cap > 0) {
    rsp[0] = '\0';
  }
  char sock_path[PATH_MAX];
  ims_state_file_path(sock_path, sizeof(sock_path), sock_name);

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
  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    close(fd);
    return -1;
  }

  size_t clen = strlen(cmd);
  char *msg = (char *)malloc(clen + 2);
  if (!msg) {
    close(fd);
    return -1;
  }
  memcpy(msg, cmd, clen);
  msg[clen] = '\n';
  msg[clen + 1] = '\0';

  size_t off = 0;
  while (off < clen + 1) {
    ssize_t w = write(fd, msg + off, (clen + 1) - off);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      free(msg);
      close(fd);
      return -1;
    }
    off += (size_t)w;
  }
  free(msg);
  shutdown(fd, SHUT_WR);

  if (!rsp || rsp_cap == 0) {
    close(fd);
    return 0;
  }

  size_t roff = 0;
  while (roff + 1 < rsp_cap) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int pr = poll(&pfd, 1, timeout_ms);
    if (pr <= 0) {
      break;
    }
    ssize_t r = read(fd, rsp + roff, (rsp_cap - 1) - roff);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (r == 0) {
      break;
    }
    roff += (size_t)r;
  }
  rsp[roff] = '\0';
  close(fd);
  return 0;
}

static void print_json_str(const char *s) {
  putchar('"');
  for (; s && *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') {
      putchar('\\');
      putchar((char)c);
    } else if (c >= 0x20) {
      putchar((char)c);
    }
  }
  putchar('"');
}

static void format_plmns(const struct ims_mbn_info *m, char *out, size_t out_len) {
  if (!out || out_len == 0) {
    return;
  }
  out[0] = '\0';
  if (!m || m->plmn_count == 0) {
    ims_str_copy(out, out_len, "-");
    return;
  }
  size_t off = 0;
  for (size_t i = 0; i < m->plmn_count; i++) {
    int n = snprintf(out + off, out_len - off, "%s%s-%s",
                     i == 0 ? "" : ",", m->plmns[i].mcc, m->plmns[i].mnc);
    if (n < 0 || off + (size_t)n >= out_len) {
      break;
    }
    off += (size_t)n;
  }
}

static int cmd_status(int argc, char **argv) {
  int json_mode = 0;
  for (int i = 2; i < argc; i++) {
    if (strcmp(argv[i], "--json") == 0) {
      json_mode = 1;
    }
  }

  struct ims_config cfg;
  ims_config_load(&cfg, NULL);
  struct ims_runtime_state st;
  if (ims_state_read(&st) != 0) {
    ims_str_copy(st.volte_mode, sizeof(st.volte_mode), cfg.volte_mode);
    ims_str_copy(st.vowifi_mode, sizeof(st.vowifi_mode), cfg.vowifi_mode);
    ims_str_copy(st.active_mbn, sizeof(st.active_mbn), cfg.active_mbn);
  }

  if (json_mode) {
    printf("{");
    printf("\"volte_mode\":"); print_json_str(cfg.volte_mode);
    printf(",\"vowifi_mode\":"); print_json_str(cfg.vowifi_mode);
    printf(",\"volte_backend_cfg\":"); print_json_str(cfg.volte_backend);
    printf(",\"volte_backend\":"); print_json_str(st.volte_backend);
    printf(",\"volte_active\":%d", st.volte_active);
    printf(",\"volte_registered\":%d", st.volte_registered);
    printf(",\"volte_capable\":%d", st.volte_capable);
    printf(",\"network_4g_only\":%d", st.network_4g_only);
    printf(",\"access_tech\":"); print_json_str(st.access_tech);
    printf(",\"vowifi_active\":%d", st.vowifi_active);
    printf(",\"vowifi_registered\":%d", st.vowifi_registered);
    printf(",\"vowifi_ipv6_epdg\":%d", st.vowifi_ipv6_epdg);
    printf(",\"ims_sim_slot\":%d", cfg.ims_sim_slot);
    printf(",\"wfc_preference\":"); print_json_str(cfg.wfc_preference);
    printf(",\"vowifi_roaming\":%d", cfg.vowifi_roaming);
    printf(",\"vowifi_codec\":"); print_json_str(cfg.vowifi_codec);
    printf(",\"ims_apn\":"); print_json_str(cfg.ims_apn);
    printf(",\"epdg_server\":"); print_json_str(cfg.epdg_server);
    printf(",\"epdg_host\":"); print_json_str(st.epdg_host);
    printf(",\"pcscf_addr\":"); print_json_str(st.pcscf_addr);
    printf(",\"tun_ip\":"); print_json_str(st.tun_ip);
    printf(",\"tun_iface\":"); print_json_str(st.tun_iface);
    printf(",\"ims_apn_iface\":"); print_json_str(st.ims_apn_iface);
    printf(",\"ims_apn_ip\":"); print_json_str(st.ims_apn_ip);
    printf(",\"sip_realm\":"); print_json_str(cfg.sip_realm);
    printf(",\"pcscf_override\":"); print_json_str(cfg.pcscf_override);
    printf(",\"sip_transport\":"); print_json_str(cfg.sip_transport);
    printf(",\"sip_ipsec\":"); print_json_str(cfg.sip_ipsec);
    printf(",\"active_mbn\":"); print_json_str(cfg.active_mbn);
    printf(",\"mbn_description\":"); print_json_str(st.mbn_description);
    printf(",\"mbn_version\":"); print_json_str(st.mbn_version);
    printf(",\"auto_install_mbn\":%d", cfg.auto_install_mbn);
    printf(",\"keep_lte_on_screen_off\":%d", cfg.keep_lte_on_screen_off);
    printf(",\"volte_auto_plmns\":"); print_json_str(cfg.volte_auto_plmns);
    printf(",\"mcc\":"); print_json_str(st.mcc);
    printf(",\"mnc\":"); print_json_str(st.mnc);
    printf(",\"last_error\":"); print_json_str(st.last_error);
    printf("}\n");
    return 0;
  }

  printf("VOLTE_MODE=%s\n", cfg.volte_mode);
  printf("VOWIFI_MODE=%s\n", cfg.vowifi_mode);
  printf("VOLTE_BACKEND=%s\n", st.volte_backend);
  printf("VOLTE_ACTIVE=%d\n", st.volte_active);
  printf("VOLTE_REGISTERED=%d\n", st.volte_registered);
  printf("VOLTE_CAPABLE=%d\n", st.volte_capable);
  printf("NETWORK_4G_ONLY=%d\n", st.network_4g_only);
  printf("ACCESS_TECH=%s\n", st.access_tech);
  printf("VOWIFI_ACTIVE=%d\n", st.vowifi_active);
  printf("VOWIFI_REGISTERED=%d\n", st.vowifi_registered);
  printf("VOWIFI_IPV6_EPDG=%d\n", st.vowifi_ipv6_epdg);
  printf("IMS_SIM_SLOT=%d\n", cfg.ims_sim_slot);
  printf("WFC_PREFERENCE=%s\n", cfg.wfc_preference);
  printf("VOWIFI_ROAMING=%d\n", cfg.vowifi_roaming);
  printf("VOWIFI_CODEC=%s\n", cfg.vowifi_codec);
  printf("IMS_APN=%s\n", cfg.ims_apn);
  printf("ACTIVE_MBN=%s\n", cfg.active_mbn);
  printf("MBN_DESCRIPTION=%s\n", st.mbn_description);
  printf("EPDG_HOST=%s\n", st.epdg_host);
  printf("PCSCF_ADDR=%s\n", st.pcscf_addr);
  printf("TUN_IP=%s\n", st.tun_ip);
  printf("IMS_APN_IFACE=%s\n", st.ims_apn_iface);
  printf("IMS_APN_IP=%s\n", st.ims_apn_ip);
  printf("SIP_TRANSPORT=%s\n", cfg.sip_transport);
  printf("SIP_IPSEC=%s\n", cfg.sip_ipsec);
  printf("VOLTE_AUTO_PLMNS=%s\n", cfg.volte_auto_plmns);
  printf("MCC=%s\n", st.mcc);
  printf("MNC=%s\n", st.mnc);
  printf("LAST_ERROR=%s\n", st.last_error);
  return 0;
}

static int cmd_probe(int argc, char **argv) {
  int json_mode = 0;
  for (int i = 2; i < argc; i++) {
    if (strcmp(argv[i], "--json") == 0) {
      json_mode = 1;
    }
  }
  struct ims_qrtr_ep ep;
  if (ims_qrtr_open(&ep) != 0) {
    if (json_mode) {
      printf("{\"qrtr_available\":0}\n");
    } else {
      printf("QRTR_AVAILABLE=0\n");
    }
    return 1;
  }
  struct ims_qrtr_addr a;
  int has_wds = (ims_qrtr_lookup(&ep, IMS_QMI_SVC_WDS, 0, 200, &a) == 0);
  int has_nas = (ims_qrtr_lookup(&ep, IMS_QMI_SVC_NAS, 0, 300, &a) == 0);
  int has_ims = (ims_qrtr_lookup(&ep, IMS_QMI_SVC_IMS, 0, 250, &a) == 0);
  int has_imsa = (ims_qrtr_lookup(&ep, IMS_QMI_SVC_IMSA, 0, 250, &a) == 0);
  int has_pdc = (ims_qrtr_lookup(&ep, IMS_QMI_SVC_PDC, 0, 250, &a) == 0);
  int has_dsd = (ims_qrtr_lookup(&ep, IMS_QMI_SVC_DSD, 0, 250, &a) == 0);
  int has_uim = (ims_qrtr_lookup(&ep, IMS_QMI_SVC_UIM, 0, 250, &a) == 0);
  int has_dcm = (ims_qrtr_lookup(&ep, IMS_QMI_SVC_IMSDCM, 0, 150, &a) == 0);

  struct ims_config cfg;
  ims_config_load(&cfg, NULL);
  int reg = 0, lte_only = 0, has_cs = 0;
  char tech[32] = "unknown", mcc[8] = "", mnc[8] = "";
  if (has_nas) {
    (void)ims_qmi_nas_get_serving(&ep, 100, &reg, &lte_only, &has_cs,
                                  tech, sizeof(tech), mcc, mnc);
  }
  int ims_reg = 0, ims_reg_state = 0, ims_volte = 0, ims_vowifi = 0;
  uint16_t ims_err_code = 0;
  char ims_err_msg[96] = "";
  if (has_imsa) {
    (void)ims_qmi_imsa_bind(&ep, 108, 0U);
    (void)ims_qmi_imsa_get_status_ex(&ep, 110, &ims_reg, &ims_reg_state,
                                     &ims_volte, &ims_vowifi, &ims_err_code,
                                     ims_err_msg, sizeof(ims_err_msg));
  }
  struct ims_wds_runtime_info wds_info;
  memset(&wds_info, 0, sizeof(wds_info));
  if (has_wds) {
    if (ims_qmi_wds_get_runtime_pcscf(&ep, 120U, cfg.ims_sim_slot,
                                      IMS_QMI_SIO_PORT_A2_MUX_RMNET2, 6U, &wds_info) != 0 ||
        (wds_info.pcscf_v6[0] == '\0' && wds_info.pcscf_v4[0] == '\0' &&
         wds_info.pcscf_domain[0] == '\0')) {
      struct ims_wds_runtime_info wds_v4;
      if (ims_qmi_wds_get_runtime_pcscf(&ep, 135U, cfg.ims_sim_slot,
                                        IMS_QMI_SIO_PORT_A2_MUX_RMNET2, 4U, &wds_v4) == 0 &&
          (wds_v4.pcscf_v4[0] || wds_v4.pcscf_v6[0] || wds_v4.pcscf_domain[0])) {
        wds_info = wds_v4;
      }
    }
  }
  ims_qrtr_close(&ep);

  const char *wds_pcscf = wds_info.pcscf_v6[0] ? wds_info.pcscf_v6
                                               : (wds_info.pcscf_v4[0] ? wds_info.pcscf_v4 : "");
  if (json_mode) {
    printf("{");
    printf("\"qrtr_available\":1");
    printf(",\"qmi_wds\":%d", has_wds);
    printf(",\"qmi_nas\":%d", has_nas);
    printf(",\"qmi_ims\":%d", has_ims);
    printf(",\"qmi_imsa\":%d", has_imsa);
    printf(",\"qmi_pdc\":%d", has_pdc);
    printf(",\"qmi_dsd\":%d", has_dsd);
    printf(",\"qmi_uim\":%d", has_uim);
    printf(",\"qmi_imsdcm_registered\":%d", has_dcm);
    printf(",\"serving_reg\":%d", reg);
    printf(",\"access_tech\":"); print_json_str(tech);
    printf(",\"network_4g_only\":%d", lte_only);
    printf(",\"has_cs_rat\":%d", has_cs);
    printf(",\"mcc\":"); print_json_str(mcc);
    printf(",\"mnc\":"); print_json_str(mnc);
    printf(",\"imsa_registered\":%d", ims_reg);
    printf(",\"imsa_reg_state\":%d", ims_reg_state);
    printf(",\"imsa_volte\":%d", ims_volte);
    printf(",\"imsa_vowifi\":%d", ims_vowifi);
    printf(",\"imsa_err_code\":%u", (unsigned)ims_err_code);
    printf(",\"imsa_err_msg\":"); print_json_str(ims_err_msg);
    printf(",\"wds_pcscf\":"); print_json_str(wds_pcscf);
    printf(",\"wds_pcscf_domain\":"); print_json_str(wds_info.pcscf_domain);
    printf(",\"wds_pcscf_pco\":%d", wds_info.pcscf_using_pco);
    printf(",\"wds_imcn_flag\":%d", wds_info.has_imcn_flag ? wds_info.imcn_flag : -1);
    printf("}\n");
    return 0;
  }
  printf("QRTR_AVAILABLE=1\n");
  printf("QMI_WDS=%d\n", has_wds);
  printf("QMI_NAS=%d\n", has_nas);
  printf("QMI_IMS=%d\n", has_ims);
  printf("QMI_IMSA=%d\n", has_imsa);
  printf("QMI_PDC=%d\n", has_pdc);
  printf("QMI_DSD=%d\n", has_dsd);
  printf("QMI_UIM=%d\n", has_uim);
  printf("QMI_IMSDCM_REGISTERED=%d\n", has_dcm);
  printf("SERVING_REG=%d\n", reg);
  printf("ACCESS_TECH=%s\n", tech);
  printf("NETWORK_4G_ONLY=%d\n", lte_only);
  printf("HAS_CS_RAT=%d\n", has_cs);
  printf("MCC=%s\n", mcc);
  printf("MNC=%s\n", mnc);
  printf("IMSA_REGISTERED=%d\n", ims_reg);
  printf("IMSA_REG_STATE=%d\n", ims_reg_state);
  printf("IMSA_VOLTE=%d\n", ims_volte);
  printf("IMSA_VOWIFI=%d\n", ims_vowifi);
  printf("IMSA_ERR_CODE=%u\n", (unsigned)ims_err_code);
  printf("IMSA_ERR_MSG=%s\n", ims_err_msg);
  printf("WDS_PCSCF=%s\n", wds_pcscf);
  printf("WDS_PCSCF_DOMAIN=%s\n", wds_info.pcscf_domain);
  printf("WDS_PCSCF_PCO=%d\n", wds_info.pcscf_using_pco);
  printf("WDS_IMCN_FLAG=%d\n", wds_info.has_imcn_flag ? wds_info.imcn_flag : -1);
  return 0;
}

static int cmd_get(const char *key) {
  struct ims_config cfg;
  ims_config_load(&cfg, NULL);
  if (strcmp(key, "volte_mode") == 0) printf("%s\n", cfg.volte_mode);
  else if (strcmp(key, "vowifi_mode") == 0) printf("%s\n", cfg.vowifi_mode);
  else if (strcmp(key, "volte_backend") == 0) printf("%s\n", cfg.volte_backend);
  else if (strcmp(key, "epdg_server") == 0) printf("%s\n", cfg.epdg_server);
  else if (strcmp(key, "ims_apn") == 0) printf("%s\n", cfg.ims_apn);
  else if (strcmp(key, "ims_sim_slot") == 0) printf("%d\n", cfg.ims_sim_slot);
  else if (strcmp(key, "active_mbn") == 0) printf("%s\n", cfg.active_mbn);
  else if (strcmp(key, "auto_install_mbn") == 0) printf("%d\n", cfg.auto_install_mbn);
  else if (strcmp(key, "vowifi_roaming") == 0) printf("%d\n", cfg.vowifi_roaming);
  else if (strcmp(key, "wfc_preference") == 0) printf("%s\n", cfg.wfc_preference);
  else if (strcmp(key, "vowifi_codec") == 0) printf("%s\n", cfg.vowifi_codec);
  else if (strcmp(key, "sip_realm") == 0) printf("%s\n", cfg.sip_realm);
  else if (strcmp(key, "pcscf_override") == 0) printf("%s\n", cfg.pcscf_override);
  else if (strcmp(key, "sip_transport") == 0) printf("%s\n", cfg.sip_transport);
  else if (strcmp(key, "sip_ipsec") == 0) printf("%s\n", cfg.sip_ipsec);
  else if (strcmp(key, "keep_lte_on_screen_off") == 0) printf("%d\n", cfg.keep_lte_on_screen_off);
  else if (strcmp(key, "volte_auto_plmns") == 0) printf("%s\n", cfg.volte_auto_plmns);
  else {
    fprintf(stderr, "Unknown key: %s\n", key);
    return 1;
  }
  return 0;
}

static int cmd_set_many(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "Usage: bananarchy-imsctl set <key> <value> [<key> <value> ...] | <key>=<value> ...\n");
    return 1;
  }
  if (ims_is_duress()) {
    fprintf(stderr, "Blocked in duress mode\n");
    return 1;
  }
  struct ims_config cfg;
  ims_config_load(&cfg, NULL);
  for (int i = 2; i < argc; ) {
    const char *arg = argv[i];
    const char *eq = strchr(arg, '=');
    if (eq && eq > arg) {
      char key[64];
      size_t klen = (size_t)(eq - arg);
      if (klen >= sizeof(key)) {
        fprintf(stderr, "Key too long: %s\n", arg);
        return 1;
      }
      memcpy(key, arg, klen);
      key[klen] = '\0';
      const char *val = eq + 1;
      if (ims_config_set_kv(&cfg, key, val) != 0) {
        fprintf(stderr, "Invalid setting %s=%s\n", key, val);
        return 1;
      }
      i++;
    } else {
      if (i + 1 >= argc) {
        fprintf(stderr, "Missing value for key: %s\n", arg);
        return 1;
      }
      if (ims_config_set_kv(&cfg, arg, argv[i + 1]) != 0) {
        fprintf(stderr, "Invalid setting %s=%s\n", arg, argv[i + 1]);
        return 1;
      }
      i += 2;
    }
  }
  if (ims_config_save(&cfg, NULL) != 0) {
    fprintf(stderr, "Failed to save %s: %s\n", ims_conf_path(), strerror(errno));
    return 1;
  }
  char rsp[256];
  (void)ims_sock_cmd("imsd.sock", "REFRESH", rsp, sizeof(rsp), 1500);
  return 0;
}

static int cmd_profile_inspect(const char *path) {
  struct ims_mbn_info info;
  if (ims_mbn_inspect_file(path, &info) != 0) {
    fprintf(stderr, "Invalid MBN %s: %s\n", path, info.err);
    return 1;
  }
  char plmns[512];
  format_plmns(&info, plmns, sizeof(plmns));
  printf("VALID=1\n");
  printf("ID=%s\n", info.id);
  printf("CONFIG_TYPE=%s\n", info.is_sw_config ? "SW" : (info.config_type == 0 ? "HW" : "UNKNOWN"));
  printf("CONFIG_TYPE_RAW=%u\n", (unsigned)info.config_type);
  printf("MCFG_FORMAT=%u\n", (unsigned)info.mcfg_format_ver);
  printf("ITEMS=%u\n", (unsigned)info.num_items);
  printf("SIZE=%zu\n", info.file_size);
  printf("SHA1=%s\n", info.sha1_hex);
  printf("VERSION=%s\n", info.version_str);
  printf("DESCRIPTION=%s\n", info.description);
  printf("IMS_CAPABLE=%d\n", ims_mbn_is_ims_capable(&info));
  printf("TRL_FLAGS=0x%x\n", (unsigned)info.trl_flags);
  printf("HAS_NV_67218=%d\n", info.has_nv_67218);
  printf("HAS_IMS_EFS=%d\n", info.has_ims_efs);
  printf("PLMNS=%s\n", plmns);
  return 0;
}

static int cmd_profile(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "Usage: bananarchy-imsctl profile <list|inspect|install|select|remove|reset-default>\n");
    return 1;
  }
  const char *sub = argv[2];
  struct ims_config cfg;
  ims_config_load(&cfg, NULL);

  if (strcmp(sub, "list") == 0) {
    int tsv = (argc >= 4 && strcmp(argv[3], "--tsv") == 0);
    struct ims_mbn_info items[IMS_MAX_PROFILES];
    size_t n = ims_profile_list(items, IMS_MAX_PROFILES);
    for (size_t i = 0; i < n; i++) {
      char plmns[512];
      format_plmns(&items[i], plmns, sizeof(plmns));
      int active = (cfg.active_mbn[0] && strcmp(cfg.active_mbn, items[i].id) == 0) ? 1 : 0;
      if (tsv) {
        printf("%s\t%d\t%s\t%d\t%s\t%s\t%s\n",
               items[i].id, active, items[i].is_sw_config ? "SW" : "HW",
               ims_mbn_is_ims_capable(&items[i]),
               items[i].version_str, plmns, items[i].description);
      } else {
        printf("%c %-20s %-3s ims=%d v=%-10s plmn=%-14s %s\n",
               active ? '*' : ' ', items[i].id, items[i].is_sw_config ? "SW" : "HW",
               ims_mbn_is_ims_capable(&items[i]),
               items[i].version_str, plmns, items[i].description);
      }
    }
    return 0;
  }

  if (strcmp(sub, "inspect") == 0) {
    if (argc < 4) {
      fprintf(stderr, "Missing MBN path\n");
      return 1;
    }
    return cmd_profile_inspect(argv[3]);
  }

  if (ims_is_duress()) {
    fprintf(stderr, "Blocked in duress mode\n");
    return 1;
  }

  if (strcmp(sub, "install") == 0) {
    if (argc < 4) {
      fprintf(stderr, "Missing MBN path\n");
      return 1;
    }
    int activate = 0;
    for (int i = 4; i < argc; i++) {
      if (strcmp(argv[i], "--activate") == 0) {
        activate = 1;
      }
    }
    struct ims_mbn_info info;
    if (ims_profile_install(argv[3], &info) != 0) {
      fprintf(stderr, "Install failed: %s\n", info.err);
      return 1;
    }
    char cmd[64], rsp[256];
    if (activate) {
      ims_str_copy(cfg.active_mbn, sizeof(cfg.active_mbn), info.id);
      (void)ims_config_save(&cfg, NULL);
      snprintf(cmd, sizeof(cmd), "PDC_SELECT %s", info.id);
      (void)ims_sock_cmd("imsd.sock", cmd, rsp, sizeof(rsp), 3000);
    } else {
      snprintf(cmd, sizeof(cmd), "PDC_LOAD %s", info.id);
      (void)ims_sock_cmd("imsd.sock", cmd, rsp, sizeof(rsp), 3000);
    }
    printf("INSTALLED=%s\nDESCRIPTION=%s\nVERSION=%s\nACTIVATED=%d\n",
           info.id, info.description, info.version_str, activate);
    return 0;
  }

  if (strcmp(sub, "select") == 0) {
    if (argc < 4 || !ims_is_valid_profile_id(argv[3])) {
      fprintf(stderr, "Invalid or missing profile ID\n");
      return 1;
    }
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s/%s.mbn", ims_profiles_dir(), argv[3]);
    struct ims_mbn_info info;
    if (ims_mbn_inspect_file(p, &info) != 0 || !info.is_sw_config) {
      fprintf(stderr, "Profile not installed or invalid SW MBN: %s\n", argv[3]);
      return 1;
    }
    ims_str_copy(cfg.active_mbn, sizeof(cfg.active_mbn), argv[3]);
    if (ims_config_save(&cfg, NULL) != 0) {
      fprintf(stderr, "Failed to update config\n");
      return 1;
    }
    char cmd[64], rsp[256];
    snprintf(cmd, sizeof(cmd), "PDC_SELECT %s", argv[3]);
    (void)ims_sock_cmd("imsd.sock", cmd, rsp, sizeof(rsp), 3000);
    printf("SELECTED=%s\n", argv[3]);
    return 0;
  }

  if (strcmp(sub, "remove") == 0) {
    if (argc < 4) {
      fprintf(stderr, "Missing profile ID\n");
      return 1;
    }
    char err[128];
    if (ims_profile_remove(argv[3], err, sizeof(err)) != 0) {
      fprintf(stderr, "Remove failed: %s\n", err);
      return 1;
    }
    if (strcmp(cfg.active_mbn, argv[3]) == 0) {
      cfg.active_mbn[0] = '\0';
      (void)ims_config_save(&cfg, NULL);
    }
    char cmd[64], rsp[256];
    snprintf(cmd, sizeof(cmd), "PDC_DELETE %s", argv[3]);
    (void)ims_sock_cmd("imsd.sock", cmd, rsp, sizeof(rsp), 2000);
    printf("REMOVED=%s\n", argv[3]);
    return 0;
  }

  if (strcmp(sub, "reset-default") == 0) {
    cfg.active_mbn[0] = '\0';
    (void)ims_config_save(&cfg, NULL);
    char rsp[256];
    (void)ims_sock_cmd("imsd.sock", "PDC_RESET", rsp, sizeof(rsp), 2000);
    printf("RESET=1\n");
    return 0;
  }

  fprintf(stderr, "Unknown profile subcommand: %s\n", sub);
  return 1;
}

static int cmd_auto_match(void) {
  if (ims_is_duress()) {
    fprintf(stderr, "Blocked in duress mode\n");
    return 1;
  }
  char rsp[512];
  if (ims_sock_cmd("imsd.sock", "AUTO_MATCH", rsp, sizeof(rsp), 15000) == 0 && rsp[0]) {
    printf("%s", rsp);
    return (strncmp(rsp, "OK", 2) == 0) ? 0 : 1;
  }

  /* Offline / no-daemon fallback via QRTR NAS / DMS IMSI + profile/firmware match. */
  struct ims_qrtr_ep ep;
  char mcc[8] = "", mnc[8] = "", tech[32] = "", imsi[32] = "";
  if (ims_qrtr_open(&ep) == 0) {
    int reg = 0, lte = 0, cs = 0;
    (void)ims_qmi_nas_get_serving(&ep, 100U, &reg, &lte, &cs, tech, sizeof(tech), mcc, mnc);
    if (!mcc[0] || !mnc[0]) {
      (void)ims_qmi_dms_get_imsi(&ep, 102U, imsi, sizeof(imsi));
    }
    ims_qrtr_close(&ep);
  }
  const char *env_mcc = getenv("BANANARCHY_MOCK_MCC");
  const char *env_mnc = getenv("BANANARCHY_MOCK_MNC");
  if (!mcc[0] && env_mcc) ims_str_copy(mcc, sizeof(mcc), env_mcc);
  if (!mnc[0] && env_mnc) ims_str_copy(mnc, sizeof(mnc), env_mnc);

  struct ims_mbn_info match;
  int got_match = 0;
  if (mcc[0] && mnc[0]) {
    got_match = ims_profile_auto_match_or_install(mcc, mnc, 1, &match, NULL);
  } else if (imsi[0]) {
    got_match = ims_profile_auto_match_imsi(imsi, 1, &match, mcc, mnc, NULL);
  }
  if (got_match) {
    struct ims_config cfg;
    ims_config_load(&cfg, NULL);
    ims_str_copy(cfg.active_mbn, sizeof(cfg.active_mbn), match.id);
    (void)ims_config_save(&cfg, NULL);
    printf("OK MATCHED=%s PLMN=%s-%s DESC=%s\n", match.id, mcc, mnc, match.description);
    return 0;
  }
  printf("NO_MATCH PLMN=%s-%s\n", mcc, mnc);
  return 1;
}

static int cmd_wds_ensure_profile(int argc, char **argv) {
  if (ims_is_duress()) {
    fprintf(stderr, "Blocked in duress mode\n");
    return 1;
  }
  struct ims_config cfg;
  ims_config_load(&cfg, NULL);
  const char *apn = (argc >= 3 && argv[2][0]) ? argv[2] : cfg.ims_apn;
  uint32_t hint = (argc >= 4 && argv[3][0]) ? (uint32_t)strtoul(argv[3], NULL, 10) : 0U;
  uint8_t pdp = IMS_QMI_WDS_PDP_TYPE_IPV4V6;
  if (argc >= 5 && (strcmp(argv[4], "ipv6") == 0 || strcmp(argv[4], "6") == 0 ||
                    strcmp(argv[4], "v6") == 0)) {
    pdp = IMS_QMI_WDS_PDP_TYPE_IPV6;
  }
  struct ims_qrtr_ep ep;
  if (ims_qrtr_open(&ep) != 0) {
    printf("WDS_PROFILE=0\nMODIFIED=0\n");
    return 1;
  }
  uint32_t prof_idx = 0U;
  int modified = 0;
  int rc = ims_qmi_wds_ensure_ims_profile(&ep, 100U, cfg.ims_sim_slot, apn, hint,
                                          pdp, &prof_idx, &modified);
  ims_qrtr_close(&ep);
  printf("WDS_PROFILE=%u\nMODIFIED=%d\n", (unsigned)prof_idx, modified);
  return (rc == 0 && prof_idx > 0U) ? 0 : 1;
}

static int cmd_wds_get_pcscf(int argc, char **argv) {
  struct ims_config cfg;
  ims_config_load(&cfg, NULL);
  uint8_t ip_fam = 6U;
  if (argc >= 3 && (strcmp(argv[2], "ipv4") == 0 || strcmp(argv[2], "4") == 0 ||
                    strcmp(argv[2], "v4") == 0)) {
    ip_fam = 4U;
  }
  uint16_t sio_port = IMS_QMI_SIO_PORT_A2_MUX_RMNET2;
  if (argc >= 4 && argv[3][0]) {
    sio_port = (uint16_t)strtoul(argv[3], NULL, 0);
  }
  struct ims_qrtr_ep ep;
  if (ims_qrtr_open(&ep) != 0) {
    printf("PCSCF=\nPCSCF_V6=\nPCSCF_V4=\nPCSCF_DOMAIN=\nPCSCF_PCO=0\nIMCN_FLAG=-1\n");
    return 1;
  }
  struct ims_wds_runtime_info info;
  int rc = ims_qmi_wds_get_runtime_pcscf(&ep, 150U, cfg.ims_sim_slot, sio_port,
                                         ip_fam, &info);
  ims_qrtr_close(&ep);
  if (rc != 0) {
    printf("PCSCF=\nPCSCF_V6=\nPCSCF_V4=\nPCSCF_DOMAIN=\nPCSCF_PCO=0\nIMCN_FLAG=-1\n");
    return 1;
  }
  const char *best = info.pcscf_v6[0] ? info.pcscf_v6
                                      : (info.pcscf_v4[0] ? info.pcscf_v4 : info.pcscf_domain);
  printf("PCSCF=%s\n", best);
  printf("PCSCF_V6=%s\n", info.pcscf_v6);
  printf("PCSCF_V4=%s\n", info.pcscf_v4);
  printf("PCSCF_DOMAIN=%s\n", info.pcscf_domain);
  printf("PCSCF_PCO=%d\n", info.pcscf_using_pco);
  printf("IMCN_FLAG=%d\n", info.has_imcn_flag ? info.imcn_flag : -1);
  return 0;
}

static int cmd_vowifi_forward(const char *verb, int argc, char **argv, int start_idx) {
  char cmd[1024];
  size_t off = (size_t)snprintf(cmd, sizeof(cmd), "%s", verb);
  for (int i = start_idx; i < argc && off + 2 < sizeof(cmd); i++) {
    int n = snprintf(cmd + off, sizeof(cmd) - off, " %s", argv[i]);
    if (n < 0 || off + (size_t)n >= sizeof(cmd)) {
      break;
    }
    off += (size_t)n;
  }
  char rsp[512];
  if (ims_sock_cmd("vowifi.sock", cmd, rsp, sizeof(rsp), 4000) != 0 || !rsp[0]) {
    fprintf(stderr, "ERR vowifi daemon unavailable\n");
    return 1;
  }
  printf("%s", rsp);
  return (strncmp(rsp, "OK", 2) == 0) ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr,
            "Usage: bananarchy-imsctl <status|probe|get|set|profile|auto-match|notify|"
            "wds-ensure-profile|wds-get-pcscf|call-dial|call-dial-bb|call-accept|"
            "call-hangup|call-mute|call-dtmf|blackbox|sms-send> ...\n");
    return 1;
  }
  const char *cmd = argv[1];
  if (strcmp(cmd, "status") == 0) {
    return cmd_status(argc, argv);
  }
  if (strcmp(cmd, "probe") == 0) {
    return cmd_probe(argc, argv);
  }
  if (strcmp(cmd, "get") == 0) {
    if (argc < 3) {
      fprintf(stderr, "Usage: bananarchy-imsctl get <key>\n");
      return 1;
    }
    return cmd_get(argv[2]);
  }
  if (strcmp(cmd, "set") == 0) {
    return cmd_set_many(argc, argv);
  }
  if (strcmp(cmd, "profile") == 0) {
    return cmd_profile(argc, argv);
  }
  if (strcmp(cmd, "auto-match") == 0) {
    return cmd_auto_match();
  }
  if (strcmp(cmd, "wds-ensure-profile") == 0) {
    return cmd_wds_ensure_profile(argc, argv);
  }
  if (strcmp(cmd, "wds-get-pcscf") == 0) {
    return cmd_wds_get_pcscf(argc, argv);
  }
  if (strcmp(cmd, "notify") == 0) {
    char msg[256], rsp[256];
    const char *ifn = (argc >= 3) ? argv[2] : "any";
    const char *evt = (argc >= 4) ? argv[3] : "change";
    snprintf(msg, sizeof(msg), "NET_EVENT %s %s", ifn, evt);
    if (ims_sock_cmd("imsd.sock", msg, rsp, sizeof(rsp), 1500) == 0) {
      return 0;
    }
    return 0; /* Non-blocking dispatcher safe */
  }
  if (strcmp(cmd, "call-dial") == 0) {
    if (argc < 3) {
      fprintf(stderr, "Usage: bananarchy-imsctl call-dial <number>\n");
      return 1;
    }
    return cmd_vowifi_forward("DIAL", argc, argv, 2);
  }
  if (strcmp(cmd, "call-dial-bb") == 0) {
    if (argc < 3) {
      fprintf(stderr, "Usage: bananarchy-imsctl call-dial-bb <number>\n");
      return 1;
    }
    return cmd_vowifi_forward("DIAL_BB", argc, argv, 2);
  }
  if (strcmp(cmd, "blackbox") == 0) {
    if (argc < 3) {
      fprintf(stderr, "Usage: bananarchy-imsctl blackbox <subcmd...>\n");
      return 1;
    }
    return cmd_vowifi_forward("BLACKBOX", argc, argv, 2);
  }
  if (strcmp(cmd, "call-accept") == 0) {
    return cmd_vowifi_forward("ACCEPT", argc, argv, 2);
  }
  if (strcmp(cmd, "call-hangup") == 0) {
    return cmd_vowifi_forward("HANGUP", argc, argv, 2);
  }
  if (strcmp(cmd, "call-mute") == 0) {
    if (argc < 3) {
      fprintf(stderr, "Usage: bananarchy-imsctl call-mute <0|1>\n");
      return 1;
    }
    return cmd_vowifi_forward("MUTE", argc, argv, 2);
  }
  if (strcmp(cmd, "call-dtmf") == 0) {
    if (argc < 3) {
      fprintf(stderr, "Usage: bananarchy-imsctl call-dtmf <digits>\n");
      return 1;
    }
    return cmd_vowifi_forward("DTMF", argc, argv, 2);
  }
  if (strcmp(cmd, "sms-send") == 0) {
    if (argc < 4) {
      fprintf(stderr, "Usage: bananarchy-imsctl sms-send <number> <text>\n");
      return 1;
    }
    return cmd_vowifi_forward("SMS_SEND", argc, argv, 2);
  }

  fprintf(stderr, "Unknown command: %s\n", cmd);
  return 1;
}
