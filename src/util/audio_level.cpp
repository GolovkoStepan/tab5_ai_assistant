#include "util/audio_level.h"

namespace audiolevel {
namespace {

constexpr int32_t kFullScale = 32767;

}  // namespace

int gain_for(int32_t peak)
{
    // Пик за пределами шкалы — данные битые; не трогаем, а не «усиливаем»
    // мусор. Отрицательный пик — тоже (вызывающий должен дать модуль).
    if (peak <= 0 || peak > kFullScale) return kGainOne;

    const int32_t target = kFullScale * kTargetPercent / 100;
    if (peak >= target) return kGainOne;

    // Целевой коэффициент в 1/256: target/peak, переведённое в целое.
    // 64-битное умножение до деления — иначе 32767*256 не влезет в int32.
    int32_t gain = static_cast<int32_t>((static_cast<int64_t>(target) * kGainOne) / peak);
    if (gain < kGainOne) gain = kGainOne;
    if (gain > kMaxBoost * kGainOne) gain = kMaxBoost * kGainOne;
    return gain;
}

void apply(int16_t* samples, size_t count, int gain)
{
    if (samples == nullptr || gain <= kGainOne) return;
    for (size_t i = 0; i < count; ++i) {
        int32_t s = static_cast<int32_t>(samples[i]) * gain / kGainOne;
        if (s > kFullScale) s = kFullScale;
        if (s < -32768) s = -32768;
        samples[i] = static_cast<int16_t>(s);
    }
}

}  // namespace audiolevel
