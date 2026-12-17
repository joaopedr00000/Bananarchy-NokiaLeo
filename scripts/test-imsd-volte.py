#!/usr/bin/env python3
# Offline host integration test for bananarchy-imsd + bananarchy-imsctl + bananarchy-ims-bearer.sh
# over a mock AF_UNIX SEQPACKET QRTR router (NAS 4G-only auto-activation, QMI_IMS/IMSA bind + IND,
# QMI_PDC single-TLV chunked MBN upload + IND, QMI_DSD IMS bitmask, QMI_IMSDCM IPv6 PDP_ACTIVATE,
# real bearer script IPv6 WDS CID reuse + disable_ipv6 toggle, and userspace VoLTE fallback).

import hashlib
import os
import selectors
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from importlib.machinery import SourceFileLoader
from pathlib import Path

BASE_DIR = Path(__file__).resolve().parents[1]
SRC_DIR = BASE_DIR / "src/bananarchy-daemons"
BEARER_SH = BASE_DIR / "overlay/rootfs/usr/bin/bananarchy-ims-bearer.sh"
sys.path.insert(0, str(BASE_DIR / "scripts"))

MOCK_MAGIC = 0x51525452
MSG_LOOKUP = 1
MSG_REGISTER = 2
MSG_DATA = 3
HDR_FMT = "<9I"
HDR_SIZE = struct.calcsize(HDR_FMT)

SVC_WDS = 0x0001
SVC_NAS = 0x0003
SVC_IMS = 0x0012
SVC_IMSA = 0x0021
SVC_PDC = 0x0024
SVC_DSD = 0x002A
SVC_IMSDCM = 0x0302


def tlv(t, val_bytes):
  return struct.pack("<BH", t, len(val_bytes)) + val_bytes


def find_tlvs(buf):
  out = {}
  off = 0
  while off + 3 <= len(buf):
    t, l = struct.unpack_from("<BH", buf, off)
    off += 3
    if off + l > len(buf):
      break
    out[t] = buf[off:off + l]
    off += l
  return out


def pack_qmi_msg(flags, txn_id, msg_id, tlvs_bytes=b""):
  return struct.pack("<BHHH", flags, txn_id, msg_id, len(tlvs_bytes)) + tlvs_bytes


def pack_qmi_rsp(txn_id, msg_id, extra_tlvs=b"", err=0):
  res = struct.pack("<HH", 0 if err == 0 else 1, err)
  tlvs = tlv(0x02, res) + extra_tlvs
  return pack_qmi_msg(0x02, txn_id, msg_id, tlvs)


def pack_qmi_ind(txn_id, msg_id, tlvs_bytes=b""):
  return pack_qmi_msg(0x04, txn_id, msg_id, tlvs_bytes)


class MockQrtrRouter:
  def __init__(self, sock_path):
    self.sock_path = sock_path
    self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    self.srv.bind(str(sock_path))
    self.srv.listen(16)
    self.srv.setblocking(False)
    self.sel = selectors.DefaultSelector()
    self.sel.register(self.srv, selectors.EVENT_READ)
    self.clients = {}   # conn -> (node, port)
    self.ports = {}     # (node, port) -> conn
    self.services = {}  # svc -> (node, port)
    self.stop_evt = threading.Event()

    # Configurable modem simulation state
    self.lte_only = False
    self.serving_mode = "mixed"
    self.plmn = (240, 1)
    self.qrtr_rx_pkts = 0
    self.has_ims_qmi = True
    self.imsa_reg_state = 2  # 0=NOT_REG, 1=REGISTERING, 2=REGISTERED
    self.imsa_voice_rat = 1  # 0=WLAN, 1=WWAN, 2=INTERWORKING_WLAN
    self.imsa_err_code = 0
    self.imsa_err_msg = ""
    self.ims_bound_clients = set()
    self.imsa_bound_clients = set()
    self.imsa_ind_clients = set()
    self.ims_bind_calls = []
    self.imsa_bind_calls = []
    self.ims_set_calls = []
    self.pdc_chunks = bytearray()
    self.pdc_selected = ""
    self.pdc_activated = False
    self.pdc_deactivate_calls = 0
    self.pdc_deleted = []
    self.pdc_test_frame_reset = False
    self.pdc_reset_injected = False
    self.dsd_ims_apn_set = False
    self.dsd_masks = []
    self.wds_profiles = {
      1: {"apn": "3gnet", "pdp_type": 0, "pco": 0, "imcn": 0, "mask": 0x01},
      2: {"apn": "ims", "pdp_type": 0, "pco": 0, "imcn": 0, "mask": 0x01},
    }
    self.wds_modify_calls = []
    self.wds_create_calls = []
    self.wds_sub_binds = []
    self.wds_port_binds = []
    self.wds_mux_port_binds = []
    self.wds_mux_bind_fail = False
    self.wds_ip_fams = []
    self.wds_req_settings = []
    self.wds_pcscf_v6 = "2408:8140:8001::1"
    self.wds_pcscf_domain = "pcscf.ims.mnc001.mcc460.3gppnetwork.org"
    self.wds_pcscf_pco = 1
    self.wds_imcn_flag = 1
    self.pending_local_pkts = {}  # seq/msg matcher for unsolicited test driver calls
    self.imsdcm_rx = []
    self.imsdcm_evt = threading.Event()
    self.lock = threading.Lock()
    self.thread = threading.Thread(target=self._loop, daemon=True)

  def start(self):
    self.thread.start()

  def stop(self):
    self.stop_evt.set()
    self.thread.join(timeout=2)
    self.sel.close()
    self.srv.close()

  def _send_mock_pkt(self, conn, msg_type, src_n, src_p, dst_n, dst_p, svc, inst, payload=b""):
    pkt = struct.pack(HDR_FMT, MOCK_MAGIC, msg_type, src_n, src_p, dst_n, dst_p,
                      svc, inst, len(payload)) + payload
    try:
      conn.send(pkt)
    except OSError:
      pass

  def _handle_builtin_qmi(self, client_addr, svc_port, payload):
    if len(payload) < 7:
      return pack_qmi_rsp(0, 0, err=1), []
    _, txn_id, msg_id, tlen = struct.unpack_from("<BHHH", payload, 0)
    tlvs = find_tlvs(payload[7:7 + tlen])
    follow_inds = []
    with self.lock:
      if svc_port == 100 + SVC_NAS:
        if msg_id == 0x0024:
          mode = "lte_only" if self.lte_only else self.serving_mode
          if mode == "lte_only":
            srv = struct.pack("<BBBBBB", 1, 2, 1, 0, 1, 0x08)  # LTE PS-only, no CS
          elif mode == "combined_lte":
            srv = struct.pack("<BBBBBB", 1, 1, 1, 0, 1, 0x08)  # Combined EPS/IMSI
          elif mode == "searching_lte":
            srv = struct.pack("<BBBBBB", 2, 2, 2, 0, 1, 0x08)  # Searching LTE
          else:
            srv = struct.pack("<BBBBBBB", 1, 1, 1, 0, 2, 0x08, 0x05)  # LTE + UMTS
          plmn = struct.pack("<HHB", self.plmn[0], self.plmn[1], 0)
          return pack_qmi_rsp(txn_id, msg_id, tlv(0x01, srv) + tlv(0x12, plmn)), []
        if msg_id == 0x0034:
          mode = "lte_only" if self.lte_only else self.serving_mode
          mask = 0x0010 if mode == "lte_only" else (0x001C if mode == "combined_lte" else 0x001F)
          return pack_qmi_rsp(txn_id, msg_id, tlv(0x11, struct.pack("<H", mask))), []
      elif svc_port == 100 + SVC_DSD:
        if msg_id == 0x0051:
          v = tlvs.get(0x01, b"")
          if len(v) >= 10:
            alen = v[0]
            apn = v[1:1 + alen].decode("ascii", errors="ignore")
            mask = struct.unpack_from("<Q", v, 1 + alen)[0]
            self.dsd_masks.append((apn, mask))
            # Enforce exact QMI_DSD_APN_TYPE_PREFERENCE_IMS = 0x02 (not 0x04 MMS).
            if apn == "ims" and mask == 0x02:
              self.dsd_ims_apn_set = True
        return pack_qmi_rsp(txn_id, msg_id), []
      elif svc_port == 100 + SVC_IMS:
        if msg_id == 0x0098:  # QMI_IMS_BIND
          b = tlvs.get(0x01, b"")
          if len(b) != 4:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0003), []
          binding = struct.unpack("<I", b)[0]
          self.ims_bind_calls.append(binding)
          if binding != 0:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0022), []  # InvalidOperation
          self.ims_bound_clients.add(client_addr)
          return pack_qmi_rsp(txn_id, msg_id), []
        if msg_id == 0x008F:  # SET_IMS_SERVICES_ENABLED_SETTING
          if client_addr not in self.ims_bound_clients:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0022), []
          if 0x11 in tlvs or 0x1C in tlvs:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0013), []
          en_volte = tlvs.get(0x10, b"\x00")[0]
          en_vowifi = tlvs.get(0x14, b"\x00")[0]
          en_master = tlvs.get(0x18, b"\x00")[0]
          en_sms = tlvs.get(0x1A, b"\x00")[0]
          self.ims_set_calls.append((en_volte, en_vowifi, en_master, en_sms))
        return pack_qmi_rsp(txn_id, msg_id), []
      elif svc_port == 100 + SVC_IMSA:
        if msg_id == 0x0033:  # QMI_IMSA_BIND
          b = tlvs.get(0x10, b"")
          if len(b) != 4:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0003), []
          binding = struct.unpack("<I", b)[0]
          self.imsa_bind_calls.append(binding)
          self.imsa_bound_clients.add(client_addr)
          return pack_qmi_rsp(txn_id, msg_id), []
        if msg_id == 0x0022:  # QMI_IMSA_REGISTER_INDICATIONS
          self.imsa_ind_clients.add(client_addr)
          return pack_qmi_rsp(txn_id, msg_id), []
        if msg_id == 0x0020:
          # libqmi IMSA REG_STATUS: TLV 0x12 (u32 state) + 0x14 (u32 rat)
          extra = tlv(0x12, struct.pack("<I", self.imsa_reg_state)) + \
                  tlv(0x14, struct.pack("<I", self.imsa_voice_rat))
          if self.imsa_err_code:
            extra += tlv(0x11, struct.pack("<H", self.imsa_err_code))
          if self.imsa_err_msg:
            extra += tlv(0x13, self.imsa_err_msg.encode("ascii"))
          return pack_qmi_rsp(txn_id, msg_id, extra), []
        if msg_id == 0x0021:
          # libqmi IMSA SVC_STATUS: TLV 0x11 (u32 voice_status) + TLV 0x14 (u32 voice_rat)
          vstat = 2 if self.imsa_reg_state == 2 else 0
          extra = tlv(0x11, struct.pack("<I", vstat)) + \
                  tlv(0x14, struct.pack("<I", self.imsa_voice_rat))
          return pack_qmi_rsp(txn_id, msg_id, extra), []
      elif svc_port == 100 + SVC_PDC:
        if msg_id == 0x0026:  # LOAD_CONFIG (single TLV 0x01 Config Chunk)
          if 0x02 in tlvs or 0x03 in tlvs:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0003), []
          chk = tlvs.get(0x01, b"")
          if len(chk) < 11:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0003), []
          ctype, idlen = struct.unpack_from("<IB", chk, 0)
          if ctype != 1 or 5 + idlen + 6 > len(chk):
            return pack_qmi_rsp(txn_id, msg_id, err=0x0003), []
          total_sz, clen = struct.unpack_from("<IH", chk, 5 + idlen)
          if 5 + idlen + 6 + clen != len(chk):
            return pack_qmi_rsp(txn_id, msg_id, err=0x0003), []
          chunk_bytes = chk[11 + idlen:11 + idlen + clen]
          tok = struct.unpack("<I", tlvs[0x10])[0] if 0x10 in tlvs and len(tlvs[0x10]) == 4 else 0
          freset = 0
          if self.pdc_test_frame_reset and not self.pdc_reset_injected and len(self.pdc_chunks) > 0:
            self.pdc_reset_injected = True
            self.pdc_chunks.clear()
            freset = 1
          else:
            self.pdc_chunks.extend(chunk_bytes)
          rem = max(0, total_sz - len(self.pdc_chunks))
          ind_tlvs = (
            tlv(0x01, struct.pack("<H", 1 if freset else 0)) +
            tlv(0x10, struct.pack("<I", tok)) +
            tlv(0x11, struct.pack("<I", len(self.pdc_chunks))) +
            tlv(0x12, struct.pack("<I", rem)) +
            tlv(0x13, bytes([freset]))
          )
          follow_inds.append(pack_qmi_ind(1, 0x0026, ind_tlvs))
          return pack_qmi_rsp(txn_id, msg_id), follow_inds
        if msg_id == 0x0023:  # SET_SELECTED_CONFIG (TLV 0x01 Type With Id v2: u32 + u8 + id)
          sel = tlvs.get(0x01, b"")
          if len(sel) < 5:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0003), []
          ctype, ilen = struct.unpack_from("<IB", sel, 0)
          if ctype != 1 or 5 + ilen != len(sel):
            return pack_qmi_rsp(txn_id, msg_id, err=0x0003), []
          self.pdc_selected = sel[5:5 + ilen].decode("ascii", errors="ignore")
          tok = struct.unpack("<I", tlvs[0x10])[0] if 0x10 in tlvs and len(tlvs[0x10]) == 4 else 0
          follow_inds.append(pack_qmi_ind(1, 0x0023, tlv(0x01, struct.pack("<H", 0)) + tlv(0x10, struct.pack("<I", tok))))
          return pack_qmi_rsp(txn_id, msg_id), follow_inds
        if msg_id == 0x0027:  # ACTIVATE_CONFIG
          ct = tlvs.get(0x01, b"")
          if len(ct) != 4 or struct.unpack("<I", ct)[0] != 1:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0003), []
          self.pdc_activated = True
          tok = struct.unpack("<I", tlvs[0x10])[0] if 0x10 in tlvs and len(tlvs[0x10]) == 4 else 0
          follow_inds.append(pack_qmi_ind(1, 0x0027, tlv(0x01, struct.pack("<H", 0)) + tlv(0x10, struct.pack("<I", tok))))
          return pack_qmi_rsp(txn_id, msg_id), follow_inds
        if msg_id == 0x0025:  # DELETE_CONFIG (TLV 0x11: u8 id_len + id)
          idv = tlvs.get(0x11, b"")
          if len(idv) >= 2 and 1 + idv[0] == len(idv):
            self.pdc_deleted.append(idv[1:].decode("ascii", errors="ignore"))
          tok = struct.unpack("<I", tlvs[0x10])[0] if 0x10 in tlvs and len(tlvs[0x10]) == 4 else 0
          follow_inds.append(pack_qmi_ind(1, 0x0025, tlv(0x01, struct.pack("<H", 0)) + tlv(0x10, struct.pack("<I", tok))))
          return pack_qmi_rsp(txn_id, msg_id), follow_inds
        if msg_id == 0x0022:  # GET_SELECTED_CONFIG
          tok = struct.unpack("<I", tlvs[0x10])[0] if 0x10 in tlvs and len(tlvs[0x10]) == 4 else 0
          if self.pdc_selected and self.pdc_activated:
            sb = self.pdc_selected.encode("ascii", errors="ignore")
            ind_t = tlv(0x01, struct.pack("<H", 0)) + tlv(0x10, struct.pack("<I", tok)) + tlv(0x11, bytes([len(sb)]) + sb)
          else:
            ind_t = tlv(0x01, struct.pack("<H", 0x0010)) + tlv(0x10, struct.pack("<I", tok))
          follow_inds.append(pack_qmi_ind(1, 0x0022, ind_t))
          return pack_qmi_rsp(txn_id, msg_id), follow_inds
        if msg_id == 0x002B:  # DEACTIVATE_CONFIG
          self.pdc_deactivate_calls += 1
          self.pdc_activated = False
          tok = struct.unpack("<I", tlvs[0x10])[0] if 0x10 in tlvs and len(tlvs[0x10]) == 4 else 0
          follow_inds.append(pack_qmi_ind(1, 0x002B, tlv(0x01, struct.pack("<H", 0)) + tlv(0x10, struct.pack("<I", tok))))
          return pack_qmi_rsp(txn_id, msg_id), follow_inds
        if msg_id == 0x0020:
          return pack_qmi_rsp(txn_id, msg_id), []
      elif svc_port == 100 + SVC_WDS:
        if msg_id == 0x00AF:  # BIND_SUBSCRIPTION
          if 0x01 in tlvs and len(tlvs[0x01]) >= 4:
            self.wds_sub_binds.append(struct.unpack("<I", tlvs[0x01][:4])[0])
          return pack_qmi_rsp(txn_id, msg_id), []
        if msg_id == 0x0089:  # BIND_DATA_PORT
          if 0x01 in tlvs and len(tlvs[0x01]) >= 2:
            self.wds_port_binds.append(struct.unpack("<H", tlvs[0x01][:2])[0])
          return pack_qmi_rsp(txn_id, msg_id), []
        if msg_id == 0x00A2:  # BIND_MUX_DATA_PORT
          ep = tlvs.get(0x10, b"")
          mux = tlvs.get(0x11, b"")
          if len(ep) >= 8 and len(mux) >= 1:
            ep_type, iface_num = struct.unpack("<II", ep[:8])
            self.wds_mux_port_binds.append((ep_type, iface_num, mux[0]))
          if self.wds_mux_bind_fail:
            return pack_qmi_rsp(txn_id, msg_id, err=0x0046), []
          return pack_qmi_rsp(txn_id, msg_id), []
        if msg_id == 0x004D:  # SET_IP_FAMILY
          if 0x01 in tlvs and len(tlvs[0x01]) >= 1:
            self.wds_ip_fams.append(tlvs[0x01][0])
          return pack_qmi_rsp(txn_id, msg_id), []
        if msg_id == 0x002A:  # GET_PROFILE_LIST
          entries = bytearray([len(self.wds_profiles)])
          for pidx in sorted(self.wds_profiles):
            nm = self.wds_profiles[pidx]["apn"].encode("ascii")
            entries += struct.pack("<BBB", 0, pidx, len(nm)) + nm
          return pack_qmi_rsp(txn_id, msg_id, tlv(0x01, bytes(entries))), []
        if msg_id == 0x002B:  # GET_PROFILE_SETTINGS
          pid = tlvs.get(0x01, b"")
          if len(pid) < 2 or pid[0] != 0 or pid[1] not in self.wds_profiles:
            return pack_qmi_rsp(txn_id, msg_id, err=0x002A), []
          pr = self.wds_profiles[pid[1]]
          extra = (
            tlv(0x14, pr["apn"].encode("ascii")) +
            tlv(0x11, bytes([pr["pdp_type"]])) +
            tlv(0x1F, bytes([pr["pco"]])) +
            tlv(0x22, bytes([pr["imcn"]])) +
            tlv(0xDD, struct.pack("<Q", pr["mask"]))
          )
          return pack_qmi_rsp(txn_id, msg_id, extra), []
        if msg_id == 0x0028:  # MODIFY_PROFILE
          pid = tlvs.get(0x01, b"")
          if len(pid) < 2 or pid[0] != 0 or pid[1] not in self.wds_profiles:
            return pack_qmi_rsp(txn_id, msg_id, err=0x002A), []
          pr = self.wds_profiles[pid[1]]
          self.wds_modify_calls.append((pid[1], dict(tlvs)))
          if 0x11 in tlvs and len(tlvs[0x11]) >= 1:
            pr["pdp_type"] = tlvs[0x11][0]
          if 0x14 in tlvs:
            pr["apn"] = tlvs[0x14].decode("ascii", errors="ignore")
          if 0x1F in tlvs and len(tlvs[0x1F]) >= 1:
            pr["pco"] = tlvs[0x1F][0]
          if 0x22 in tlvs and len(tlvs[0x22]) >= 1:
            pr["imcn"] = tlvs[0x22][0]
          if 0xDD in tlvs and len(tlvs[0xDD]) >= 8:
            pr["mask"] = struct.unpack("<Q", tlvs[0xDD][:8])[0]
          return pack_qmi_rsp(txn_id, msg_id), []
        if msg_id == 0x0027:  # CREATE_PROFILE
          nxt = max(self.wds_profiles.keys(), default=0) + 1
          apn_s = tlvs.get(0x14, b"ims").decode("ascii", errors="ignore")
          pr = {
            "apn": apn_s,
            "pdp_type": tlvs[0x11][0] if 0x11 in tlvs else 2,
            "pco": tlvs[0x1F][0] if 0x1F in tlvs else 0,
            "imcn": tlvs[0x22][0] if 0x22 in tlvs else 0,
            "mask": struct.unpack("<Q", tlvs[0xDD][:8])[0] if 0xDD in tlvs else 0,
          }
          self.wds_profiles[nxt] = pr
          self.wds_create_calls.append((nxt, dict(tlvs)))
          return pack_qmi_rsp(txn_id, msg_id, tlv(0x01, bytes([0, nxt]))), []
        if msg_id == 0x002D:  # GET_CURRENT_SETTINGS
          if 0x10 in tlvs and len(tlvs[0x10]) >= 4:
            self.wds_req_settings.append(struct.unpack("<I", tlvs[0x10][:4])[0])
          v6_bytes = socket.inet_pton(socket.AF_INET6, self.wds_pcscf_v6)
          dom_b = self.wds_pcscf_domain.encode("ascii")
          extra = (
            tlv(0x22, bytes([self.wds_pcscf_pco])) +
            tlv(0x2C, struct.pack("<b", self.wds_imcn_flag)) +
            tlv(0x2E, bytes([1]) + v6_bytes) +
            tlv(0x24, bytes([1]) + struct.pack("<H", len(dom_b)) + dom_b)
          )
          return pack_qmi_rsp(txn_id, msg_id, extra), []
      return pack_qmi_rsp(txn_id, msg_id), []

  def push_imsa_reg_ind(self, reg_state, rat=1):
    with self.lock:
      self.imsa_reg_state = reg_state
      self.imsa_voice_rat = rat
      targets = [self.ports[a] for a in self.imsa_ind_clients if a in self.ports]
    ind = pack_qmi_ind(
      1, 0x0023,
      tlv(0x11, struct.pack("<I", reg_state)) + tlv(0x13, struct.pack("<I", rat)),
    )
    for conn in targets:
      self._send_mock_pkt(conn, MSG_DATA, 2, 100 + SVC_IMSA, *self.clients[conn], 0, 0, ind)

  def _lookup_addr(self, svc):
    with self.lock:
      if svc in self.services:
        return self.services[svc]
      if svc == SVC_WDS:
        return (2, 100 + SVC_WDS)
      if svc == SVC_NAS:
        return (2, 100 + SVC_NAS)
      if svc == SVC_DSD:
        return (2, 100 + SVC_DSD)
      if svc == SVC_PDC:
        return (2, 100 + SVC_PDC)
      if svc in (SVC_IMS, SVC_IMSA) and self.has_ims_qmi:
        return (2, 100 + svc)
      return (0, 0)

  def transact_imsdcm(self, msg_id, tlvs_bytes, expect_ind=False):
    dn, dp = self._lookup_addr(SVC_IMSDCM)
    if dp == 0:
      raise RuntimeError("IMSDCM not registered")
    with self.lock:
      self.imsdcm_rx.clear()
      self.imsdcm_evt.clear()
      conn = self.ports[(dn, dp)]
    txn = 900 + msg_id
    qmi_req = pack_qmi_msg(0x00, txn, msg_id, tlvs_bytes)
    self._send_mock_pkt(conn, MSG_DATA, 2, 999, dn, dp, 0, 0, qmi_req)

    need = 2 if expect_ind else 1
    deadline = time.monotonic() + 3.0
    while time.monotonic() < deadline:
      with self.lock:
        if len(self.imsdcm_rx) >= need:
          if not expect_ind:
            time.sleep(0.12)
          pkts = list(self.imsdcm_rx)
          return pkts
        self.imsdcm_evt.clear()
      self.imsdcm_evt.wait(timeout=0.1)
    raise RuntimeError(f"timeout waiting for IMSDCM packets (got {len(self.imsdcm_rx)}/{need})")

  def _loop(self):
    next_port = 1000
    while not self.stop_evt.is_set():
      events = self.sel.select(timeout=0.05)
      for key, _ in events:
        if key.fileobj is self.srv:
          conn, _ = self.srv.accept()
          conn.setblocking(False)
          self.sel.register(conn, selectors.EVENT_READ)
          self.clients[conn] = None
        else:
          conn = key.fileobj
          try:
            data = conn.recv(8192)
          except OSError:
            data = b""
          if not data:
            addr = self.clients.pop(conn, None)
            if addr:
              self.ports.pop(addr, None)
              with self.lock:
                self.ims_bound_clients.discard(addr)
                self.imsa_bound_clients.discard(addr)
                self.imsa_ind_clients.discard(addr)
                for svc_k in [k for k, v in self.services.items() if v == addr]:
                  del self.services[svc_k]
            self.sel.unregister(conn)
            conn.close()
            continue
          if len(data) < HDR_SIZE:
            continue
          magic, mtype, sn, sp, dn, dp, svc, inst, plen = struct.unpack_from(HDR_FMT, data, 0)
          if magic != MOCK_MAGIC:
            continue
          payload = data[HDR_SIZE:HDR_SIZE + plen]
          if self.clients[conn] is None:
            if sp == 0:
              sp = next_port
              next_port += 1
            self.clients[conn] = (sn, sp)
            self.ports[(sn, sp)] = conn
          else:
            sn, sp = self.clients[conn]

          if mtype in (MSG_LOOKUP, MSG_REGISTER, MSG_DATA):
            with self.lock:
              self.qrtr_rx_pkts += 1

          if mtype == MSG_LOOKUP:
            rn, rp = self._lookup_addr(svc)
            self._send_mock_pkt(conn, MSG_LOOKUP, 0, 0, rn, rp, svc, inst)
          elif mtype == MSG_REGISTER:
            with self.lock:
              self.services[svc] = (sn, sp)
          elif mtype == MSG_DATA:
            if dn == 2 and dp == 999:
              with self.lock:
                self.imsdcm_rx.append(payload)
                self.imsdcm_evt.set()
            elif dn == 2:
              rsp, inds = self._handle_builtin_qmi((sn, sp), dp, payload)
              self._send_mock_pkt(conn, MSG_DATA, dn, dp, sn, sp, 0, 0, rsp)
              for ind in inds:
                self._send_mock_pkt(conn, MSG_DATA, dn, dp, sn, sp, 0, 0, ind)
            else:
              tconn = self.ports.get((dn, dp))
              if tconn:
                self._send_mock_pkt(tconn, MSG_DATA, sn, sp, dn, dp, 0, 0, payload)


def fail(msg):
  print(f"[FAIL] {msg}", file=sys.stderr)
  return 1


def read_state_dict(path):
  d = {}
  for line in Path(path).read_text().splitlines():
    if "=" in line:
      k, v = line.split("=", 1)
      d[k] = v.strip("'")
  return d


def wait_for_state(st_path, pred, timeout=3.0):
  deadline = time.monotonic() + timeout
  st = {}
  while time.monotonic() < deadline:
    if st_path.exists():
      st = read_state_dict(st_path)
      if pred(st):
        return st
    time.sleep(0.05)
  return st


def test_real_bearer_ipv6_script(tmp):
  bearer_tmp = tmp / "bearer_real"
  bearer_tmp.mkdir(parents=True, exist_ok=True)
  mock_bin = bearer_tmp / "bin"
  mock_bin.mkdir(parents=True, exist_ok=True)
  state_dir = bearer_tmp / "state"
  sys_net = bearer_tmp / "sys_net"
  proc_net = bearer_tmp / "proc_net"
  (sys_net / "wwan1").mkdir(parents=True, exist_ok=True)
  (proc_net / "ipv6/conf/wwan1").mkdir(parents=True, exist_ok=True)
  (proc_net / "ipv6/conf/wwan1/disable_ipv6").write_text("1\n")
  (proc_net / "ipv6/conf/wwan1/accept_ra").write_text("1\n")
  (proc_net / "ipv6/conf/wwan1/use_tempaddr").write_text("2\n")

  qmi_log = bearer_tmp / "qmicli.log"
  ip_log = bearer_tmp / "ip.log"
  mode_file = bearer_tmp / "mode.txt"
  mode_file.write_text("ipv6_ok\n")

  mock_qmicli = mock_bin / "qmicli"
  mock_qmicli.write_text(f"""#!/usr/bin/env python3
import pathlib, sys
args = sys.argv[1:]
open({repr(str(qmi_log))}, "a").write(" ".join(args) + "\\n")
mode = pathlib.Path({repr(str(mode_file))}).read_text().strip()
if "--wds-noop" in args:
  sys.exit(0)
if "-p" not in args:
  sys.stderr.write("missing -p proxy flag\\n")
  sys.exit(1)
if any(a.startswith("--wds-bind-mux-data-port=") for a in args):
  if mode == "mux_fallback":
    sys.stderr.write("error: couldn't bind mux data port: QMI protocol error (70): 'InvalidOperation'\\n")
    sys.exit(1)
  if mode == "ipv4_fallback" and "--wds-start-network=" not in " ".join(args):
    lines = pathlib.Path({repr(str(qmi_log))}).read_text().splitlines()
    cid = "7" if sum(1 for l in lines if "--wds-bind-mux-data-port=" in l) == 1 else "8"
  else:
    cid = "7"
  print(f"[qrtr://0] Client ID not released:\\n\\t    CID: '{{cid}}'")
  sys.exit(0)
if any(a.startswith("--wds-bind-data-port=") for a in args):
  fam_cid = "8" if mode == "ipv4_fallback" else "7"
  if mode == "ipv4_fallback" and "--wds-start-network=" not in " ".join(args):
    # Track invocations cleanly using count
    lines = pathlib.Path({repr(str(qmi_log))}).read_text().splitlines()
    cid = "7" if sum(1 for l in lines if "--wds-bind-data-port=" in l) == 1 else "8"
  else:
    cid = "7"
  print(f"[qrtr://0] Client ID not released:\\n\\t    CID: '{{cid}}'")
  sys.exit(0)
if any(a.startswith("--wds-set-ip-family=") for a in args):
  sys.exit(0)
if any(a.startswith("--wds-start-network=") for a in args):
  cmdline = " ".join(args)
  if "ip-type=ipv6" in cmdline and mode == "ipv4_fallback":
    sys.exit(1)
  if mode == "profile_fallback" and "3gpp-profile=" in cmdline:
    sys.exit(1)
  if "ip-type=ipv6" in cmdline:
    print("Network started\\n\\tPacket data handle: '111'")
  else:
    print("Network started\\n\\tPacket data handle: '222'")
  sys.exit(0)
if "--wds-get-current-settings" in args:
  if mode == "ipv4_fallback":
    print("Current settings retrieved:\\n"
          "        IPv4 address: 10.64.10.2\\n"
          "    IPv4 subnet mask: 255.255.255.252\\n"
          "IPv4 gateway address: 10.64.10.1\\n"
          "  P-CSCF IPv4 address: 10.64.0.10")
  elif mode == "profile_fallback":
    print("Current settings retrieved:\\n"
          "        IPv6 address: 2408:8400:1234::1/64\\n"
          "IPv6 gateway address: fe80::1/64")
  else:
    print("Current settings retrieved:\\n"
          "        IPv6 address: 2408:8400:1234::1/64\\n"
          "IPv6 gateway address: fe80::1/64\\n"
          "  P-CSCF IPv6 address: 2408:8000::5060")
  sys.exit(0)
if any(a.startswith("--wds-stop-network=") for a in args):
  sys.exit(0)
sys.exit(0)
""")
  mock_qmicli.chmod(0o755)

  mock_ip = mock_bin / "ip"
  mock_ip.write_text(f"""#!/bin/sh
echo "$*" >> {repr(str(ip_log))}
exit 0
""")
  mock_ip.chmod(0o755)

  env = os.environ.copy()
  env.update({
    "PATH": f"{mock_bin}:{env.get('PATH', '')}",
    "BANANARCHY_QMICLI_BIN": str(mock_qmicli),
    "BANANARCHY_IMS_QMI_DEV": "qrtr://0",
    "BANANARCHY_IMS_STATE_DIR": str(state_dir),
    "BANANARCHY_SYS_CLASS_NET": str(sys_net),
    "BANANARCHY_PROC_SYS_NET": str(proc_net),
  })

  # 1) IPv6-only IMS bearer up + single CID reuse + disable_ipv6=0
  res = subprocess.run([str(BEARER_SH), "up", "ims", "ipv6", "2"],
                       env=env, capture_output=True, text=True)
  if res.returncode != 0:
    return fail(f"bearer IPv6 up failed: rc={res.returncode} out={res.stdout!r} err={res.stderr!r}")
  out_map = dict(l.split("=", 1) for l in res.stdout.strip().splitlines() if "=" in l)
  if out_map.get("IFACE") != "wwan1" or out_map.get("IP") != "2408:8400:1234::1" or \
     out_map.get("IP_FAMILY") != "6" or out_map.get("PCSCF") != "2408:8000::5060":
    return fail(f"unexpected IPv6 bearer output: {out_map}")
  if (proc_net / "ipv6/conf/wwan1/disable_ipv6").read_text().strip() != "0" or \
     (proc_net / "ipv6/conf/wwan1/accept_ra").read_text().strip() != "0" or \
     (proc_net / "ipv6/conf/wwan1/use_tempaddr").read_text().strip() != "0":
    return fail("bearer did not enable ipv6 or clear accept_ra/use_tempaddr on wwan1")

  qops = qmi_log.read_text().splitlines()
  if not any("--wds-bind-mux-data-port=mux-id=2,ep-type=bam-dmux,ep-iface-number=2" in l for l in qops):
    return fail(f"bearer did not try --wds-bind-mux-data-port first: {qops}")
  cid7_cmds = [l for l in qops if "--client-cid=7" in l]
  if not any("--wds-set-ip-family=ipv6" in l and "--client-no-release-cid" in l for l in cid7_cmds) or \
     not any("--wds-start-network=3gpp-profile=2,ip-type=ipv6" in l for l in cid7_cmds) or \
     not any("--wds-get-current-settings" in l for l in cid7_cmds):
    return fail(f"WDS CID=7 did not try 3gpp-profile=2 first across set-ip-family/start-network/settings: {qops}")
  if any("--device-open-sync" in l for l in qops):
    return fail(f"bearer must not invoke --device-open-sync after CID allocation: {qops}")

  iops = ip_log.read_text().splitlines()
  if not any("-6 addr replace 2408:8400:1234::1/64 dev wwan1" in l for l in iops) or \
     not any("-6 route replace default via fe80::1 dev wwan1 table 204" in l for l in iops) or \
     not any("-6 rule add from 2408:8400:1234::/64 table 204 pref 204" in l for l in iops):
    return fail(f"unexpected ip -6 calls: {iops}")
  if "PREFIX_CIDR=2408:8400:1234::/64\n" not in (state_dir / "bearer.env").read_text():
    return fail(f"bearer.env missing PREFIX_CIDR: {(state_dir / 'bearer.env').read_text()}")

  # 2) IPv6 bearer down cleans rules/routes/addrs and releases CID=7 on stop
  qmi_log.write_text("")
  ip_log.write_text("")
  res_down = subprocess.run([str(BEARER_SH), "down", "ims"],
                            env=env, capture_output=True, text=True, check=True)
  qops_d = qmi_log.read_text().splitlines()
  stop_lines = [l for l in qops_d if "--wds-stop-network=111" in l]
  if not stop_lines or "--client-cid=7" not in stop_lines[0] or "--client-no-release-cid" in stop_lines[0]:
    return fail(f"bearer down must stop handle 111 on CID 7 and release CID: {qops_d}")
  iops_d = ip_log.read_text().splitlines()
  if not any("-6 rule del from 2408:8400:1234::/64 table 204" in l for l in iops_d) or \
     not any("-6 route flush table 204" in l for l in iops_d) or \
     not any("-6 addr flush dev wwan1" in l for l in iops_d):
    return fail(f"bearer down did not flush IPv6 state: {iops_d}")

  # 2b) mux_fallback falls back to legacy --wds-bind-data-port=a2-mux-rmnet2 if mux bind fails
  qmi_log.write_text("")
  ip_log.write_text("")
  mode_file.write_text("mux_fallback\n")
  res_mux_fb = subprocess.run([str(BEARER_SH), "up", "ims", "ipv6", "2"],
                              env=env, capture_output=True, text=True)
  if res_mux_fb.returncode != 0:
    return fail(f"mux fallback failed: rc={res_mux_fb.returncode} err={res_mux_fb.stderr}")
  qops_mfb = qmi_log.read_text().splitlines()
  if not any("--wds-bind-mux-data-port=" in l for l in qops_mfb) or \
     not any("--wds-bind-data-port=a2-mux-rmnet2" in l for l in qops_mfb):
    return fail(f"expected mux bind followed by a2-mux-rmnet2 fallback: {qops_mfb}")
  subprocess.run([str(BEARER_SH), "down", "ims"], env=env, capture_output=True, text=True, check=True)

  # 3) Auto mode falls back to IPv4 if IPv6 fails and releases failed IPv6 CID=7
  qmi_log.write_text("")
  ip_log.write_text("")
  mode_file.write_text("ipv4_fallback\n")
  res_fb = subprocess.run([str(BEARER_SH), "up", "ims", "auto"],
                          env=env, capture_output=True, text=True)
  if res_fb.returncode != 0:
    return fail(f"auto IPv4 fallback failed: {res_fb.stderr}")
  fb_map = dict(l.split("=", 1) for l in res_fb.stdout.strip().splitlines() if "=" in l)
  if fb_map.get("IP_FAMILY") != "4" or fb_map.get("IP") != "10.64.10.2":
    return fail(f"unexpected auto fallback output: {fb_map}")
  qops_fb = qmi_log.read_text().splitlines()
  if not any("--client-cid=7" in l and "--wds-noop" in l for l in qops_fb) or \
     not any("--client-cid=8" in l and "--wds-start-network=apn=ims,ip-type=ipv4" in l for l in qops_fb):
    return fail(f"auto fallback did not release failed IPv6 CID=7 or start IPv4 on CID=8: {qops_fb}")

  # 4) Stale bearer.env must not clobber caller's IFACE or QMI_DEV during repeated 'up'
  mode_file.write_text("ipv6_ok\n")
  (state_dir / "bearer.env").write_text(
    "IFACE=wwan0\n"
    "IP=10.0.0.9\n"
    "HANDLE=111\n"
    "CID=7\n"
    "QMI_DEV=qrtr://0\n"
    "PROXY_FLAG=-p\n"
  )
  qmi_log.write_text("")
  ip_log.write_text("")
  res_stale_a = subprocess.run([str(BEARER_SH), "up", "ims", "ipv6", "2"],
                               env=env, capture_output=True, text=True)
  if res_stale_a.returncode != 0:
    return fail(f"stale bearer.env (4a) up failed: rc={res_stale_a.returncode} out={res_stale_a.stdout!r} err={res_stale_a.stderr!r}")
  stale_a_map = dict(l.split("=", 1) for l in res_stale_a.stdout.strip().splitlines() if "=" in l)
  if stale_a_map.get("IFACE") != "wwan1" or stale_a_map.get("IP") != "2408:8400:1234::1" or \
     stale_a_map.get("IP_FAMILY") != "6":
    return fail(f"stale bearer.env (4a) clobbered bearer output: {stale_a_map}")
  qops_stale_a = qmi_log.read_text().splitlines()
  stop_stale_a = [l for l in qops_stale_a if "--wds-stop-network=111" in l]
  if not stop_stale_a or "--client-cid=7" not in stop_stale_a[0] or \
     "--client-no-release-cid" in stop_stale_a[0]:
    return fail(f"stale bearer.env (4a) did not stop stale handle 111 on CID 7: {qops_stale_a}")
  if "wwan0" in ip_log.read_text():
    return fail(f"stale bearer.env (4a) touched wwan0: {ip_log.read_text()}")

  (state_dir / "bearer.env").write_text(
    "IFACE=wwan0\n"
    "QMI_DEV=\n"
  )
  qmi_log.write_text("")
  ip_log.write_text("")
  res_stale_b = subprocess.run([str(BEARER_SH), "up", "ims", "ipv6", "2"],
                               env=env, capture_output=True, text=True)
  if res_stale_b.returncode != 0:
    return fail(f"stale bearer.env (4b) up failed: rc={res_stale_b.returncode} out={res_stale_b.stdout!r} err={res_stale_b.stderr!r}")
  stale_b_map = dict(l.split("=", 1) for l in res_stale_b.stdout.strip().splitlines() if "=" in l)
  if stale_b_map.get("IFACE") != "wwan1" or stale_b_map.get("IP") != "2408:8400:1234::1" or \
     stale_b_map.get("IP_FAMILY") != "6":
    return fail(f"stale bearer.env (4b) clobbered IFACE/QMI_DEV: {stale_b_map}")
  if "wwan0" in ip_log.read_text():
    return fail(f"stale bearer.env (4b) touched wwan0: {ip_log.read_text()}")

  # 5) Mock imsctl WDS PCO profile ensure + raw TLV 0x2E P-CSCF fallback when qmicli omits P-CSCF,
  #    plus fallback from failed 3gpp-profile=2 to apn=ims on the same WDS CID=7.
  ctl_log = bearer_tmp / "imsctl.log"
  mock_ctl = mock_bin / "bananarchy-imsctl"
  mock_ctl.write_text(f"""#!/usr/bin/env python3
import pathlib, sys
open({repr(str(ctl_log))}, "a").write(" ".join(sys.argv[1:]) + "\\n")
sub = sys.argv[1] if len(sys.argv) > 1 else ""
if sub == "wds-ensure-profile":
  print("WDS_PROFILE=2\\nMODIFIED=1")
elif sub == "wds-get-pcscf":
  print("PCSCF=2408:8140:8001::1\\nPCSCF_V6=2408:8140:8001::1\\nPCSCF_V4=\\nPCSCF_DOMAIN=\\nPCSCF_PCO=1\\nIMCN_FLAG=1")
""")
  mock_ctl.chmod(0o755)
  mode_file.write_text("profile_fallback\n")
  qmi_log.write_text("")
  ip_log.write_text("")
  ctl_env = env.copy()
  ctl_env["BANANARCHY_IMSCTL_BIN"] = str(mock_ctl)
  res_p = subprocess.run([str(BEARER_SH), "up", "ims", "ipv6"],
                         env=ctl_env, capture_output=True, text=True)
  if res_p.returncode != 0:
    return fail(f"profile_fallback + wds-get-pcscf failed: rc={res_p.returncode} err={res_p.stderr}")
  p_map = dict(l.split("=", 1) for l in res_p.stdout.strip().splitlines() if "=" in l)
  if p_map.get("PCSCF") != "2408:8140:8001::1" or p_map.get("IP_FAMILY") != "6":
    return fail(f"expected WDS TLV 0x2E PCSCF=2408:8140:8001::1, got {p_map}")
  qops_p = qmi_log.read_text().splitlines()
  starts_p = [l for l in qops_p if "--client-cid=7" in l and "--wds-start-network=" in l]
  if len(starts_p) < 2 or "3gpp-profile=2,ip-type=ipv6" not in starts_p[0] or \
     "apn=ims,ip-type=ipv6" not in starts_p[1]:
    return fail(f"expected 3gpp-profile=2 first then apn=ims fallback on CID=7: {qops_p}")
  c_logs = ctl_log.read_text().splitlines()
  if "wds-ensure-profile ims 0 ipv6" not in c_logs or "wds-get-pcscf ipv6" not in c_logs:
    return fail(f"unexpected imsctl calls from bearer script: {c_logs}")

  print("[ok] test-imsd-volte: bananarchy-ims-bearer.sh IPv6/auto WDS CID reuse & disable_ipv6 handling")
  return 0


def main():
  test_mbn_mod = SourceFileLoader("test_ims_mbn", str(BASE_DIR / "scripts/test-ims-mbn.py")).load_module()

  with tempfile.TemporaryDirectory(prefix="bananarchy-imsd-test-") as td:
    tmp = Path(td)
    if test_real_bearer_ipv6_script(tmp) != 0:
      return 1

    imsd_bin = tmp / "bananarchy-imsd"
    ctl_bin = tmp / "bananarchy-imsctl"
    subprocess.run(
      ["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
       f"-I{SRC_DIR}", str(SRC_DIR / "bananarchy-imsd.c"), "-o", str(imsd_bin)],
      check=True
    )
    subprocess.run(
      ["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
       f"-I{SRC_DIR}", str(SRC_DIR / "bananarchy-imsctl.c"), "-o", str(ctl_bin)],
      check=True
    )

    state_dir = tmp / "state"
    state_dir.mkdir()
    conf_path = tmp / "ims.conf"
    lib_dir = tmp / "lib"
    prof_dir = lib_dir / "profiles"
    qrtr_sock = tmp / "qrtr.sock"
    vowifi_log = tmp / "vowifi.log"
    bearer_log = tmp / "bearer.log"

    conf_path.write_text(
      "volte_mode=auto\n"
      "vowifi_mode=auto\n"
      "volte_backend=auto\n"
      "ims_apn=ims\n"
      "ims_sim_slot=1\n"
      "auto_install_mbn=1\n"
    )

    mock_vowifi = tmp / "mock-vowifi.py"
    mock_vowifi.write_text(f"""#!/usr/bin/env python3
import os, signal, socket, sys
sd = os.environ["BANANARCHY_IMS_STATE_DIR"]
open({repr(str(vowifi_log))}, "a").write("START " + " ".join(sys.argv[1:]) + "\\n")
sp = sd + "/vowifi.sock"
try: os.unlink(sp)
except OSError: pass
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.bind(sp)
s.listen(4)
s.settimeout(0.2)
stop = False
def on_sig(*_):
  global stop
  stop = True
signal.signal(signal.SIGTERM, on_sig)
mode = "vowifi"
for a in sys.argv[1:]:
  if a.startswith("--mode="): mode = a.split("=", 1)[1]
while not stop:
  try:
    c, _ = s.accept()
  except socket.timeout:
    continue
  d = c.recv(256).decode().strip()
  if d == "STATUS":
    c.send(f"OK registered=1 active_calls=0 tech={{mode}} ipv6=0 pcscf={{os.environ.get('BANANARCHY_VOLTE_PCSCF', '10.99.0.10')}} tun_ip=10.99.0.2 epdg=epdg.test\\n".encode())
  elif d == "STOP":
    c.send(b"OK\\n")
    stop = True
  c.close()
open({repr(str(vowifi_log))}, "a").write("STOP " + mode + " PCSCF=" + os.environ.get("BANANARCHY_VOLTE_PCSCF", "") + "\\n")
""")
    mock_vowifi.chmod(0o755)

    mock_bearer = tmp / "mock-bearer.sh"
    mock_bearer.write_text(f"""#!/bin/sh
echo "$*" >> {repr(str(bearer_log))}
if [ "$1" = "up" ]; then
  if [ "$3" = "ipv6" ]; then
    echo "IFACE=wwan1"
    echo "IP=2408:8400:1234::1"
    echo "IP_FAMILY=6"
  else
    echo "IFACE=wwan1"
    echo "IP=10.64.0.2"
    echo "IP_FAMILY=4"
  fi
else
  echo "IFACE="
  echo "IP="
  echo "IP_FAMILY="
fi
""")
    mock_bearer.chmod(0o755)

    router = MockQrtrRouter(qrtr_sock)
    router.start()

    env = os.environ.copy()
    env.update({
      "BANANARCHY_IMS_CONF_PATH": str(conf_path),
      "BANANARCHY_IMS_STATE_DIR": str(state_dir),
      "BANANARCHY_IMS_LIB_DIR": str(lib_dir),
      "BANANARCHY_IMS_PROFILES_DIR": str(prof_dir),
      "BANANARCHY_QRTR_MOCK_SOCK": str(qrtr_sock),
      "BANANARCHY_VOWIFI_BIN": str(mock_vowifi),
      "BANANARCHY_IMS_BEARER_SH": str(mock_bearer),
      "BANANARCHY_IMS_ALLOW_NONROOT": "1",
      "BANANARCHY_IMS_NO_UI_NOTIFY": "1",
      "BANANARCHY_VOWIFI_WIFI_UP": "1",
    })

    imsd_proc = subprocess.Popen([str(imsd_bin)], env=env,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
      st_path = state_dir / "state.env"
      deadline = time.monotonic() + 4.0
      while time.monotonic() < deadline and not st_path.exists():
        time.sleep(0.05)
      if not st_path.exists():
        return fail("bananarchy-imsd did not write state.env")

      # 1) Default auto mode on LTE+UMTS -> DISABLED
      st = read_state_dict(st_path)
      if st.get("VOLTE_ACTIVE") != "0" or st.get("VOWIFI_ACTIVE") != "0" or st.get("NETWORK_4G_ONLY") != "0":
        return fail(f"expected auto mode disabled on LTE+UMTS, got {st}")
      with router.lock:
        if SVC_IMSDCM in router.services:
          return fail(f"QMI_IMSDCM (0x0302) must not be registered at idle: {router.services}")

      # 1b) Combined EPS/IMSI attach -> DISABLED and 0 QRTR idle wakeups
      with router.lock:
        router.serving_mode = "combined_lte"
      subprocess.run([str(ctl_bin), "notify", "wwan0", "up"], env=env, check=True)
      time.sleep(0.25)
      st = read_state_dict(st_path)
      if st.get("NETWORK_4G_ONLY") != "0" or st.get("VOLTE_ACTIVE") != "0" or st.get("VOWIFI_ACTIVE") != "0":
        return fail(f"Combined EPS/IMSI attach falsely triggered 4G-only IMS: {st}")
      with router.lock:
        router.qrtr_rx_pkts = 0
      time.sleep(2.2)
      with router.lock:
        idle_pkts = router.qrtr_rx_pkts
      if idle_pkts != 0:
        return fail(f"bananarchy-imsd sent {idle_pkts} QRTR packets over 2.2s idle in Combined EPS/IMSI")

      # 2) Switch mock NAS to true PS-only 4G while IMSA is still REGISTERING (1) -> NOT registered yet,
      #    then push live IMSA REG_STATUS IND (2=REGISTERED on 1=WWAN) -> transitions to VOLTE_REGISTERED=1!
      with router.lock:
        router.lte_only = True
        router.imsa_reg_state = 1  # REGISTERING must not be treated as REGISTERED
      subprocess.run([str(ctl_bin), "notify", "wwan0", "up"], env=env, check=True)
      st = wait_for_state(st_path, lambda s: (
        s.get("NETWORK_4G_ONLY") == "1" and s.get("VOLTE_ACTIVE") == "1" and s.get("VOWIFI_REGISTERED") == "1"
      ), timeout=3.5)
      if st.get("VOLTE_REGISTERED") != "0":
        return fail(f"IMSA REGISTERING (1) must not falsely report VOLTE_REGISTERED=1: {st}")
      if 0 not in router.ims_bind_calls or 0 not in router.imsa_bind_calls:
        return fail(f"expected QMI_IMS_BIND(0) and QMI_IMSA_BIND(0), got ims={router.ims_bind_calls} imsa={router.imsa_bind_calls}")
      if not router.dsd_ims_apn_set or (1, 0, 1, 1) not in router.ims_set_calls:
        return fail(f"expected DSD IMS(0x02) & QMI_IMS TLVs (0x10=1,0x14=0,0x18=1,0x1A=1), got dsd={router.dsd_masks} ims={router.ims_set_calls}")

      router.push_imsa_reg_ind(2, rat=1)  # REGISTERED on WWAN
      st = wait_for_state(st_path, lambda s: s.get("VOLTE_REGISTERED") == "1", timeout=3.0)
      if st.get("VOLTE_REGISTERED") != "1":
        return fail(f"expected IMSA 0x0023 IND to flip VOLTE_REGISTERED=1, got {st}")

      with router.lock:
        router.qrtr_rx_pkts = 0
      time.sleep(2.2)
      with router.lock:
        reg_idle_pkts = router.qrtr_rx_pkts
      if reg_idle_pkts != 0:
        return fail(f"bananarchy-imsd polled QRTR {reg_idle_pkts} times while already registered")

      # Check bananarchy-imsctl probe reports IMSA_VOLTE=1 and NOT IMSA_VOWIFI=1 on WWAN (rat=1),
      # plus QMI_WDS P-CSCF (TLV 0x2E) diagnostics.
      probe_out = subprocess.run([str(ctl_bin), "probe"], env=env, capture_output=True, text=True, check=True).stdout
      if "IMSA_REGISTERED=1\n" not in probe_out or "IMSA_VOLTE=1\n" not in probe_out or \
         "IMSA_VOWIFI=0\n" not in probe_out or "IMSA_REG_STATE=2\n" not in probe_out or \
         "QMI_WDS=1\n" not in probe_out or "WDS_PCSCF=2408:8140:8001::1\n" not in probe_out or \
         "WDS_PCSCF_PCO=1\n" not in probe_out or "WDS_IMCN_FLAG=1\n" not in probe_out:
        return fail(f"imsctl probe misreported WWAN IMSA/WDS state:\n{probe_out}")

      # Check bananarchy-imsctl wds-ensure-profile fixes profile 2 (IPV4 -> IPV6, PCO=1, IMCN=1, mask=0x02)
      # and wds-get-pcscf returns TLV 0x2E IPv6 P-CSCF via a2-mux-rmnet2 (0x0E06).
      ens_out = subprocess.run([str(ctl_bin), "wds-ensure-profile", "ims", "2", "ipv6"],
                               env=env, capture_output=True, text=True, check=True).stdout
      if "WDS_PROFILE=2\n" not in ens_out or "MODIFIED=1\n" not in ens_out:
        return fail(f"wds-ensure-profile unexpected output:\n{ens_out}")
      with router.lock:
        p2 = dict(router.wds_profiles[2])
      if p2.get("pdp_type") != 2 or p2.get("pco") != 1 or p2.get("imcn") != 1 or \
         (p2.get("mask", 0) & 0x02) != 0x02:
        return fail(f"WDS profile 2 not provisioned for IPv6 PCO IMS: {p2}")

      pc_out = subprocess.run([str(ctl_bin), "wds-get-pcscf", "ipv6"],
                              env=env, capture_output=True, text=True, check=True).stdout
      if "PCSCF=2408:8140:8001::1\n" not in pc_out or "PCSCF_V6=2408:8140:8001::1\n" not in pc_out or \
         "PCSCF_PCO=1\n" not in pc_out or "IMCN_FLAG=1\n" not in pc_out:
        return fail(f"wds-get-pcscf unexpected output:\n{pc_out}")
      with router.lock:
        if (5, 2, 2) not in router.wds_mux_port_binds:
          return fail(f"expected WDS BIND_MUX_DATA_PORT bam-dmux (5,2,2), got {router.wds_mux_port_binds}")
        router.wds_mux_bind_fail = True
      pc_fb = subprocess.run([str(ctl_bin), "wds-get-pcscf", "ipv6"],
                             env=env, capture_output=True, text=True, check=True).stdout
      if "PCSCF=2408:8140:8001::1\n" not in pc_fb:
        return fail(f"wds-get-pcscf mux fallback failed:\n{pc_fb}")
      with router.lock:
        router.wds_mux_bind_fail = False
        if 0x0E06 not in router.wds_port_binds:
          return fail(f"expected WDS BIND_DATA_PORT fallback a2-mux-rmnet2 (0x0E06), got {router.wds_port_binds}")

      # 3) Install + activate SW MBN through imsctl -> single-TLV 0x01 QMI_PDC chunked upload + IND + frame_reset!
      sw_bytes = test_mbn_mod.build_synthetic_mbn(desc="MockCarrier-4G")
      # Pad to >1200 bytes so multi-chunk upload & frame_reset retry execute.
      sw_bytes = sw_bytes + (b"\x00" * (1400 - len(sw_bytes)))
      mbn_file = tmp / "carrier.mbn"
      mbn_file.write_bytes(sw_bytes)
      exp_id = "ba_" + hashlib.sha1(sw_bytes).hexdigest()[:16]
      with router.lock:
        router.pdc_test_frame_reset = True
      subprocess.run([str(ctl_bin), "profile", "install", str(mbn_file), "--activate"],
                     env=env, check=True)
      time.sleep(0.2)
      with router.lock:
        uploaded_sha1 = hashlib.sha1(bytes(router.pdc_chunks)).hexdigest()
        sel_id = router.pdc_selected
        act_ok = router.pdc_activated
        reset_seen = router.pdc_reset_injected
      if uploaded_sha1 != hashlib.sha1(sw_bytes).hexdigest() or sel_id != exp_id or not act_ok or not reset_seen:
        return fail(f"QMI_PDC MBN install mismatch: sel={sel_id} act={act_ok} reset={reset_seen}")

      # 3b) Installing/selecting a second SW MBN must deactivate previous active MBN cleanly,
      #     ignore any concurrent IMSA 0x0023 IND, and imsctl set / probe --json must behave cleanly.
      sw_bytes2 = test_mbn_mod.build_synthetic_mbn(desc="MockCarrier2-4G")
      mbn_file2 = tmp / "carrier2.mbn"
      mbn_file2.write_bytes(sw_bytes2)
      exp_id2 = "ba_" + hashlib.sha1(sw_bytes2).hexdigest()[:16]
      router.push_imsa_reg_ind(2, rat=1)
      subprocess.run([str(ctl_bin), "profile", "install", str(mbn_file2), "--activate"],
                     env=env, check=True)
      time.sleep(0.2)
      with router.lock:
        if router.pdc_selected != exp_id2 or not router.pdc_activated or router.pdc_deactivate_calls < 1:
          return fail(f"switching active SW MBN did not deactivate+reactivate cleanly: sel={router.pdc_selected} act={router.pdc_activated} deact={router.pdc_deactivate_calls}")
      bad_set = subprocess.run([str(ctl_bin), "set"], env=env, capture_output=True, text=True)
      if bad_set.returncode == 0 or "Unknown command" in bad_set.stderr:
        return fail(f"imsctl set with missing args returned wrong error: rc={bad_set.returncode} err={bad_set.stderr!r}")
      subprocess.run([str(ctl_bin), "set", "volte_auto_plmns", "208-15,208-16", "keep_lte_on_screen_off", "1"],
                     env=env, check=True)
      plmns_val = subprocess.run([str(ctl_bin), "get", "volte_auto_plmns"], env=env, capture_output=True, text=True, check=True).stdout.strip()
      if plmns_val != "208-15,208-16":
        return fail(f"imsctl set multi-pair failed: got {plmns_val!r}")
      probe_json = subprocess.run([str(ctl_bin), "probe", "--json"], env=env, capture_output=True, text=True, check=True).stdout
      if '"qrtr_available":1' not in probe_json:
        return fail(f"imsctl probe --json unexpected output: {probe_json}")

      # Re-select first MBN so original Test 3 state remains cleanly configured
      subprocess.run([str(ctl_bin), "profile", "select", exp_id], env=env, check=True)
      time.sleep(0.2)

      # 4) QMI_IMSDCM (0x0302) China Unicom IPv6-only PDP_ACTIVATE REQ -> RSP + IND -> PDP_DEACTIVATE REQ -> RSP
      conn_param = bytes([3]) + b"ims" + struct.pack("<IIII", 0, 1, 1, 2)  # IMS, LTE, ip_family=V6, profile=2
      req_tlvs = (
        tlv(0x01, conn_param) +
        tlv(0x10, struct.pack("<I", 42)) +
        tlv(0x11, struct.pack("<I", 0)) +
        tlv(0x12, struct.pack("<I", 1)) +
        tlv(0x13, struct.pack("<I", 1))
      )
      act_pkts = router.transact_imsdcm(0x0020, req_tlvs, expect_ind=True)
      rsp_p, ind_p = act_pkts[0], act_pkts[1]
      if rsp_p[0] != 0x02 or ind_p[0] != 0x04:
        return fail(f"expected RSP then IND from IMSDCM PDP_ACTIVATE, got flags {[p[0] for p in act_pkts]}")
      rsp_tlvs = find_tlvs(rsp_p[7:])
      if struct.unpack("<HH", rsp_tlvs.get(0x02, b"\x01\x00\x01\x00")) != (0, 0) or \
         len(rsp_tlvs.get(0x10, b"")) != 1 or \
         struct.unpack("<I", rsp_tlvs.get(0x11, b"\x00" * 4))[0] != 42 or \
         struct.unpack("<I", rsp_tlvs.get(0x12, b"\x00" * 4))[0] != 1:
        return fail(f"QMI_IMSDCM PDP_ACTIVATE RSP mismatch: {rsp_tlvs}")
      pdp_id = rsp_tlvs[0x10][0]
      if pdp_id == 0:
        return fail("pdp_id must be non-zero")

      ind_tlvs = find_tlvs(ind_p[7:])
      exp_addr = struct.pack("<IB", 1, len(b"2408:8400:1234::1")) + b"2408:8400:1234::1"
      if ind_tlvs.get(0x01) != bytes([pdp_id]) or \
         struct.unpack("<HH", ind_tlvs.get(0x02, b"\x01\x00\x01\x00")) != (0, 0) or \
         struct.unpack("<I", ind_tlvs.get(0x10, b"\x00" * 4))[0] != 42 or \
         ind_tlvs.get(0x11) != exp_addr or \
         struct.unpack("<I", ind_tlvs.get(0x12, b"\x00" * 4))[0] != 1:
        return fail(f"QMI_IMSDCM PDP_ACTIVATE IPv6 IND mismatch: {ind_tlvs}")

      deact_pkts = router.transact_imsdcm(
        0x0021, tlv(0x01, bytes([pdp_id])) + tlv(0x10, struct.pack("<I", 1)), expect_ind=False
      )
      if len(deact_pkts) != 1 or deact_pkts[0][0] != 0x02:
        return fail(f"expected single RSP from PDP_DEACTIVATE, got {deact_pkts}")
      deact_tlvs = find_tlvs(deact_pkts[0][7:])
      if deact_tlvs.get(0x10) != bytes([pdp_id]) or \
         struct.unpack("<I", deact_tlvs.get(0x11, b"\x00" * 4))[0] != 1:
        return fail(f"PDP_DEACTIVATE RSP mismatch: {deact_tlvs}")

      blogs = bearer_log.read_text().splitlines()
      if "up ims ipv6 2" not in blogs or not any(l.startswith("down ims") for l in blogs):
        return fail(f"expected bearer 'up ims ipv6 2' and 'down ims', got {blogs}")

      # 5) Turn Wi-Fi off and simulate missing QMI_IMS -> auto fallback to userspace VoLTE!
      env["BANANARCHY_VOWIFI_WIFI_UP"] = "0"
      subprocess.run([str(ctl_bin), "notify", "wlan0", "down"], env=env, check=True)
      imsd_proc.terminate()
      imsd_proc.wait(timeout=3)
      with router.lock:
        router.has_ims_qmi = False
      imsd_proc = subprocess.Popen([str(imsd_bin)], env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
      st = wait_for_state(st_path, lambda s: (
        s.get("VOLTE_BACKEND") == "userspace" and s.get("VOLTE_REGISTERED") == "1"
      ), timeout=3.5)
      if st.get("VOLTE_BACKEND") != "userspace" or st.get("VOLTE_REGISTERED") != "1" or \
         st.get("PCSCF_ADDR") != "2408:8140:8001::1":
        return fail(f"expected userspace VoLTE fallback with WDS P-CSCF 2408:8140:8001::1, got {st}")
      if "START --mode=volte" not in vowifi_log.read_text():
        return fail(f"expected bananarchy-vowifi --mode=volte launch, log={vowifi_log.read_text()}")

      # Verify WDS profile auto-provisioning executed again when userspace VoLTE brought up bearer
      with router.lock:
        if len(router.wds_modify_calls) < 1:
          return fail("expected WDS MODIFY_PROFILE call with TLV 0x1F=1 & 0x22=1")

    finally:
      if imsd_proc.poll() is None:
        imsd_proc.terminate()
        try:
          imsd_proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
          imsd_proc.kill()
      router.stop()

    # 6) auto_install_mbn=1 with empty profile store: idle in Combined LTE, auto-install + PDC on 4G-only (460-01)
    fw_state = tmp / "fw_state"
    fw_state.mkdir()
    fw_conf = tmp / "fw_ims.conf"
    fw_lib = tmp / "fw_lib"
    fw_prof = fw_lib / "profiles"
    fw_root = tmp / "fw_modem"
    fw_qrtr = tmp / "fw_qrtr.sock"

    fw_conf.write_text(
      "volte_mode=auto\n"
      "vowifi_mode=auto\n"
      "volte_backend=auto\n"
      "ims_apn=ims\n"
      "ims_sim_slot=1\n"
      "auto_install_mbn=1\n"
    )
    cu_volte_bytes = test_mbn_mod.build_qcom_mbn(
      desc="VoLTE-CU", op2_plmn=(460, 1),
      mnoid_plmns=((460, 1), (460, 6), (460, 9)),
      trl_flags=4, ims_enable=1, extra_ims_efs=True
    )
    cu_volte_id = "ba_" + hashlib.sha1(cu_volte_bytes).hexdigest()[:16]
    cmcc_decoy_bytes = test_mbn_mod.build_qcom_mbn(
      desc="Volte_OpenMkt-Commercial-CMCC", op2_plmn=(460, 1),
      mnoid_plmns=((460, 0), (460, 2)),
      trl_flags=4, ims_enable=1, extra_ims_efs=True
    )
    cu_openmkt_bytes = test_mbn_mod.build_qcom_mbn(
      desc="OpenMkt-Commercial-CU", op2_plmn=(460, 1),
      mnoid_plmns=((460, 1), (460, 6), (460, 9)),
      trl_flags=0, ims_enable=0, extra_ims_efs=False
    )
    for rel, content in [
      ("generic/china/cmcc/commerci/volte_op/mcfg_sw.mbn", cmcc_decoy_bytes),
      ("generic/china/cu/commerci/openmkt/mcfg_sw.mbn", cu_openmkt_bytes),
      ("generic/china/cu/commerci/volte/mcfg_sw.mbn", cu_volte_bytes),
    ]:
      p = fw_root / rel
      p.parent.mkdir(parents=True, exist_ok=True)
      p.write_bytes(content)

    fw_router = MockQrtrRouter(fw_qrtr)
    fw_router.plmn = (460, 1)
    fw_router.serving_mode = "combined_lte"
    fw_router.start()
    fw_env = env.copy()
    fw_env.update({
      "BANANARCHY_IMS_CONF_PATH": str(fw_conf),
      "BANANARCHY_IMS_STATE_DIR": str(fw_state),
      "BANANARCHY_IMS_LIB_DIR": str(fw_lib),
      "BANANARCHY_IMS_PROFILES_DIR": str(fw_prof),
      "BANANARCHY_IMS_FIRMWARE_DIRS": str(fw_root),
      "BANANARCHY_QRTR_MOCK_SOCK": str(fw_qrtr),
    })
    fw_imsd = subprocess.Popen([str(imsd_bin)], env=fw_env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
      fw_st_path = fw_state / "state.env"
      st = wait_for_state(fw_st_path, lambda s: "VOLTE_ACTIVE" in s, timeout=3.0)
      if st.get("VOLTE_ACTIVE") != "0" or st.get("ACTIVE_MBN") != "" or fw_prof.exists():
        return fail(f"auto_install_mbn must not trigger during Combined LTE idle: {st}")
      with fw_router.lock:
        if fw_router.pdc_selected or len(fw_router.pdc_chunks) > 0:
          return fail("QMI_PDC traffic must stay 0 during Combined LTE idle")
        fw_router.qrtr_rx_pkts = 0
      time.sleep(1.5)
      with fw_router.lock:
        if fw_router.qrtr_rx_pkts != 0:
          return fail(f"expected 0 QRTR wakeups during auto_install_mbn idle, got {fw_router.qrtr_rx_pkts}")

      with fw_router.lock:
        fw_router.lte_only = True
      subprocess.run([str(ctl_bin), "notify", "wwan0", "up"], env=fw_env, check=True)
      st = wait_for_state(fw_st_path, lambda s: (
        s.get("VOLTE_ACTIVE") == "1" and s.get("ACTIVE_MBN") == cu_volte_id
      ), timeout=4.0)
      if st.get("ACTIVE_MBN") != cu_volte_id or st.get("MBN_DESCRIPTION") != "VoLTE-CU":
        return fail(f"imsd did not auto-install/activate CU VoLTE MBN on 4G-only: {st}")
      if not (fw_prof / f"{cu_volte_id}.mbn").is_file() or \
         f"active_mbn={cu_volte_id}\n" not in fw_conf.read_text():
        return fail("auto-installed MBN or ims.conf active_mbn missing on disk")
      with fw_router.lock:
        if fw_router.pdc_selected != cu_volte_id or not fw_router.pdc_activated:
          return fail(f"QMI_PDC did not activate auto-installed MBN: sel={fw_router.pdc_selected} act={fw_router.pdc_activated}")

      # 6b) Free Mobile France (208-15) in Combined EPS/IMSI LTE must activate volte_mode=auto
      #     via volte_auto_plmns even when cs_attach==1.
      with fw_router.lock:
        fw_router.lte_only = False
        fw_router.serving_mode = "combined_lte"
        fw_router.plmn = (208, 15)
      subprocess.run([str(ctl_bin), "notify", "wwan0", "up"], env=fw_env, check=True)
      st = wait_for_state(fw_st_path, lambda s: (
        s.get("MCC") == "208" and s.get("MNC") == "15" and
        s.get("NETWORK_4G_ONLY") == "1" and s.get("VOLTE_ACTIVE") == "1"
      ), timeout=3.5)
      if st.get("NETWORK_4G_ONLY") != "1" or st.get("VOLTE_ACTIVE") != "1":
        return fail(f"Free Mobile 208-15 combined_lte must activate volte_mode=auto: {st}")
    finally:
      if fw_imsd.poll() is None:
        fw_imsd.terminate()
        try:
          fw_imsd.wait(timeout=3)
        except subprocess.TimeoutExpired:
          fw_imsd.kill()
      fw_router.stop()

  print("[ok] test-imsd-volte: IMS/IMSA bind+IND, PDC single-TLV+reset, DSD 0x02, IMSDCM IPv6, auto-MBN, and fallback")
  return 0


if __name__ == "__main__":
  sys.exit(main())
