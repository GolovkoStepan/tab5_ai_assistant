// Воспроизведение звука. Подробности — include/hw/audio_out.h.

#include "hw/audio_out.h"

#include "util/audio_level.h"

#include <M5Unified.h>
#include <esp_heap_caps.h>
#include <stdio.h>

namespace hw {

int16_t* AudioOut::buffer(size_t* capacity)
{
    if (_buf == nullptr) {
        _buf = static_cast<int16_t*>(heap_caps_malloc(kMaxBytes, MALLOC_CAP_SPIRAM));
        if (_buf == nullptr) return nullptr;
        _capacity = kMaxBytes;
    }
    if (capacity != nullptr) *capacity = _capacity;
    return _buf;
}

bool AudioOut::play(size_t bytes, uint32_t rate, uint8_t channels, char* err, size_t err_len)
{
    if (err != nullptr && err_len > 0) err[0] = '\0';
    if (_buf == nullptr || bytes < sizeof(int16_t)) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "нечего играть");
        return false;
    }
    if (bytes > _capacity) bytes = _capacity;
    if (rate == 0) rate = kDefaultRate;
    if (channels != 1 && channels != 2) channels = 1;

    // Порт I2S один на микрофон и динамик: если запись ещё не отпустила его,
    // динамик не поднимется. Микрофон останавливает сам экран, но страховка
    // здесь стоит дешевле, чем «нажал озвучить — тишина».
    M5.Speaker.stop();
    M5.Speaker.begin();
    // После begin() громкость — заводская; своя ставится здесь, иначе
    // настройка «тише» не пережила бы первую же озвучку.
    M5.Speaker.setVolume(_volume.load(std::memory_order_relaxed));

    _bytes = bytes;
    _rate = rate;
    _channels = channels;
    _started_ms = millis();

    // Пик сигнала: нужен и для журнала, и для выравнивания. «Тихая озвучка»
    // может быть по двум причинам, и лечатся они по-разному: сервер прислал
    // тихий звук (пик много ниже шкалы — помогает усиление) или звук полной
    // амплитуды (громче делает только железо). Без числа это гадание.
    const size_t samples_total = bytes / sizeof(int16_t);
    int32_t peak = 0;
    for (size_t i = 0; i < samples_total; ++i) {
        const int32_t s = _buf[i] < 0 ? -static_cast<int32_t>(_buf[i]) : _buf[i];
        if (s > peak) peak = s;
    }

    // Выравнивание громкости фраз: синтез отдаёт «да» и длинный ответ на разном
    // уровне. Правило и его границы (только вверх, потолок ×4, запас 5 % под
    // интерполяцию) — util/audio_level, 9 тестов.
    const int gain = audiolevel::gain_for(peak);
    audiolevel::apply(_buf, samples_total, gain);
    const int peak_percent = static_cast<int>(peak * 100 / 32767);

    // `stop_current_sound = true`: новый ответ заменяет предыдущий, а не встаёт
    // за ним в очередь. Иначе два быстрых «озвучить» подряд сложились бы в
    // очередь на минуту.
    //
    // Второй аргумент `playRaw` — число элементов, а не байт: у int16_t это
    // вдвое меньше.
    const size_t samples = bytes / sizeof(int16_t);
    if (!M5.Speaker.playRaw(_buf, samples, rate, channels == 2, /*repeat=*/1, /*channel=*/-1,
            /*stop_current_sound=*/true)) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "динамик не принял звук");
        return false;
    }
    _playing.store(true, std::memory_order_release);
    // В журнал — потому что «звука нет» иначе не отличить от «сервер молчит».
    Serial.printf("Голос: играю %u байт, %lu Гц, %s, пик %d %%, усиление %d/256, громкость %u/255\n",
        static_cast<unsigned>(bytes), static_cast<unsigned long>(rate), channels == 2 ? "стерео" : "моно", peak_percent,
        gain, static_cast<unsigned>(_volume.load(std::memory_order_relaxed)));
    return true;
}

void AudioOut::tick()
{
    if (!_playing.load(std::memory_order_acquire)) return;
    if (M5.Speaker.isPlaying()) return;

    // Звук кончился. Порт отпускаем: следующий, кто попросит I2S (микрофон),
    // должен получить его чистым. Без этого `Mic.record()` после озвучки
    // возвращал бы false.
    _playing.store(false, std::memory_order_release);
    M5.Speaker.end();
    Serial.println("Голос: воспроизведение закончено");
}

void AudioOut::stop()
{
    if (!_playing.exchange(false)) return;
    M5.Speaker.stop();
    M5.Speaker.end();
}

void AudioOut::set_volume(uint8_t v)
{
    _volume.store(v, std::memory_order_relaxed);
    if (_playing.load(std::memory_order_acquire)) M5.Speaker.setVolume(v);
}

float AudioOut::progress() const
{
    if (!_playing.load(std::memory_order_acquire) || _rate == 0) return 0.0f;
    const size_t bytes_per_s = static_cast<size_t>(_rate) * _channels * sizeof(int16_t);
    const float total_s = static_cast<float>(_bytes) / static_cast<float>(bytes_per_s);
    if (total_s <= 0.0f) return 1.0f;
    const float elapsed_s = static_cast<float>(millis() - _started_ms) / 1000.0f;
    float p = elapsed_s / total_s;
    if (p > 1.0f) p = 1.0f;
    return p;
}

void AudioOut::release()
{
    stop();
    if (_buf != nullptr) {
        heap_caps_free(_buf);
        _buf = nullptr;
    }
    _capacity = 0;
    _bytes = 0;
}

}  // namespace hw
