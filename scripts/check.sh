#!/usr/bin/env bash
#
# Локальный прогон всех проверок, которые выполняет CI.
#
# Зачем: CI на GitHub падал дважды на том, что локально «проходило».
# Причина — разные версии инструментов (Ubuntu ставит clang-format 18,
# у разработчика на macOS 21) и пустой список файлов до первого коммита.
#
# Здесь версии зафиксированы так же, как в .github/workflows/ci.yml.
#
# Использование:
#   scripts/check.sh            # все проверки, хост-инструменты
#   scripts/check.sh format     # только форматирование
#   scripts/check.sh tests      # только юнит-тесты
#   scripts/check.sh build      # только сборка прошивки
#   scripts/check.sh docker     # всё в контейнере ubuntu:24.04 (как в CI)
#   scripts/check.sh all        # то же, что без аргументов

set -euo pipefail

# --- Версии, синхронные с CI ------------------------------------------------
CLANG_FORMAT_VERSION="21.1.8"
CPPCHECK_VERSION="2.13"
# Тег контейнера = версии ubuntu-latest на GitHub Actions
DOCKER_IMAGE="ubuntu:24.04"

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"

ok()   { printf '\033[32m✓\033[0m %s\n' "$*"; }
fail() { printf '\033[31m✗\033[0m %s\n' "$*" >&2; }
step() { printf '\n\033[1m== %s ==\033[0m\n' "$*"; }

# --- Список файлов ----------------------------------------------------------
# Берём и отслеживаемые, и новые файлы: git ls-files без --others молча
# пропускает то, что ещё не добавлено в индекс, поэтому новый исходник мог
# не проверяться ни форматтером, ни cppcheck ни в одной локальной проверке.
# В CI он всплывал бы только после пуша.
collect_cpp_files() {
    local files
    files=$(git ls-files --cached --others --exclude-standard '*.cpp' '*.h' '*.hpp' 2>/dev/null || true)
    if [ -z "$files" ]; then
        files=$(find include src test -type f \( -name '*.cpp' -o -name '*.h' -o -name '*.hpp' \) 2>/dev/null || true)
    fi
    printf '%s\n' "$files"
}

# --- Поиск clang-format нужной версии ---------------------------------------
# Порядок: venv проекта → pip-установка в .cache → системный (с проверкой).
find_clang_format() {
    local bin="$REPO_ROOT/.cache/tools/bin/clang-format"

    if [ -x "$bin" ] && "$bin" --version 2>/dev/null | grep -q "$CLANG_FORMAT_VERSION"; then
        printf '%s' "$bin"
        return 0
    fi

    # Ставим в .cache, чтобы не трогать системный Python и не требовать root.
    local venv="$REPO_ROOT/.cache/tools"
    if [ ! -x "$venv/bin/python" ]; then
        python3 -m venv "$venv" >/dev/null 2>&1
    fi
    if "$venv/bin/pip" install -q "clang-format==${CLANG_FORMAT_VERSION}" >/dev/null 2>&1; then
        printf '%s' "$bin"
        return 0
    fi

    return 1
}

# --- Проверки ---------------------------------------------------------------

check_format() {
    step "Форматирование (clang-format ${CLANG_FORMAT_VERSION})"

    local files cf
    files=$(collect_cpp_files)
    if [ -z "$files" ]; then
        fail "Не найдено ни одного файла C++ — проверка ничего не проверила"
        return 1
    fi

    local count
    count=$(printf '%s\n' "$files" | wc -l | tr -d ' ')

    if ! cf=$(find_clang_format); then
        fail "clang-format ${CLANG_FORMAT_VERSION} не установился"
        printf '  Поставь вручную: pip install clang-format==%s\n' "$CLANG_FORMAT_VERSION"
        return 1
    fi

    if "$cf" --dry-run --Werror $files 2>&1; then
        ok "форматирование: ${count} файлов"
    else
        fail "форматирование: нарушения найдены"
        printf '  Исправить: %s -i $(git ls-files "*.cpp" "*.h" "*.hpp")\n' "$cf"
        return 1
    fi
}

check_tests() {
    step "Юнит-тесты (env:native)"

    if ! command -v pio >/dev/null 2>&1; then
        fail "PlatformIO (pio) не найден"
        return 1
    fi

    local out
    if out=$(pio test -e native 2>&1); then
        printf '%s\n' "$out" | tail -8
        ok "тесты native"
    else
        printf '%s\n' "$out" | tail -40
        fail "тесты native: есть падения"
        return 1
    fi

    # Те же тесты под санитайзерами: обычный прогон не видит ни записи за
    # границу буфера, ни утечек. Так 29.11.2026 прошёл тест base64, который на
    # одной архитектуре проходил, а на другой ронял прогон (см. docker-режим).
    step "Тесты native под санитайзерами (ASan + UBSan)"
    rm -rf .pio/build/native
    if out=$(PLATFORMIO_BUILD_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -g' \
        pio test -e native 2>&1); then
        printf '%s\n' "$out" | tail -4
        ok "тесты под санитайзерами чисты"
    else
        printf '%s\n' "$out" | tail -40
        fail "санитайзеры нашли дефект — обычный прогон его скрывал"
        return 1
    fi
    rm -rf .pio/build/native
}

# Глифы шрифта: M5GFX рисует отсутствующий символ рамкой, и на плате это
# выглядит квадратом. Так знак рубля попал в строку статуса (Р-073). Тесты на
# хосте ui:: не собирают, а глазами ловится только на плате, поэтому проверка
# отдельным шагом.
check_font_glyphs() {
    step "Глифы шрифта (efontJA_16)"

    if python3 scripts/check_font_glyphs.py; then
        ok "глифы шрифта"
    else
        fail "в строках интерфейса есть символ, которого нет в шрифте"
        return 1
    fi
}

check_cppcheck() {
    step "cppcheck"

    if ! command -v cppcheck >/dev/null 2>&1; then
        printf '\033[33m…\033[0m cppcheck не установлен — пропускаем (в CI он есть)\n'
        printf '  Поставить: brew install cppcheck\n'
        return 0
    fi

    local log
    log=$(mktemp)
    if cppcheck --enable=warning,performance,portability \
                 --error-exitcode=1 \
                 --inline-suppr \
                 --suppress=missingIncludeSystem \
                 -I include src/ 2>&1 | tee "$log"; then
        ok "cppcheck"
        rm -f "$log"
    else
        fail "cppcheck: ошибки"
        rm -f "$log"
        return 1
    fi
}

check_build() {
    step "Сборка прошивки (env:tab5)"

    if ! command -v pio >/dev/null 2>&1; then
        fail "PlatformIO (pio) не найден"
        return 1
    fi

    local out
    if out=$(pio run -e tab5 2>&1); then
        printf '%s\n' "$out" | grep -E "^RAM:|^Flash:|SUCCESS" || true
        ok "прошивка собирается"
    else
        printf '%s\n' "$out" | tail -40
        fail "сборка прошивки"
        return 1
    fi
}

# --- Прогон в Docker: максимально близко к CI -------------------------------
run_docker() {
    step "Все проверки в ${DOCKER_IMAGE}"

    if ! command -v docker >/dev/null 2>&1; then
        fail "Docker не найден"
        return 1
    fi
    if ! docker info >/dev/null 2>&1; then
        fail "Docker-демон не запущен"
        return 1
    fi

    # DNS контейнера наследуется от Docker Engine и может быть нерабочим
    # (видели «Could not resolve ports.ubuntu.com» при живом интернете на
    # хосте: в /etc/resolv.conf контейнера был 8.8.8.8, недоступный из сети
    # провайдера). Без этого apt-get не находит ни одного пакета, и проверка
    # падает на инфраструктуре, а не на коде. Задаём DNS явно; при желании
    # заменить — через переменную окружения CHECK_DOCKER_DNS.
    local dns="${CHECK_DOCKER_DNS:-8.8.4.4}"

    # Кеш тулчейна и хостовой сборки между прогонами. Без него каждая проверка
    # качала бы Arduino core, ESP-IDF и RISC-V-компилятор заново — это
    # несколько гигабайт и около пяти минут только на скачивание.
    #
    # Сборка идёт в КОПИИ репозитория, а не в смонтированном каталоге:
    # .pio/build с хоста содержит объектные файлы macOS (Mach-O), и Linux-линкер
    # получил бы чужой формат. Копия монтируется как /src только для чтения,
    # а собирается уже без неё.
    local pio_cache="tab5-pio-core-${DOCKER_IMAGE//[:.]/-}"
    # Архитектура. Раннеры GitHub Actions — x86_64, а Mac разработчика — arm64,
    # и разница не косметическая: 29.11.2026 CI упал на тесте, который локально
    # проходил, потому что запись за границу буфера на arm64 не задевала
    # канарейку стека. Проверка, которая этого не воспроизводит, ничего не
    # говорит о CI. По умолчанию берём платформу раннера; на arm64 Docker
    # запустит её через эмуляцию (медленнее, зато честно).
    local platform="${CHECK_DOCKER_PLATFORM:-linux/amd64}"

    # Кэш содержит не только скачанные пакеты, но и собранный `penv` — двоичные
    # файлы конкретной архитектуры. Общий том на arm64 и amd64 дал «Error: uv
    # command not found»: Python-окружение из arm64 не запускается на x86_64.
    # Архитектура в имени тома разводит их по разным каталогам.
    local arch="${platform//\//-}"
    pio_cache="${pio_cache}-${arch}"

    docker run --rm --platform "$platform" --dns "$dns" \
        -v "$REPO_ROOT":/src:ro \
        -v "$pio_cache":/root/.platformio \
        -w /work "$DOCKER_IMAGE" bash -c "
        set -e
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -qq >/dev/null
        apt-get install -y -qq python3 python3-pip python3-venv g++ make cppcheck git >/dev/null

        python3 -m venv /opt/venv
        /opt/venv/bin/pip install -q --upgrade platformio 'clang-format==${CLANG_FORMAT_VERSION}'

        export PATH=/opt/venv/bin:\$PATH

        # Работаем в копии, а не в смонтированном каталоге. Причина — .pio:
        # в нём лежат объектные файлы macOS (Mach-O), и Linux-линкер получил бы
        # чужой формат. Копия .pio не содержит, поэтому сборка честная, а
        # исходники хоста при этом не меняются ни на байт.
        mkdir -p /work
        cp -a /src/. /work/
        cd /work
        rm -rf .pio

        echo '--- clang-format ---'
        clang-format --version
        # Файлы берём вместе с ещё не добавленными в индекс: CI видит только
        # закоммиченное, и без --others локальный прогон проверял бы 13 файлов
        # вместо 41 — новые исходники всплывали бы лишь после пуша, то есть
        # ровно в тот момент, когда исправлять уже поздно.
        files=\$(git ls-files --cached --others --exclude-standard '*.cpp' '*.h' '*.hpp')
        [ -n \"\$files\" ] || { echo 'нет файлов C++'; exit 1; }
        echo \"файлов: \$(printf '%s\n' \$files | wc -l)\"
        clang-format --dry-run --Werror \$files
        echo 'форматирование: OK'

        echo '--- cppcheck ---'
        cppcheck --enable=warning,performance,portability --error-exitcode=1 \
                 --inline-suppr --suppress=missingIncludeSystem -I include src/
        echo 'cppcheck: OK'

        # Символы интерфейса против таблицы покрытия шрифта. Здесь, а не в
        # тестах: ui:: в env:native не собирается, а M5GFX рисует отсутствующий
        # глиф рамкой — квадрат на живой плате (Р-073).
        echo '--- глифы шрифта ---'
        python3 scripts/check_font_glyphs.py
        echo 'глифы шрифта: OK'

        echo '--- тесты ---'
        pio test -e native

        # Те же тесты под санитайзерами. Обычный прогон их НЕ заменяет: 29.11.2026
        # CI упал на test_base64, где тест объявлял ёмкость буфера больше самого
        # буфера — декодер честно писал за границу. На arm64 (машина разработчика)
        # это проходило молча, на x86_64 роняло прогон SIGABRT, и «локально
        # зелено» ничего не значило. Санитайзеры ловят такое независимо от
        # архитектуры — и заодно нашли утечку strndup в test_web_sources.
        echo '--- тесты под санитайзерами (ASan + UBSan) ---'
        rm -rf .pio/build/native
        PLATFORMIO_BUILD_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -g' \
            pio test -e native

        # Сборка прошивки: в CI это отдельный job, и он собирает на Linux.
        # Раньше docker-режим её пропускал, поэтому «локально зелено» ничего
        # не говорило о том, соберётся ли прошивка в CI.
        echo '--- сборка прошивки (env:tab5) ---'
        pio run -e tab5
        ls -lh .pio/build/tab5/firmware.bin
    "

    ok "все проверки в контейнере прошли"
}

# --- main -------------------------------------------------------------------
target="${1:-all}"

case "$target" in
    format)   check_format ;;
    tests)    check_tests ;;
    glyphs)   check_font_glyphs ;;
    cppcheck) check_cppcheck ;;
    build)    check_build ;;
    docker)   run_docker ;;
    all)      check_format; check_font_glyphs; check_tests; check_cppcheck; check_build ;;
    *)
        printf 'Неизвестная цель: %s\n' "$target" >&2
        printf 'Цели: format, glyphs, tests, cppcheck, build, docker, all\n' >&2
        exit 1
        ;;
esac

printf '\n\033[32mГотово.\033[0m\n'
