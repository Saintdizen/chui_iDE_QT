#!/usr/bin/env python3
"""Попиксельный дифф двух скриншотов драйвера: что сдвинулось.

Вторая половина «глаз»: эталонный снимок против нового — где и насколько
изменился кадр. Текст на снимке читает screenshot-ocr.py, а здесь ответ на
«что сдвинулось»: прямоугольник изменений и доля изменившихся пикселей.

Два способа задать пару:

    python3 tools/screenshot-diff.py эталон.png снимок.png
    python3 tools/screenshot-diff.py a.png b.png --threshold 16 --out /tmp/diff.png

    # эталон из каталога эталонов: tools/baselines/<режим>/<имя>.png
    python3 tools/screenshot-diff.py --name smoke --shot /tmp/chui-drive-smoke.png
    python3 tools/screenshot-diff.py --name smoke --shot /tmp/shot.png --update

Режим (`--mode offscreen|x11`, по умолчанию из CHUI_DRIVE_MODE или offscreen) —
часть пути к эталону: offscreen и Xvfb рисуют по-разному (шрифты, DPI), и один
эталон на оба режима молча врал бы. `--update` кладёт снимок на место эталона
(первый эталон или осознанное обновление), `--store DIR` меняет каталог эталонов
(по умолчанию tools/baselines рядом с этим скриптом).

--threshold N — допуск на канал (0…255, по умолчанию 8): сглаживание шрифтов
и полупрозрачные края — не сдвиг вёрстки.
--allow N — сколько изменившихся пикселей считать нормой (по умолчанию 0):
мигающий курсор ввода даёт 16 пикселей в полоске 1×16 — в сценарии допуск
пишется рядом с кадром: "allow": 40 у команды shot).
--out FILE — сохранить снимок, где изменившиеся пиксели залиты красным.

Код возврата: 0 — одинаково (или эталон обновлён), 1 — есть отличия (сдвинулось
или размеры разные), 2 — ошибка (нет файла, не картинка, нет эталона).
"""

import argparse
import os
import shutil
import sys

DEFAULT_STORE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "baselines")


def baseline_path(store, mode, name):
    return os.path.join(store, mode, name + ".png")


def main():
    parser = argparse.ArgumentParser(
        description="Попиксельный дифф скриншотов драйвера: что сдвинулось.")
    parser.add_argument("baseline", nargs="?",
                        help="эталонный снимок (PNG) — или --name/--shot для каталога эталонов")
    parser.add_argument("current", nargs="?",
                        help="новый снимок (PNG) — или --name/--shot для каталога эталонов")
    parser.add_argument("--name", help="имя эталона в каталоге эталонов (smoke, layout-ru…)")
    parser.add_argument("--shot", help="новый снимок для --name")
    parser.add_argument("--mode", default=os.environ.get("CHUI_DRIVE_MODE", "offscreen"),
                        help="режим отрисовки: offscreen или x11 (по умолчанию offscreen)")
    parser.add_argument("--store", default=os.environ.get("CHUI_DRIVE_BASELINES", DEFAULT_STORE),
                        help="каталог эталонов (по умолчанию tools/baselines)")
    parser.add_argument("--update", action="store_true",
                        help="положить --shot на место эталона --name и выйти")
    parser.add_argument("--threshold", type=int, default=8,
                        help="допуск на канал 0…255 (по умолчанию 8)")
    parser.add_argument("--allow", type=int, default=0,
                        help="сколько изменившихся пикселей считать нормой "
                             "(мигающий курсор ввода — 16 штук; по умолчанию 0)")
    parser.add_argument("--out", help="куда сохранить карту изменений (PNG)")
    args = parser.parse_args()

    if args.name:
        if not args.shot:
            print("screenshot-diff: с --name нужен --shot (новый снимок)", file=sys.stderr)
            return 2
        if args.baseline or args.current:
            print("screenshot-diff: либо два файла, либо --name с --shot", file=sys.stderr)
            return 2
        target = baseline_path(args.store, args.mode, args.name)
        if args.update:
            if not os.path.isfile(args.shot):
                print(f"screenshot-diff: снимок не найден: {args.shot}", file=sys.stderr)
                return 2
            os.makedirs(os.path.dirname(target), exist_ok=True)
            shutil.copyfile(args.shot, target)
            print(f"эталон обновлён: {target} ({args.mode})")
            return 0
        if not os.path.isfile(target):
            print(f"screenshot-diff: эталона нет: {target}\n"
                  f"  создать: screenshot-diff.py --name {args.name} --shot {args.shot} "
                  f"--mode {args.mode} --update", file=sys.stderr)
            return 2
        baseline_file, current_file = target, args.shot
    else:
        if not args.baseline or not args.current:
            parser.error("нужны два файла (эталон и снимок) либо --name с --shot")
        baseline_file, current_file = args.baseline, args.current
    if not os.path.isfile(current_file):
        print(f"screenshot-diff: снимок не найден: {current_file}", file=sys.stderr)
        return 2

    try:
        from PIL import Image, ImageChops
    except ImportError:
        print("screenshot-diff: нужен Pillow (python3-pil)", file=sys.stderr)
        return 2
    try:
        baseline = Image.open(baseline_file).convert("RGB")
        current = Image.open(current_file).convert("RGB")
    except OSError as exc:
        print(f"screenshot-diff: картинка не открылась: {exc}", file=sys.stderr)
        return 2

    print(f"эталон: {baseline_file}")
    print(f"снимок: {current_file}")
    print(f"размеры: эталон {baseline.width}x{baseline.height}, "
          f"снимок {current.width}x{current.height}")
    if baseline.size != current.size:
        print("вердикт: размеры разные — кадр другой")
        return 1

    # Максимум по каналам, а не яркость: цветная рамка на тёмном фоне не
    # должна исчезать от усреднения.
    red, green, blue = ImageChops.difference(baseline, current).split()
    peak = ImageChops.lighter(ImageChops.lighter(red, green), blue)
    mask = peak.point(lambda value: 255 if value > args.threshold else 0)
    box = mask.getbbox()
    if box is None:
        print("изменено пикселей: 0 (0.00%)")
        print("вердикт: одинаково")
        return 0

    changed = mask.histogram()[255]
    total = baseline.width * baseline.height
    x0, y0, x1, y1 = box
    print(f"изменено пикселей: {changed} ({100.0 * changed / total:.2f}%)")
    print(f"область изменений: x={x0} y={y0} w={x1 - x0} h={y1 - y0}")
    if changed <= args.allow:
        print(f"вердикт: одинаково (в пределах допуска {args.allow} пикселей: "
              f"мигает курсор ввода)")
        return 0
    print(f"вердикт: сдвинулось (допуск {args.threshold})")
    if args.out:
        highlight = Image.composite(Image.new("RGB", current.size, (255, 0, 0)), current, mask)
        highlight.save(args.out)
        print(f"карта изменений: {args.out}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
