#ifndef BANANARCHY_VOWIFI_IKEV2_H
#define BANANARCHY_VOWIFI_IKEV2_H

/* Userspace 3GPP SWu IKEv2 (RFC 7296) + EAP-AKA/EAP-AKA' (RFC 4187/5448) +
 * RFC 3948 UDP/4500 ESP tunnel bridged to tun_ims (/dev/net/tun) or userspace UDP demux. */

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <netdb.h>
#include <netinet/in.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "vowifi_aka.h"

namespace ba_vowifi {

inline void putBe16(std::vector<uint8_t>& v, size_t off, uint16_t val) {
  v[off] = static_cast<uint8_t>((val >> 8) & 0xFFU);
  v[off + 1] = static_cast<uint8_t>(val & 0xFFU);
}

inline void putBe32(std::vector<uint8_t>& v, size_t off, uint32_t val) {
  v[off] = static_cast<uint8_t>((val >> 24) & 0xFFU);
  v[off + 1] = static_cast<uint8_t>((val >> 16) & 0xFFU);
  v[off + 2] = static_cast<uint8_t>((val >> 8) & 0xFFU);
  v[off + 3] = static_cast<uint8_t>(val & 0xFFU);
}

inline void appendBe16(std::vector<uint8_t>& v, uint16_t val) {
  v.push_back(static_cast<uint8_t>((val >> 8) & 0xFFU));
  v.push_back(static_cast<uint8_t>(val & 0xFFU));
}

inline void appendBe32(std::vector<uint8_t>& v, uint32_t val) {
  v.push_back(static_cast<uint8_t>((val >> 24) & 0xFFU));
  v.push_back(static_cast<uint8_t>((val >> 16) & 0xFFU));
  v.push_back(static_cast<uint8_t>((val >> 8) & 0xFFU));
  v.push_back(static_cast<uint8_t>(val & 0xFFU));
}

inline uint16_t getBe16(const uint8_t* p) {
  return (static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]);
}

inline uint32_t getBe32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline uint64_t getBe64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) {
    v = (v << 8) | p[i];
  }
  return v;
}

inline std::vector<uint8_t> hmacCalc(const EVP_MD* md, const uint8_t* key, size_t klen,
                                     const uint8_t* data, size_t dlen) {
  unsigned int outLen = 0;
  uint8_t out[EVP_MAX_MD_SIZE]{};
  HMAC(md, key, static_cast<int>(klen), data, dlen, out, &outLen);
  return std::vector<uint8_t>(out, out + outLen);
}

inline std::vector<uint8_t> digestSha1(const uint8_t* data, size_t len) {
  std::vector<uint8_t> out(20, 0);
  ims_sha1(data, len, out.data());
  return out;
}

/* RFC 7296 Section 2.13 prf+: T1 = prf(K, S | 0x01), Tn = prf(K, T_{n-1} | S | n) */
inline std::vector<uint8_t> ikePrfPlus(const EVP_MD* md, const std::vector<uint8_t>& key,
                                       const std::vector<uint8_t>& seed, size_t needBytes) {
  std::vector<uint8_t> out;
  std::vector<uint8_t> prev;
  uint8_t ctr = 1;
  while (out.size() < needBytes && ctr < 64) {
    std::vector<uint8_t> input = prev;
    input.insert(input.end(), seed.begin(), seed.end());
    input.push_back(ctr++);
    prev = hmacCalc(md, key.data(), key.size(), input.data(), input.size());
    if (prev.empty()) {
      break;
    }
    out.insert(out.end(), prev.begin(), prev.end());
  }
  if (out.size() > needBytes) {
    out.resize(needBytes);
  }
  return out;
}

/* RFC 4187 / FIPS 186-2 SHA-1 PRF reusing ims_sha1_transform (no padding). */
inline std::vector<uint8_t> eapAkaFipsPrf(const uint8_t mk[20], size_t outBytes) {
  std::vector<uint8_t> out;
  uint8_t xkey[20];
  std::memcpy(xkey, mk, 20);
  while (out.size() < outBytes) {
    uint32_t t[5] = {0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U};
    uint8_t block[64]{};
    std::memcpy(block, xkey, 20);
    ims_sha1_transform(t, block);
    uint8_t wi[20];
    for (int i = 0; i < 5; ++i) {
      wi[i * 4] = static_cast<uint8_t>((t[i] >> 24) & 0xFFU);
      wi[i * 4 + 1] = static_cast<uint8_t>((t[i] >> 16) & 0xFFU);
      wi[i * 4 + 2] = static_cast<uint8_t>((t[i] >> 8) & 0xFFU);
      wi[i * 4 + 3] = static_cast<uint8_t>(t[i] & 0xFFU);
    }
    out.insert(out.end(), wi, wi + 20);
    /* XKEY = (1 + XKEY + w_i) mod 2^160 */
    uint32_t carry = 1;
    for (int i = 19; i >= 0; --i) {
      uint32_t sum = static_cast<uint32_t>(xkey[i]) + static_cast<uint32_t>(wi[i]) + carry;
      xkey[i] = static_cast<uint8_t>(sum & 0xFFU);
      carry = sum >> 8;
    }
  }
  out.resize(outBytes);
  return out;
}

/* RFC 5448 PRF' based on HMAC-SHA256. */
inline std::vector<uint8_t> eapAkaPrimePrf(const std::vector<uint8_t>& key,
                                           const std::vector<uint8_t>& seed,
                                           size_t needBytes) {
  return ikePrfPlus(EVP_sha256(), key, seed, needBytes);
}

inline bool aesCbcEncrypt(const uint8_t* key, size_t klen, const uint8_t iv[16],
                          const uint8_t* in, size_t inLen, std::vector<uint8_t>& out) {
  const EVP_CIPHER* ciph = (klen == 32) ? EVP_aes_256_cbc() : EVP_aes_128_cbc();
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return false;
  out.resize(inLen + 16);
  int out1 = 0, out2 = 0;
  bool ok = EVP_EncryptInit_ex(ctx, ciph, nullptr, key, iv) == 1 &&
            EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
            EVP_EncryptUpdate(ctx, out.data(), &out1, in, static_cast<int>(inLen)) == 1 &&
            EVP_EncryptFinal_ex(ctx, out.data() + out1, &out2) == 1;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) return false;
  out.resize(static_cast<size_t>(out1 + out2));
  return true;
}

inline bool aesCbcDecrypt(const uint8_t* key, size_t klen, const uint8_t iv[16],
                          const uint8_t* in, size_t inLen, std::vector<uint8_t>& out) {
  const EVP_CIPHER* ciph = (klen == 32) ? EVP_aes_256_cbc() : EVP_aes_128_cbc();
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return false;
  out.resize(inLen + 16);
  int out1 = 0, out2 = 0;
  bool ok = EVP_DecryptInit_ex(ctx, ciph, nullptr, key, iv) == 1 &&
            EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
            EVP_DecryptUpdate(ctx, out.data(), &out1, in, static_cast<int>(inLen)) == 1 &&
            EVP_DecryptFinal_ex(ctx, out.data() + out1, &out2) == 1;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) return false;
  out.resize(static_cast<size_t>(out1 + out2));
  return true;
}

inline uint16_t inetChecksum(const uint8_t* buf, size_t len, uint32_t sum = 0) {
  size_t i = 0;
  while (i + 1 < len) {
    sum += (static_cast<uint32_t>(buf[i]) << 8) | buf[i + 1];
    i += 2;
  }
  if (i < len) {
    sum += static_cast<uint32_t>(buf[i]) << 8;
  }
  while (sum >> 16) {
    sum = (sum & 0xFFFFU) + (sum >> 16);
  }
  return static_cast<uint16_t>(~sum & 0xFFFFU);
}

inline std::vector<uint8_t> buildIpv4UdpPacket(const std::string& srcIp, uint16_t srcPort,
                                               const std::string& dstIp, uint16_t dstPort,
                                               const uint8_t* payload, size_t payloadLen) {
  struct in_addr s{}, d{};
  if (inet_pton(AF_INET, srcIp.c_str(), &s) != 1 ||
      inet_pton(AF_INET, dstIp.c_str(), &d) != 1) {
    return {};
  }
  uint16_t udpLen = static_cast<uint16_t>(8U + payloadLen);
  uint16_t totLen = static_cast<uint16_t>(20U + udpLen);
  std::vector<uint8_t> pkt(totLen, 0);
  pkt[0] = 0x45U;
  putBe16(pkt, 2, totLen);
  pkt[8] = 64;
  pkt[9] = 17; /* UDP */
  std::memcpy(pkt.data() + 12, &s.s_addr, 4);
  std::memcpy(pkt.data() + 16, &d.s_addr, 4);
  putBe16(pkt, 10, inetChecksum(pkt.data(), 20));

  putBe16(pkt, 20, srcPort);
  putBe16(pkt, 22, dstPort);
  putBe16(pkt, 24, udpLen);
  if (payloadLen > 0 && payload) {
    std::memcpy(pkt.data() + 28, payload, payloadLen);
  }
  /* Compute IPv4 pseudo-header UDP checksum */
  uint32_t psum = 0;
  for (int i = 12; i < 20; i += 2) {
    psum += (static_cast<uint32_t>(pkt[i]) << 8) | pkt[i + 1];
  }
  psum += 17U + udpLen;
  uint16_t ucs = inetChecksum(pkt.data() + 20, udpLen, psum);
  putBe16(pkt, 26, ucs == 0 ? 0xFFFFU : ucs);
  return pkt;
}

inline std::vector<uint8_t> buildIpv6UdpPacket(const std::string& srcIp, uint16_t srcPort,
                                               const std::string& dstIp, uint16_t dstPort,
                                               const uint8_t* payload, size_t payloadLen) {
  struct in6_addr s{}, d{};
  if (inet_pton(AF_INET6, srcIp.c_str(), &s) != 1 ||
      inet_pton(AF_INET6, dstIp.c_str(), &d) != 1) {
    return {};
  }
  uint16_t udpLen = static_cast<uint16_t>(8U + payloadLen);
  std::vector<uint8_t> pkt(40U + udpLen, 0);
  pkt[0] = 0x60U;
  putBe16(pkt, 4, udpLen);
  pkt[6] = 17; /* Next header UDP */
  pkt[7] = 64;
  std::memcpy(pkt.data() + 8, s.s6_addr, 16);
  std::memcpy(pkt.data() + 24, d.s6_addr, 16);

  putBe16(pkt, 40, srcPort);
  putBe16(pkt, 42, dstPort);
  putBe16(pkt, 44, udpLen);
  if (payloadLen > 0 && payload) {
    std::memcpy(pkt.data() + 48, payload, payloadLen);
  }
  uint32_t psum = 0;
  for (int i = 8; i < 40; i += 2) {
    psum += (static_cast<uint32_t>(pkt[i]) << 8) | pkt[i + 1];
  }
  psum += static_cast<uint32_t>(udpLen) + 17U;
  uint16_t ucs = inetChecksum(pkt.data() + 40, udpLen, psum);
  putBe16(pkt, 46, ucs == 0 ? 0xFFFFU : ucs);
  return pkt;
}

inline bool parseIpUdpPacket(const uint8_t* pkt, size_t len, uint16_t& srcPort,
                             uint16_t& dstPort, const uint8_t*& outPayload,
                             size_t& outLen) {
  if (!pkt || len < 28) return false;
  uint8_t ver = (pkt[0] >> 4) & 0x0FU;
  if (ver == 4) {
    size_t ihl = static_cast<size_t>(pkt[0] & 0x0FU) * 4U;
    if (ihl < 20 || len < ihl + 8 || pkt[9] != 17) return false;
    srcPort = getBe16(pkt + ihl);
    dstPort = getBe16(pkt + ihl + 2);
    size_t ulen = getBe16(pkt + ihl + 4);
    if (ulen < 8 || ihl + ulen > len) return false;
    outPayload = pkt + ihl + 8;
    outLen = ulen - 8;
    return true;
  }
  if (ver == 6 && len >= 48 && pkt[6] == 17) {
    srcPort = getBe16(pkt + 40);
    dstPort = getBe16(pkt + 42);
    size_t ulen = getBe16(pkt + 44);
    if (ulen < 8 || 40 + ulen > len) return false;
    outPayload = pkt + 48;
    outLen = ulen - 8;
    return true;
  }
  return false;
}

class SwuIkev2Tunnel {
public:
  enum PayloadType : uint8_t {
    PT_NONE = 0,
    PT_SA = 33,
    PT_KE = 34,
    PT_IDi = 35,
    PT_IDr = 36,
    PT_AUTH = 39,
    PT_NONCE = 40,
    PT_N = 41,
    PT_D = 42,
    PT_TSi = 44,
    PT_TSr = 45,
    PT_SK = 46,
    PT_CP = 47,
    PT_EAP = 48,
  };

  bool connected = false;
  bool usingIpv6 = false;
  std::string epdgHost;
  std::string epdgIp;
  std::string tunIp;
  std::string tunIp6;
  std::string pcscfIp;
  std::string pcscfIp6;
  std::string dnsIp;
  std::string lastError;

  int udpFd = -1;
  int tunFd = -1;

  ~SwuIkev2Tunnel() { disconnect(); }

  void disconnect() {
    if (connected && udpFd >= 0) {
      sendIkeDelete();
    }
    if (tunFd >= 0) {
      if (!tunMock_) {
        ::close(tunFd);
      }
      tunFd = -1;
      tunMock_ = false;
    }
    if (udpFd >= 0) {
      ::close(udpFd);
      udpFd = -1;
    }
    connected = false;
    tunIp.clear();
    tunIp6.clear();
    pcscfIp.clear();
    pcscfIp6.clear();
  }

  bool connect(const std::string& host, const SimIdentity& id, SimAkaClient& aka) {
    disconnect();
    epdgHost = host;
    uint16_t initPort = 500;
    uint16_t espPort = 4500;
    const char* envPort = std::getenv("BANANARCHY_EPDG_PORT");
    if (envPort && *envPort) {
      int p = std::atoi(envPort);
      if (p > 0 && p <= 65535) {
        initPort = static_cast<uint16_t>(p);
        espPort = static_cast<uint16_t>(p);
      }
    }

    if (!openUdpToEpdg(host, initPort)) {
      return false;
    }

    RAND_bytes(reinterpret_cast<unsigned char*>(&spiI_), 8);
    if (spiI_ == 0) spiI_ = 0x123456789ABCDEF0ULL;
    spiR_ = 0;
    msgId_ = 0;

    /* Step 1: IKE_SA_INIT (handles COOKIE & INVALID_KE_PAYLOAD DH group fallback 14->2) */
    uint16_t dhGroup = 14;
    std::vector<uint8_t> cookie;
    std::vector<uint8_t> ikeInitReqBytes;
    std::vector<uint8_t> nr;
    bool gotInitRsp = false;

    for (int attempt = 0; attempt < 4; ++attempt) {
      if (!generateDhKeypair(dhGroup)) {
        lastError = "DH keygen failed";
        return false;
      }
      ni_.resize(16);
      RAND_bytes(ni_.data(), static_cast<int>(ni_.size()));

      std::vector<std::pair<uint8_t, std::vector<uint8_t>>> pls;
      if (!cookie.empty()) {
        std::vector<uint8_t> npl{0, 0, 0x40, 0x06}; /* N(COOKIE=16390) */
        npl.insert(npl.end(), cookie.begin(), cookie.end());
        pls.push_back({PT_N, std::move(npl)});
      }
      pls.push_back({PT_SA, buildIkeSaPayload(dhGroup)});
      std::vector<uint8_t> keBody;
      appendBe16(keBody, dhGroup);
      appendBe16(keBody, 0);
      keBody.insert(keBody.end(), dhPub_.begin(), dhPub_.end());
      pls.push_back({PT_KE, std::move(keBody)});
      pls.push_back({PT_NONCE, ni_});
      pls.push_back({PT_N, buildNatDetection(16388, localAddrBytes_, localPort_)});
      pls.push_back({PT_N, buildNatDetection(16389, remoteAddrBytes_, initPort)});

      ikeInitReqBytes = buildIkePacket(spiI_, 0, 34 /* IKE_SA_INIT */, 0x08 /* I */, 0, pls);
      if (::send(udpFd, ikeInitReqBytes.data(), ikeInitReqBytes.size(), 0) < 0) {
        lastError = "Failed sending IKE_SA_INIT";
        return false;
      }

      std::vector<uint8_t> rsp;
      if (!recvUdp(rsp, 2500) || rsp.size() < 28) {
        continue;
      }
      /* Ignore possible 4-byte non-ESP marker */
      if (rsp.size() >= 32 && getBe32(rsp.data()) == 0) {
        rsp.erase(rsp.begin(), rsp.begin() + 4);
      }
      spiR_ = getBe64(rsp.data() + 8);
      auto parsed = parseIkePayloads(rsp);
      bool retry = false;
      std::vector<uint8_t> keRsp;
      bool useSha256 = false;
      for (const auto& item : parsed) {
        if (item.first == PT_N && item.second.size() >= 4) {
          uint16_t ntype = getBe16(item.second.data() + 2);
          if (ntype == 16390 /* COOKIE */) {
            cookie.assign(item.second.begin() + 4, item.second.end());
            retry = true;
          } else if (ntype == 17 /* INVALID_KE_PAYLOAD */ && item.second.size() >= 6) {
            dhGroup = getBe16(item.second.data() + 4);
            retry = true;
          }
        } else if (item.first == PT_SA) {
          useSha256 = saUsesSha256(item.second);
        } else if (item.first == PT_KE && item.second.size() > 4) {
          keRsp.assign(item.second.begin() + 4, item.second.end());
        } else if (item.first == PT_NONCE) {
          nr = item.second;
        }
      }
      if (retry) {
        spiR_ = 0;
        continue;
      }
      if (!keRsp.empty() && !nr.empty()) {
        ikeInitRspBytes_ = rsp;
        useSha256Ike_ = useSha256;
        if (!deriveIkeKeys(keRsp, nr)) {
          lastError = "DH shared secret failed";
          return false;
        }
        gotInitRsp = true;
        break;
      }
    }

    if (!gotInitRsp) {
      lastError = "IKE_SA_INIT handshake timed out";
      return false;
    }

    /* Float to ESP port 4500 if needed */
    if (espPort != initPort) {
      if (!openUdpToEpdg(host, espPort)) {
        lastError = "Failed floating to UDP/4500";
        return false;
      }
    }
    nattEncap_ = (espPort == 4500 || std::getenv("BANANARCHY_EPDG_PORT") != nullptr);

    /* Step 2: IKE_AUTH Msg 1 (IDi + CFG_REQ(P-CSCF IPv4/IPv6 + IP4/IP6) + SA(ESP) + TSi + TSr) */
    msgId_ = 1;
    std::string mnc3 = id.mnc;
    while (mnc3.size() < 3) mnc3 = "0" + mnc3;
    std::string nai = "0." + id.imsi + "@nai.epc.mnc" + mnc3 + ".mcc" + id.mcc +
                      ".3gppnetwork.org";
    std::vector<uint8_t> idiBody{3, 0, 0, 0}; /* ID_RFC822_ADDR = 3 */
    idiBody.insert(idiBody.end(), nai.begin(), nai.end());

    RAND_bytes(reinterpret_cast<unsigned char*>(&espSpiIn_), 4);
    if (espSpiIn_ == 0) espSpiIn_ = 0x10203040U;

    std::vector<std::pair<uint8_t, std::vector<uint8_t>>> auth1Pls;
    auth1Pls.push_back({PT_IDi, idiBody});
    auth1Pls.push_back({PT_CP, buildCfgRequest()});
    auth1Pls.push_back({PT_SA, buildChildSaPayload(espSpiIn_)});
    auth1Pls.push_back({PT_TSi, buildTrafficSelectorAll()});
    auth1Pls.push_back({PT_TSr, buildTrafficSelectorAll()});

    if (!sendEncryptedIke(msgId_, auth1Pls)) {
      lastError = "Failed sending IKE_AUTH 1";
      return false;
    }

    std::vector<uint8_t> msk;
    std::vector<uint8_t> responderIdr;
    std::vector<uint8_t> responderAuth;
    bool eapDone = false;

    for (int step = 0; step < 6; ++step) {
      std::vector<std::pair<uint8_t, std::vector<uint8_t>>> rspPls;
      if (!recvEncryptedIke(rspPls, 3000)) {
        lastError = "IKE_AUTH response timeout/decrypt failed";
        return false;
      }
      std::vector<uint8_t> eapIn;
      for (const auto& p : rspPls) {
        if (p.first == PT_IDr) responderIdr = p.second;
        else if (p.first == PT_AUTH) responderAuth = p.second;
        else if (p.first == PT_EAP) eapIn = p.second;
        else if (p.first == PT_CP) parseCfgReply(p.second);
        else if (p.first == PT_SA) parseChildSaReply(p.second);
      }

      if (!eapIn.empty() && eapIn.size() >= 4) {
        uint8_t code = eapIn[0];
        uint8_t ident = eapIn[1];
        if (code == 1 /* EAP-Request */ && eapIn.size() >= 8) {
          uint8_t eapType = eapIn[4]; /* 23 = AKA, 50 = AKA' */
          uint8_t subtype = eapIn[5];
          if (subtype == 1 /* Challenge */) {
            std::vector<uint8_t> eapOut;
            if (!processEapAkaChallenge(eapIn, ident, eapType, nai, aka, eapOut, msk)) {
              return false;
            }
            msgId_++;
            std::vector<std::pair<uint8_t, std::vector<uint8_t>>> nextPls;
            nextPls.push_back({PT_EAP, std::move(eapOut)});
            if (!sendEncryptedIke(msgId_, nextPls)) {
              lastError = "Failed sending EAP-AKA response";
              return false;
            }
            continue;
          }
        } else if (code == 3 /* EAP-Success */) {
          eapDone = true;
          break;
        } else if (code == 4 /* EAP-Failure */) {
          lastError = "ePDG returned EAP-Failure";
          return false;
        }
      }

      if (!responderAuth.empty() && !tunIp.empty()) {
        eapDone = true;
        break;
      }
    }

    if (!eapDone) {
      lastError = "EAP-AKA did not complete";
      return false;
    }

    /* Final IKE_AUTH with RFC 7296 AUTH payload using MSK (EAP session key) */
    if (!responderAuth.size()) {
      msgId_++;
      std::vector<uint8_t> authKey = msk.size() >= 32 ? std::vector<uint8_t>(msk.begin(), msk.begin() + 32)
                                                      : std::vector<uint8_t>(32, 0);
      std::vector<uint8_t> authBody = computeAuthPayload(authKey, ikeInitReqBytes, nr, skPi_, idiBody);
      std::vector<std::pair<uint8_t, std::vector<uint8_t>>> finPls;
      finPls.push_back({PT_AUTH, std::move(authBody)});
      if (!sendEncryptedIke(msgId_, finPls)) {
        lastError = "Failed sending final AUTH";
        return false;
      }
      std::vector<std::pair<uint8_t, std::vector<uint8_t>>> finRsp;
      if (!recvEncryptedIke(finRsp, 3000)) {
        lastError = "Timeout waiting for IKE_AUTH completion";
        return false;
      }
      for (const auto& p : finRsp) {
        if (p.first == PT_CP) parseCfgReply(p.second);
        else if (p.first == PT_SA) parseChildSaReply(p.second);
      }
    }

    deriveChildEspKeys(nr);
    if (espSpiOut_ == 0) {
      espSpiOut_ = 0x55667788U;
    }

    openTunInterface();
    connected = true;
    return true;
  }

  /* Encapsulate inner IPv4/IPv6 packet inside RFC 3948 UDP/4500 ESP and send to ePDG. */
  bool sendEspIpPacket(const uint8_t* ipPkt, size_t ipLen) {
    if (!connected || udpFd < 0 || !ipPkt || ipLen < 20) {
      return false;
    }
    uint8_t nextProto = ((ipPkt[0] >> 4) == 6) ? 41 : 4; /* IPv6 or IPv4 */
    size_t bodyBase = ipLen + 2U; /* payload + pad_len + next_proto */
    size_t padLen = (16U - (bodyBase % 16U)) % 16U;
    std::vector<uint8_t> pt(ipLen + padLen + 2U, 0);
    std::memcpy(pt.data(), ipPkt, ipLen);
    for (size_t i = 0; i < padLen; ++i) {
      pt[ipLen + i] = static_cast<uint8_t>(i + 1U);
    }
    pt[ipLen + padLen] = static_cast<uint8_t>(padLen);
    pt[ipLen + padLen + 1U] = nextProto;

    uint8_t iv[16];
    RAND_bytes(iv, 16);
    std::vector<uint8_t> ct;
    if (!aesCbcEncrypt(espEncOut_.data(), espEncOut_.size(), iv, pt.data(), pt.size(), ct)) {
      return false;
    }

    std::vector<uint8_t> esp;
    appendBe32(esp, espSpiOut_);
    appendBe32(esp, ++espSeqOut_);
    esp.insert(esp.end(), iv, iv + 16);
    esp.insert(esp.end(), ct.begin(), ct.end());

    const EVP_MD* imd = useSha256Child_ ? EVP_sha256() : EVP_sha1();
    size_t icvLen = useSha256Child_ ? 16 : 12;
    auto mac = hmacCalc(imd, espAuthOut_.data(), espAuthOut_.size(), esp.data(), esp.size());
    esp.insert(esp.end(), mac.begin(), mac.begin() + static_cast<long>(icvLen));
    return ::send(udpFd, esp.data(), esp.size(), 0) == static_cast<ssize_t>(esp.size());
  }

  /* Process UDP packet received on udpFd; returns decrypted inner IP packet(s) and writes to tunFd if open. */
  bool handleUdpRx(std::vector<uint8_t>& outInnerIp) {
    outInnerIp.clear();
    uint8_t buf[4096];
    ssize_t n = ::recv(udpFd, buf, sizeof(buf), 0);
    if (n <= 1) {
      return false; /* Keepalive 0xFF or empty */
    }
    if (static_cast<size_t>(n) >= 28 && getBe32(buf) == 0) {
      /* Non-ESP IKE DPD/INFORMATIONAL request -> acknowledge if request */
      if ((buf[23] & 0x20U) == 0) {
        std::vector<uint8_t> ack;
        if (nattEncap_) appendBe32(ack, 0);
        ack.insert(ack.end(), buf + 4, buf + 4 + 28);
        ack[nattEncap_ ? 23 : 19] |= 0x20U; /* Response bit */
        ack[nattEncap_ ? 20 : 16] = 0;      /* Next payload NONE */
        putBe32(ack, nattEncap_ ? 28 : 24, 28);
        (void)::send(udpFd, ack.data(), ack.size(), 0);
      }
      return false;
    }

    size_t icvLen = useSha256Child_ ? 16 : 12;
    if (static_cast<size_t>(n) < 8 + 16 + 16 + icvLen) {
      return false;
    }
    uint32_t spi = getBe32(buf);
    uint32_t seq = getBe32(buf + 4);
    if (spi != espSpiIn_) {
      return false;
    }
    if (!checkAntiReplay(seq)) {
      return false;
    }

    const EVP_MD* imd = useSha256Child_ ? EVP_sha256() : EVP_sha1();
    size_t bodyLen = static_cast<size_t>(n) - icvLen;
    auto mac = hmacCalc(imd, espAuthIn_.data(), espAuthIn_.size(), buf, bodyLen);
    if (mac.size() < icvLen || std::memcmp(mac.data(), buf + bodyLen, icvLen) != 0) {
      return false;
    }

    std::vector<uint8_t> pt;
    if (!aesCbcDecrypt(espEncIn_.data(), espEncIn_.size(), buf + 8,
                       buf + 24, bodyLen - 24, pt) || pt.size() < 2) {
      return false;
    }
    uint8_t padLen = pt[pt.size() - 2];
    uint8_t nextProto = pt[pt.size() - 1];
    if ((nextProto != 4 && nextProto != 41) || padLen + 2U > pt.size()) {
      return false;
    }
    outInnerIp.assign(pt.begin(), pt.end() - static_cast<long>(padLen + 2U));

    if (tunFd >= 0 && !outInnerIp.empty()) {
      ssize_t w = ::write(tunFd, outInnerIp.data(), outInnerIp.size());
      (void)w;
    }
    return !outInnerIp.empty();
  }

  void sendNatKeepalive() {
    if (connected && udpFd >= 0 && nattEncap_) {
      uint8_t ka = 0xFFU;
      (void)::send(udpFd, &ka, 1, 0);
    }
  }

private:
  uint64_t spiI_ = 0;
  uint64_t spiR_ = 0;
  uint32_t msgId_ = 0;
  bool nattEncap_ = false;
  bool useSha256Ike_ = true;
  bool useSha256Child_ = false;
  bool tunMock_ = false;

  std::vector<uint8_t> dhPriv_;
  std::vector<uint8_t> dhPub_;
  std::vector<uint8_t> dhPrime_;
  std::vector<uint8_t> ni_;
  std::vector<uint8_t> ikeInitRspBytes_;
  std::vector<uint8_t> localAddrBytes_;
  std::vector<uint8_t> remoteAddrBytes_;
  uint16_t localPort_ = 0;

  std::vector<uint8_t> skD_, skAi_, skAr_, skEi_, skEr_, skPi_, skPr_;
  uint32_t espSpiIn_ = 0, espSpiOut_ = 0;
  uint32_t espSeqOut_ = 0;
  uint32_t replayMaxSeq_ = 0;
  uint64_t replayMask_ = 0;
  std::vector<uint8_t> espEncOut_, espAuthOut_, espEncIn_, espAuthIn_;

  bool checkAntiReplay(uint32_t seq) {
    if (seq == 0) return false;
    if (seq > replayMaxSeq_) {
      uint32_t diff = seq - replayMaxSeq_;
      replayMask_ = (diff >= 64) ? 1ULL : ((replayMask_ << diff) | 1ULL);
      replayMaxSeq_ = seq;
      return true;
    }
    uint32_t diff = replayMaxSeq_ - seq;
    if (diff >= 64) return false;
    if ((replayMask_ >> diff) & 1ULL) return false;
    replayMask_ |= (1ULL << diff);
    return true;
  }

  bool openUdpToEpdg(const std::string& host, uint16_t port) {
    if (udpFd >= 0) {
      ::close(udpFd);
      udpFd = -1;
    }
    struct addrinfo hints{};
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_family = AF_UNSPEC;
    char portStr[16];
    std::snprintf(portStr, sizeof(portStr), "%u", port);
    struct addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), portStr, &hints, &res) != 0 || !res) {
      lastError = "DNS resolve failed for ePDG";
      return false;
    }
    int fd = -1;
    for (struct addrinfo* ai = res; ai; ai = ai->ai_next) {
      fd = ::socket(ai->ai_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
      if (fd < 0) continue;
      if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
        usingIpv6 = (ai->ai_family == AF_INET6);
        char ipbuf[INET6_ADDRSTRLEN]{};
        if (ai->ai_family == AF_INET) {
          auto* sin = reinterpret_cast<const struct sockaddr_in*>(ai->ai_addr);
          inet_ntop(AF_INET, &sin->sin_addr, ipbuf, sizeof(ipbuf));
          remoteAddrBytes_.assign(reinterpret_cast<const uint8_t*>(&sin->sin_addr),
                                  reinterpret_cast<const uint8_t*>(&sin->sin_addr) + 4);
        } else if (ai->ai_family == AF_INET6) {
          auto* sin6 = reinterpret_cast<const struct sockaddr_in6*>(ai->ai_addr);
          inet_ntop(AF_INET6, &sin6->sin6_addr, ipbuf, sizeof(ipbuf));
          remoteAddrBytes_.assign(sin6->sin6_addr.s6_addr, sin6->sin6_addr.s6_addr + 16);
        }
        epdgIp = ipbuf;

        struct sockaddr_storage ss{};
        socklen_t sl = sizeof(ss);
        if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&ss), &sl) == 0) {
          if (ss.ss_family == AF_INET) {
            auto* l4 = reinterpret_cast<const struct sockaddr_in*>(&ss);
            localAddrBytes_.assign(reinterpret_cast<const uint8_t*>(&l4->sin_addr),
                                   reinterpret_cast<const uint8_t*>(&l4->sin_addr) + 4);
            localPort_ = ntohs(l4->sin_port);
          } else {
            auto* l6 = reinterpret_cast<const struct sockaddr_in6*>(&ss);
            localAddrBytes_.assign(l6->sin6_addr.s6_addr, l6->sin6_addr.s6_addr + 16);
            localPort_ = ntohs(l6->sin6_port);
          }
        }
        break;
      }
      ::close(fd);
      fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
      lastError = "UDP connect to ePDG failed";
      return false;
    }
    udpFd = fd;
    return true;
  }

  bool recvUdp(std::vector<uint8_t>& out, int timeoutMs) {
    struct pollfd pfd{udpFd, POLLIN, 0};
    if (::poll(&pfd, 1, timeoutMs) <= 0) return false;
    uint8_t buf[4096];
    ssize_t n = ::recv(udpFd, buf, sizeof(buf), 0);
    if (n <= 0) return false;
    out.assign(buf, buf + n);
    return true;
  }

  bool generateDhKeypair(uint16_t group) {
    BIGNUM* p = (group == 2) ? BN_get_rfc2409_prime_1024(nullptr)
                             : BN_get_rfc3526_prime_2048(nullptr);
    BIGNUM* g = BN_new();
    BIGNUM* priv = BN_new();
    BIGNUM* pub = BN_new();
    BN_CTX* ctx = BN_CTX_new();
    if (!p || !g || !priv || !pub || !ctx) {
      BN_free(p); BN_free(g); BN_free(priv); BN_free(pub); BN_CTX_free(ctx);
      return false;
    }
    BN_set_word(g, 2);
    size_t primeBytes = static_cast<size_t>(BN_num_bytes(p));
    dhPriv_.resize(32);
    RAND_bytes(dhPriv_.data(), static_cast<int>(dhPriv_.size()));
    BN_bin2bn(dhPriv_.data(), static_cast<int>(dhPriv_.size()), priv);
    BN_mod_exp(pub, g, priv, p, ctx);

    dhPrime_.resize(primeBytes);
    BN_bn2binpad(p, dhPrime_.data(), static_cast<int>(primeBytes));
    dhPub_.resize(primeBytes);
    BN_bn2binpad(pub, dhPub_.data(), static_cast<int>(primeBytes));

    BN_free(p); BN_free(g); BN_free(priv); BN_free(pub); BN_CTX_free(ctx);
    return true;
  }

  bool deriveIkeKeys(const std::vector<uint8_t>& keRsp, const std::vector<uint8_t>& nr) {
    BIGNUM* p = BN_bin2bn(dhPrime_.data(), static_cast<int>(dhPrime_.size()), nullptr);
    BIGNUM* peer = BN_bin2bn(keRsp.data(), static_cast<int>(keRsp.size()), nullptr);
    BIGNUM* priv = BN_bin2bn(dhPriv_.data(), static_cast<int>(dhPriv_.size()), nullptr);
    BIGNUM* shared = BN_new();
    BN_CTX* ctx = BN_CTX_new();
    if (!p || !peer || !priv || !shared || !ctx) {
      BN_free(p); BN_free(peer); BN_free(priv); BN_free(shared); BN_CTX_free(ctx);
      return false;
    }
    BN_mod_exp(shared, peer, priv, p, ctx);
    std::vector<uint8_t> gIr(dhPrime_.size(), 0);
    BN_bn2binpad(shared, gIr.data(), static_cast<int>(gIr.size()));
    BN_free(p); BN_free(peer); BN_free(priv); BN_free(shared); BN_CTX_free(ctx);

    std::vector<uint8_t> nonces = ni_;
    nonces.insert(nonces.end(), nr.begin(), nr.end());

    const EVP_MD* prfMd = useSha256Ike_ ? EVP_sha256() : EVP_sha1();
    size_t prfLen = useSha256Ike_ ? 32 : 20;
    size_t integLen = useSha256Ike_ ? 32 : 20;
    size_t encLen = 16; /* AES-CBC-128 */

    auto skeyseed = hmacCalc(prfMd, nonces.data(), nonces.size(), gIr.data(), gIr.size());
    std::vector<uint8_t> seed = nonces;
    for (int i = 7; i >= 0; --i) seed.push_back(static_cast<uint8_t>((spiI_ >> (i * 8)) & 0xFFU));
    for (int i = 7; i >= 0; --i) seed.push_back(static_cast<uint8_t>((spiR_ >> (i * 8)) & 0xFFU));

    size_t total = prfLen + integLen * 2 + encLen * 2 + prfLen * 2;
    auto mat = ikePrfPlus(prfMd, skeyseed, seed, total);
    if (mat.size() < total) return false;
    size_t off = 0;
    auto take = [&](std::vector<uint8_t>& dst, size_t n) {
      dst.assign(mat.begin() + static_cast<long>(off),
                 mat.begin() + static_cast<long>(off + n));
      off += n;
    };
    take(skD_, prfLen);
    take(skAi_, integLen);
    take(skAr_, integLen);
    take(skEi_, encLen);
    take(skEr_, encLen);
    take(skPi_, prfLen);
    take(skPr_, prfLen);
    return true;
  }

  void deriveChildEspKeys(const std::vector<uint8_t>& nr) {
    const EVP_MD* prfMd = useSha256Ike_ ? EVP_sha256() : EVP_sha1();
    size_t authLen = useSha256Child_ ? 32 : 20;
    size_t encLen = 16;
    std::vector<uint8_t> seed = ni_;
    seed.insert(seed.end(), nr.begin(), nr.end());
    auto mat = ikePrfPlus(prfMd, skD_, seed, (encLen + authLen) * 2);
    size_t off = 0;
    auto take = [&](std::vector<uint8_t>& dst, size_t n) {
      dst.assign(mat.begin() + static_cast<long>(off),
                 mat.begin() + static_cast<long>(off + n));
      off += n;
    };
    take(espEncOut_, encLen);
    take(espAuthOut_, authLen);
    take(espEncIn_, encLen);
    take(espAuthIn_, authLen);
  }

  std::vector<uint8_t> buildIkeSaPayload(uint16_t dhGroup) {
    auto addTransform = [](std::vector<uint8_t>& prop, uint8_t type, uint16_t id,
                           uint16_t keyBits, bool last) {
      std::vector<uint8_t> tr(8, 0);
      tr[0] = last ? 0 : 3;
      putBe16(tr, 2, static_cast<uint16_t>(keyBits ? 12 : 8));
      tr[4] = type;
      putBe16(tr, 6, id);
      if (keyBits) {
        appendBe16(tr, 0x800EU);
        appendBe16(tr, keyBits);
      }
      prop.insert(prop.end(), tr.begin(), tr.end());
    };
    std::vector<uint8_t> prop{0, 0, 0, 0, 1, 1 /* IKE */, 0, 4};
    addTransform(prop, 1 /* ENCR */, 12 /* AES-CBC */, 128, false);
    addTransform(prop, 2 /* PRF */, 5 /* HMAC-SHA256 */, 0, false);
    addTransform(prop, 3 /* INTEG */, 12 /* HMAC-SHA256-128 */, 0, false);
    addTransform(prop, 4 /* DH */, dhGroup, 0, true);
    putBe16(prop, 2, static_cast<uint16_t>(prop.size()));
    return prop;
  }

  std::vector<uint8_t> buildChildSaPayload(uint32_t spiIn) {
    auto addTr = [](std::vector<uint8_t>& p, uint8_t type, uint16_t id, uint16_t kb, bool last) {
      std::vector<uint8_t> tr(8, 0);
      tr[0] = last ? 0 : 3;
      putBe16(tr, 2, static_cast<uint16_t>(kb ? 12 : 8));
      tr[4] = type;
      putBe16(tr, 6, id);
      if (kb) {
        appendBe16(tr, 0x800EU);
        appendBe16(tr, kb);
      }
      p.insert(p.end(), tr.begin(), tr.end());
    };
    std::vector<uint8_t> prop{0, 0, 0, 0, 1, 3 /* ESP */, 4, 3};
    appendBe32(prop, spiIn);
    addTr(prop, 1, 12, 128, false);
    addTr(prop, 3, 2 /* HMAC-SHA1-96 */, 0, false);
    addTr(prop, 5 /* ESN */, 0, 0, true);
    putBe16(prop, 2, static_cast<uint16_t>(prop.size()));
    return prop;
  }

  std::vector<uint8_t> buildCfgRequest() {
    std::vector<uint8_t> cp{1 /* CFG_REQUEST */, 0, 0, 0};
    for (uint16_t attr : {uint16_t{1} /* IP4 */, uint16_t{3} /* DNS4 */,
                          uint16_t{8} /* IP6 */, uint16_t{10} /* DNS6 */,
                          uint16_t{20} /* P_CSCF_IP4 */, uint16_t{21} /* P_CSCF_IP6 */}) {
      appendBe16(cp, attr);
      appendBe16(cp, 0);
    }
    return cp;
  }

  std::vector<uint8_t> buildTrafficSelectorAll() {
    std::vector<uint8_t> ts{1, 0, 0, 0}; /* 1 TS */
    /* TS_IPV4_ADDR_RANGE (7), proto=0, len=16, ports 0..65535, 0.0.0.0..255.255.255.255 */
    ts.push_back(7);
    ts.push_back(0);
    appendBe16(ts, 16);
    appendBe16(ts, 0);
    appendBe16(ts, 65535);
    ts.insert(ts.end(), {0, 0, 0, 0, 255, 255, 255, 255});
    return ts;
  }

  std::vector<uint8_t> buildNatDetection(uint16_t ntype, const std::vector<uint8_t>& ip,
                                         uint16_t port) {
    std::vector<uint8_t> data;
    for (int i = 7; i >= 0; --i) data.push_back(static_cast<uint8_t>((spiI_ >> (i * 8)) & 0xFFU));
    for (int i = 7; i >= 0; --i) data.push_back(static_cast<uint8_t>((spiR_ >> (i * 8)) & 0xFFU));
    data.insert(data.end(), ip.begin(), ip.end());
    appendBe16(data, port);
    auto h = digestSha1(data.data(), data.size());
    std::vector<uint8_t> n{0, 0};
    appendBe16(n, ntype);
    n.insert(n.end(), h.begin(), h.end());
    return n;
  }

  bool saUsesSha256(const std::vector<uint8_t>& sa) {
    if (sa.size() < 8) return true;
    uint8_t spiSz = sa[6];
    size_t pos = 8 + spiSz;
    while (pos + 8 <= sa.size()) {
      uint16_t tlen = getBe16(sa.data() + pos + 2);
      if (tlen < 8 || pos + tlen > sa.size()) break;
      if (sa[pos + 4] == 2 /* PRF */) {
        uint16_t id = getBe16(sa.data() + pos + 6);
        return (id == 5);
      }
      pos += tlen;
    }
    return true;
  }

  std::vector<uint8_t> buildIkePacket(uint64_t si, uint64_t sr, uint8_t exch,
                                      uint8_t flags, uint32_t mid,
                                      const std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& pls) {
    std::vector<uint8_t> out(28, 0);
    for (int i = 0; i < 8; ++i) {
      out[i] = static_cast<uint8_t>((si >> ((7 - i) * 8)) & 0xFFU);
      out[8 + i] = static_cast<uint8_t>((sr >> ((7 - i) * 8)) & 0xFFU);
    }
    out[16] = pls.empty() ? static_cast<uint8_t>(PT_NONE) : pls[0].first;
    out[17] = 0x20U; /* IKEv2 */
    out[18] = exch;
    out[19] = flags;
    putBe32(out, 20, mid);

    for (size_t i = 0; i < pls.size(); ++i) {
      uint8_t nextPt = (i + 1 < pls.size()) ? pls[i + 1].first : static_cast<uint8_t>(PT_NONE);
      const auto& body = pls[i].second;
      out.push_back(nextPt);
      out.push_back(0);
      appendBe16(out, static_cast<uint16_t>(4U + body.size()));
      out.insert(out.end(), body.begin(), body.end());
    }
    putBe32(out, 24, static_cast<uint32_t>(out.size()));
    return out;
  }

  std::vector<std::pair<uint8_t, std::vector<uint8_t>>> parsePayloadChain(
      const uint8_t* p, size_t len, uint8_t firstType) {
    std::vector<std::pair<uint8_t, std::vector<uint8_t>>> res;
    uint8_t curType = firstType;
    size_t off = 0;
    while (curType != PT_NONE && off + 4 <= len) {
      uint8_t nextType = p[off];
      uint16_t plen = getBe16(p + off + 2);
      if (plen < 4 || off + plen > len) break;
      res.emplace_back(curType, std::vector<uint8_t>(p + off + 4, p + off + plen));
      curType = nextType;
      off += plen;
    }
    return res;
  }

  std::vector<std::pair<uint8_t, std::vector<uint8_t>>> parseIkePayloads(
      const std::vector<uint8_t>& pkt) {
    if (pkt.size() < 28) return {};
    return parsePayloadChain(pkt.data() + 28, pkt.size() - 28, pkt[16]);
  }

  bool sendEncryptedIke(uint32_t mid,
                        const std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& inner) {
    std::vector<uint8_t> plain;
    for (size_t i = 0; i < inner.size(); ++i) {
      uint8_t nextPt = (i + 1 < inner.size()) ? inner[i + 1].first : static_cast<uint8_t>(PT_NONE);
      const auto& b = inner[i].second;
      plain.push_back(nextPt);
      plain.push_back(0);
      appendBe16(plain, static_cast<uint16_t>(4U + b.size()));
      plain.insert(plain.end(), b.begin(), b.end());
    }
    size_t padLen = (16U - ((plain.size() + 1U) % 16U)) % 16U;
    for (size_t i = 0; i < padLen; ++i) plain.push_back(0);
    plain.push_back(static_cast<uint8_t>(padLen));

    uint8_t iv[16];
    RAND_bytes(iv, 16);
    std::vector<uint8_t> ct;
    if (!aesCbcEncrypt(skEi_.data(), skEi_.size(), iv, plain.data(), plain.size(), ct)) {
      return false;
    }
    size_t icvLen = useSha256Ike_ ? 16 : 12;
    uint8_t firstInner = inner.empty() ? static_cast<uint8_t>(PT_NONE) : inner[0].first;
    std::vector<uint8_t> skBody(iv, iv + 16);
    skBody.insert(skBody.end(), ct.begin(), ct.end());
    skBody.resize(skBody.size() + icvLen, 0);

    std::vector<uint8_t> pkt = buildIkePacket(spiI_, spiR_, 35 /* IKE_AUTH */, 0x08, mid,
                                              {{PT_SK, std::move(skBody)}});
    /* Fix SK header next-payload to firstInner before computing ICV */
    pkt[28] = firstInner;
    const EVP_MD* imd = useSha256Ike_ ? EVP_sha256() : EVP_sha1();
    auto mac = hmacCalc(imd, skAi_.data(), skAi_.size(), pkt.data(), pkt.size() - icvLen);
    std::memcpy(pkt.data() + pkt.size() - icvLen, mac.data(), icvLen);

    if (nattEncap_) {
      std::vector<uint8_t> wrapped{0, 0, 0, 0};
      wrapped.insert(wrapped.end(), pkt.begin(), pkt.end());
      return ::send(udpFd, wrapped.data(), wrapped.size(), 0) == static_cast<ssize_t>(wrapped.size());
    }
    return ::send(udpFd, pkt.data(), pkt.size(), 0) == static_cast<ssize_t>(pkt.size());
  }

  bool recvEncryptedIke(std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& out, int timeoutMs) {
    std::vector<uint8_t> pkt;
    if (!recvUdp(pkt, timeoutMs)) return false;
    if (pkt.size() >= 32 && getBe32(pkt.data()) == 0) {
      pkt.erase(pkt.begin(), pkt.begin() + 4);
    }
    size_t icvLen = useSha256Ike_ ? 16 : 12;
    if (pkt.size() < 28 + 4 + 16 + 16 + icvLen || pkt[16] != PT_SK) {
      return false;
    }
    const EVP_MD* imd = useSha256Ike_ ? EVP_sha256() : EVP_sha1();
    auto mac = hmacCalc(imd, skAr_.data(), skAr_.size(), pkt.data(), pkt.size() - icvLen);
    if (mac.size() < icvLen ||
        std::memcmp(mac.data(), pkt.data() + pkt.size() - icvLen, icvLen) != 0) {
      return false;
    }
    uint8_t firstInner = pkt[28];
    std::vector<uint8_t> pt;
    if (!aesCbcDecrypt(skEr_.data(), skEr_.size(), pkt.data() + 32,
                       pkt.data() + 48, pkt.size() - 48 - icvLen, pt) || pt.empty()) {
      return false;
    }
    uint8_t padLen = pt.back();
    if (padLen + 1U > pt.size()) return false;
    out = parsePayloadChain(pt.data(), pt.size() - padLen - 1U, firstInner);
    return true;
  }

  bool processEapAkaChallenge(const std::vector<uint8_t>& eapIn, uint8_t ident, uint8_t eapType,
                              const std::string& identity, SimAkaClient& aka,
                              std::vector<uint8_t>& eapOut, std::vector<uint8_t>& outMsk) {
    std::vector<uint8_t> randV, autnV, macIn, kdfInput;
    uint16_t kdfVal = 0;
    size_t macOffset = 0;

    size_t pos = 8;
    while (pos + 2 <= eapIn.size()) {
      uint8_t at = eapIn[pos];
      size_t alen = static_cast<size_t>(eapIn[pos + 1]) * 4U;
      if (alen < 4 || pos + alen > eapIn.size()) break;
      if (at == 1 /* AT_RAND */ && alen >= 20) {
        randV.assign(eapIn.begin() + static_cast<long>(pos + 4),
                     eapIn.begin() + static_cast<long>(pos + 20));
      } else if (at == 2 /* AT_AUTN */ && alen >= 20) {
        autnV.assign(eapIn.begin() + static_cast<long>(pos + 4),
                     eapIn.begin() + static_cast<long>(pos + 20));
      } else if (at == 11 /* AT_MAC */ && alen >= 20) {
        macOffset = pos + 4;
        macIn.assign(eapIn.begin() + static_cast<long>(macOffset),
                     eapIn.begin() + static_cast<long>(macOffset + 16));
      } else if (at == 23 /* AT_KDF_INPUT */ && alen >= 4) {
        uint16_t sl = getBe16(eapIn.data() + pos + 2);
        if (4U + sl <= alen) {
          kdfInput.assign(eapIn.begin() + static_cast<long>(pos + 4),
                          eapIn.begin() + static_cast<long>(pos + 4 + sl));
        }
      } else if (at == 24 /* AT_KDF */ && alen >= 4) {
        kdfVal = getBe16(eapIn.data() + pos + 2);
      }
      pos += alen;
    }
    (void)kdfVal;

    if (randV.size() != 16 || autnV.size() != 16) {
      lastError = "EAP-AKA challenge missing RAND/AUTN";
      return false;
    }

    AkaResult ares = aka.authenticate(randV.data(), autnV.data());
    if (!ares.ok) {
      lastError = ares.error.empty() ? "SIM AKA failed" : ares.error;
      return false;
    }

    if (ares.syncFailure) {
      /* EAP-Response / Synchronization-Failure (subtype=4, AT_AUTS=4) */
      eapOut = {2, ident, 0, 0, eapType, 4, 0, 0};
      eapOut.push_back(4); /* AT_AUTS */
      eapOut.push_back(4); /* 16 bytes = 4*4 */
      eapOut.insert(eapOut.end(), ares.auts.begin(), ares.auts.begin() + 14);
      putBe16(eapOut, 2, static_cast<uint16_t>(eapOut.size()));
      return true;
    }

    std::vector<uint8_t> kAut, msk;
    if (eapType == 50 /* EAP-AKA' RFC 5448 */) {
      std::vector<uint8_t> cki = ares.ck;
      cki.insert(cki.end(), ares.ik.begin(), ares.ik.end());
      std::vector<uint8_t> s0{'E','A','P','-','A','K','A','\''};
      if (!kdfInput.empty()) {
        s0.push_back(static_cast<uint8_t>((kdfInput.size() >> 8) & 0xFFU));
        s0.push_back(static_cast<uint8_t>(kdfInput.size() & 0xFFU));
        s0.insert(s0.end(), kdfInput.begin(), kdfInput.end());
      } else {
        std::string wl = "WLAN";
        s0.push_back(0); s0.push_back(4);
        s0.insert(s0.end(), wl.begin(), wl.end());
      }
      auto ckikPrime = eapAkaPrimePrf(cki, s0, 32);
      std::vector<uint8_t> ikckPrime(ckikPrime.begin() + 16, ckikPrime.end());
      ikckPrime.insert(ikckPrime.end(), ckikPrime.begin(), ckikPrime.begin() + 16);
      std::vector<uint8_t> seed{'E','A','P','-','A','K','A','\''};
      seed.insert(seed.end(), identity.begin(), identity.end());
      auto mkOut = eapAkaPrimePrf(ikckPrime, seed, 208); /* K_encr(16)+K_aut(32)+K_re(32)+MSK(64)+EMSK(64) */
      kAut.assign(mkOut.begin() + 16, mkOut.begin() + 48);
      msk.assign(mkOut.begin() + 80, mkOut.begin() + 144);
    } else {
      /* EAP-AKA RFC 4187 */
      std::vector<uint8_t> mkIn(identity.begin(), identity.end());
      mkIn.insert(mkIn.end(), ares.ik.begin(), ares.ik.end());
      mkIn.insert(mkIn.end(), ares.ck.begin(), ares.ck.end());
      auto mk = digestSha1(mkIn.data(), mkIn.size());
      auto keys = eapAkaFipsPrf(mk.data(), 16 + 16 + 64 + 64);
      kAut.assign(keys.begin() + 16, keys.begin() + 32);
      msk.assign(keys.begin() + 32, keys.begin() + 96);
    }

    if (!macIn.empty() && macOffset + 16 <= eapIn.size()) {
      std::vector<uint8_t> zeroed = eapIn;
      std::memset(zeroed.data() + macOffset, 0, 16);
      auto expectedMac = hmacCalc(eapType == 50 ? EVP_sha256() : EVP_sha1(),
                                  kAut.data(), kAut.size(), zeroed.data(), zeroed.size());
      if (expectedMac.size() < 16 || std::memcmp(expectedMac.data(), macIn.data(), 16) != 0) {
        lastError = "EAP-AKA AT_MAC check failed";
        return false;
      }
    }

    outMsk = msk;

    /* Build EAP-Response / Challenge with AT_RES(3) and AT_MAC(11) */
    eapOut = {2, ident, 0, 0, eapType, 1, 0, 0};
    size_t resWords = (4U + ares.res.size() + 3U) / 4U;
    eapOut.push_back(3); /* AT_RES */
    eapOut.push_back(static_cast<uint8_t>(resWords));
    appendBe16(eapOut, static_cast<uint16_t>(ares.res.size() * 8U));
    eapOut.insert(eapOut.end(), ares.res.begin(), ares.res.end());
    while (eapOut.size() < 8U + resWords * 4U) eapOut.push_back(0);

    size_t outMacOff = eapOut.size() + 4U;
    eapOut.push_back(11); /* AT_MAC */
    eapOut.push_back(5);  /* 20 bytes */
    eapOut.resize(eapOut.size() + 18, 0);
    putBe16(eapOut, 2, static_cast<uint16_t>(eapOut.size()));

    auto outMac = hmacCalc(eapType == 50 ? EVP_sha256() : EVP_sha1(),
                           kAut.data(), kAut.size(), eapOut.data(), eapOut.size());
    std::memcpy(eapOut.data() + outMacOff, outMac.data(), 16);
    return true;
  }

  void parseCfgReply(const std::vector<uint8_t>& cp) {
    if (cp.size() < 4) return;
    size_t off = 4;
    while (off + 4 <= cp.size()) {
      uint16_t atype = getBe16(cp.data() + off) & 0x7FFFU;
      uint16_t alen = getBe16(cp.data() + off + 2);
      off += 4;
      if (off + alen > cp.size()) break;
      char buf[INET6_ADDRSTRLEN]{};
      if (atype == 1 && alen >= 4) {
        inet_ntop(AF_INET, cp.data() + off, buf, sizeof(buf));
        tunIp = buf;
      } else if (atype == 3 && alen >= 4) {
        inet_ntop(AF_INET, cp.data() + off, buf, sizeof(buf));
        dnsIp = buf;
      } else if (atype == 8 && alen >= 16) {
        struct in6_addr a6{};
        std::memcpy(a6.s6_addr, cp.data() + off, 16);
        inet_ntop(AF_INET6, &a6, buf, sizeof(buf));
        tunIp6 = buf;
      } else if (atype == 20 /* P_CSCF_IP4_ADDRESS */ && alen >= 4 && pcscfIp.empty()) {
        inet_ntop(AF_INET, cp.data() + off, buf, sizeof(buf));
        pcscfIp = buf;
      } else if (atype == 21 /* P_CSCF_IP6_ADDRESS */ && alen >= 16 && pcscfIp6.empty()) {
        struct in6_addr a6{};
        std::memcpy(a6.s6_addr, cp.data() + off, 16);
        inet_ntop(AF_INET6, &a6, buf, sizeof(buf));
        pcscfIp6 = buf;
      }
      off += alen;
    }
  }

  void parseChildSaReply(const std::vector<uint8_t>& sa) {
    if (sa.size() >= 12 && sa[6] == 4) {
      espSpiOut_ = getBe32(sa.data() + 8);
    }
  }

  std::vector<uint8_t> computeAuthPayload(const std::vector<uint8_t>& key,
                                          const std::vector<uint8_t>& ikeInitReq,
                                          const std::vector<uint8_t>& nr,
                                          const std::vector<uint8_t>& skPi,
                                          const std::vector<uint8_t>& idiBody) {
    const EVP_MD* prfMd = useSha256Ike_ ? EVP_sha256() : EVP_sha1();
    auto idMac = hmacCalc(prfMd, skPi.data(), skPi.size(), idiBody.data(), idiBody.size());
    std::vector<uint8_t> signedOctets = ikeInitReq;
    signedOctets.insert(signedOctets.end(), nr.begin(), nr.end());
    signedOctets.insert(signedOctets.end(), idMac.begin(), idMac.end());

    static const char kPad[] = "Key Pad for IKEv2";
    auto padKey = hmacCalc(prfMd, key.data(), key.size(),
                           reinterpret_cast<const uint8_t*>(kPad), sizeof(kPad) - 1);
    auto authTag = hmacCalc(prfMd, padKey.data(), padKey.size(),
                            signedOctets.data(), signedOctets.size());
    std::vector<uint8_t> auth{2 /* Shared Key MIC */, 0, 0, 0};
    auth.insert(auth.end(), authTag.begin(), authTag.end());
    return auth;
  }

  void sendIkeDelete() {
    std::vector<uint8_t> del{1 /* IKE */, 0, 0, 0};
    msgId_++;
    (void)sendEncryptedIke(msgId_, {{PT_D, std::move(del)}});
  }

  void openTunInterface() {
    const char* mockTunFdEnv = std::getenv("BANANARCHY_TUN_MOCK_FD");
    if (mockTunFdEnv && *mockTunFdEnv) {
      tunFd = std::atoi(mockTunFdEnv);
      tunMock_ = true;
      return;
    }
    if (std::getenv("BANANARCHY_VOWIFI_USERSPACE_TUN")) {
      return; /* Userspace IP/UDP demux only (rootless tests) */
    }
    int fd = ::open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    struct ifreq ifr{};
    ifr.ifr_flags = IFF_TUN | IFF_NO_PI;
    std::snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "tun_ims");
    if (::ioctl(fd, TUNSETIFF, &ifr) != 0) {
      ::close(fd);
      return;
    }
    tunFd = fd;
    /* Configure assigned IPv4/IPv6 and policy routing table 205 non-fatally. */
    char cmd[512];
    std::string targetPcscf = !pcscfIp.empty() ? pcscfIp : pcscfIp6;
    // The assigned addresses come from the network. Never interpolate
    // unvalidated strings into shell commands.
    struct in_addr addr4{};
    struct in6_addr addr6{};
    if (!tunIp.empty() && inet_pton(AF_INET, tunIp.c_str(), &addr4) == 1 &&
        (pcscfIp.empty() || inet_pton(AF_INET, pcscfIp.c_str(), &addr4) == 1) &&
        (targetPcscf.empty() || inet_pton(AF_INET, targetPcscf.c_str(), &addr4) == 1 ||
         inet_pton(AF_INET6, targetPcscf.c_str(), &addr6) == 1)) {
      std::snprintf(cmd, sizeof(cmd),
                    "ip link set dev tun_ims up mtu 1380 >/dev/null 2>&1; "
                    "ip addr replace %s/32 dev tun_ims >/dev/null 2>&1; "
                    "ip route replace default dev tun_ims table 205 >/dev/null 2>&1; "
                    "ip rule del to %s/32 table 205 >/dev/null 2>&1 || true; "
                    "ip rule add from %s/32 table 205 pref 205 >/dev/null 2>&1 || true; "
                    "[ -n '%s' ] && ip rule add to %s table 205 pref 204 >/dev/null 2>&1 || true",
                    tunIp.c_str(), targetPcscf.c_str(), tunIp.c_str(),
                    pcscfIp.c_str(), pcscfIp.c_str());
      if (std::system(cmd) != 0) {
        std::fprintf(stderr, "VoWiFi: IPv4 TUN routing setup failed\n");
      }
    }
    if (!tunIp6.empty() && inet_pton(AF_INET6, tunIp6.c_str(), &addr6) == 1) {
      std::snprintf(cmd, sizeof(cmd),
                    "ip link set dev tun_ims up mtu 1380 >/dev/null 2>&1; "
                    "ip -6 addr replace %s/64 dev tun_ims >/dev/null 2>&1; "
                    "ip -6 route replace default dev tun_ims table 205 >/dev/null 2>&1; "
                    "ip -6 rule add from %s/128 table 205 pref 205 >/dev/null 2>&1 || true",
                    tunIp6.c_str(), tunIp6.c_str());
      if (std::system(cmd) != 0) {
        std::fprintf(stderr, "VoWiFi: IPv6 TUN routing setup failed\n");
      }
    }
  }
};

}  // namespace ba_vowifi

#endif /* BANANARCHY_VOWIFI_IKEV2_H */
