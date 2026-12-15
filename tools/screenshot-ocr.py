#!/usr/bin/env python3
"""Текст со скриншота драйвера: OCR через tesseract (языки rus+eng).

«Глаза» драйвера — вторая половина осмотра: снимок окна (`shot` в WindowDriver
сохраняет PNG) читается OCR'ом, чтобы ревизия вида не была только «глазами
человека».

    python3 tools/screenshot-ocr.py /tmp/shot.png
    python3 tools/screenshot-ocr.py --lang rus+eng --psm 6 /tmp/shot.png
    python3 tools/screenshot-ocr.py --crop 0,0,1280,44 /tmp/shot.png

--crop x,y,w,h — распознать только прямоугольник (шапку, строку статуса).
Тот же разбор зовёт `expect`/`waitFor` с условием `ocr` (`tools/drive-client.py`):
Canvas-текст (значок, пилюля доступа) в дереве элементов не читается, а на
снимке элемента (`shot` с `name`) — читается.
OCR внешний: нужен tesseract в PATH (пакеты tesseract-ocr и tesseract-ocr-rus);
без него — ошибка словами и код 2. Печатает распознанный текст.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile


def recognize(image, lang="rus+eng", psm="6", crop=None):
    """Текст с картинки. Возвращает (текст, ошибка): ошибка — словами.

    Ошибка не исключением: её печатает и CLI, и шаг сценария, а глотать
    исключение в сценарии значило бы «ok» там, где ничего не распознано.
    """
    tesseract = shutil.which("tesseract")
    if not tesseract:
        return None, ("tesseract не найден в PATH — поставьте tesseract-ocr "
                      "и tesseract-ocr-rus (OCR в проект не встроен)")
    if not os.path.isfile(image):
        return None, f"нет файла {image}"

    source = image
    temporary_path = None
    if crop:
        try:
            from PIL import Image
        except ImportError:
            return None, "для --crop нужен Pillow (python3-pil)"
        try:
            x, y, width, height = (int(value) for value in crop.split(","))
            cropped = Image.open(image).crop((x, y, x + width, y + height))
            with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as temporary:
                temporary_path = temporary.name
            cropped.save(temporary_path)
            source = temporary_path
        except (ValueError, OSError) as exc:
            return None, f"--crop {crop}: {exc}"

    try:
        result = subprocess.run(
            [tesseract, source, "stdout", "-l", lang, "--psm", str(psm)],
            capture_output=True, text=True)
    finally:
        if temporary_path:
            os.unlink(temporary_path)

    if result.returncode != 0:
        detail = result.stderr.strip() or f"tesseract вышел с кодом {result.returncode}"
        return None, detail
    return result.stdout.rstrip("\n"), None


def main():
    parser = argparse.ArgumentParser(
        description="OCR скриншота драйвера: tesseract, по умолчанию rus+eng.")
    parser.add_argument("image", help="PNG-снимок окна (shot драйвера)")
    parser.add_argument("--lang", default="rus+eng", help="языки tesseract (по умолчанию rus+eng)")
    parser.add_argument("--psm", default="6", help="режим сегментации tesseract (по умолчанию 6)")
    parser.add_argument("--crop", help="x,y,w,h — распознать только этот прямоугольник")
    args = parser.parse_args()

    text, error = recognize(args.image, args.lang, args.psm, args.crop)
    if error:
        print(f"screenshot-ocr: {error}", file=sys.stderr)
        return 2
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
