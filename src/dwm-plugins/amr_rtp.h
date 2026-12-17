#ifndef BANANARCHY_AMR_RTP_H
#define BANANARCHY_AMR_RTP_H

/* Runtime dlopen AMR-NB / AMR-WB codec bridge + RFC 4867 octet-aligned and
 * bandwidth-efficient RTP payload packer/unpacker for VoWiFi, VoLTE, and xsip. */

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <vector>

namespace ba_amr {

/* Core speech bit counts per FT (modes 0..15). -1 = invalid/reserved, 0 = NO_DATA. */
inline int amrNbSpeechBits(uint8_t ft) {
  static constexpr int kBits[16] = {
    95, 103, 118, 134, 148, 159, 204, 244, 39, -1, -1, -1, -1, -1, -1, 0
  };
  return (ft < 16) ? kBits[ft] : -1;
}

inline int amrWbSpeechBits(uint8_t ft) {
  static constexpr int kBits[16] = {
    132, 177, 253, 285, 317, 365, 397, 461, 477, 40, -1, -1, -1, -1, 0, 0
  };
  return (ft < 16) ? kBits[ft] : -1;
}

inline int amrSpeechBits(bool wideband, uint8_t ft) {
  return wideband ? amrWbSpeechBits(ft) : amrNbSpeechBits(ft);
}

struct BitWriter {
  std::vector<uint8_t> bytes;
  int bitPos = 0;

  void writeBit(uint8_t b) {
    if ((bitPos & 7) == 0) {
      bytes.push_back(0);
    }
    if (b & 1U) {
      bytes[bitPos >> 3] |= static_cast<uint8_t>(0x80U >> (bitPos & 7));
    }
    bitPos++;
  }

  void writeBits(uint32_t v, int count) {
    for (int i = count - 1; i >= 0; --i) {
      writeBit(static_cast<uint8_t>((v >> i) & 1U));
    }
  }

  void writeBytesMsbBits(const uint8_t* src, int numBits) {
    for (int i = 0; i < numBits; ++i) {
      uint8_t bit = (src[i >> 3] >> (7 - (i & 7))) & 1U;
      writeBit(bit);
    }
  }

  void alignByte() {
    while ((bitPos & 7) != 0) {
      writeBit(0);
    }
  }
};

struct BitReader {
  const uint8_t* data = nullptr;
  int totalBits = 0;
  int bitPos = 0;

  bool hasBits(int count) const { return (bitPos + count) <= totalBits; }

  uint32_t readBits(int count) {
    uint32_t v = 0;
    for (int i = 0; i < count; ++i) {
      v <<= 1;
      if (bitPos < totalBits) {
        uint8_t b = (data[bitPos >> 3] >> (7 - (bitPos & 7))) & 1U;
        v |= b;
      }
      bitPos++;
    }
    return v;
  }

  void readToBytesMsb(int numBits, std::vector<uint8_t>& dst, size_t dstOffset) {
    int nbytes = (numBits + 7) / 8;
    if (dst.size() < dstOffset + static_cast<size_t>(nbytes)) {
      dst.resize(dstOffset + static_cast<size_t>(nbytes), 0);
    }
    for (int i = 0; i < numBits; ++i) {
      uint8_t bit = static_cast<uint8_t>(readBits(1));
      if (bit) {
        dst[dstOffset + static_cast<size_t>(i >> 3)] |=
            static_cast<uint8_t>(0x80U >> (i & 7));
      }
    }
  }
};

/* Pack single IF1 encoded frame (byte0=[P FT Q P], followed by speech bytes) into RFC 4867. */
inline std::vector<uint8_t> packRfc4867(bool wideband, bool octetAligned, uint8_t cmr,
                                        const uint8_t* if1, size_t if1Len) {
  std::vector<uint8_t> out;
  if (!if1 || if1Len < 1) {
    return out;
  }
  uint8_t ft = static_cast<uint8_t>((if1[0] >> 3) & 0x0FU);
  uint8_t q = static_cast<uint8_t>((if1[0] >> 2) & 0x01U);
  int bits = amrSpeechBits(wideband, ft);
  if (bits < 0) {
    return out;
  }
  size_t needSpeechBytes = static_cast<size_t>((bits + 7) / 8);
  if (if1Len < 1U + needSpeechBytes) {
    return out;
  }

  if (octetAligned) {
    out.reserve(2U + needSpeechBytes);
    out.push_back(static_cast<uint8_t>((cmr & 0x0FU) << 4));
    out.push_back(static_cast<uint8_t>(((ft & 0x0FU) << 3) | ((q & 0x01U) << 2)));
    for (size_t i = 0; i < needSpeechBytes; ++i) {
      out.push_back(if1[1U + i]);
    }
    if (bits > 0 && (bits & 7) != 0) {
      uint8_t mask = static_cast<uint8_t>(0xFFU << (8 - (bits & 7)));
      out.back() &= mask;
    }
    return out;
  }

  BitWriter bw;
  bw.writeBits(cmr & 0x0FU, 4);
  bw.writeBit(0); /* F = 0 (last frame) */
  bw.writeBits(ft & 0x0FU, 4);
  bw.writeBit(q & 0x01U);
  if (bits > 0) {
    bw.writeBytesMsbBits(if1 + 1, bits);
  }
  return bw.bytes;
}

/* Unpack RFC 4867 RTP payload into IF1 frame(s) ready for opencore decoder. */
inline std::vector<std::vector<uint8_t>> unpackRfc4867(bool wideband, bool octetAligned,
                                                       const uint8_t* pkt, size_t pktLen,
                                                       uint8_t* outCmr = nullptr) {
  std::vector<std::vector<uint8_t>> frames;
  if (!pkt || pktLen < 2) {
    return frames;
  }

  struct TocEntry {
    uint8_t f;
    uint8_t ft;
    uint8_t q;
  };
  std::vector<TocEntry> tocs;

  if (octetAligned) {
    if (outCmr) {
      *outCmr = static_cast<uint8_t>((pkt[0] >> 4) & 0x0FU);
    }
    size_t pos = 1;
    while (pos < pktLen) {
      uint8_t b = pkt[pos++];
      TocEntry e{};
      e.f = static_cast<uint8_t>((b >> 7) & 0x01U);
      e.ft = static_cast<uint8_t>((b >> 3) & 0x0FU);
      e.q = static_cast<uint8_t>((b >> 2) & 0x01U);
      tocs.push_back(e);
      if (e.f == 0 || tocs.size() >= 16) {
        break;
      }
    }
    for (const auto& e : tocs) {
      int bits = amrSpeechBits(wideband, e.ft);
      if (bits < 0) {
        break;
      }
      size_t nbytes = static_cast<size_t>((bits + 7) / 8);
      if (pos + nbytes > pktLen) {
        break;
      }
      std::vector<uint8_t> if1(1U + nbytes, 0);
      if1[0] = static_cast<uint8_t>(((e.ft & 0x0FU) << 3) | ((e.q & 0x01U) << 2));
      if (nbytes > 0) {
        std::memcpy(if1.data() + 1, pkt + pos, nbytes);
        pos += nbytes;
      }
      frames.push_back(std::move(if1));
    }
    return frames;
  }

  /* Bandwidth-efficient mode */
  BitReader br;
  br.data = pkt;
  br.totalBits = static_cast<int>(pktLen) * 8;
  uint32_t cmr = br.readBits(4);
  if (outCmr) {
    *outCmr = static_cast<uint8_t>(cmr & 0x0FU);
  }
  while (br.hasBits(6)) {
    TocEntry e{};
    e.f = static_cast<uint8_t>(br.readBits(1));
    e.ft = static_cast<uint8_t>(br.readBits(4));
    e.q = static_cast<uint8_t>(br.readBits(1));
    tocs.push_back(e);
    if (e.f == 0 || tocs.size() >= 16) {
      break;
    }
  }
  for (const auto& e : tocs) {
    int bits = amrSpeechBits(wideband, e.ft);
    if (bits < 0 || !br.hasBits(bits)) {
      break;
    }
    size_t nbytes = static_cast<size_t>((bits + 7) / 8);
    std::vector<uint8_t> if1(1U + nbytes, 0);
    if1[0] = static_cast<uint8_t>(((e.ft & 0x0FU) << 3) | ((e.q & 0x01U) << 2));
    if (bits > 0) {
      br.readToBytesMsb(bits, if1, 1);
    }
    frames.push_back(std::move(if1));
  }
  return frames;
}

class AmrLibraryLoader {
public:
  using FnNbEncInit = void* (*)(int);
  using FnNbEncExit = void (*)(void*);
  using FnNbEncEncode = int (*)(void*, int, const short*, unsigned char*, int);

  using FnNbDecInit = void* (*)();
  using FnNbDecExit = void (*)(void*);
  using FnNbDecDecode = void (*)(void*, const unsigned char*, short*, int);

  using FnWbDecInit = void* (*)();
  using FnWbDecExit = void (*)(void*);
  using FnWbDecDecode = void (*)(void*, const unsigned char*, short*, int);

  using FnWbEncInit = void* (*)();
  using FnWbEncExit = void (*)(void*);
  using FnWbEncEncode = int (*)(void*, int, const short*, unsigned char*, int);

  FnNbEncInit nbEncInit = nullptr;
  FnNbEncExit nbEncExit = nullptr;
  FnNbEncEncode nbEncEncode = nullptr;

  FnNbDecInit nbDecInit = nullptr;
  FnNbDecExit nbDecExit = nullptr;
  FnNbDecDecode nbDecDecode = nullptr;

  FnWbDecInit wbDecInit = nullptr;
  FnWbDecExit wbDecExit = nullptr;
  FnWbDecDecode wbDecDecode = nullptr;

  FnWbEncInit wbEncInit = nullptr;
  FnWbEncExit wbEncExit = nullptr;
  FnWbEncEncode wbEncEncode = nullptr;

  static AmrLibraryLoader& instance() {
    static AmrLibraryLoader inst;
    return inst;
  }

  bool hasNbEnc() const { return nbEncInit && nbEncExit && nbEncEncode; }
  bool hasNbDec() const { return nbDecInit && nbDecExit && nbDecDecode; }
  bool hasWbDec() const { return wbDecInit && wbDecExit && wbDecDecode; }
  bool hasWbEnc() const { return wbEncInit && wbEncExit && wbEncEncode; }

private:
  void* hNb_ = nullptr;
  void* hWbDec_ = nullptr;
  void* hWbEnc_ = nullptr;

  template <typename Fn>
  static Fn loadSym(void* h, const char* name) {
    return h ? reinterpret_cast<Fn>(dlsym(h, name)) : nullptr;
  }

  AmrLibraryLoader() {
    hNb_ = dlopen("libopencore-amrnb.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!hNb_) {
      hNb_ = dlopen("libopencore-amrnb.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (hNb_) {
      nbEncInit = loadSym<FnNbEncInit>(hNb_, "Encoder_Interface_init");
      nbEncExit = loadSym<FnNbEncExit>(hNb_, "Encoder_Interface_exit");
      nbEncEncode = loadSym<FnNbEncEncode>(hNb_, "Encoder_Interface_Encode");
      nbDecInit = loadSym<FnNbDecInit>(hNb_, "Decoder_Interface_init");
      nbDecExit = loadSym<FnNbDecExit>(hNb_, "Decoder_Interface_exit");
      nbDecDecode = loadSym<FnNbDecDecode>(hNb_, "Decoder_Interface_Decode");
    }

    hWbDec_ = dlopen("libopencore-amrwb.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!hWbDec_) {
      hWbDec_ = dlopen("libopencore-amrwb.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (hWbDec_) {
      wbDecInit = loadSym<FnWbDecInit>(hWbDec_, "D_IF_init");
      wbDecExit = loadSym<FnWbDecExit>(hWbDec_, "D_IF_exit");
      wbDecDecode = loadSym<FnWbDecDecode>(hWbDec_, "D_IF_decode");
    }

    hWbEnc_ = dlopen("libvo-amrwbenc.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!hWbEnc_) {
      hWbEnc_ = dlopen("libvo-amrwbenc.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (hWbEnc_) {
      wbEncInit = loadSym<FnWbEncInit>(hWbEnc_, "E_IF_init");
      wbEncExit = loadSym<FnWbEncExit>(hWbEnc_, "E_IF_exit");
      wbEncEncode = loadSym<FnWbEncEncode>(hWbEnc_, "E_IF_encode");
    }
  }

  ~AmrLibraryLoader() = default;
};

class AmrCodecSession {
public:
  AmrCodecSession() = default;
  ~AmrCodecSession() { close(); }

  AmrCodecSession(const AmrCodecSession&) = delete;
  AmrCodecSession& operator=(const AmrCodecSession&) = delete;

  bool init(bool wideband) {
    close();
    wideband_ = wideband;
    auto& ldr = AmrLibraryLoader::instance();
    if (wideband_) {
      if (ldr.hasWbEnc()) {
        enc_ = ldr.wbEncInit();
      }
      if (ldr.hasWbDec()) {
        dec_ = ldr.wbDecInit();
      }
      return (dec_ != nullptr || enc_ != nullptr);
    }
    if (ldr.hasNbEnc()) {
      enc_ = ldr.nbEncInit(0);
    }
    if (ldr.hasNbDec()) {
      dec_ = ldr.nbDecInit();
    }
    return (enc_ != nullptr && dec_ != nullptr);
  }

  void close() {
    auto& ldr = AmrLibraryLoader::instance();
    if (enc_) {
      if (wideband_ && ldr.wbEncExit) {
        ldr.wbEncExit(enc_);
      } else if (!wideband_ && ldr.nbEncExit) {
        ldr.nbEncExit(enc_);
      }
      enc_ = nullptr;
    }
    if (dec_) {
      if (wideband_ && ldr.wbDecExit) {
        ldr.wbDecExit(dec_);
      } else if (!wideband_ && ldr.nbDecExit) {
        ldr.nbDecExit(dec_);
      }
      dec_ = nullptr;
    }
  }

  bool canEncode() const { return enc_ != nullptr; }
  bool canDecode() const { return dec_ != nullptr; }
  bool isWideband() const { return wideband_; }

  /* Encode 320 samples (AMR-WB 16 kHz) or 160 samples (AMR-NB 8 kHz) into RFC 4867 RTP payload. */
  std::vector<uint8_t> encodeRtp(const int16_t* pcm, size_t samples,
                                 bool octetAligned, int mode = -1) {
    std::vector<uint8_t> empty;
    auto& ldr = AmrLibraryLoader::instance();
    if (!enc_ || !pcm) {
      return empty;
    }
    uint8_t if1[128];
    int n = 0;
    if (wideband_) {
      if (samples < 320 || !ldr.wbEncEncode) {
        return empty;
      }
      int m = (mode >= 0 && mode <= 8) ? mode : 8; /* 23.85 kbps default */
      n = ldr.wbEncEncode(enc_, m, pcm, if1, 0);
    } else {
      if (samples < 160 || !ldr.nbEncEncode) {
        return empty;
      }
      int m = (mode >= 0 && mode <= 7) ? mode : 7; /* 12.2 kbps MR122 default */
      n = ldr.nbEncEncode(enc_, m, pcm, if1, 0);
    }
    if (n <= 0) {
      return empty;
    }
    return packRfc4867(wideband_, octetAligned, 15, if1, static_cast<size_t>(n));
  }

  /* Decode RFC 4867 RTP payload into PCM samples (320/frame for WB, 160/frame for NB). */
  std::vector<int16_t> decodeRtp(const uint8_t* rtpPayload, size_t len, bool octetAligned) {
    std::vector<int16_t> pcm;
    auto& ldr = AmrLibraryLoader::instance();
    if (!dec_ || !rtpPayload || len < 2) {
      return pcm;
    }
    auto frames = unpackRfc4867(wideband_, octetAligned, rtpPayload, len);
    const size_t frameSamples = wideband_ ? 320U : 160U;
    for (const auto& f : frames) {
      if (f.empty()) {
        continue;
      }
      uint8_t ft = static_cast<uint8_t>((f[0] >> 3) & 0x0FU);
      if ((wideband_ && ft == 15) || (!wideband_ && ft == 15)) {
        pcm.resize(pcm.size() + frameSamples, 0);
        continue;
      }
      size_t cur = pcm.size();
      pcm.resize(cur + frameSamples, 0);
      if (wideband_ && ldr.wbDecDecode) {
        ldr.wbDecDecode(dec_, f.data(), pcm.data() + cur, 0);
      } else if (!wideband_ && ldr.nbDecDecode) {
        ldr.nbDecDecode(dec_, f.data(), pcm.data() + cur, 0);
      }
    }
    return pcm;
  }

private:
  bool wideband_ = false;
  void* enc_ = nullptr;
  void* dec_ = nullptr;
};

/* Linear 8k <-> 16k PCM helpers matching CallScreen/PulseAudio 16 kHz pipe. */
inline void resample8to16(const int16_t* in, size_t n8, std::vector<int16_t>& out) {
  out.resize(n8 * 2);
  for (size_t i = 0; i < n8; ++i) {
    int16_t s0 = in[i];
    int16_t s1 = (i + 1 < n8) ? in[i + 1] : s0;
    out[i * 2] = s0;
    out[i * 2 + 1] = static_cast<int16_t>((static_cast<int32_t>(s0) + s1) / 2);
  }
}

inline void resample16to8(const int16_t* in, size_t n16, std::vector<int16_t>& out) {
  size_t n8 = n16 / 2;
  out.resize(n8);
  for (size_t i = 0; i < n8; ++i) {
    int32_t sum = static_cast<int32_t>(in[i * 2]) + static_cast<int32_t>(in[i * 2 + 1]);
    out[i] = static_cast<int16_t>(sum / 2);
  }
}

}  // namespace ba_amr

#endif /* BANANARCHY_AMR_RTP_H */
