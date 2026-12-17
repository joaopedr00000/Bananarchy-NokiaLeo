#ifndef BANANARCHY_VOWIFI_AKA_H
#define BANANARCHY_VOWIFI_AKA_H

/* 3GPP USIM/ISIM AKA authentication via QMI_UIM (serialized by uim_apdu.lock)
 * plus standard AES-128 Milenage software engine for offline verification. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <openssl/evp.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/file.h>
#include <unistd.h>
#include <vector>

#include "../bananarchy-daemons/ims_mbn.h"
#include "../bananarchy-daemons/ims_qrtr.h"

namespace ba_vowifi {

struct SimIdentity {
  std::string imsi;
  std::string impi;
  std::string impu;
  std::string homeDomain;
  std::string mcc;
  std::string mnc;
};

struct AkaResult {
  bool ok = false;
  bool syncFailure = false;
  std::vector<uint8_t> res;
  std::vector<uint8_t> ck;
  std::vector<uint8_t> ik;
  std::vector<uint8_t> auts;
  std::string error;
};

class ScopedUimLock {
public:
  explicit ScopedUimLock(const std::string& stateDir) {
    ims_mkdir_p(stateDir.c_str(), 0755);
    std::string lockPath = stateDir + "/uim_apdu.lock";
    fd_ = ::open(lockPath.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd_ >= 0) {
      ::flock(fd_, LOCK_EX);
    }
  }
  ~ScopedUimLock() {
    if (fd_ >= 0) {
      ::flock(fd_, LOCK_UN);
      ::close(fd_);
    }
  }
  ScopedUimLock(const ScopedUimLock&) = delete;
  ScopedUimLock& operator=(const ScopedUimLock&) = delete;

private:
  int fd_ = -1;
};

inline bool hexToBytes(const std::string& hex, std::vector<uint8_t>& out) {
  out.clear();
  if (hex.size() % 2 != 0) {
    return false;
  }
  out.reserve(hex.size() / 2);
  for (size_t i = 0; i < hex.size(); i += 2) {
    unsigned int b = 0;
    if (std::sscanf(hex.c_str() + i, "%2x", &b) != 1) {
      return false;
    }
    out.push_back(static_cast<uint8_t>(b));
  }
  return true;
}

inline std::string bytesToHex(const uint8_t* p, size_t n) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    out.push_back(kHex[(p[i] >> 4) & 0x0FU]);
    out.push_back(kHex[p[i] & 0x0FU]);
  }
  return out;
}

inline bool aes128EcbBlock(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) {
    return false;
  }
  int outl = 0, finl = 0;
  bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_128_ecb(), nullptr, key, nullptr) == 1 &&
            EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
            EVP_EncryptUpdate(ctx, out, &outl, in, 16) == 1 &&
            EVP_EncryptFinal_ex(ctx, out + outl, &finl) == 1;
  EVP_CIPHER_CTX_free(ctx);
  return ok;
}

/* 3GPP TS 35.206 Milenage core (compute OPc from K and OP if OP provided, else OP=0). */
inline void milenageComputeOpc(const uint8_t k[16], const uint8_t op[16], uint8_t opc[16]) {
  uint8_t enc[16]{};
  aes128EcbBlock(k, op, enc);
  for (int i = 0; i < 16; ++i) {
    opc[i] = enc[i] ^ op[i];
  }
}

inline void milenageRotateXor(const uint8_t in[16], uint8_t rotBits, uint8_t cByte,
                              uint8_t out[16]) {
  uint8_t rbytes = rotBits / 8;
  for (int i = 0; i < 16; ++i) {
    out[i] = in[(i + rbytes) & 15];
  }
  out[15] ^= cByte;
}

inline bool milenageAuthenticate(const uint8_t k[16], const uint8_t opc[16],
                                 const uint8_t rand[16], const uint8_t autn[16],
                                 uint64_t& sqnTracker, AkaResult& res) {
  uint8_t temp[16]{};
  uint8_t xbuf[16]{};
  for (int i = 0; i < 16; ++i) xbuf[i] = rand[i] ^ opc[i];
  if (!aes128EcbBlock(k, xbuf, temp)) {
    res.error = "AES failed";
    return false;
  }

  auto runRound = [&](uint8_t rotBits, uint8_t cByte, uint8_t out[16]) {
    uint8_t shifted[16]{};
    uint8_t tx[16]{};
    for (int i = 0; i < 16; ++i) tx[i] = temp[i] ^ opc[i];
    milenageRotateXor(tx, rotBits, cByte, shifted);
    uint8_t enc[16]{};
    aes128EcbBlock(k, shifted, enc);
    for (int i = 0; i < 16; ++i) out[i] = enc[i] ^ opc[i];
  };

  uint8_t out2[16]{}, out3[16]{}, out4[16]{}, out5[16]{};
  runRound(0, 1, out2);   /* f2: RES [8..15], f5: AK [0..5] */
  runRound(32, 2, out3);  /* f3: CK [0..15] */
  runRound(64, 4, out4);  /* f4: IK [0..15] */
  runRound(96, 8, out5);  /* f5*: AK* [0..5] */
  (void)out5;

  uint8_t sqn[6]{};
  for (int i = 0; i < 6; ++i) {
    sqn[i] = autn[i] ^ out2[i];
  }
  uint8_t amf[2] = {autn[6], autn[7]};
  uint8_t in1[16]{};
  std::memcpy(in1, sqn, 6);
  std::memcpy(in1 + 6, amf, 2);
  std::memcpy(in1 + 8, sqn, 6);
  std::memcpy(in1 + 14, amf, 2);

  uint8_t in1Rot[16]{};
  for (int i = 0; i < 16; ++i) xbuf[i] = in1[i] ^ opc[i];
  milenageRotateXor(xbuf, 64, 0, in1Rot);
  uint8_t out1[16]{};
  for (int i = 0; i < 16; ++i) xbuf[i] = temp[i] ^ in1Rot[i];
  aes128EcbBlock(k, xbuf, out1);
  for (int i = 0; i < 16; ++i) out1[i] ^= opc[i];

  /* Verify XMAC == AUTN[8..15] */
  if (std::memcmp(out1, autn + 8, 8) != 0) {
    res.error = "MAC verification failed";
    return false;
  }

  /* Verify SQN freshness; if below tracker, return TS 33.102 AUTS */
  uint64_t rxSqn = 0;
  for (int i = 0; i < 6; ++i) {
    rxSqn = (rxSqn << 8) | sqn[i];
  }
  if (rxSqn <= sqnTracker) {
    /* Generate AUTS = (SQN_MS XOR AK*) || MAC-S */
    uint8_t sqnMs[6]{};
    uint64_t nextSqn = sqnTracker;
    for (int i = 5; i >= 0; --i) {
      sqnMs[i] = static_cast<uint8_t>(nextSqn & 0xFFU);
      nextSqn >>= 8;
    }
    uint8_t amfZero[2] = {0, 0};
    std::memcpy(in1, sqnMs, 6);
    std::memcpy(in1 + 6, amfZero, 2);
    std::memcpy(in1 + 8, sqnMs, 6);
    std::memcpy(in1 + 14, amfZero, 2);
    for (int i = 0; i < 16; ++i) xbuf[i] = in1[i] ^ opc[i];
    milenageRotateXor(xbuf, 64, 0, in1Rot);
    for (int i = 0; i < 16; ++i) xbuf[i] = temp[i] ^ in1Rot[i];
    aes128EcbBlock(k, xbuf, out1);
    for (int i = 0; i < 16; ++i) out1[i] ^= opc[i];

    res.auts.resize(14);
    for (int i = 0; i < 6; ++i) {
      res.auts[i] = sqnMs[i] ^ out5[i];
    }
    std::memcpy(res.auts.data() + 6, out1 + 8, 8);
    res.syncFailure = true;
    res.ok = true;
    return true;
  }

  sqnTracker = rxSqn;
  res.res.assign(out2 + 8, out2 + 16);
  res.ck.assign(out3, out3 + 16);
  res.ik.assign(out4, out4 + 16);
  res.ok = true;
  return true;
}

class SimAkaClient {
public:
  SimAkaClient(int simSlot, std::string stateDir)
      : simSlot_(simSlot), stateDir_(std::move(stateDir)) {}

  SimIdentity readIdentity(const ims_runtime_state& st, const ims_config& cfg) {
    SimIdentity id;
    const char* mMcc = std::getenv("BANANARCHY_MOCK_MCC");
    const char* mMnc = std::getenv("BANANARCHY_MOCK_MNC");
    const char* mImsi = std::getenv("BANANARCHY_MOCK_IMSI");
    const char* mImpi = std::getenv("BANANARCHY_MOCK_IMPI");
    const char* mImpu = std::getenv("BANANARCHY_MOCK_IMPU");

    id.mcc = (mMcc && *mMcc) ? mMcc : (st.mcc[0] ? st.mcc : "240");
    id.mnc = (mMnc && *mMnc) ? mMnc : (st.mnc[0] ? st.mnc : "01");
    while (id.mcc.size() < 3) id.mcc = "0" + id.mcc;
    std::string mnc3 = id.mnc;
    while (mnc3.size() < 3) mnc3 = "0" + mnc3;

    if (cfg.sip_realm[0]) {
      id.homeDomain = cfg.sip_realm;
    } else {
      id.homeDomain = "ims.mnc" + mnc3 + ".mcc" + id.mcc + ".3gppnetwork.org";
    }
    if (mImsi && *mImsi) {
      id.imsi = mImsi;
    }

    /* Attempt QMI_DMS IMSI + QMI_UIM EF_DOMAIN / EF_IMPI read on live hardware when not mocked. */
    if (!std::getenv("BANANARCHY_MOCK_AKA_KEY") && (!mImsi || !mImpi)) {
      tryReadSimQrtr(id, !(mImsi && *mImsi), !(mImpi && *mImpi));
    }
    if (id.imsi.empty()) {
      id.imsi = id.mcc + id.mnc + "0000000001";
    }

    if (mImpi && *mImpi) {
      id.impi = mImpi;
    } else if (id.impi.empty()) {
      id.impi = id.imsi + "@" + id.homeDomain;
    }
    if (mImpu && *mImpu) {
      id.impu = mImpu;
    } else if (id.impu.empty()) {
      id.impu = "sip:" + id.imsi + "@" + id.homeDomain;
    }
    return id;
  }

  AkaResult authenticate(const uint8_t rand[16], const uint8_t autn[16]) {
    AkaResult out;
    const char* mockKeyHex = std::getenv("BANANARCHY_MOCK_AKA_KEY");
    if (mockKeyHex && *mockKeyHex) {
      std::vector<uint8_t> kBytes;
      if (!hexToBytes(mockKeyHex, kBytes) || kBytes.size() != 16) {
        out.error = "Invalid BANANARCHY_MOCK_AKA_KEY";
        return out;
      }
      uint8_t opc[16]{};
      const char* mockOpcHex = std::getenv("BANANARCHY_MOCK_AKA_OPC");
      if (mockOpcHex && *mockOpcHex) {
        std::vector<uint8_t> v;
        if (hexToBytes(mockOpcHex, v) && v.size() == 16) {
          std::memcpy(opc, v.data(), 16);
        }
      } else {
        uint8_t op[16]{};
        const char* mockOpHex = std::getenv("BANANARCHY_MOCK_AKA_OP");
        if (mockOpHex && *mockOpHex) {
          std::vector<uint8_t> v;
          if (hexToBytes(mockOpHex, v) && v.size() == 16) {
            std::memcpy(op, v.data(), 16);
          }
        }
        milenageComputeOpc(kBytes.data(), op, opc);
      }
      milenageAuthenticate(kBytes.data(), opc, rand, autn, mockSqn_, out);
      return out;
    }

    ScopedUimLock lock(stateDir_);
    return authenticateQrtrUim(rand, autn);
  }

  void resetMockSqn(uint64_t v) { mockSqn_ = v; }

private:
  int simSlot_ = 1;
  std::string stateDir_;
  uint64_t mockSqn_ = 0;

  void tryReadSimQrtr(SimIdentity& id, bool wantImsi, bool wantIsim) {
    struct ims_qrtr_ep ep{};
    if (ims_qrtr_open(&ep) != 0) {
      return;
    }
    if (wantImsi) {
      char dmsImsi[32] = "";
      if (ims_qmi_dms_get_imsi(&ep, 298, dmsImsi, sizeof(dmsImsi)) == 0 && dmsImsi[0]) {
        id.imsi = dmsImsi;
      }
    }
    struct ims_qrtr_addr uimAddr{};
    if (!wantIsim || ims_qrtr_lookup(&ep, IMS_QMI_SVC_UIM, 0, 300, &uimAddr) != 0) {
      ims_qrtr_close(&ep);
      return;
    }
    /* Send QMI_UIM_READ_TRANSPARENT on session for EF_DOMAIN (0x6F03) / EF_IMPI (0x6F02). */
    auto readEf = [&](uint16_t fileId) -> std::string {
      uint8_t tlvs[64];
      size_t off = 0;
      uint8_t sess[2] = {static_cast<uint8_t>(simSlot_ == 2 ? 2 : 0), 0};
      ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x01U, sess, 2);
      uint8_t fpath[7] = {static_cast<uint8_t>(fileId & 0xFFU),
                          static_cast<uint8_t>((fileId >> 8) & 0xFFU),
                          4, 0x00, 0x3F, 0xFF, 0x7F};
      ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x02U, fpath, 7);
      uint8_t rr[4] = {0, 0, 0, 0};
      ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x03U, rr, 4);
      uint8_t rsp[512];
      size_t rlen = 0;
      if (ims_qmi_transact(&ep, &uimAddr, 300, IMS_QMI_UIM_READ_TRANSPARENT,
                           tlvs, off, 500, rsp, sizeof(rsp), &rlen) != 0 ||
          ims_qmi_check_result(rsp, rlen, nullptr) != 0 || rlen < 7) {
        return "";
      }
      uint16_t tlen = ims_qmi_get_le16(rsp + 5);
      if (7U + tlen > rlen) return "";
      uint16_t fl = 0;
      const uint8_t* val = ims_qmi_tlv_find(rsp + 7, tlen, 0x10U, &fl);
      if (!val || fl < 4) return "";
      uint16_t clen = ims_qmi_get_le16(val);
      if (2U + clen > fl || clen < 3 || val[2] != 0x80U) return "";
      size_t slen = val[3];
      if (4U + slen > fl) return "";
      return std::string(reinterpret_cast<const char*>(val + 4), slen);
    };
    std::string dom = readEf(0x6F03U);
    if (!dom.empty()) id.homeDomain = dom;
    std::string impi = readEf(0x6F02U);
    if (!impi.empty()) id.impi = impi;
    ims_qrtr_close(&ep);
  }

  AkaResult authenticateQrtrUim(const uint8_t rand[16], const uint8_t autn[16]) {
    AkaResult res;
    struct ims_qrtr_ep ep{};
    if (ims_qrtr_open(&ep) != 0) {
      res.error = "QRTR unavailable";
      return res;
    }
    struct ims_qrtr_addr uimAddr{};
    if (ims_qrtr_lookup(&ep, IMS_QMI_SVC_UIM, 0, 400, &uimAddr) != 0) {
      ims_qrtr_close(&ep);
      res.error = "QMI_UIM service not found";
      return res;
    }

    uint16_t txn = 400;
    uint8_t slot = static_cast<uint8_t>(simSlot_ == 2 ? 2 : 1);
    uint8_t channel = 0;

    /* Try opening ISIM AID first, then USIM AID. */
    static constexpr uint8_t kIsimAid[7] = {0xA0, 0x00, 0x00, 0x00, 0x87, 0x10, 0x04};
    static constexpr uint8_t kUsimAid[7] = {0xA0, 0x00, 0x00, 0x00, 0x87, 0x10, 0x02};
    for (int tryAid = 0; tryAid < 2 && channel == 0; ++tryAid) {
      uint8_t tlvs[32];
      size_t off = 0;
      ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x01U, &slot, 1);
      uint8_t aidVal[8];
      aidVal[0] = 7;
      std::memcpy(aidVal + 1, tryAid == 0 ? kIsimAid : kUsimAid, 7);
      ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x10U, aidVal, 8);
      uint8_t rsp[512];
      size_t rlen = 0;
      if (ims_qmi_transact(&ep, &uimAddr, txn++, IMS_QMI_UIM_OPEN_LOGICAL_CHANNEL,
                           tlvs, off, 800, rsp, sizeof(rsp), &rlen) == 0 &&
          ims_qmi_check_result(rsp, rlen, nullptr) == 0 && rlen >= 7) {
        uint16_t tlen = ims_qmi_get_le16(rsp + 5);
        uint16_t cl = 0;
        const uint8_t* ch = ims_qmi_tlv_find(rsp + 7, tlen, 0x10U, &cl);
        if (ch && cl >= 1 && ch[0] != 0) {
          channel = ch[0];
        }
      }
    }

    if (channel == 0) {
      ims_qrtr_close(&ep);
      res.error = "Failed opening ISIM/USIM logical channel";
      return res;
    }

    auto sendApdu = [&](const uint8_t* apdu, size_t apduLen,
                        std::vector<uint8_t>& outData) -> bool {
      uint8_t tlvs[256];
      size_t off = 0;
      ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x01U, &slot, 1);
      uint8_t abuf[160];
      ims_qmi_put_le16(abuf, static_cast<uint16_t>(apduLen));
      std::memcpy(abuf + 2, apdu, apduLen);
      ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x02U, abuf,
                      static_cast<uint16_t>(2 + apduLen));
      ims_qmi_tlv_add(tlvs, sizeof(tlvs), &off, 0x10U, &channel, 1);

      uint8_t rsp[1024];
      size_t rlen = 0;
      if (ims_qmi_transact(&ep, &uimAddr, txn++, IMS_QMI_UIM_SEND_APDU,
                           tlvs, off, 1200, rsp, sizeof(rsp), &rlen) != 0 ||
          ims_qmi_check_result(rsp, rlen, nullptr) != 0 || rlen < 7) {
        return false;
      }
      uint16_t tlen = ims_qmi_get_le16(rsp + 5);
      uint16_t al = 0;
      const uint8_t* ar = ims_qmi_tlv_find(rsp + 7, tlen, 0x10U, &al);
      if (!ar || al < 4) return false;
      uint16_t len = ims_qmi_get_le16(ar);
      if (2U + len > al) return false;
      outData.assign(ar + 2, ar + 2 + len);
      return true;
    };

    uint8_t authApdu[40]{};
    authApdu[0] = static_cast<uint8_t>(channel & 0x03U);
    authApdu[1] = 0x88U;
    authApdu[2] = 0x00U;
    authApdu[3] = 0x81U; /* 3G Security Context */
    authApdu[4] = 0x22U;
    authApdu[5] = 0x10U;
    std::memcpy(authApdu + 6, rand, 16);
    authApdu[22] = 0x10U;
    std::memcpy(authApdu + 23, autn, 16);
    authApdu[39] = 0x00U;

    std::vector<uint8_t> apduOut;
    if (sendApdu(authApdu, sizeof(authApdu), apduOut)) {
      /* Handle SW 61 XX GET RESPONSE chaining if needed. */
      if (apduOut.size() == 2 && apduOut[0] == 0x61U) {
        uint8_t getRsp[5] = {static_cast<uint8_t>(channel & 0x03U),
                             0xC0U, 0x00U, 0x00U, apduOut[1]};
        sendApdu(getRsp, sizeof(getRsp), apduOut);
      }
      if (apduOut.size() >= 3) {
        size_t bodyLen = apduOut.size() - 2;
        uint8_t sw1 = apduOut[bodyLen];
        uint8_t sw2 = apduOut[bodyLen + 1];
        if (sw1 == 0x90U && sw2 == 0x00U) {
          if (apduOut[0] == 0xDBU) {
            size_t p = 1;
            if (p < bodyLen) {
              size_t rl = apduOut[p++];
              if (p + rl <= bodyLen) {
                res.res.assign(apduOut.begin() + static_cast<long>(p),
                               apduOut.begin() + static_cast<long>(p + rl));
                p += rl;
              }
            }
            if (p < bodyLen) {
              size_t cl = apduOut[p++];
              if (p + cl <= bodyLen) {
                res.ck.assign(apduOut.begin() + static_cast<long>(p),
                              apduOut.begin() + static_cast<long>(p + cl));
                p += cl;
              }
            }
            if (p < bodyLen) {
              size_t il = apduOut[p++];
              if (p + il <= bodyLen) {
                res.ik.assign(apduOut.begin() + static_cast<long>(p),
                              apduOut.begin() + static_cast<long>(p + il));
              }
            }
            if (!res.res.empty() && res.ck.size() == 16 && res.ik.size() == 16) {
              res.ok = true;
            }
          } else if (apduOut[0] == 0xDCU && bodyLen >= 2) {
            size_t alen = apduOut[1];
            if (2U + alen <= bodyLen) {
              res.auts.assign(apduOut.begin() + 2, apduOut.begin() + 2 + static_cast<long>(alen));
              res.syncFailure = true;
              res.ok = true;
            }
          }
        } else {
          res.error = "UIM auth APDU SW error";
        }
      }
    } else {
      res.error = "QMI_UIM_SEND_APDU failed";
    }

    /* Close logical channel. */
    uint8_t clTlvs[16];
    size_t coff = 0;
    ims_qmi_tlv_add(clTlvs, sizeof(clTlvs), &coff, 0x01U, &slot, 1);
    ims_qmi_tlv_add(clTlvs, sizeof(clTlvs), &coff, 0x10U, &channel, 1);
    uint8_t crsp[256];
    size_t crlen = 0;
    (void)ims_qmi_transact(&ep, &uimAddr, txn++, IMS_QMI_UIM_LOGICAL_CHANNEL,
                           clTlvs, coff, 400, crsp, sizeof(crsp), &crlen);
    ims_qrtr_close(&ep);
    return res;
  }
};

}  // namespace ba_vowifi

#endif /* BANANARCHY_VOWIFI_AKA_H */
