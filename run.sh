#!/usr/bin/env bash
# Собрать и запустить chui_iDE.
#   ./run.sh                 # инкрементальная сборка (RelWithDebInfo) + запуск
#   BUILD_TYPE=Debug ./run.sh
#   ./run.sh --rebuild       # с нуля
#   ./run.sh --build-only    # только собрать
#   ./run.sh --clean         # удалить build/ и выйти
# Аргументы после `--` уходят приложению.
set -euo pipefail

cd "$(dirname "$(readlink -f "$0")")"

BUILD_DIR="${BUILD_DIR:-build}"
BUILD_TYPE="${BUILD_TYPE:-RelWithDebInfo}"

clean_only=0 rebuild=0 build_only=0 app_args=()
while (($#)); do
    case "$1" in
        --clean)      clean_only=1 ;;
        --rebuild)    rebuild=1 ;;
        --build-only) build_only=1 ;;
        --)           shift; app_args=("$@"); break ;;
        *)            app_args+=("$1") ;;
    esac
    shift
done

if (( clean_only )); then
    rm -rf -- "$BUILD_DIR"
    echo "удалено: $BUILD_DIR"
    exit 0
fi

if (( rebuild )); then
    rm -rf -- "$BUILD_DIR"
fi

if [[ ! -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    if command -v ninja >/dev/null 2>&1; then gen=(-G Ninja); else gen=(); fi
    echo "==> configure ($BUILD_TYPE, $BUILD_DIR)"
    cmake -S . -B "$BUILD_DIR" "${gen[@]}" -DCMAKE_BUILD_TYPE="$BUILD_TYPE"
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
