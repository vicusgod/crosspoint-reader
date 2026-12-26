#pragma once

#include <cstddef>
#include <cstdint>

namespace SamTts {

// Synthesizes short English text 100% offline using s-macke/SAM (pure C formant
// synth) and resamples 22050 Hz u8 -> 16000 Hz mono 16-bit signed PCM WAV
// matching metalio_eink4's I2S/BT audio clock.
// Returns true on success and writes total WAV byte length to wavLenOut.
bool synthesizeToWav16k(const char* text, uint8_t* wavOut, size_t wavCap, size_t& wavLenOut);

// Same as above, writing directly to a file path on disk/SD (e.g. for
// AudioManager download/play-from-SD flow).
bool synthesizeToWavFile16k(const char* text, const char* filePath, size_t& wavLenOut);

}  // namespace SamTts
