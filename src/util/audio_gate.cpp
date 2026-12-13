#include "util/audio_gate.h"

namespace audiogate {

Verdict decide(size_t pcm_bytes, size_t min_bytes, uint8_t peak_level)
{
    // Сначала длина: короткая запись — это ещё не вопрос про тишину, и
    // «в записи тихо» на 0,1 с звучало бы загадочно.
    if (pcm_bytes < min_bytes) return Verdict::TooShort;
    if (peak_level < kSilenceLevel) return Verdict::Silent;
    return Verdict::Ok;
}

}  // namespace audiogate
