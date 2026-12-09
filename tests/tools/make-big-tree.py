#!/usr/bin/env python3
"""Дерево для замеров индекса: много файлов и каталогов одного корня.

Зачем: P4 в TASKS.md ждёт корня «хотя бы в 100 тыс. файлов», а в системе
крупнейшее настоящее дерево — /usr/include примерно на 8,3 тыс. файлов
(`find -type f`). Скрипт
создаёт синтетический корень с правдоподобным составом: мелкие текстовые
файлы (код), один крупный файл больше потолка kMaxIndexedFile и один файл
ровно под потолок, чтобы были видны обе ветки — память и сегмент.

    python3 tests/tools/make-big-tree.py /tmp/chui-big-tree
    python3 tests/tools/make-big-tree.py /tmp/chui-big-tree --files 100000 --dirs 2500

Два вида дерева, и они врут по-разному: без --random текст однородный (одни и
те же слова во всех файлах), триграмм мало и потолок пар в сегменте не
достигается; с --random у каждого файла свои слова — ближе к настоящему коду,
и потолок достигается плотными файлами (--random --lines 12).

Затем замер (в переменной CHUI_INDEX_BIG — корень дерева; у этой сборки
аргумент — имя слота, потому что qExec зовётся на каждый класс):

    CHUI_INDEX_BIG=/tmp/chui-big-tree ./build/tests/chui_tests bigTreeMeasurements

Дерево в git не попадает: путь задаётся снаружи, по умолчанию — /tmp.
"""

import argparse
import os
import random

WORDS = [
    "index", "search", "project", "buffer", "editor", "socket", "client",
    "server", "widget", "layout", "window", "reader", "writer", "parser",
    "lexer", "token", "stream", "filter", "cache", "entry", "record",
]


def random_word(rnd: random.Random, length: int = 8) -> str:
    """Случайное «слово»: чем меньше в дереве повторов, тем больше разных
    триграмм на файл — так проверяется потолок пар (kMaxSegmentPairs)."""
    return "".join(rnd.choice("abcdefghijklmnopqrstuvwxyz") for _ in range(length))


def body(serial: int, lines: int, rnd: random.Random | None = None) -> str:
    """Небольшой текстовый файл: у каждого свой маркер и общие слова.

    Без rnd текст однородный (одни и те же 20 слов во всех файлах): триграмм
    мало, пары в сегменте далеки от потолка. С rnd в каждом файле свои слова —
    это ближе к настоящему коду и упирается в потолок пар раньше.
    """
    out = [f"// file {serial:06d}", f"int marker{serial} = {serial};", ""]
    for i in range(lines):
        word = random_word(rnd) if rnd else WORDS[(serial + i) % len(WORDS)]
        if rnd:
            out.append(f"int {word} = {random_word(rnd)}({i}, {serial});")
        else:
            out.append(f"int {word}_{serial}_{i} = compute_{word}({i}, {serial});")
    out.append(f"// needle{serial} в конце файла")
    return "\n".join(out) + "\n"


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("root", help="куда писать дерево (создаётся, если нет)")
    parser.add_argument("--files", type=int, default=100000)
    parser.add_argument("--dirs", type=int, default=2500)
    parser.add_argument("--lines", type=int, default=6,
                        help="строк кода в мелком файле")
    parser.add_argument("--big-mb", type=float, default=1.0,
                        help="размер одного файла сверх потолка индексации")
    parser.add_argument("--random", action="store_true",
                        help="разные слова в каждом файле (ближе к настоящему коду)")
    args = parser.parse_args()

    root = os.path.abspath(args.root)
    if os.path.isdir(root) and os.listdir(root):
        raise SystemExit(f"{root} не пуст — возьмите другой каталог")
    rnd = random.Random(42) if args.random else None
    per_dir = max(1, args.files // args.dirs)
    made = 0
    for d in range(args.dirs):
        # Глубина как в настоящем дереве: два уровня каталогов.
        sub = os.path.join(root, f"m{d // 50:02d}", f"pkg{d:04d}")
        os.makedirs(sub, exist_ok=True)
        for n in range(per_dir):
            if made >= args.files:
                break
            serial = made
            suffix = ".h" if n % 5 == 0 else ".cpp"
            name = os.path.join(sub, f"unit{serial:06d}{suffix}")
            with open(name, "w", encoding="utf-8") as f:
                f.write(body(serial, args.lines, rnd))
            made += 1
        if made >= args.files:
            break

    # Крупный файл: больше kMaxIndexedFile (512 КБ), но меньше kMaxSegmentFile
    # (4 МБ) — в память не идёт, постинги на диске получает.
    big = os.path.join(root, "m00", "pkg0000", "big_generated.cpp")
    with open(big, "w", encoding="utf-8") as f:
        chunk = "".join(f"int big_line_{i} = {i};\n" for i in range(1000))
        target = int(args.big_mb * 1024 * 1024)
        while f.tell() < target:
            f.write(chunk)
        f.write("int только_в_конце_большого = 1;\n")

    print(f"готово: {made} файлов, {args.dirs} каталогов, корень {root}")
    print(f"крупный файл: {big} ({os.path.getsize(big) // 1024} КБ)")


if __name__ == "__main__":
    main()
