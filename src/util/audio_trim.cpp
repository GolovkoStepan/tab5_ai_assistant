// Обрезка тишины по краям записи. Подробности — include/util/audio_trim.h.

#include "util/audio_trim.h"

namespace audiotrim {
namespace {

/// Порог речи для конкретной записи: доля её пика между полом и потолком.
int threshold_for(int32_t peak)
{
    int t = peak / kSpeechDivisor;
    if (t < kFloorThreshold) t = kFloorThreshold;
    if (t > kCeilThreshold) t = kCeilThreshold;
    return t;
}

}  // namespace

Range find_speech(const int16_t* pcm, size_t count)
{
    Range r;
    r.begin = 0;
    r.end = count;
    if (pcm == nullptr || count == 0) return r;

    // Пик записи — по нему и порог. Считать его отдельным проходом, а не
    // «на глаз»: абсолютный порог на тихой фразе срезал её начало (живой
    // прогон 13.12.2026, см. kSpeechDivisor).
    int32_t peak = 0;
    for (size_t i = 0; i < count; ++i) {
        int32_t v = pcm[i];
        if (v < 0) v = -v;
        if (v > peak) peak = v;
    }
    const int32_t threshold = threshold_for(peak);

    size_t first = count;
    size_t last = 0;
    for (size_t i = 0; i < count; ++i) {
        int32_t v = pcm[i];
        if (v < 0) v = -v;
        if (v >= threshold) {
            if (first == count) first = i;
            last = i;
        }
    }

    // Речи не нашли — оставляем запись целиком: пусть решает audio_gate.
    if (first == count) return r;

    r.begin = first > kPadSamples ? first - kPadSamples : 0;
    r.end = last + 1 + kPadSamples;
    if (r.end > count) r.end = count;
    return r;
}

}  // namespace audiotrim
