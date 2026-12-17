#ifndef BANANARCHY_IMS_QRTR_H
#define BANANARCHY_IMS_QRTR_H

/* QMI QMUX + AF_QIPCRTR client/server helper with BANANARCHY_QRTR_MOCK_SOCK test support. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#if defined(__has_include) && __has_include(<linux/qrtr.h>)
#include <linux/qrtr.h>
#else
struct sockaddr_qrtr {
  sa_family_t sq_family;
  uint32_t sq_node;
  uint32_t sq_port;
};
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif
#ifndef QRTR_PORT_CTRL
#define QRTR_PORT_CTRL 0xfffffffeU
#endif
#ifndef QRTR_TYPE_NEW_SERVER
#define QRTR_TYPE_NEW_SERVER 4U
#define QRTR_TYPE_DEL_SERVER 5U
#define QRTR_TYPE_NEW_LOOKUP 10U
#define QRTR_TYPE_DEL_LOOKUP 11U
#endif

/* QMI Service IDs (verified against rootfs libqmi-glib.so.5). */
#define IMS_QMI_SVC_WDS    0x0001U
#define IMS_QMI_SVC_DMS    0x0002U
#define IMS_QMI_SVC_NAS    0x0003U
#define IMS_QMI_SVC_UIM    0x000BU
#define IMS_QMI_SVC_IMS    0x0012U /* IMSS */
#define IMS_QMI_SVC_IMSA   0x0021U
#define IMS_QMI_SVC_PDC    0x0024U
#define IMS_QMI_SVC_DSD    0x002AU
#define IMS_QMI_SVC_DPM    0x002FU
#define IMS_QMI_SVC_IMSDCM 0x0302U

/* QMI Message IDs (verified against rootfs libqmi-glib.so.5). */
#define IMS_QMI_NAS_INDICATION_REGISTER  0x0003U
#define IMS_QMI_NAS_GET_SERVING_SYSTEM   0x0024U
#define IMS_QMI_NAS_GET_SYS_SEL_PREF     0x0034U
#define IMS_QMI_NAS_BIND_SUBSCRIPTION    0x0045U

#define IMS_QMI_DMS_UIM_GET_IMSI         0x0043U

#define IMS_QMI_UIM_READ_TRANSPARENT     0x0020U
#define IMS_QMI_UIM_READ_RECORD          0x0021U
#define IMS_QMI_UIM_GET_CARD_STATUS      0x002FU
#define IMS_QMI_UIM_AUTHENTICATE         0x0034U
#define IMS_QMI_UIM_SEND_APDU            0x003BU
#define IMS_QMI_UIM_LOGICAL_CHANNEL      0x003FU
#define IMS_QMI_UIM_OPEN_LOGICAL_CHANNEL 0x0042U

#define IMS_QMI_IMS_SET_POLICY_SETTINGS  0x0047U
#define IMS_QMI_IMS_GET_POLICY_SETTINGS  0x0048U
#define IMS_QMI_IMS_SET_SERVICES_ENABLED 0x008FU
#define IMS_QMI_IMS_GET_SERVICES_ENABLED 0x0090U
#define IMS_QMI_IMS_BIND                 0x0098U

#define IMS_QMI_IMSA_GET_REG_STATUS      0x0020U
#define IMS_QMI_IMSA_GET_SVC_STATUS      0x0021U
#define IMS_QMI_IMSA_REGISTER_IND        0x0022U
#define IMS_QMI_IMSA_REG_STATUS_IND      0x0023U
#define IMS_QMI_IMSA_SVC_STATUS_IND      0x0024U
#define IMS_QMI_IMSA_BIND                0x0033U
#define IMS_QMI_IMSA_GET_BIND            0x0034U

#define IMS_QMI_PDC_RESET                0x0020U
#define IMS_QMI_PDC_REGISTER             0x0020U
#define IMS_QMI_PDC_GET_SELECTED_CONFIG  0x0022U
#define IMS_QMI_PDC_SET_SELECTED_CONFIG  0x0023U
#define IMS_QMI_PDC_LIST_CONFIGS         0x0024U
#define IMS_QMI_PDC_DELETE_CONFIG        0x0025U
#define IMS_QMI_PDC_LOAD_CONFIG          0x0026U
#define IMS_QMI_PDC_ACTIVATE_CONFIG      0x0027U
#define IMS_QMI_PDC_GET_CONFIG_INFO      0x0028U
#define IMS_QMI_PDC_DEACTIVATE_CONFIG    0x002BU

#define IMS_QMI_DSD_GET_SYSTEM_STATUS    0x0024U
#define IMS_QMI_DSD_SYSTEM_STATUS_CHANGE 0x0025U
#define IMS_QMI_DSD_GET_APN_INFO         0x0033U
#define IMS_QMI_DSD_SET_APN_TYPE         0x0051U

#define IMS_QMI_WDS_CREATE_PROFILE       0x0027U
#define IMS_QMI_WDS_MODIFY_PROFILE       0x0028U
#define IMS_QMI_WDS_GET_PROFILE_LIST     0x002AU
#define IMS_QMI_WDS_GET_PROFILE_SETTINGS 0x002BU
#define IMS_QMI_WDS_GET_CURRENT_SETTINGS 0x002DU
#define IMS_QMI_WDS_SET_IP_FAMILY        0x004DU
#define IMS_QMI_WDS_BIND_DATA_PORT       0x0089U
#define IMS_QMI_WDS_BIND_MUX_DATA_PORT   0x00A2U
#define IMS_QMI_WDS_BIND_SUBSCRIPTION    0x00AFU

#define IMS_QMI_SIO_PORT_A2_MUX_RMNET2   0x0E06U
#define IMS_QMI_DATA_EP_TYPE_BAM_DMUX    5U
#define IMS_QMI_WDS_PDP_TYPE_IPV4        0U
#define IMS_QMI_WDS_PDP_TYPE_IPV6        2U
#define IMS_QMI_WDS_PDP_TYPE_IPV4V6      3U
#define IMS_QMI_WDS_APN_TYPE_IMS         0x02ULL
#define IMS_QMI_WDS_REQ_SETTINGS_IMS     0x0001BF10U

#define IMS_QMI_IMSDCM_PDP_ACTIVATE      0x0020U
#define IMS_QMI_IMSDCM_PDP_DEACTIVATE    0x0021U

/* QMUX flags */
#define IMS_QMI_FLAG_REQ 0x00U
#define IMS_QMI_FLAG_RSP 0x02U
#define IMS_QMI_FLAG_IND 0x04U

/* Mock QRTR router wire framing when BANANARCHY_QRTR_MOCK_SOCK is set. */
#define IMS_MOCK_MAGIC        0x51525452U /* "QRTR" */
#define IMS_MOCK_MSG_LOOKUP   1U
#define IMS_MOCK_MSG_REGISTER 2U
#define IMS_MOCK_MSG_DATA     3U

struct ims_qrtr_mock_pkt {
  uint32_t magic;
  uint32_t msg_type;
  uint32_t src_node;
  uint32_t src_port;
  uint32_t dst_node;
  uint32_t dst_port;
  uint32_t service;
  uint32_t instance;
  uint32_t payload_len;
  uint8_t payload[4096];
};

struct ims_qrtr_ep {
  int fd;
  int is_mock;
  uint32_t local_node;
  uint32_t local_port;
};

struct ims_qrtr_addr {
  uint32_t node;
  uint32_t port;
};

static inline void ims_qmi_put_le16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static inline void ims_qmi_put_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)((v >> 8) & 0xFFU);
  p[2] = (uint8_t)((v >> 16) & 0xFFU);
  p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline void ims_qmi_put_le64(uint8_t *p, uint64_t v) {
  for (int i = 0; i < 8; i++) {
    p[i] = (uint8_t)((v >> (i * 8)) & 0xFFU);
  }
}

static inline uint64_t ims_qmi_get_le64(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; i++) {
    v |= ((uint64_t)p[i]) << (i * 8);
  }
  return v;
}

static inline uint16_t ims_qmi_get_le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t ims_qmi_get_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int ims_qmi_tlv_add(uint8_t *buf, size_t cap, size_t *off,
                                  uint8_t type, const void *val, uint16_t len) {
  if (!buf || !off || *off + 3U + (size_t)len > cap) {
    return -1;
  }
  buf[*off] = type;
  ims_qmi_put_le16(buf + *off + 1, len);
  if (len > 0 && val) {
    memcpy(buf + *off + 3, val, len);
  }
  *off += 3U + (size_t)len;
  return 0;
}

static inline const uint8_t *ims_qmi_tlv_find(const uint8_t *tlvs, size_t tlvs_len,
                                              uint8_t type, uint16_t *out_len) {
  size_t off = 0;
  while (off + 3 <= tlvs_len) {
    uint8_t t = tlvs[off];
    uint16_t l = ims_qmi_get_le16(tlvs + off + 1);
    off += 3;
    if (off + l > tlvs_len) {
      break;
    }
    if (t == type) {
      if (out_len) {
        *out_len = l;
      }
      return tlvs + off;
    }
    off += l;
  }
  return NULL;
}

static inline int ims_qmi_check_result(const uint8_t *msg, size_t msg_len, uint16_t *out_err) {
  if (!msg || msg_len < 7) {
    if (out_err) {
      *out_err = 0xFFFFU;
    }
    return -1;
  }
  uint16_t tlv_len = ims_qmi_get_le16(msg + 5);
  if (7U + (size_t)tlv_len > msg_len) {
    if (out_err) {
      *out_err = 0xFFFFU;
    }
    return -1;
  }
  uint16_t rl = 0;
  const uint8_t *rv = ims_qmi_tlv_find(msg + 7, tlv_len, 0x02U, &rl);
  if (!rv || rl < 4) {
    if (out_err) {
      *out_err = 0;
    }
    return 0;
  }
  uint16_t res = ims_qmi_get_le16(rv);
  uint16_t err = ims_qmi_get_le16(rv + 2);
  if (out_err) {
    *out_err = err;
  }
  return (res == 0) ? 0 : -1;
}

static inline size_t ims_qmi_pack_msg(uint8_t *out, size_t cap, uint8_t flags,
                                      uint16_t txn_id, uint16_t msg_id,
                                      const uint8_t *tlvs, size_t tlvs_len) {
  if (!out || cap < 7U + tlvs_len || tlvs_len > 65535U) {
    return 0;
  }
  out[0] = flags;
  ims_qmi_put_le16(out + 1, txn_id);
  ims_qmi_put_le16(out + 3, msg_id);
  ims_qmi_put_le16(out + 5, (uint16_t)tlvs_len);
  if (tlvs_len > 0 && tlvs) {
    memcpy(out + 7, tlvs, tlvs_len);
  }
  return 7U + tlvs_len;
}

static inline const char *ims_qrtr_mock_path(void) {
  const char *p = getenv("BANANARCHY_QRTR_MOCK_SOCK");
  return (p && *p) ? p : NULL;
}

static inline int ims_qrtr_open(struct ims_qrtr_ep *ep) {
  if (!ep) {
    return -1;
  }
  memset(ep, 0, sizeof(*ep));
  ep->fd = -1;
  const char *mock = ims_qrtr_mock_path();
  if (mock) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) {
      fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
      if (fd < 0) {
        return -1;
      }
      struct sockaddr_un local_addr;
      memset(&local_addr, 0, sizeof(local_addr));
      local_addr.sun_family = AF_UNIX;
      snprintf(local_addr.sun_path, sizeof(local_addr.sun_path),
               "/tmp/.ba_qrtr_%ld_%d", (long)getpid(), fd);
      unlink(local_addr.sun_path);
      if (bind(fd, (struct sockaddr *)&local_addr, sizeof(local_addr)) != 0) {
        close(fd);
        return -1;
      }
    }
    struct sockaddr_un remote;
    memset(&remote, 0, sizeof(remote));
    remote.sun_family = AF_UNIX;
    if (strlen(mock) >= sizeof(remote.sun_path)) {
      close(fd);
      return -1;
    }
    memcpy(remote.sun_path, mock, strlen(mock) + 1);
    if (connect(fd, (struct sockaddr *)&remote, sizeof(remote)) != 0) {
      close(fd);
      return -1;
    }
    ep->fd = fd;
    ep->is_mock = 1;
    ep->local_node = 1;
    ep->local_port = (uint32_t)(((getpid() & 0xFFFFU) << 8) ^ (uint32_t)fd);
    return 0;
  }

  int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return -1;
  }
  struct sockaddr_qrtr sq;
  socklen_t slen = sizeof(sq);
  memset(&sq, 0, sizeof(sq));
  if (getsockname(fd, (struct sockaddr *)&sq, &slen) == 0) {
    ep->local_node = sq.sq_node;
    ep->local_port = sq.sq_port;
  }
  ep->fd = fd;
  ep->is_mock = 0;
  return 0;
}

static inline void ims_qrtr_close(struct ims_qrtr_ep *ep) {
  if (!ep) {
    return;
  }
  if (ep->fd >= 0) {
    close(ep->fd);
    ep->fd = -1;
  }
}

static inline int ims_qrtr_lookup(struct ims_qrtr_ep *ep, uint32_t service,
                                  uint32_t instance_mask, int timeout_ms,
                                  struct ims_qrtr_addr *out) {
  if (!ep || ep->fd < 0 || !out) {
    return -1;
  }
  if (ep->is_mock) {
    struct ims_qrtr_mock_pkt req;
    memset(&req, 0, sizeof(req));
    req.magic = IMS_MOCK_MAGIC;
    req.msg_type = IMS_MOCK_MSG_LOOKUP;
    req.src_node = ep->local_node;
    req.src_port = ep->local_port;
    req.service = service;
    req.instance = instance_mask;
    if (send(ep->fd, &req, offsetof(struct ims_qrtr_mock_pkt, payload), 0) < 0) {
      return -1;
    }
    struct pollfd pfd;
    pfd.fd = ep->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, timeout_ms) <= 0) {
      return -1;
    }
    struct ims_qrtr_mock_pkt rsp;
    ssize_t n = recv(ep->fd, &rsp, sizeof(rsp), 0);
    if (n < (ssize_t)offsetof(struct ims_qrtr_mock_pkt, payload) ||
        rsp.magic != IMS_MOCK_MAGIC || rsp.dst_port == 0) {
      return -1;
    }
    out->node = rsp.dst_node;
    out->port = rsp.dst_port;
    return 0;
  }

  /* Live AF_QIPCRTR control lookup. */
  uint32_t ctrl[5];
  ctrl[0] = QRTR_TYPE_NEW_LOOKUP;
  ctrl[1] = service;
  ctrl[2] = instance_mask;
  ctrl[3] = 0;
  ctrl[4] = 0;
  struct sockaddr_qrtr csq;
  memset(&csq, 0, sizeof(csq));
  csq.sq_family = AF_QIPCRTR;
  csq.sq_node = ep->local_node;
  csq.sq_port = QRTR_PORT_CTRL;
  if (sendto(ep->fd, ctrl, sizeof(ctrl), 0, (struct sockaddr *)&csq, sizeof(csq)) < 0) {
    return -1;
  }

  int found = 0;
  for (int iter = 0; iter < 16; iter++) {
    struct pollfd pfd;
    pfd.fd = ep->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int prc = poll(&pfd, 1, iter == 0 ? timeout_ms : 150);
    if (prc <= 0) {
      break;
    }
    uint32_t pkt[16];
    struct sockaddr_qrtr from;
    socklen_t flen = sizeof(from);
    memset(&from, 0, sizeof(from));
    ssize_t r = recvfrom(ep->fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&from, &flen);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (from.sq_port != QRTR_PORT_CTRL) {
      continue;
    }
    if (r >= 20 && pkt[0] == QRTR_TYPE_NEW_SERVER) {
      if (pkt[3] == 0 && pkt[4] == 0) {
        break; /* End-of-lookup terminator from kernel QRTR */
      }
      if (pkt[1] == service) {
        out->node = pkt[3];
        out->port = pkt[4];
        found = 1;
      }
    }
  }
  ctrl[0] = QRTR_TYPE_DEL_LOOKUP;
  (void)sendto(ep->fd, ctrl, sizeof(ctrl), 0, (struct sockaddr *)&csq, sizeof(csq));
  return found ? 0 : -1;
}

static inline int ims_qrtr_register_server(struct ims_qrtr_ep *ep, uint32_t service,
                                           uint32_t instance) {
  if (!ep || ep->fd < 0) {
    return -1;
  }
  if (ep->is_mock) {
    struct ims_qrtr_mock_pkt req;
    memset(&req, 0, sizeof(req));
    req.magic = IMS_MOCK_MAGIC;
    req.msg_type = IMS_MOCK_MSG_REGISTER;
    req.src_node = ep->local_node;
    req.src_port = ep->local_port;
    req.service = service;
    req.instance = instance;
    if (send(ep->fd, &req, offsetof(struct ims_qrtr_mock_pkt, payload), 0) < 0) {
      return -1;
    }
    return 0;
  }

  uint32_t ctrl[5];
  ctrl[0] = QRTR_TYPE_NEW_SERVER;
  ctrl[1] = service;
  ctrl[2] = instance;
  ctrl[3] = ep->local_node;
  ctrl[4] = ep->local_port;
  struct sockaddr_qrtr csq;
  memset(&csq, 0, sizeof(csq));
  csq.sq_family = AF_QIPCRTR;
  csq.sq_node = ep->local_node;
  csq.sq_port = QRTR_PORT_CTRL;
  return sendto(ep->fd, ctrl, sizeof(ctrl), 0, (struct sockaddr *)&csq, sizeof(csq)) < 0 ? -1 : 0;
}

static inline int ims_qrtr_send(struct ims_qrtr_ep *ep, const struct ims_qrtr_addr *dst,
                                const uint8_t *payload, size_t len) {
  if (!ep || ep->fd < 0 || !dst || !payload || len == 0 || len > 4096) {
    return -1;
  }
  if (ep->is_mock) {
    struct ims_qrtr_mock_pkt pkt;
    memset(&pkt, 0, offsetof(struct ims_qrtr_mock_pkt, payload));
    pkt.magic = IMS_MOCK_MAGIC;
    pkt.msg_type = IMS_MOCK_MSG_DATA;
    pkt.src_node = ep->local_node;
    pkt.src_port = ep->local_port;
    pkt.dst_node = dst->node;
    pkt.dst_port = dst->port;
    pkt.payload_len = (uint32_t)len;
    memcpy(pkt.payload, payload, len);
    size_t total = offsetof(struct ims_qrtr_mock_pkt, payload) + len;
    return (send(ep->fd, &pkt, total, 0) < 0) ? -1 : 0;
  }
  struct sockaddr_qrtr dsq;
  memset(&dsq, 0, sizeof(dsq));
  dsq.sq_family = AF_QIPCRTR;
  dsq.sq_node = dst->node;
  dsq.sq_port = dst->port;
  return (sendto(ep->fd, payload, len, 0, (struct sockaddr *)&dsq, sizeof(dsq)) < 0) ? -1 : 0;
}

static inline ssize_t ims_qrtr_recv(struct ims_qrtr_ep *ep, struct ims_qrtr_addr *src,
                                    uint8_t *buf, size_t cap, int timeout_ms) {
  if (!ep || ep->fd < 0 || !buf || cap == 0) {
    return -1;
  }
  struct pollfd pfd;
  pfd.fd = ep->fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int prc = poll(&pfd, 1, timeout_ms);
  if (prc <= 0) {
    return (prc == 0) ? 0 : -1;
  }
  if (ep->is_mock) {
    struct ims_qrtr_mock_pkt pkt;
    ssize_t n = recv(ep->fd, &pkt, sizeof(pkt), 0);
    if (n < (ssize_t)offsetof(struct ims_qrtr_mock_pkt, payload) || pkt.magic != IMS_MOCK_MAGIC) {
      return -1;
    }
    if (pkt.msg_type != IMS_MOCK_MSG_DATA) {
      return 0;
    }
    size_t plen = pkt.payload_len;
    if (plen > sizeof(pkt.payload)) {
      plen = sizeof(pkt.payload);
    }
    if (plen > cap) {
      plen = cap;
    }
    memcpy(buf, pkt.payload, plen);
    if (src) {
      src->node = pkt.src_node;
      src->port = pkt.src_port;
    }
    return (ssize_t)plen;
  }
  struct sockaddr_qrtr ssq;
  socklen_t slen = sizeof(ssq);
  memset(&ssq, 0, sizeof(ssq));
  ssize_t r = recvfrom(ep->fd, buf, cap, 0, (struct sockaddr *)&ssq, &slen);
  if (r > 0 && src) {
    src->node = ssq.sq_node;
    src->port = ssq.sq_port;
  }
  return r;
}

static inline int ims_qmi_transact(struct ims_qrtr_ep *ep, const struct ims_qrtr_addr *dst,
                                   uint16_t txn_id, uint16_t msg_id,
                                   const uint8_t *req_tlvs, size_t req_tlvs_len,
                                   int timeout_ms, uint8_t *rsp_buf, size_t rsp_cap,
                                   size_t *out_rsp_len) {
  uint8_t req[4096];
  size_t req_len = ims_qmi_pack_msg(req, sizeof(req), IMS_QMI_FLAG_REQ, txn_id, msg_id,
                                    req_tlvs, req_tlvs_len);
  if (req_len == 0) {
    return -1;
  }
  if (ims_qrtr_send(ep, dst, req, req_len) != 0) {
    return -1;
  }
  for (int tries = 0; tries < 12; tries++) {
    struct ims_qrtr_addr from;
    memset(&from, 0, sizeof(from));
    ssize_t n = ims_qrtr_recv(ep, &from, rsp_buf, rsp_cap, timeout_ms);
    if (n <= 0) {
      break;
    }
    if (n >= 7 && (rsp_buf[0] & 0x06U) == IMS_QMI_FLAG_RSP &&
        (!dst || (from.node == dst->node && from.port == dst->port)) &&
        ims_qmi_get_le16(rsp_buf + 1) == txn_id &&
        ims_qmi_get_le16(rsp_buf + 3) == msg_id) {
      if (out_rsp_len) {
        *out_rsp_len = (size_t)n;
      }
      return 0;
    }
  }
  return -1;
}

static inline int ims_qmi_wait_ind_from(struct ims_qrtr_ep *ep,
                                        const struct ims_qrtr_addr *expected_src,
                                        uint16_t msg_id, int timeout_ms,
                                        uint8_t *ind_buf, size_t ind_cap,
                                        size_t *out_ind_len) {
  if (!ep || ep->fd < 0 || !ind_buf || ind_cap < 7) {
    return -1;
  }
  if (out_ind_len) {
    *out_ind_len = 0;
  }
  struct timespec ts_start;
  memset(&ts_start, 0, sizeof(ts_start));
  clock_gettime(CLOCK_MONOTONIC, &ts_start);
  int64_t start_ms = (int64_t)ts_start.tv_sec * 1000LL +
                     (int64_t)(ts_start.tv_nsec / 1000000L);
  for (int tries = 0; tries < 24; tries++) {
    struct timespec ts_now;
    memset(&ts_now, 0, sizeof(ts_now));
    clock_gettime(CLOCK_MONOTONIC, &ts_now);
    int64_t elapsed = (int64_t)ts_now.tv_sec * 1000LL +
                      (int64_t)(ts_now.tv_nsec / 1000000L) - start_ms;
    int rem = timeout_ms - (int)elapsed;
    if (rem <= 0 && tries > 0) {
      break;
    }
    if (rem < 0) {
      rem = 0;
    }
    struct ims_qrtr_addr from;
    memset(&from, 0, sizeof(from));
    ssize_t n = ims_qrtr_recv(ep, &from, ind_buf, ind_cap, rem);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      break;
    }
    if (n >= 7 && (ind_buf[0] & 0x06U) == IMS_QMI_FLAG_IND &&
        (!expected_src || (from.node == expected_src->node && from.port == expected_src->port)) &&
        ims_qmi_get_le16(ind_buf + 3) == msg_id) {
      if (out_ind_len) {
        *out_ind_len = (size_t)n;
      }
      return 0;
    }
  }
  return -1;
}

static inline int ims_qmi_wait_ind(struct ims_qrtr_ep *ep, uint16_t msg_id,
                                   int timeout_ms, uint8_t *ind_buf,
                                   size_t ind_cap, size_t *out_ind_len) {
  return ims_qmi_wait_ind_from(ep, NULL, msg_id, timeout_ms, ind_buf, ind_cap, out_ind_len);
}

static inline int ims_qmi_nas_get_serving(struct ims_qrtr_ep *ep, uint16_t txn_id,
                                          int *out_reg_state, int *out_lte_only,
                                          int *out_has_cs_rat, char *out_tech, size_t tech_len,
                                          char *out_mcc, char *out_mnc) {
  if (out_reg_state) *out_reg_state = 0;
  if (out_lte_only) *out_lte_only = 0;
  if (out_has_cs_rat) *out_has_cs_rat = 0;
  if (out_tech && tech_len) ims_str_copy(out_tech, tech_len, "unknown");
  if (out_mcc) out_mcc[0] = '\0';
  if (out_mnc) out_mnc[0] = '\0';

  struct ims_qrtr_addr nas_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_NAS, 0, 500, &nas_addr) != 0) {
    return -1;
  }
  uint8_t rsp[1024];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, &nas_addr, txn_id, IMS_QMI_NAS_GET_SERVING_SYSTEM,
                       NULL, 0, 800, rsp, sizeof(rsp), &rlen) != 0) {
    return -1;
  }
  if (ims_qmi_check_result(rsp, rlen, NULL) != 0 || rlen < 7) {
    return -1;
  }
  const uint8_t *tlvs = rsp + 7;
  size_t tlen = ims_qmi_get_le16(rsp + 5);
  if (7U + tlen > rlen) {
    tlen = rlen - 7U;
  }

  int reg_state = 0;
  int cs_attach = 0;
  int ps_attach = 0;
  int has_lte = 0;
  int has_cs = 0;
  uint16_t s_len = 0;
  const uint8_t *srv = ims_qmi_tlv_find(tlvs, tlen, 0x01U, &s_len);
  if (srv && s_len >= 6) {
    reg_state = srv[0]; /* 1 = REGISTERED */
    cs_attach = srv[1]; /* 1 = ATTACHED */
    ps_attach = srv[2]; /* 1 = ATTACHED */
    if (out_reg_state) {
      *out_reg_state = reg_state;
    }
    if (cs_attach == 1) {
      has_cs = 1;
    }
    uint8_t n_rad = srv[4];
    for (uint8_t i = 0; i < n_rad && (size_t)(5 + i) < s_len; i++) {
      uint8_t rad = srv[5 + i];
      /* QMI NAS Radio Interface: 0x04=GSM, 0x05=UMTS, 0x08=LTE, 0x09=TD-SCDMA */
      if (rad == 0x08U) {
        has_lte = 1;
        if (out_tech && tech_len) ims_str_copy(out_tech, tech_len, "lte");
      } else if (rad == 0x04U || rad == 0x05U || rad == 0x01U || rad == 0x02U || rad == 0x09U) {
        has_cs = 1;
        if (out_tech && tech_len && !has_lte) {
          ims_str_copy(out_tech, tech_len, rad == 0x04U ? "gsm" : "umts");
        }
      }
    }
  }

  /* Current PLMN TLV 0x12: mcc (u16 LE), mnc (u16 LE), description */
  uint16_t p_len = 0;
  const uint8_t *plmn = ims_qmi_tlv_find(tlvs, tlen, 0x12U, &p_len);
  if (plmn && p_len >= 4) {
    uint16_t mcc = ims_qmi_get_le16(plmn);
    uint16_t mnc = ims_qmi_get_le16(plmn + 2);
    if (out_mcc && mcc > 0 && mcc <= 999) {
      snprintf(out_mcc, 8, "%03u", (unsigned)mcc);
    }
    if (out_mnc && mnc != 0xFFFFU && mnc <= 999) {
      /* Check optional TLV 0x29 MNC includes PCS digit if present. */
      uint16_t d_len = 0;
      const uint8_t *pcs = ims_qmi_tlv_find(tlvs, tlen, 0x29U, &d_len);
      int is3 = (pcs && d_len >= 3 && pcs[2] != 0) || mnc >= 100U;
      snprintf(out_mnc, 8, is3 ? "%03u" : "%02u", (unsigned)mnc);
    }
  }

  /* Also query System Selection Preference (0x0034) to check mode_pref (LTE-only mask 0x10). */
  int pref_lte_only = 0;
  size_t plen = 0;
  if (ims_qmi_transact(ep, &nas_addr, (uint16_t)(txn_id + 1),
                       IMS_QMI_NAS_GET_SYS_SEL_PREF, NULL, 0, 600,
                       rsp, sizeof(rsp), &plen) == 0 &&
      ims_qmi_check_result(rsp, plen, NULL) == 0 && plen >= 7) {
    uint16_t stlv_len = ims_qmi_get_le16(rsp + 5);
    if (7U + stlv_len <= plen) {
      uint16_t mpl = 0;
      const uint8_t *mp = ims_qmi_tlv_find(rsp + 7, stlv_len, 0x11U, &mpl);
      if (mp && mpl >= 2) {
        uint16_t mask = ims_qmi_get_le16(mp);
        /* QMI_NAS_RAT_MODE_PREFERENCE_LTE = 0x0010 */
        if (mask == 0x0010U) {
          pref_lte_only = 1;
        }
      }
    }
  }

  if (out_has_cs_rat) {
    *out_has_cs_rat = has_cs;
  }
  if (out_lte_only) {
    /* 4G-only if registered EPS-only LTE without CS attach/fallback, OR LTE-only mode_pref. */
    *out_lte_only = (pref_lte_only || (reg_state == 1 && ps_attach == 1 && has_lte && !has_cs)) ? 1 : 0;
  }
  return 0;
}

static inline int ims_qmi_dms_get_imsi(struct ims_qrtr_ep *ep, uint16_t txn_id,
                                       char *out_imsi, size_t cap) {
  if (!ep || !out_imsi || cap == 0) {
    return -1;
  }
  out_imsi[0] = '\0';
  struct ims_qrtr_addr dms_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_DMS, 0, 300, &dms_addr) != 0) {
    return -1;
  }
  uint8_t rsp[512];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, &dms_addr, txn_id, IMS_QMI_DMS_UIM_GET_IMSI,
                       NULL, 0, 500, rsp, sizeof(rsp), &rlen) != 0 ||
      ims_qmi_check_result(rsp, rlen, NULL) != 0 || rlen < 7) {
    return -1;
  }
  uint16_t tlen = ims_qmi_get_le16(rsp + 5);
  if (7U + tlen > rlen) {
    return -1;
  }
  uint16_t ilen = 0;
  const uint8_t *iv = ims_qmi_tlv_find(rsp + 7, tlen, 0x01U, &ilen);
  if (!iv || ilen == 0) {
    return -1;
  }
  size_t n = (ilen < cap - 1U) ? (size_t)ilen : (cap - 1U);
  size_t w = 0;
  for (size_t i = 0; i < n; i++) {
    if (iv[i] >= (uint8_t)'0' && iv[i] <= (uint8_t)'9') {
      out_imsi[w++] = (char)iv[i];
    }
  }
  out_imsi[w] = '\0';
  return (w > 0) ? 0 : -1;
}

static inline int ims_qmi_ims_bind(struct ims_qrtr_ep *ep, uint16_t txn_id,
                                   uint32_t binding) {
  struct ims_qrtr_addr ims_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_IMS, 0, 400, &ims_addr) != 0) {
    return -1;
  }
  uint8_t tlvs[16];
  uint8_t le32[4];
  size_t off = 0;
  /* QMI_IMS_BIND TLV 0x01: u32 binding (0 = default/primary; 1/2 yield InvalidOperation). */
  ims_qmi_put_le32(le32, binding);
  (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x01U, le32, 4);

  uint8_t rsp[512];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, &ims_addr, txn_id, IMS_QMI_IMS_BIND,
                       tlvs, off, 600, rsp, sizeof(rsp), &rlen) != 0) {
    return -1;
  }
  return ims_qmi_check_result(rsp, rlen, NULL);
}

static inline int ims_qmi_imsa_bind(struct ims_qrtr_ep *ep, uint16_t txn_id,
                                    uint32_t binding) {
  struct ims_qrtr_addr imsa_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_IMSA, 0, 400, &imsa_addr) != 0) {
    return -1;
  }
  uint8_t tlvs[16];
  uint8_t le32[4];
  size_t off = 0;
  /* QMI_IMSA_BIND TLV 0x10: u32 QmiSubscriptionType. */
  ims_qmi_put_le32(le32, binding);
  (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x10U, le32, 4);

  uint8_t rsp[512];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, &imsa_addr, txn_id, IMS_QMI_IMSA_BIND,
                       tlvs, off, 600, rsp, sizeof(rsp), &rlen) == 0 &&
      ims_qmi_check_result(rsp, rlen, NULL) == 0) {
    return 0;
  }
  if (binding != 0U) {
    off = 0;
    ims_qmi_put_le32(le32, 0U);
    (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x10U, le32, 4);
    if (ims_qmi_transact(ep, &imsa_addr, (uint16_t)(txn_id + 1U), IMS_QMI_IMSA_BIND,
                         tlvs, off, 600, rsp, sizeof(rsp), &rlen) == 0 &&
        ims_qmi_check_result(rsp, rlen, NULL) == 0) {
      return 0;
    }
  }
  return -1;
}

static inline int ims_qmi_imsa_register_ind(struct ims_qrtr_ep *ep, uint16_t txn_id,
                                            int reg_status, int svc_status) {
  struct ims_qrtr_addr imsa_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_IMSA, 0, 400, &imsa_addr) != 0) {
    return -1;
  }
  uint8_t tlvs[16];
  size_t off = 0;
  uint8_t v_reg = reg_status ? 1U : 0U;
  uint8_t v_svc = svc_status ? 1U : 0U;
  (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x10U, &v_reg, 1);
  (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x11U, &v_svc, 1);

  uint8_t rsp[512];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, &imsa_addr, txn_id, IMS_QMI_IMSA_REGISTER_IND,
                       tlvs, off, 600, rsp, sizeof(rsp), &rlen) != 0) {
    return -1;
  }
  return ims_qmi_check_result(rsp, rlen, NULL);
}

static inline int ims_qmi_imsa_get_status_ex(struct ims_qrtr_ep *ep, uint16_t txn_id,
                                             int *out_registered, int *out_reg_state,
                                             int *out_volte, int *out_vowifi,
                                             uint16_t *out_err_code, char *out_err_msg,
                                             size_t err_msg_cap) {
  if (out_registered) *out_registered = 0;
  if (out_reg_state) *out_reg_state = 0;
  if (out_volte) *out_volte = 0;
  if (out_vowifi) *out_vowifi = 0;
  if (out_err_code) *out_err_code = 0;
  if (out_err_msg && err_msg_cap > 0) out_err_msg[0] = '\0';

  struct ims_qrtr_addr imsa_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_IMSA, 0, 400, &imsa_addr) != 0) {
    return -1;
  }
  uint8_t rsp[512];
  size_t rlen = 0;
  int has_reg_tech = 0;
  uint32_t reg_tech = 1U; /* QMI_IMSA_REGISTERED_WWAN = 1 */
  if (ims_qmi_transact(ep, &imsa_addr, txn_id, IMS_QMI_IMSA_GET_REG_STATUS,
                       NULL, 0, 500, rsp, sizeof(rsp), &rlen) == 0 &&
      ims_qmi_check_result(rsp, rlen, NULL) == 0 && rlen >= 7) {
    uint16_t tlen = ims_qmi_get_le16(rsp + 5);
    if (7U + tlen <= rlen) {
      const uint8_t *tlvs = rsp + 7;
      uint16_t rl = 0;
      const uint8_t *rv12 = ims_qmi_tlv_find(tlvs, tlen, 0x12U, &rl);
      if (rv12 && rl >= 1) {
        /* TLV 0x12: 0=NOT_REGISTERED, 1=REGISTERING, 2=REGISTERED, 3=LIMITED */
        uint32_t st = (rl >= 4) ? ims_qmi_get_le32(rv12) : (uint32_t)rv12[0];
        if (out_reg_state) {
          *out_reg_state = (int)st;
        }
        if (out_registered) {
          *out_registered = (st == 2U) ? 1 : 0;
        }
      } else {
        const uint8_t *rv10 = ims_qmi_tlv_find(tlvs, tlen, 0x10U, &rl);
        if (rv10 && rl >= 1) {
          uint32_t st = (rl >= 4) ? ims_qmi_get_le32(rv10) : (uint32_t)rv10[0];
          int is_reg = (st == 1U || st == 2U) ? 1 : 0;
          if (out_reg_state) {
            *out_reg_state = is_reg ? 2 : 0;
          }
          if (out_registered) {
            *out_registered = is_reg;
          }
        }
      }
      uint16_t el = 0;
      const uint8_t *ev = ims_qmi_tlv_find(tlvs, tlen, 0x11U, &el);
      if (ev && el >= 2 && out_err_code) {
        *out_err_code = ims_qmi_get_le16(ev);
      }
      uint16_t ml = 0;
      const uint8_t *mv = ims_qmi_tlv_find(tlvs, tlen, 0x13U, &ml);
      if (mv && ml > 0 && out_err_msg && err_msg_cap > 1) {
        size_t cp = (ml < err_msg_cap - 1U) ? (size_t)ml : (err_msg_cap - 1U);
        memcpy(out_err_msg, mv, cp);
        out_err_msg[cp] = '\0';
      }
      uint16_t tl = 0;
      const uint8_t *tv = ims_qmi_tlv_find(tlvs, tlen, 0x14U, &tl);
      if (tv && tl >= 1) {
        reg_tech = (tl >= 4) ? ims_qmi_get_le32(tv) : (uint32_t)tv[0];
        has_reg_tech = 1;
      }
    }
  }
  if (ims_qmi_transact(ep, &imsa_addr, (uint16_t)(txn_id + 1U), IMS_QMI_IMSA_GET_SVC_STATUS,
                       NULL, 0, 500, rsp, sizeof(rsp), &rlen) == 0 &&
      ims_qmi_check_result(rsp, rlen, NULL) == 0 && rlen >= 7) {
    uint16_t tlen = ims_qmi_get_le16(rsp + 5);
    if (7U + tlen <= rlen) {
      const uint8_t *tlvs = rsp + 7;
      uint16_t vl = 0;
      uint16_t rlen_tlv = 0;
      const uint8_t *voip = ims_qmi_tlv_find(tlvs, tlen, 0x11U, &vl);
      const uint8_t *rat = ims_qmi_tlv_find(tlvs, tlen, 0x14U, &rlen_tlv);
      if (voip && vl >= 1) {
        uint32_t vstat = (vl >= 4) ? ims_qmi_get_le32(voip) : (uint32_t)voip[0];
        if (vstat == 2U) {
          /* QmiImsaRegistrationTechnology: 0=WLAN, 1=WWAN, 2=INTERWORKING_WLAN */
          uint32_t v_rat = has_reg_tech ? reg_tech : 1U;
          if (rat && rlen_tlv >= 1) {
            v_rat = (rlen_tlv >= 4) ? ims_qmi_get_le32(rat) : (uint32_t)rat[0];
          }
          if (v_rat == 0U || v_rat == 2U) {
            if (out_vowifi) *out_vowifi = 1;
          } else {
            if (out_volte) *out_volte = 1;
          }
        }
      }
    }
  }
  return 0;
}

static inline int ims_qmi_imsa_get_status(struct ims_qrtr_ep *ep, uint16_t txn_id,
                                          int *out_registered, int *out_volte,
                                          int *out_vowifi) {
  return ims_qmi_imsa_get_status_ex(ep, txn_id, out_registered, NULL,
                                    out_volte, out_vowifi, NULL, NULL, 0);
}

static inline int ims_qmi_ims_set_services(struct ims_qrtr_ep *ep, uint16_t txn_id,
                                           int enable_volte, int enable_vowifi,
                                           int enable_sms) {
  struct ims_qrtr_addr ims_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_IMS, 0, 400, &ims_addr) != 0) {
    return -1;
  }
  uint8_t v_voip = enable_volte ? 1U : 0U;
  uint8_t v_wfc = enable_vowifi ? 1U : 0U;
  uint8_t v_ims = (enable_volte || enable_vowifi || enable_sms) ? 1U : 0U;
  uint8_t v_sms = enable_sms ? 1U : 0U;

  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t tlvs[64];
    size_t off = 0;
    /* Verified libqmi 1.38 TLVs: 0x10=VoLTE, 0x14=VoWiFi, 0x18=IMS master, 0x1A=SMS. */
    (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x10U, &v_voip, 1);
    if (attempt < 2) {
      (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x14U, &v_wfc, 1);
      (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x18U, &v_ims, 1);
    }
    if (attempt == 0) {
      (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x1AU, &v_sms, 1);
    }
    uint8_t rsp[512];
    size_t rlen = 0;
    if (ims_qmi_transact(ep, &ims_addr, (uint16_t)(txn_id + (uint16_t)attempt),
                         IMS_QMI_IMS_SET_SERVICES_ENABLED,
                         tlvs, off, 600, rsp, sizeof(rsp), &rlen) != 0) {
      return -1;
    }
    if (ims_qmi_check_result(rsp, rlen, NULL) == 0) {
      return 0;
    }
  }
  return -1;
}

static inline int ims_qmi_dsd_set_ims_apn(struct ims_qrtr_ep *ep, uint16_t txn_id,
                                          const char *apn_name) {
  if (!apn_name || !*apn_name) {
    apn_name = "ims";
  }
  struct ims_qrtr_addr dsd_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_DSD, 0, 400, &dsd_addr) != 0) {
    return -1;
  }
  uint8_t tlvs[256];
  size_t off = 0;
  size_t alen = strlen(apn_name);
  if (alen > 100) {
    alen = 100;
  }
  uint8_t apn_type[128];
  apn_type[0] = (uint8_t)alen;
  memcpy(apn_type + 1, apn_name, alen);
  /* QMI_DSD_APN_TYPE_PREFERENCE_IMS = 0x02 (0x04 is MMS). */
  ims_qmi_put_le64(apn_type + 1 + alen, 0x02ULL);
  (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x01U, apn_type, (uint16_t)(1U + alen + 8U));

  uint8_t rsp[512];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, &dsd_addr, txn_id, IMS_QMI_DSD_SET_APN_TYPE,
                       tlvs, off, 600, rsp, sizeof(rsp), &rlen) != 0) {
    return -1;
  }
  return ims_qmi_check_result(rsp, rlen, NULL);
}

struct ims_wds_runtime_info {
  char pcscf_v6[64];
  char pcscf_v4[32];
  char pcscf_domain[128];
  char ip_v6[64];
  char ip_v4[32];
  uint8_t prefix_v6;
  int pcscf_using_pco;
  int has_imcn_flag;
  int imcn_flag;
};

static inline int ims_qmi_strcasecmp_ascii(const char *a, const char *b) {
  if (!a || !b) {
    return (a == b) ? 0 : (a ? 1 : -1);
  }
  while (*a && *b) {
    int ca = (*a >= 'A' && *a <= 'Z') ? (*a + ('a' - 'A')) : (unsigned char)*a;
    int cb = (*b >= 'A' && *b <= 'Z') ? (*b + ('a' - 'A')) : (unsigned char)*b;
    if (ca != cb) {
      return ca - cb;
    }
    a++;
    b++;
  }
  return (unsigned char)*a - (unsigned char)*b;
}

static inline int ims_qmi_wds_bind_sub(struct ims_qrtr_ep *ep,
                                       const struct ims_qrtr_addr *wds_addr,
                                       uint16_t txn_id, int sim_slot) {
  uint8_t tlvs[16];
  uint8_t le32[4];
  size_t off = 0;
  /* QMI_WDS_BIND_SUBSCRIPTION TLV 0x01: u32 subscription (1=PRIMARY, 2=SECONDARY). */
  uint32_t sub = (sim_slot == 2) ? 2U : 1U;
  ims_qmi_put_le32(le32, sub);
  (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x01U, le32, 4);
  uint8_t rsp[256];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, wds_addr, txn_id, IMS_QMI_WDS_BIND_SUBSCRIPTION,
                       tlvs, off, 400, rsp, sizeof(rsp), &rlen) != 0) {
    return -1;
  }
  return ims_qmi_check_result(rsp, rlen, NULL);
}

static inline int ims_qmi_wds_get_profile(struct ims_qrtr_ep *ep,
                                          const struct ims_qrtr_addr *wds_addr,
                                          uint16_t txn_id, uint8_t prof_idx,
                                          char *apn_out, size_t apn_cap,
                                          int *has_pdp, uint8_t *pdp_type,
                                          int *has_pco, uint8_t *pco_flag,
                                          int *has_imcn, uint8_t *imcn_flag,
                                          int *has_mask, uint64_t *apn_mask) {
  if (apn_out && apn_cap > 0) apn_out[0] = '\0';
  if (has_pdp) *has_pdp = 0;
  if (pdp_type) *pdp_type = 0U;
  if (has_pco) *has_pco = 0;
  if (pco_flag) *pco_flag = 0U;
  if (has_imcn) *has_imcn = 0;
  if (imcn_flag) *imcn_flag = 0U;
  if (has_mask) *has_mask = 0;
  if (apn_mask) *apn_mask = 0ULL;

  uint8_t tlvs[16];
  size_t off = 0;
  uint8_t pid[2] = {0U, prof_idx}; /* 3GPP profile type=0 */
  (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x01U, pid, 2);
  uint8_t rsp[1024];
  size_t rlen = 0;
  if (ims_qmi_transact(ep, wds_addr, txn_id, IMS_QMI_WDS_GET_PROFILE_SETTINGS,
                       tlvs, off, 500, rsp, sizeof(rsp), &rlen) != 0 ||
      ims_qmi_check_result(rsp, rlen, NULL) != 0 || rlen < 7) {
    return -1;
  }
  uint16_t tlen = ims_qmi_get_le16(rsp + 5);
  if (7U + tlen > rlen) {
    return -1;
  }
  const uint8_t *rt = rsp + 7;
  uint16_t l = 0;
  const uint8_t *v = ims_qmi_tlv_find(rt, tlen, 0x14U, &l);
  if (v && l > 0 && apn_out && apn_cap > 1) {
    size_t cp = (l < apn_cap - 1U) ? (size_t)l : (apn_cap - 1U);
    memcpy(apn_out, v, cp);
    apn_out[cp] = '\0';
  }
  v = ims_qmi_tlv_find(rt, tlen, 0x11U, &l);
  if (v && l >= 1) {
    if (has_pdp) *has_pdp = 1;
    if (pdp_type) *pdp_type = v[0];
  }
  v = ims_qmi_tlv_find(rt, tlen, 0x1FU, &l);
  if (v && l >= 1) {
    if (has_pco) *has_pco = 1;
    if (pco_flag) *pco_flag = v[0];
  }
  v = ims_qmi_tlv_find(rt, tlen, 0x22U, &l);
  if (v && l >= 1) {
    if (has_imcn) *has_imcn = 1;
    if (imcn_flag) *imcn_flag = v[0];
  }
  v = ims_qmi_tlv_find(rt, tlen, 0xDDU, &l);
  if (v && l >= 8) {
    if (has_mask) *has_mask = 1;
    if (apn_mask) *apn_mask = ims_qmi_get_le64(v);
  }
  return 0;
}

static inline int ims_qmi_wds_ensure_ims_profile(struct ims_qrtr_ep *ep, uint16_t txn_base,
                                                 int sim_slot, const char *apn_name,
                                                 uint32_t hint_profile, uint8_t req_pdp_type,
                                                 uint32_t *out_profile_idx, int *out_modified) {
  if (out_profile_idx) *out_profile_idx = 0U;
  if (out_modified) *out_modified = 0;
  if (!apn_name || !*apn_name) {
    apn_name = "ims";
  }
  struct ims_qrtr_addr wds_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_WDS, 0, 400, &wds_addr) != 0) {
    return -1;
  }
  uint16_t txn = txn_base;
  (void)ims_qmi_wds_bind_sub(ep, &wds_addr, txn++, sim_slot);

  uint8_t target_idx = 0U;
  char prof_apn[64] = "";
  int has_pdp = 0, has_pco = 0, has_imcn = 0, has_mask = 0;
  uint8_t pdp_type = 0U, pco_flag = 0U, imcn_flag = 0U;
  uint64_t apn_mask = 0ULL;

  if (hint_profile > 0U && hint_profile <= 255U) {
    char c_apn[64];
    int c_hpdp = 0, c_hpco = 0, c_himcn = 0, c_hmask = 0;
    uint8_t c_pdp = 0U, c_pco = 0U, c_imcn = 0U;
    uint64_t c_mask = 0ULL;
    if (ims_qmi_wds_get_profile(ep, &wds_addr, txn++, (uint8_t)hint_profile,
                                c_apn, sizeof(c_apn), &c_hpdp, &c_pdp,
                                &c_hpco, &c_pco, &c_himcn, &c_imcn,
                                &c_hmask, &c_mask) == 0 &&
        (c_apn[0] == '\0' || ims_qmi_strcasecmp_ascii(c_apn, apn_name) == 0 ||
         (c_hmask && (c_mask & IMS_QMI_WDS_APN_TYPE_IMS) != 0ULL))) {
      target_idx = (uint8_t)hint_profile;
      snprintf(prof_apn, sizeof(prof_apn), "%s", c_apn);
      has_pdp = c_hpdp; pdp_type = c_pdp;
      has_pco = c_hpco; pco_flag = c_pco;
      has_imcn = c_himcn; imcn_flag = c_imcn;
      has_mask = c_hmask; apn_mask = c_mask;
    }
  }

  if (target_idx == 0U) {
    uint8_t l_tlvs[16];
    size_t l_off = 0;
    uint8_t ptype_3gpp = 0U;
    (void)ims_qmi_tlv_add(l_tlvs, sizeof(l_tlvs), &l_off, 0x10U, &ptype_3gpp, 1);
    uint8_t rsp[2048];
    size_t rlen = 0;
    if (ims_qmi_transact(ep, &wds_addr, txn++, IMS_QMI_WDS_GET_PROFILE_LIST,
                         l_tlvs, l_off, 500, rsp, sizeof(rsp), &rlen) == 0 &&
        ims_qmi_check_result(rsp, rlen, NULL) == 0 && rlen >= 7) {
      uint16_t tlen = ims_qmi_get_le16(rsp + 5);
      if (7U + tlen <= rlen) {
        uint16_t llen = 0;
        const uint8_t *lv = ims_qmi_tlv_find(rsp + 7, tlen, 0x01U, &llen);
        if (lv && llen >= 1) {
          uint8_t count = lv[0];
          size_t pos = 1U;
          uint8_t fb_idx = 0U;
          char fb_apn[64] = "";
          int fb_hpdp = 0, fb_hpco = 0, fb_himcn = 0, fb_hmask = 0;
          uint8_t fb_pdp = 0U, fb_pco = 0U, fb_imcn = 0U;
          uint64_t fb_mask = 0ULL;

          for (uint8_t i = 0; i < count && pos + 3U <= (size_t)llen; i++) {
            uint8_t ptype = lv[pos];
            uint8_t pidx = lv[pos + 1U];
            uint8_t nlen = lv[pos + 2U];
            pos += 3U;
            if (pos + (size_t)nlen > (size_t)llen) {
              break;
            }
            pos += (size_t)nlen;
            if (ptype != 0U || pidx == 0U) {
              continue;
            }
            char c_apn[64];
            int c_hpdp = 0, c_hpco = 0, c_himcn = 0, c_hmask = 0;
            uint8_t c_pdp = 0U, c_pco = 0U, c_imcn = 0U;
            uint64_t c_mask = 0ULL;
            if (ims_qmi_wds_get_profile(ep, &wds_addr, txn++, pidx,
                                        c_apn, sizeof(c_apn), &c_hpdp, &c_pdp,
                                        &c_hpco, &c_pco, &c_himcn, &c_imcn,
                                        &c_hmask, &c_mask) != 0) {
              continue;
            }
            if (ims_qmi_strcasecmp_ascii(c_apn, apn_name) == 0) {
              target_idx = pidx;
              snprintf(prof_apn, sizeof(prof_apn), "%s", c_apn);
              has_pdp = c_hpdp; pdp_type = c_pdp;
              has_pco = c_hpco; pco_flag = c_pco;
              has_imcn = c_himcn; imcn_flag = c_imcn;
              has_mask = c_hmask; apn_mask = c_mask;
              break;
            }
            if (fb_idx == 0U && c_hmask && (c_mask & IMS_QMI_WDS_APN_TYPE_IMS) != 0ULL) {
              fb_idx = pidx;
              snprintf(fb_apn, sizeof(fb_apn), "%s", c_apn);
              fb_hpdp = c_hpdp; fb_pdp = c_pdp;
              fb_hpco = c_hpco; fb_pco = c_pco;
              fb_himcn = c_himcn; fb_imcn = c_imcn;
              fb_hmask = c_hmask; fb_mask = c_mask;
            }
          }
          if (target_idx == 0U && fb_idx != 0U) {
            target_idx = fb_idx;
            snprintf(prof_apn, sizeof(prof_apn), "%s", fb_apn);
            has_pdp = fb_hpdp; pdp_type = fb_pdp;
            has_pco = fb_hpco; pco_flag = fb_pco;
            has_imcn = fb_himcn; imcn_flag = fb_imcn;
            has_mask = fb_hmask; apn_mask = fb_mask;
          }
        }
      }
    }
  }

  size_t apn_len = strlen(apn_name);
  if (apn_len > 100U) {
    apn_len = 100U;
  }
  uint8_t new_pdp = (req_pdp_type == IMS_QMI_WDS_PDP_TYPE_IPV6)
                      ? IMS_QMI_WDS_PDP_TYPE_IPV6
                      : IMS_QMI_WDS_PDP_TYPE_IPV4V6;

  if (target_idx > 0U) {
    int need_pdp_upgrade = (!has_pdp || pdp_type == IMS_QMI_WDS_PDP_TYPE_IPV4 || pdp_type == 1U);
    int need_pco = (!has_pco || pco_flag != 1U);
    int need_imcn = (!has_imcn || imcn_flag != 1U);
    int need_mask = (!has_mask || (apn_mask & IMS_QMI_WDS_APN_TYPE_IMS) == 0ULL);
    if (need_pdp_upgrade || need_pco || need_imcn || need_mask) {
      for (int attempt = 0; attempt < 2; attempt++) {
        uint8_t mtlvs[256];
        size_t moff = 0;
        uint8_t pid[2] = {0U, target_idx};
        uint8_t one = 1U;
        (void)ims_qmi_tlv_add(mtlvs, sizeof(mtlvs), &moff, 0x01U, pid, 2);
        if (need_pdp_upgrade) {
          (void)ims_qmi_tlv_add(mtlvs, sizeof(mtlvs), &moff, 0x11U, &new_pdp, 1);
        }
        if (prof_apn[0] == '\0') {
          (void)ims_qmi_tlv_add(mtlvs, sizeof(mtlvs), &moff, 0x14U, apn_name, (uint16_t)apn_len);
        }
        (void)ims_qmi_tlv_add(mtlvs, sizeof(mtlvs), &moff, 0x1FU, &one, 1);
        (void)ims_qmi_tlv_add(mtlvs, sizeof(mtlvs), &moff, 0x22U, &one, 1);
        if (attempt == 0 && need_mask) {
          uint8_t m64[8];
          uint64_t next_mask = (has_mask ? apn_mask : 0ULL) | IMS_QMI_WDS_APN_TYPE_IMS;
          ims_qmi_put_le64(m64, next_mask);
          (void)ims_qmi_tlv_add(mtlvs, sizeof(mtlvs), &moff, 0xDDU, m64, 8);
        }
        uint8_t mrsp[256];
        size_t mrlen = 0;
        if (ims_qmi_transact(ep, &wds_addr, txn++, IMS_QMI_WDS_MODIFY_PROFILE,
                             mtlvs, moff, 600, mrsp, sizeof(mrsp), &mrlen) == 0 &&
            ims_qmi_check_result(mrsp, mrlen, NULL) == 0) {
          if (out_modified) *out_modified = 1;
          break;
        }
      }
    }
    if (out_profile_idx) *out_profile_idx = (uint32_t)target_idx;
    return 0;
  }

  for (int attempt = 0; attempt < 2; attempt++) {
    uint8_t ctlvs[256];
    size_t coff = 0;
    uint8_t ptype_3gpp = 0U;
    uint8_t one = 1U;
    (void)ims_qmi_tlv_add(ctlvs, sizeof(ctlvs), &coff, 0x01U, &ptype_3gpp, 1);
    (void)ims_qmi_tlv_add(ctlvs, sizeof(ctlvs), &coff, 0x10U, "ims", 3);
    (void)ims_qmi_tlv_add(ctlvs, sizeof(ctlvs), &coff, 0x11U, &new_pdp, 1);
    (void)ims_qmi_tlv_add(ctlvs, sizeof(ctlvs), &coff, 0x14U, apn_name, (uint16_t)apn_len);
    (void)ims_qmi_tlv_add(ctlvs, sizeof(ctlvs), &coff, 0x1FU, &one, 1);
    (void)ims_qmi_tlv_add(ctlvs, sizeof(ctlvs), &coff, 0x22U, &one, 1);
    if (attempt == 0) {
      uint8_t m64[8];
      ims_qmi_put_le64(m64, IMS_QMI_WDS_APN_TYPE_IMS);
      (void)ims_qmi_tlv_add(ctlvs, sizeof(ctlvs), &coff, 0xDDU, m64, 8);
    }
    uint8_t crsp[256];
    size_t crlen = 0;
    if (ims_qmi_transact(ep, &wds_addr, txn++, IMS_QMI_WDS_CREATE_PROFILE,
                         ctlvs, coff, 600, crsp, sizeof(crsp), &crlen) == 0 &&
        ims_qmi_check_result(crsp, crlen, NULL) == 0 && crlen >= 7) {
      uint16_t tlen = ims_qmi_get_le16(crsp + 5);
      if (7U + tlen <= crlen) {
        uint16_t plen = 0;
        const uint8_t *pv = ims_qmi_tlv_find(crsp + 7, tlen, 0x01U, &plen);
        if (pv && plen >= 2) {
          target_idx = pv[1];
        }
      }
      if (out_modified) *out_modified = 1;
      if (out_profile_idx) *out_profile_idx = (uint32_t)target_idx;
      return (target_idx > 0U) ? 0 : -1;
    }
  }
  return -1;
}

static inline int ims_qmi_wds_get_runtime_pcscf(struct ims_qrtr_ep *ep, uint16_t txn_base,
                                                int sim_slot, uint16_t sio_port,
                                                uint8_t ip_family,
                                                struct ims_wds_runtime_info *out) {
  if (!out) {
    return -1;
  }
  memset(out, 0, sizeof(*out));
  struct ims_qrtr_addr wds_addr;
  if (ims_qrtr_lookup(ep, IMS_QMI_SVC_WDS, 0, 400, &wds_addr) != 0) {
    return -1;
  }
  uint16_t txn = txn_base;
  uint8_t rsp[1024];
  size_t rlen = 0;
  if (sio_port != 0U) {
    int port_bound = 0;
    uint32_t iface_num = (sio_port == IMS_QMI_SIO_PORT_A2_MUX_RMNET2) ? 2U : 1U;
    uint8_t mux_id = (uint8_t)iface_num;
    uint8_t mtlvs[32];
    size_t moff = 0;
    uint8_t ep_info[8];
    ims_qmi_put_le32(ep_info, IMS_QMI_DATA_EP_TYPE_BAM_DMUX);
    ims_qmi_put_le32(ep_info + 4, iface_num);
    (void)ims_qmi_tlv_add(mtlvs, sizeof(mtlvs), &moff, 0x10U, ep_info, 8);
    (void)ims_qmi_tlv_add(mtlvs, sizeof(mtlvs), &moff, 0x11U, &mux_id, 1);
    if (ims_qmi_transact(ep, &wds_addr, txn++, IMS_QMI_WDS_BIND_MUX_DATA_PORT,
                         mtlvs, moff, 400, rsp, sizeof(rsp), &rlen) == 0 &&
        ims_qmi_check_result(rsp, rlen, NULL) == 0) {
      port_bound = 1;
    }
    if (!port_bound) {
      uint8_t tlvs[16];
      uint8_t le16[2];
      size_t off = 0;
      ims_qmi_put_le16(le16, sio_port);
      (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x01U, le16, 2);
      if (ims_qmi_transact(ep, &wds_addr, txn++, IMS_QMI_WDS_BIND_DATA_PORT,
                           tlvs, off, 400, rsp, sizeof(rsp), &rlen) != 0) {
        return -1;
      }
    }
  }
  (void)ims_qmi_wds_bind_sub(ep, &wds_addr, txn++, sim_slot);
  if (ip_family == 4U || ip_family == 6U) {
    uint8_t tlvs[16];
    size_t off = 0;
    (void)ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x01U, &ip_family, 1);
    (void)ims_qmi_transact(ep, &wds_addr, txn++, IMS_QMI_WDS_SET_IP_FAMILY,
                           tlvs, off, 400, rsp, sizeof(rsp), &rlen);
  }

  uint8_t req_tlvs[16];
  uint8_t req_le[4];
  size_t req_off = 0;
  ims_qmi_put_le32(req_le, IMS_QMI_WDS_REQ_SETTINGS_IMS);
  (void)ims_qmi_tlv_add(req_tlvs, sizeof(req_tlvs), &req_off, 0x10U, req_le, 4);
  if (ims_qmi_transact(ep, &wds_addr, txn++, IMS_QMI_WDS_GET_CURRENT_SETTINGS,
                       req_tlvs, req_off, 600, rsp, sizeof(rsp), &rlen) != 0 ||
      ims_qmi_check_result(rsp, rlen, NULL) != 0 || rlen < 7) {
    return -1;
  }
  uint16_t tlen = ims_qmi_get_le16(rsp + 5);
  if (7U + tlen > rlen) {
    return -1;
  }
  const uint8_t *rt = rsp + 7;
  uint16_t l = 0;
  const uint8_t *v = ims_qmi_tlv_find(rt, tlen, 0x22U, &l);
  if (v && l >= 1) {
    out->pcscf_using_pco = v[0] ? 1 : 0;
  }
  v = ims_qmi_tlv_find(rt, tlen, 0x2CU, &l);
  if (v && l >= 1) {
    out->has_imcn_flag = 1;
    out->imcn_flag = (int)(int8_t)v[0];
  }
  /* Qualcomm WDS TLV 0x2E: IPv6 P-CSCF Server Address List (u8 count + count * 16B net-order IPv6). */
  v = ims_qmi_tlv_find(rt, tlen, 0x2EU, &l);
  if (v && l >= 16) {
    size_t start_off = 0;
    uint8_t cnt = 0;
    if ((l % 16U) == 1U && v[0] > 0U && 1U + (size_t)v[0] * 16U <= (size_t)l) {
      start_off = 1U;
      cnt = v[0];
    } else if ((l % 16U) == 0U) {
      cnt = (uint8_t)(l / 16U);
    }
    for (uint8_t i = 0; i < cnt; i++) {
      const uint8_t *a16 = v + start_off + (size_t)i * 16U;
      int nonzero = 0;
      for (int b = 0; b < 16; b++) {
        if (a16[b] != 0U) { nonzero = 1; break; }
      }
      if (nonzero && inet_ntop(AF_INET6, a16, out->pcscf_v6, sizeof(out->pcscf_v6)) != NULL) {
        break;
      }
    }
  }
  /* TLV 0x23: IPv4 P-CSCF Server Address List (u8 count + count * u32 LE). */
  v = ims_qmi_tlv_find(rt, tlen, 0x23U, &l);
  if (v && l >= 5) {
    uint8_t cnt = v[0];
    for (uint8_t i = 0; i < cnt && 1U + ((size_t)i + 1U) * 4U <= (size_t)l; i++) {
      uint32_t ip = ims_qmi_get_le32(v + 1U + (size_t)i * 4U);
      if (ip != 0U) {
        snprintf(out->pcscf_v4, sizeof(out->pcscf_v4), "%u.%u.%u.%u",
                 (unsigned)((ip >> 24) & 0xFFU), (unsigned)((ip >> 16) & 0xFFU),
                 (unsigned)((ip >> 8) & 0xFFU), (unsigned)(ip & 0xFFU));
        break;
      }
    }
  }
  /* TLV 0x24: P-CSCF Domain Name List (u8 count + count * (u16 LE len + ASCII)). */
  v = ims_qmi_tlv_find(rt, tlen, 0x24U, &l);
  if (v && l >= 3) {
    uint8_t cnt = v[0];
    size_t pos = 1U;
    for (uint8_t i = 0; i < cnt && pos + 2U <= (size_t)l; i++) {
      uint16_t dlen = ims_qmi_get_le16(v + pos);
      pos += 2U;
      if (pos + (size_t)dlen > (size_t)l) {
        break;
      }
      if (dlen > 0U && out->pcscf_domain[0] == '\0') {
        size_t cp = (dlen < sizeof(out->pcscf_domain) - 1U) ? (size_t)dlen : (sizeof(out->pcscf_domain) - 1U);
        memcpy(out->pcscf_domain, v + pos, cp);
        out->pcscf_domain[cp] = '\0';
        break;
      }
      pos += (size_t)dlen;
    }
  }
  /* TLV 0x25: IPv6 Address (16B net-order + u8 prefix_len). */
  v = ims_qmi_tlv_find(rt, tlen, 0x25U, &l);
  if (v && l >= 17) {
    if (inet_ntop(AF_INET6, v, out->ip_v6, sizeof(out->ip_v6)) != NULL) {
      out->prefix_v6 = v[16];
    }
  }
  /* TLV 0x1E: IPv4 Address (u32 LE). */
  v = ims_qmi_tlv_find(rt, tlen, 0x1EU, &l);
  if (v && l >= 4) {
    uint32_t ip = ims_qmi_get_le32(v);
    if (ip != 0U) {
      snprintf(out->ip_v4, sizeof(out->ip_v4), "%u.%u.%u.%u",
               (unsigned)((ip >> 24) & 0xFFU), (unsigned)((ip >> 16) & 0xFFU),
               (unsigned)((ip >> 8) & 0xFFU), (unsigned)(ip & 0xFFU));
    }
  }
  return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* BANANARCHY_IMS_QRTR_H */
