#!/usr/bin/env bash
# Собрать и запустить chui_iDE.
#   ./run.sh                      # инкрементальная сборка (RelWithDebInfo) + запуск
#   BUILD_TYPE=Debug ./run.sh
#   ./run.sh --rebuild            # с нуля
#   ./run.sh --build-only         # только собрать
#   ./run.sh --clean              # удалить build/ и выйти
#   ./run.sh --test               # собрать chui_tests и прогнать ctest (окно не открывается)
#   ./run.sh --drive <сценарий>   # драйвер окна: chui_smoke с --driver, клиент tools/drive-client.py
#   ./run.sh --drive-x11 [:дисплей] <сценарий>  # то же с настоящим X (свой Xvfb): раскладка ОС и xdotool
#   ./run.sh --drive-display <сценарий>  # то же, что --drive-x11 с дисплеем по умолчанию (:99)
#   ./run.sh --asan               # сборка и запуск под AddressSanitizer/UBSan (build-asan, Debug)
#   ./run.sh --asan --test        # то же для тестов: санитайзеры ловят утечки и UB
#   ./run.sh --no-tree-sitter     # скелет без AST: -DCHUI_WITH_TREE_SITTER=OFF
#   ./run.sh --tree-sitter        # вернуть AST (по умолчанию ON)
#   TREE_SITTER=OFF ./run.sh      # то же переменной окружения; пусто — как в кэше
#   FETCHCONTENT_SOURCE_DIR_TS_CPP=/path ./run.sh   # локальные исходники, без сети
# Аргументы после `--` уходят приложению.
set -euo pipefail

cd "$(dirname "$(readlink -f "$0")")"

BUILD_DIR_ASKED="${BUILD_DIR:-}"
BUILD_TYPE_ASKED="${BUILD_TYPE:-}"
BUILD_DIR="${BUILD_DIR:-build}"
BUILD_TYPE="${BUILD_TYPE:-RelWithDebInfo}"

# Флаги санитайзеров — те же, что в build-asan/CMakeCache.txt.
ASAN_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
ASAN_LD_FLAGS="-fsanitize=address,undefined"

# ON / OFF / пусто. Пусто — не трогать уже собранную конфигурацию.
ts_want=""
normalize_ts() {
    case "${1^^}" in
        '')             echo "" ;;
        ON|1|TRUE|YES)  echo ON ;;
        OFF|0|FALSE|NO) echo OFF ;;
        *) echo "run.sh: TREE_SITTER=$1 — ожидается ON или OFF" >&2; exit 2 ;;
    esac
}
[[ -n "${TREE_SITTER:-}" ]] && ts_want="$(normalize_ts "$TREE_SITTER")"

clean_only=0 rebuild=0 build_only=0 test_only=0 asan=0 app_args=()
drive_scenario="" drive_mode=offscreen drive_display=":99"
while (($#)); do
    case "$1" in
        --clean)          clean_only=1 ;;
        --rebuild)        rebuild=1 ;;
        --build-only)     build_only=1 ;;
        --test)           test_only=1 ;;
        --asan)           asan=1 ;;
        --tree-sitter)    ts_want=ON ;;
        --no-tree-sitter) ts_want=OFF ;;
        --drive)
                          if (($# < 2)); then
                              echo "run.sh: --drive <сценарий>" >&2; exit 2
                          fi
                          drive_scenario="$2" drive_mode=offscreen
                          shift ;;
        --drive-display)
                          if (($# < 2)); then
                              echo "run.sh: --drive-display <сценарий>" >&2; exit 2
                          fi
                          drive_scenario="$2" drive_mode=x11 drive_display=":99"
                          shift ;;
        --drive-x11)
                          # --drive-x11 [:дисплей] <сценарий>: двоеточие первым — это дисплей.
                          if (($# < 2)); then
                              echo "run.sh: --drive-x11 [:дисплей] <сценарий>" >&2; exit 2
                          fi
                          drive_mode=x11 drive_display=":99"
                          shift
                          if [[ "$1" == :* ]]; then
                              drive_display="$1"
                              shift
                              if (($# < 1)); then
                                  echo "run.sh: --drive-x11 $drive_display <сценарий>" >&2; exit 2
                              fi
                          fi
                          drive_scenario="$1" ;;
        --)               shift; app_args=("$@"); break ;;
        *)                app_args+=("$1") ;;
    esac
    shift
done

if (( clean_only )); then
    rm -rf -- "$BUILD_DIR"
    echo "удалено: $BUILD_DIR"
    exit 0
fi

# --asan: своё дерево и Debug, если пользователь не задал их сам.
asan_args=()
if (( asan )); then
    [[ -n "$BUILD_DIR_ASKED" ]]  || BUILD_DIR=build-asan
    [[ -n "$BUILD_TYPE_ASKED" ]] || BUILD_TYPE=Debug
    asan_args=(-DCMAKE_CXX_FLAGS="$ASAN_CXX_FLAGS" -DCMAKE_EXE_LINKER_FLAGS="$ASAN_LD_FLAGS")
fi

if (( rebuild )); then
    rm -rf -- "$BUILD_DIR"
fi

# FetchContent-переменные окружения пробрасываем в кэш: офлайн-сборка
# обходится без правки CMakeLists и без сети.
fetch_args=()
while IFS= read -r name; do
    case "$name" in
        FETCHCONTENT_SOURCE_DIR_*|FETCHCONTENT_FULLY_DISCONNECTED|FETCHCONTENT_UPDATES_DISCONNECTED)
            [[ -n "${!name}" ]] && fetch_args+=("-D$name=${!name}") ;;
    esac
done < <(compgen -e)

cache_get() {  # $1 — имя переменной кэша
    sed -n "s/^$1:[A-Za-z]*=//p" "$BUILD_DIR/CMakeCache.txt" 2>/dev/null | head -n1
}

configure_log="$BUILD_DIR/configure.log"

# Переконфигурируем, только если кэша нет или запрошенное отличается от него
# (иначе -D молча терялся бы: cmake зовётся не на каждый запуск).
need_configure=0
if [[ ! -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    need_configure=1
else
    if [[ -n "$ts_want" && "$ts_want" != "$(cache_get CHUI_WITH_TREE_SITTER)" ]]; then
        need_configure=1
    fi
    if (( asan )); then
        [[ "$ASAN_CXX_FLAGS" == "$(cache_get CMAKE_CXX_FLAGS)" ]] || need_configure=1
        [[ "$ASAN_LD_FLAGS" == "$(cache_get CMAKE_EXE_LINKER_FLAGS)" ]] || need_configure=1
    fi
    for arg in "${fetch_args[@]}"; do
        key="${arg%%=*}"; key="${key#-D}"
        [[ "${arg#*=}" == "$(cache_get "$key")" ]] || need_configure=1
    done
fi

configure() {  # $1 — CHUI_WITH_TREE_SITTER ("" — оставить как в кэше)
    local ts="$1" args=(-S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$BUILD_TYPE")
    if [[ ! -f "$BUILD_DIR/CMakeCache.txt" ]] && command -v ninja >/dev/null 2>&1; then
        args+=(-G Ninja)
    fi
    [[ -n "$ts" ]] && args+=("-DCHUI_WITH_TREE_SITTER=$ts")
    args+=("${fetch_args[@]}")
    [[ ${#asan_args[@]} -gt 0 ]] && args+=("${asan_args[@]}")
    echo "==> configure ($BUILD_TYPE, $BUILD_DIR${ts:+, tree-sitter=$ts})"
    mkdir -p "$BUILD_DIR"
    cmake "${args[@]}" 2>&1 | tee "$configure_log"
}

if (( need_configure )); then
    ts_eff="$ts_want"
    [[ -z "$ts_eff" && ! -f "$BUILD_DIR/CMakeCache.txt" ]] && ts_eff=ON
    if ! configure "$ts_eff"; then
        # Похоже на отсутствие сети при скачивании tree-sitter — повторяем
        # без AST, чтобы редактор всё равно собрался (скелет будет эвристикой).
        if [[ "$ts_eff" == ON ]] && grep -qiE 'failed to download|could not resolve|resolve host|curl|ssl|timeout|download' "$configure_log"; then
            echo "!! не удалось скачать tree-sitter (нет сети?) — повторяю с CHUI_WITH_TREE_SITTER=OFF" >&2
            echo "!! локальные исходники: FETCHCONTENT_SOURCE_DIR_TS_CPP=/path ... ./run.sh" >&2
            configure OFF || { tail -n 30 "$configure_log" >&2; exit 1; }
        else
            tail -n 30 "$configure_log" >&2
            exit 1
        fi
    fi
fi

if (( test_only )); then
    echo "==> build chui_tests ($BUILD_DIR)"
    cmake --build "$BUILD_DIR" --target chui_tests
    echo "==> ctest $BUILD_DIR"
    ctest --test-dir "$BUILD_DIR" --output-on-failure
    exit $?
fi

# Драйвер окна: сценарий «как человек» без человека. Окно — chui_smoke с
# --driver <сокет>, команды — tools/drive-client.py (JSON-строки в сокет).
# Сама проводка — tools/drive-run.py: тем же кодом сценарий гоняет и ctest.
if [[ -n "$drive_scenario" ]]; then
    if [[ ! -f "$drive_scenario" ]]; then
        echo "run.sh: сценарий не найден: $drive_scenario" >&2
        exit 2
    fi
    echo "==> build chui_smoke ($BUILD_DIR)"
    cmake --build "$BUILD_DIR" --target chui_smoke

    # BUILD_DIR может быть абсолютным — склеивать с pwd нельзя.
    log_path="$BUILD_DIR/drive.log"
    [[ "$log_path" == /* ]] || log_path="$(pwd)/$log_path"
    # CHUI_DRIVE_ROOT — свой корень проекта у сценария (пустая папка для броска
    # файла из чужого окна: бросать в репозиторий нельзя).
    drive_root="$(pwd)"
    [[ -n "${CHUI_DRIVE_ROOT:-}" ]] && drive_root="$CHUI_DRIVE_ROOT"
    drive_args=(--app "$BUILD_DIR/chui_smoke" --root "$drive_root" --scenario "$drive_scenario"
                --mode "$drive_mode" --log "$log_path")
    [[ "$drive_mode" == x11 ]] && drive_args+=(--display "$drive_display")
    # Эталон кадра — как у ctest: CHUI_DRIVE_BASELINE=smoke сверяет,
    # CHUI_DRIVE_BASELINE_UPDATE=smoke кладёт нынешний кадр на место эталона.
    [[ -n "${CHUI_DRIVE_BASELINE:-}" ]] && drive_args+=(--compare "$CHUI_DRIVE_BASELINE")
    [[ -n "${CHUI_DRIVE_BASELINE_UPDATE:-}" ]] &&
        drive_args+=(--update-baseline "$CHUI_DRIVE_BASELINE_UPDATE")
    exec python3 tools/drive-run.py "${drive_args[@]}"
fi

echo "==> build"
cmake --build "$BUILD_DIR"

(( build_only )) && exit 0

echo "==> run $BUILD_DIR/chui_ide ${app_args[*]-}"
# Без явного аргумента приложение берёт cwd как путь проекта, а мы уже
# внутри build/. Считаем корень репозитория ДО cd (BUILD_DIR может быть
# переопределён) и передаём его — открывается сама папка проекта.
PROJECT_ROOT=$(cd "$(dirname "$0")" && pwd)
cd "$BUILD_DIR"
if ((${#app_args[@]})); then
    exec ./chui_ide "${app_args[@]}"
fi
exec ./chui_ide "$PROJECT_ROOT"
