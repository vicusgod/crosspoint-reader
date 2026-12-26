#include "SamTts.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

extern "C" {
int debug = 0;
#include "reciter.h"
#include "sam.h"
}

namespace SamTts {

namespace {

constexpr uint32_t kSamRate = 22050;
constexpr uint32_t kOutRate = 16000;
constexpr size_t kWavHeaderBytes = 44;

void writeLe16(uint8_t* p, const uint16_t v) {
  p[0] = static_cast<uint8_t>(v & 0xFFu);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void writeLe32(uint8_t* p, const uint32_t v) {
  p[0] = static_cast<uint8_t>(v & 0xFFu);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
  p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
  p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void writeWavHeader(uint8_t* hdr, const uint32_t dataBytes) {
  std::memcpy(hdr, "RIFF", 4);
  writeLe32(hdr + 4, 36u + dataBytes);
  std::memcpy(hdr + 8, "WAVEfmt ", 8);
  writeLe32(hdr + 16, 16u);            // PCM chunk size
  writeLe16(hdr + 20, 1u);             // PCM format
  writeLe16(hdr + 22, 1u);             // mono
  writeLe32(hdr + 24, kOutRate);       // 16 kHz
  writeLe32(hdr + 28, kOutRate * 2u);  // byte rate
  writeLe16(hdr + 32, 2u);             // block align
  writeLe16(hdr + 34, 16u);            // bits per sample
  std::memcpy(hdr + 36, "data", 4);
  writeLe32(hdr + 40, dataBytes);
}

bool prepareInput(const char* text, unsigned char* inputBuf, const size_t cap) {
  if (!text || text[0] == '\0' || cap < 4) return false;
  size_t out = 0;
  for (size_t i = 0; text[i] != '\0' && out + 3 < cap; ++i) {
    const unsigned char ch = static_cast<unsigned char>(text[i]);
    if (ch >= 32 && ch < 127) {
      inputBuf[out++] = static_cast<unsigned char>(std::toupper(ch));
    } else if (ch == '\n' || ch == '\r' || ch == '\t') {
      inputBuf[out++] = ' ';
    }
  }
  if (out == 0) return false;
  inputBuf[out] = 0;
  return true;
}

}  // namespace

bool synthesizeToWav16k(const char* text, uint8_t* wavOut, const size_t wavCap, size_t& wavLenOut) {
  wavLenOut = 0;
  if (!wavOut || wavCap <= kWavHeaderBytes + 2) return false;

  unsigned char input[256] = {};
  if (!prepareInput(text, input, sizeof(input))) return false;

  std::strncat(reinterpret_cast<char*>(input), "[", sizeof(input) - std::strlen(reinterpret_cast<char*>(input)) - 1);
  if (!TextToPhonemes(input)) return false;

  SetSpeed(72);
  SetPitch(64);
  SetMouth(128);
  SetThroat(128);
  SetInput(reinterpret_cast<char*>(input));
  if (!SAMMain()) {
    FreeBuffer();
    return false;
  }

  const uint8_t* src = reinterpret_cast<const uint8_t*>(GetBuffer());
  const int rawLen = GetBufferLength() / 50;
  if (!src || rawLen <= 1) {
    FreeBuffer();
    return false;
  }

  const size_t maxSamples = (wavCap - kWavHeaderBytes) / 2u;
  const size_t targetSamples = std::min(maxSamples, (static_cast<size_t>(rawLen) * kOutRate) / kSamRate);
  if (targetSamples == 0) {
    FreeBuffer();
    return false;
  }

  uint8_t* dst = wavOut + kWavHeaderBytes;
  for (size_t i = 0; i < targetSamples; ++i) {
    // Fixed-point linear interpolation: 22050 Hz u8 -> 16000 Hz s16
    const uint64_t posQ16 = (static_cast<uint64_t>(i) * kSamRate << 16) / kOutRate;
    const size_t idx = static_cast<size_t>(posQ16 >> 16);
    const uint32_t frac = static_cast<uint32_t>(posQ16 & 0xFFFFu);
    const int s0 = static_cast<int>(src[idx]) - 128;
    const int s1 = (idx + 1 < static_cast<size_t>(rawLen)) ? (static_cast<int>(src[idx + 1]) - 128) : s0;
    const int interp = s0 + (((s1 - s0) * static_cast<int>(frac)) >> 16);
    const int16_t pcm16 = static_cast<int16_t>(std::clamp(interp * 192, -32767, 32767));
    writeLe16(dst + i * 2u, static_cast<uint16_t>(pcm16));
  }

  FreeBuffer();

  const uint32_t dataBytes = static_cast<uint32_t>(targetSamples * 2u);
  writeWavHeader(wavOut, dataBytes);
  wavLenOut = kWavHeaderBytes + dataBytes;
  return true;
}

bool synthesizeToWavFile16k(const char* text, const char* filePath, size_t& wavLenOut) {
  wavLenOut = 0;
  if (!filePath || filePath[0] == '\0') return false;
  constexpr size_t kMaxWavBytes = 44 + 16000u * 10u * 2u;  // up to 10s @ 16 kHz mono s16
  uint8_t* wav = new (std::nothrow) uint8_t[kMaxWavBytes];
  if (!wav) return false;
  const bool ok = synthesizeToWav16k(text, wav, kMaxWavBytes, wavLenOut);
  if (ok) {
    FILE* f = std::fopen(filePath, "wb");
    if (!f) {
      delete[] wav;
      wavLenOut = 0;
      return false;
    }
    const size_t written = std::fwrite(wav, 1, wavLenOut, f);
    std::fclose(f);
    delete[] wav;
    return written == wavLenOut;
  }
  delete[] wav;
  return false;
}

}  // namespace SamTts
