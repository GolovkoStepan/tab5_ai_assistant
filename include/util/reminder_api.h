#pragma once

// Хранилище напоминаний — интерфейс без файловой системы.
//
// Зачем интерфейс, а не прямой hw::ReminderStore. Инструменты агента
// (`set_reminder`, `list_reminders`, `complete_reminder`, `delete_reminder`) — это логика: что
// вернуть модели, каким текстом объяснить отказ. Проверять её надо на хосте,
// где нет SD_MMC и карты, и с подставным хранилищем в памяти. Так же устроен
// архив (util/doc_api.h).
//
// Запись делает инструмент, а не хранилище: `save()` возвращает false с
// причиной, и модель получает «не сохранилось», а не «поставил».
//
// Виртуальные функции уместны: вызовов единицы за диалог, не тысячи за кадр.

#include <stddef.h>

#include "util/reminder.h"

namespace remindapi {

class Store {
public:
    virtual ~Store() = default;

    /// Список в памяти. Инструмент правит его напрямую и зовёт save().
    virtual reminder::List& list() = 0;

    /// Записать список на носитель.
    ///
    /// @param err буфер причины отказа
    /// @return false, если записать не удалось
    virtual bool save(char* err, size_t err_len) = 0;
};

}  // namespace remindapi
