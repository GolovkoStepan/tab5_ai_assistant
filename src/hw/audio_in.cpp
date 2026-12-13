// Запись с микрофона. Подробности — include/hw/audio_in.h.

#include "hw/audio_in.h"

#include <M5Unified.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>

#include "util/audio_level.h"
#include "util/audio_trim.h"
#include "util/wav.h"

namespace hw {
namespace {

/// Уровень сигнала по пику куска.
///
/// Порог подобран по живой записи: ES7210 с усилением платы даёт на обычной
/// речи пики 2000..8000, а шум комнаты — до 300. 8000 за 100 % означает
/// «говорите громко и близко», и индикатор не упирается в потолок от первого
/// же слова.
uint8_t level_from_peak(int peak)
{
    if (peak <= 0) return 0;
    int level = peak / 80;
    if (level > 100) level = 100;
    return static_cast<uint8_t>(level);
}

}  // namespace

bool AudioIn::begin(char* err, size_t err_len)
{
    if (err != nullptr && err_len > 0) err[0] = '\0';
    if (_buf != nullptr) return true;

    // Только PSRAM: 640 КБ внутренней RAM на плате нет, а рядом живут TLS и
    // история чата. Отказ здесь — честная ошибка, а не «попробуем в куче»:
    // без PSRAM голос всё равно не поедет.
    _buf = static_cast<uint8_t*>(heap_caps_malloc(kMaxBytes, MALLOC_CAP_SPIRAM));
    if (_buf == nullptr) {
        if (err != nullptr && err_len > 0)
            snprintf(err, err_len, "не хватило PSRAM под запись (%u КБ)", static_cast<unsigned>(kMaxBytes / 1024));
        return false;
    }
    _pcm = reinterpret_cast<int16_t*>(_buf + kHeaderBytes);
    return true;
}

bool AudioIn::start(char* err, size_t err_len)
{
    if (err != nullptr && err_len > 0) err[0] = '\0';
    if (!begin(err, err_len)) return false;
    if (_recording.load(std::memory_order_acquire)) return true;

    // Порт I2S на плате один на микрофон и динамик. Освобождаем его до того,
    // как попросить микрофон: иначе M5Unified пытается создать второй канал на
    // занятом порту, и запись не начинается вообще.
    M5.Speaker.stop();
    M5.Speaker.end();

    _bytes.store(0);
    _level.store(0);
    _peak.store(0);
    _full.store(false);
    _need_rearm.store(false);

    // Усиление микрофона — по умолчанию (16). Громкость добирает не тракт, а
    // программная нормализация после записи: усиление тракта необратимо, и на
    // 64 живая запись упиралась в полную шкалу (пик 100 %) и клиппировала.
    if (!_cfg_applied) {
        m5::mic_config_t cfg = M5.Mic.config();
        cfg.magnification = kMagnification;
        M5.Mic.config(cfg);
        _cfg_applied = true;
    }

    M5.Mic.setBufferReleaseCallback(this, &AudioIn::on_release);
    _recording.store(true, std::memory_order_release);

    if (!rearm()) {
        _recording.store(false, std::memory_order_release);
        M5.Mic.setBufferReleaseCallback(nullptr, nullptr);
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "микрофон не начал запись");
        return false;
    }
    Serial.printf("Голос: запись %lu Гц, моно, до %u с\n", static_cast<unsigned long>(kSampleRate),
        static_cast<unsigned>(kMaxSeconds));
    return true;
}

void AudioIn::stop()
{
    if (!_recording.load(std::memory_order_acquire)) return;
    _recording.store(false, std::memory_order_release);

    // end() останавливает фоновую задачу и снимает канал I2S: без этого
    // динамик не получит порт. Запросы, снятые end(), обработчика не вызывают
    // (так обещает M5Unified), а если и вызовут — `_recording` уже снят.
    M5.Mic.end();
    M5.Mic.setBufferReleaseCallback(nullptr, nullptr);
    _level.store(0);

    write_header();
    // Пик — в журнал: «распознано 0 байт» не отличает тишину в комнате от
    // неслышащего микрофона, а это разные поломки и разные действия.
    Serial.printf("Голос: запись остановлена, %.2f с (%u байт PCM), пик уровня %u\n", static_cast<double>(seconds()),
        static_cast<unsigned>(bytes()), static_cast<unsigned>(peak_level()));
}

void AudioIn::tick()
{
    if (!_recording.load(std::memory_order_acquire)) return;
    if (_full.load(std::memory_order_relaxed)) {
        stop();
        return;
    }
    if (_need_rearm.exchange(false, std::memory_order_acq_rel)) {
        if (!rearm()) _need_rearm.store(true, std::memory_order_release);
    }
}

bool AudioIn::rearm()
{
    const size_t at = _bytes.load(std::memory_order_relaxed);
    if (at + kChunkBytes > kMaxPcmBytes) {
        _full.store(true, std::memory_order_relaxed);
        return false;
    }
    int16_t* dst = _pcm + at / sizeof(int16_t);
    if (!M5.Mic.record(dst, kChunkSamples, kSampleRate, /*stereo=*/false)) return false;
    return true;
}

void AudioIn::on_release(void* args, void* data, size_t length)
{
    auto* self = static_cast<AudioIn*>(args);
    if (self == nullptr || self->_pcm == nullptr) return;
    // Запись остановлена, а кусок успел прийти — молча забываем его: длина
    // уже не нужна, и прибавлять её к новой записи нельзя.
    if (!self->_recording.load(std::memory_order_acquire)) return;

    const int16_t* pcm = static_cast<const int16_t*>(data);
    if (pcm == nullptr || length == 0) return;

    // `data` — ровно тот адрес, который мы передали в record(), а `length` —
    // число отсчётов. Смещение считаем по указателю, а не по счётчику: так
    // порядок слотов в очереди не важен.
    size_t bytes = (static_cast<size_t>(pcm - self->_pcm)) * sizeof(int16_t) + length * sizeof(int16_t);
    if (bytes > kMaxPcmBytes) bytes = kMaxPcmBytes;
    self->_bytes.store(bytes, std::memory_order_release);

    int peak = 0;
    for (size_t i = 0; i < length; ++i) {
        const int v = pcm[i];
        const int a = v < 0 ? -v : v;
        if (a > peak) peak = a;
    }
    const uint8_t level = level_from_peak(peak);
    self->_level.store(level, std::memory_order_relaxed);
    if (level > self->_peak.load(std::memory_order_relaxed)) self->_peak.store(level, std::memory_order_relaxed);

    // Перезапрос здесь же: до следующего кадра интерфейса очередь из двух
    // слотов успела бы опустеть, и запись встала бы с пропуском.
    if (!self->rearm()) self->_need_rearm.store(true, std::memory_order_release);
}

float AudioIn::trim_silence()
{
    if (_pcm == nullptr) return 0.0f;
    const size_t count = samples();
    if (count == 0) return 0.0f;

    const audiotrim::Range r = audiotrim::find_speech(_pcm, count);
    const size_t kept = r.count();
    // Не срезать до состояния «отправлять нечего»: короткая запись — это
    // отдельное решение (audio_gate), а не следствие обрезки.
    if (kept == 0 || kept >= count) return 0.0f;

    // И не превращать годную запись в «слишком короткую». Одно короткое слово
    // («да») с запасом 0,15 с по краям даёт около 0,5 с — это впритык к
    // минимуму 0,33 с. Если после обрезки осталось меньше минимума, лучше
    // оставить тишину: сообщение «слишком короткая запись — говорите ближе к
    // микрофону» здесь было бы неправдой, человек сказал слово целиком.
    if (kept * sizeof(int16_t) < kMinPcmBytes) return 0.0f;

    if (r.begin > 0) memmove(_pcm, _pcm + r.begin, kept * sizeof(int16_t));
    _bytes.store(kept * sizeof(int16_t), std::memory_order_release);
    write_header();

    const size_t removed = count - kept;
    const float sec = static_cast<float>(removed) / static_cast<float>(kSampleRate);
    Serial.printf("Голос: тишину по краям обрезал, -%.2f с (осталось %.2f с)\n", static_cast<double>(sec),
        static_cast<double>(seconds()));
    return sec;
}

int32_t AudioIn::peak_samples() const
{
    if (_pcm == nullptr) return 0;
    const size_t count = samples();
    int32_t peak = 0;
    for (size_t i = 0; i < count; ++i) {
        int32_t v = _pcm[i];
        if (v < 0) v = -v;
        if (v > peak) peak = v;
    }
    return peak;
}

int AudioIn::normalize()
{
    if (_pcm == nullptr) return audiolevel::kGainOne;
    const size_t count = samples();
    if (count == 0) return audiolevel::kGainOne;

    const int32_t peak = peak_samples();
    const int gain = audiolevel::gain_for(peak);
    if (gain <= audiolevel::kGainOne) return gain;

    audiolevel::apply(_pcm, count, gain);
    // Пик вырос ровно во столько же раз — пересчитываем, иначе уровень
    // остался бы от тихой записи и «слишком тихо» показывалось бы и дальше.
    int32_t new_peak = static_cast<int32_t>(peak) * gain / audiolevel::kGainOne;
    const uint8_t level = level_from_peak(static_cast<int>(new_peak));
    _peak.store(level, std::memory_order_relaxed);
    Serial.printf("Голос: подтянул громкость записи, пик %ld → коэффициент %d/256\n", static_cast<long>(peak), gain);
    return gain;
}

void AudioIn::write_header()
{
    if (_buf == nullptr) return;
    size_t pcm_bytes = bytes();
    // Нечётная длина — недописанный отсчёт: заголовок с нечётной длиной звука
    // формально допустим, но лучше округлить, иначе часть серверов отвергнет.
    pcm_bytes &= ~static_cast<size_t>(1);
    // Заголовок пишется ПОСЛЕ записи, но место под него было занято заранее:
    // звук начинается с 44-го байта, и переписывать его не нужно.
    if (!wav::build_header(kSampleRate, 1, 16, pcm_bytes, _buf)) {
        Serial.println("Голос: WAV-заголовок не собрался");
    }
}

void AudioIn::release()
{
    stop();
    if (_buf != nullptr) {
        heap_caps_free(_buf);
        _buf = nullptr;
    }
    _pcm = nullptr;
    _bytes.store(0);
    _full.store(false);
}

}  // namespace hw
