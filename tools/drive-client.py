#!/usr/bin/env python3
"""Тонкий CLI-клиент драйвера окна chui_iDE (src/app/WindowDriver).

Окно слушает локальный сокет, поднятый запуском `./run.sh --drive <сценарий>`
(он же собирает chui_smoke и гасит окно после сценария). Клиент шлёт по одной
JSON-команде на строку и читает ответ `{ok, value, error}`:

    python3 tools/drive-client.py --socket /tmp/chui.sock '{"cmd":"dump"}'
    python3 tools/drive-client.py --socket /tmp/chui.sock --scenario tools/scenarios/smoke.jsonl
    CHUI_DRIVE_SOCKET=/tmp/chui.sock python3 tools/drive-client.py --scenario s.jsonl

Сценарий — JSON-массив команд либо по одной JSON-команде в строке; пустые
строки и строки с `#` пропускаются. Первая же ошибка (`ok:false`) останавливает
сценарий и даёт код возврата 1. Команды и их поля — в WindowDriver::dispatch.

Условие `ocr` у `expect`/`waitFor` тоже выполняется здесь: снимок делает окно
(`shot`, с `name` — один элемент), а текст с него читает tesseract
(`tools/screenshot-ocr.py`). Нужно для того, что в дереве не лежит: значок
`PillIcon` рисуется Canvas'ом, его текста в свойствах нет:

    {"cmd":"expect","name":"pillKey","ocr":"подтверждение"}
    {"cmd":"waitFor","ocr":"готово","timeout":3000}

`equals: true` — текст целиком, по умолчанию — подстрока; переводы строк и
пробелы сжимаются, регистр не важен (если не `caseSensitive: true`). Условие
`name` сужает снимок до элемента, а `"absent": true` переворачивает условие:
текста на снимке быть не должно (спрятанная сворачиванием строка видна
глазу, а не дереву: в TextEdit её текст есть всегда).

Три шага смотрят на то, чего в окне не видно: два — на кадр (Pillow,
`python3-pil`), третий — в файл на диске:

    {"cmd":"pixels","path":"…png","color":"#2f2f34","min":200}
                                   — сколько пикселей цвета `color` (допуск
                                     `tolerance`, по умолчанию 8) на снимке: так
                                     спрашивается то, что рисует Canvas
                                     (направляющие отступов), а в дереве его нет
    {"cmd":"diff","before":"a.png","after":"b.png","allow":40}
                                   — кадр до и кадр после: сдвинулось ли
                                     (тот же попиксельный дифф, что у эталонов)
    {"cmd":"file","path":"…json","contains":"текст","absent":true}
                                   — что лежит в файле: снимок сессии,
                                     файл после Ctrl+S в буфере правок;
                                     без path — снимок сессии сценария
                                     (путь — CHUI_SESSION_JSON), а с
                                     `which` — файл состояния прогона по
                                     имени: find, ai, lsp, editor, python,
                                     terminal, tree, session (путь — из
                                     CHUI_*_INI / CHUI_*_JSON)

Два шага выполняются не в приложении, а здесь — им нужен настоящий X-дисплей
(режим `./run.sh --drive-x11 <сценарий>`, свой Xvfb):

    {"cmd":"layout","set":"ru"}    — раскладка ОС (setxkbmap -layout ru);
                                     без set — прочитать текущую (setxkbmap -query)
    {"cmd":"xdotool","action":"key","keys":"ctrl+Cyrillic_a"}
                                   — настоящая клавиатура и мышь через XTEST:
                                     key (имя/hex-keysym, напр. «ctrl+0x6c1»),
                                     type (text), move, click, drag, wheel,
                                     focus, window (геометрия окна приложения)

Координаты у xdotool — в окне приложения (как у `click` драйвера), если не
сказано `"absolute": true`. Дисплей берётся из CHUI_DRIVE_DISPLAY (его ставит
проводка tools/drive-run.py), иначе из DISPLAY; окно приложения ищется по
CHUI_DRIVE_PID, затем по заголовку CHUI_DRIVE_WINDOW (по умолчанию chui_iDE).
"""

import argparse
import importlib.util
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))

# Шаги, которые клиент выполняет сам: приложению они не нужны и не видны.
LOCAL_COMMANDS = ("xdotool", "layout", "prepare", "spawn", "kill", "pixels", "diff", "file")

# Запущенные помощники (чужое окно сценария): имя → (процесс, лог).
_SPAWNED = {}

BUTTONS = {"left": 1, "middle": 2, "right": 3, "wheelup": 4, "wheeldown": 5}


def send_command(socket_path, request, timeout):
    """Одна команда — одна строка JSON, один ответ — одна строка JSON."""
    payload = json.dumps(request, ensure_ascii=False).encode("utf-8") + b"\n"
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as conn:
        conn.settimeout(timeout)
        conn.connect(socket_path)
        conn.sendall(payload)
        data = b""
        while b"\n" not in data:
            chunk = conn.recv(1 << 16)
            if not chunk:
                break
            data += chunk
    line = data.split(b"\n", 1)[0].decode("utf-8", "replace")
    if not line.strip():
        return {"ok": False, "error": "пустой ответ сокета"}
    try:
        return json.loads(line)
    except json.JSONDecodeError as exc:
        return {"ok": False, "error": f"ответ не JSON: {exc}: {line[:200]}"}


def load_scenario(path):
    with open(path, encoding="utf-8") as handle:
        text = handle.read()
    if text.lstrip().startswith("["):
        commands = json.loads(text)
    else:
        commands = []
        for number, raw in enumerate(text.splitlines(), 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            try:
                commands.append(json.loads(line))
            except json.JSONDecodeError as exc:
                raise ValueError(f"{path}:{number}: не JSON: {exc}") from exc
    for number, command in enumerate(commands, 1):
        if not isinstance(command, dict):
            raise ValueError(f"{path}: команда #{number} — не JSON-объект")
    return commands


# ── Шаги на стороне клиента: настоящий X-дисплей ─────────────────────────────

def _fail(error):
    return {"ok": False, "error": error}


def _ok(value=None):
    return {"ok": True, "value": value}


def _display_env():
    """Окружение для X-инструментов: дисплей проводки, а не случайный из сессии."""
    env = dict(os.environ)
    display = env.get("CHUI_DRIVE_DISPLAY") or env.get("DISPLAY", "")
    if not display:
        return None, ("нет X-дисплея: шаг работает только с настоящим дисплеем — "
                      "./run.sh --drive-x11 <сценарий>")
    env["DISPLAY"] = display
    return env, None


def _missing_tool(name, hint):
    if shutil.which(name):
        return None
    return f"{name} не установлен: {hint}"


def _run(argv, env, timeout=60):
    return subprocess.run(argv, env=env, capture_output=True, text=True, timeout=timeout)


def _tool_error(proc, what):
    detail = (proc.stderr or proc.stdout or "").strip().splitlines()
    tail = detail[-1] if detail else f"код {proc.returncode}"
    return f"{what}: {tail}"


def window_geometry(env, window):
    proc = _run(["xdotool", "getwindowgeometry", "--shell", window], env)
    values = {}
    for line in proc.stdout.splitlines():
        key, sep, value = line.partition("=")
        if sep and value.strip().lstrip("-").isdigit():
            values[key.strip()] = int(value)
    return values


def app_window(env, title=None):
    """id окна приложения: самое крупное окно среди найденных.

    По pid — если X его знает, иначе по заголовку (без оконного менеджера
    _NET_WM_PID у окна может не быть). Из нескольких кандидатов нужно именно
    главное окно: Qt рядом держит служебные — 1×1 «chui_iDE» и владельца
    буфера обмена, — и поиск отдаёт их наравне с настоящим.

    title — чужое окно (помощник, из которого тянут файл): тогда только
    заголовок/класс, без pid приложения.
    """
    queries = []
    pid = "" if title else os.environ.get("CHUI_DRIVE_PID", "")
    title = title or os.environ.get("CHUI_DRIVE_WINDOW", "chui_iDE")
    if pid:
        queries += [["search", "--pid", pid], ["search", "--onlyvisible", "--pid", pid]]
    # --name без --onlyvisible не находит главное окно: заголовок у него в
    # _NET_WM_NAME, а поиск по WM_NAME отдаёт только служебные окна Qt.
    queries += [["search", "--class", title], ["search", "--onlyvisible", "--class", title],
                ["search", "--name", title]]
    best, best_area = None, -1
    seen = set()
    for query in queries:
        proc = _run(["xdotool", *query], env)
        if proc.returncode != 0:
            continue
        for line in proc.stdout.splitlines():
            window = line.strip()
            if not window.isdigit() or window in seen:
                continue
            seen.add(window)
            geometry = window_geometry(env, window)
            area = geometry.get("WIDTH", 0) * geometry.get("HEIGHT", 0)
            if area > best_area:
                best, best_area = window, area
    return best


def wait_window(env, title, timeout=10.0):
    """Чужое окно по заголовку: ждём, пока помощник его покажет."""
    deadline = time.monotonic() + max(0.0, timeout)
    while True:
        window = app_window(env, title)
        if window:
            return window
        if time.monotonic() >= deadline:
            return None
        time.sleep(0.1)


def _named_point(socket_path, timeout, env, window, name):
    """Точка элемента приложения в координатах экрана.

    Прямоугольник знает только окно (`dump`), а xdotool живёт в координатах
    экрана: складываем центр с положением окна. Иначе бросок в дерево зависел бы
    от вёрстки, вбитой в сценарий числом.
    """
    if not socket_path:
        return None, "нужен сокет: цель по имени ищет окно"
    answer = send_command(socket_path, {"cmd": "dump"}, timeout)
    if not answer.get("ok"):
        return None, f"dump: {answer.get('error', '')}"
    found = [item for item in answer.get("value") or [] if item.get("name") == name]
    if not found:
        return None, f"«{name}» не найден в сцене"
    # Видимый — тот, что видит человек: старые делегаты остаются в дереве.
    visible = [item for item in found if item.get("visible")]
    item = (visible or found)[-1]
    geometry = window_geometry(env, window)
    x = geometry.get("X", 0) + int(round(item.get("x", 0) + item.get("w", 0) / 2))
    y = geometry.get("Y", 0) + int(round(item.get("y", 0) + item.get("h", 0) / 2))
    return (x, y), None


def _read_point(request, env, window, key="point"):
    """Точка в окне приложения: [x, y] или {x, y}; absolute — координаты экрана."""
    value = request.get(key)
    if value is None and key == "point":
        value = [request.get("x"), request.get("y")]
    if isinstance(value, dict):
        value = [value.get("x"), value.get("y")]
    if not isinstance(value, (list, tuple)) or len(value) < 2:
        return None, "нужна точка [x, y] (или x и y)"
    try:
        x, y = int(round(float(value[0]))), int(round(float(value[1])))
    except (TypeError, ValueError):
        return None, "точка не числа"
    if request.get("absolute"):
        return (x, y), None
    geometry = window_geometry(env, window)
    return (x + geometry.get("X", 0), y + geometry.get("Y", 0)), None


def _button(value):
    if isinstance(value, int):
        return value
    return BUTTONS.get(str(value or "left").strip().lower(), 1)


def run_xdotool(request, socket_path="", timeout=120.0):
    env, error = _display_env()
    if error:
        return _fail(error)
    missing = _missing_tool("xdotool", "sudo apt install xdotool")
    if missing:
        return _fail(missing)
    action = str(request.get("action", "")).strip().lower()
    title = os.environ.get("CHUI_DRIVE_WINDOW", "chui_iDE")
    window = app_window(env)

    if action == "window":
        if not window:
            return _fail(f"окно приложения не найдено в X (искал «{title}»)")
        geometry = window_geometry(env, window)
        return _ok({"id": int(window), "x": geometry.get("X", 0), "y": geometry.get("Y", 0),
                    "w": geometry.get("WIDTH", 0), "h": geometry.get("HEIGHT", 0)})
    if not window:
        return _fail(f"окно приложения не найдено в X (искал «{title}»): "
                     "сценарий с xdotool идёт только под ./run.sh --drive-x11")
    if request.get("focus", True) is not False:
        # Без оконного менеджера фокус ввода в X ставит только клиент: иначе
        # XTEST-клавиши уходят в корневое окно и до приложения не доходят.
        _run(["xdotool", "windowfocus", "--sync", window], env)

    if action == "focus":
        return _ok({"window": int(window)})

    if action in ("key", "keypress"):
        keys = request.get("keys", request.get("key", ""))
        if isinstance(keys, (list, tuple)):
            keys = " ".join(str(item) for item in keys)
        if not str(keys).strip():
            return _fail("нужен keys: «ctrl+Cyrillic_a», «ctrl+0x6c1», «Escape»")
        argv = ["xdotool", "key", "--clearmodifiers"]
        delay = request.get("delay")
        if delay is not None:
            argv += ["--delay", str(int(delay))]
        argv.append(str(keys))
        proc = _run(argv, env)
        if proc.returncode != 0:
            return _fail(_tool_error(proc, f"xdotool key «{keys}»"))
        return _ok({"keys": str(keys), "window": int(window)})

    if action == "type":
        text = str(request.get("text", ""))
        if not text:
            return _fail("нужен text")
        delay = int(request.get("delay", 20))
        proc = _run(["xdotool", "type", "--clearmodifiers", "--delay", str(delay), "--", text], env)
        if proc.returncode != 0:
            return _fail(_tool_error(proc, "xdotool type"))
        return _ok({"typed": len(text), "window": int(window)})

    if action in ("move", "mousemove"):
        point, error = _read_point(request, env, window)
        if error:
            return _fail(error)
        proc = _run(["xdotool", "mousemove", str(point[0]), str(point[1])], env)
        if proc.returncode != 0:
            return _fail(_tool_error(proc, "xdotool mousemove"))
        return _ok({"x": point[0], "y": point[1]})

    if action == "click":
        point, error = _read_point(request, env, window)
        if error:
            return _fail(error)
        button = _button(request.get("button"))
        count = int(request.get("count", 1))
        proc = _run(["xdotool", "mousemove", str(point[0]), str(point[1])], env)
        if proc.returncode == 0:
            proc = _run(["xdotool", "click", "--repeat", str(max(1, count)), str(button)], env)
        if proc.returncode != 0:
            return _fail(_tool_error(proc, "xdotool click"))
        return _ok({"x": point[0], "y": point[1], "button": button})

    if action == "drag":
        # Источник — своё окно или чужое: `fromWindow` — заголовок/класс
        # помощника, из которого тянут (файловый менеджер, drag-source.qml).
        source = window
        foreign = request.get("fromWindow")
        if foreign:
            source = wait_window(env, str(foreign),
                                float(request.get("windowTimeout", 10)))
            if not source:
                return _fail(f"окно-источник «{foreign}» не найдено в X")
        start, error = _read_point(request, env, source, "from")
        if error:
            return _fail(f"from: {error}")
        # Цель — точкой или именем элемента приложения: прямоугольник знает
        # только окно (`dump`), а xdotool живёт в координатах экрана.
        target = request.get("to")
        if isinstance(target, dict) and target.get("name"):
            end, error = _named_point(socket_path, timeout, env, window, str(target["name"]))
        else:
            end, error = _read_point(request, env, window, "to")
        if error:
            return _fail(f"to: {error}")
        button = _button(request.get("button"))
        steps = max(1, min(int(request.get("steps", 10)), 200))
        pause = max(0.0, float(request.get("pause", 0.02)))
        proc = _run(["xdotool", "mousemove", str(start[0]), str(start[1])], env)
        if proc.returncode == 0:
            proc = _run(["xdotool", "mousedown", str(button)], env)
        for step in range(1, steps + 1):
            if proc.returncode != 0:
                break
            x = start[0] + (end[0] - start[0]) * step // steps
            y = start[1] + (end[1] - start[1]) * step // steps
            proc = _run(["xdotool", "mousemove", str(x), str(y)], env)
            time.sleep(pause)
        if proc.returncode == 0:
            proc = _run(["xdotool", "mouseup", str(button)], env)
        if proc.returncode != 0:
            return _fail(_tool_error(proc, "xdotool drag"))
        return _ok({"from": list(start), "to": list(end), "steps": steps})

    if action == "wheel":
        point, error = _read_point(request, env, window)
        if error:
            return _fail(error)
        direction = str(request.get("direction", "down")).lower()
        button = 4 if direction in ("up", "4") else 5
        times = max(1, min(int(request.get("times", 1)), 100))
        proc = _run(["xdotool", "mousemove", str(point[0]), str(point[1])], env)
        if proc.returncode == 0:
            proc = _run(["xdotool", "click", "--repeat", str(times), str(button)], env)
        if proc.returncode != 0:
            return _fail(_tool_error(proc, "xdotool wheel"))
        return _ok({"x": point[0], "y": point[1], "direction": direction, "times": times})

    return _fail("неизвестное действие xdotool: нужно key/type/move/click/drag/wheel/focus/window")


def run_layout(request):
    """Раскладка ОС в X: `set` — поставить (setxkbmap -layout), иначе прочитать."""
    env, error = _display_env()
    if error:
        return _fail(error)
    missing = _missing_tool("setxkbmap", "sudo apt install x11-xkb-utils")
    if missing:
        return _fail(missing)
    layout = str(request.get("set", request.get("layout", ""))).strip()
    if layout:
        proc = _run(["setxkbmap", "-layout", layout], env)
        if proc.returncode != 0:
            return _fail(_tool_error(proc, "setxkbmap"))
    proc = _run(["setxkbmap", "-query"], env)
    if proc.returncode != 0:
        return _fail(_tool_error(proc, "setxkbmap -query"))
    current = ""
    for line in proc.stdout.splitlines():
        if line.startswith("layout:"):
            current = line.partition(":")[2].strip()
    if layout and layout.split(",")[0] != current.split(",")[0]:
        return _fail(f"раскладка не встала: просили «{layout}», в X «{current}»")
    return _ok({"layout": current, "display": env["DISPLAY"]})


def run_prepare(request):
    """Файлы и папки сценария до его начала: свой корень проекта и то, что тянут.

    `generate` — файлы, которых не написать в JSON: строка `text` повторяется
    `lines` раз. Такой файл нужен затем, что read_file читает его целиком, и на
    большом файле пачка вызовов считается заметное время — только тогда строку
    статуса «read_file +2 · параллельно» видно на экране, а не мелькает.
    """
    for folder in request.get("dirs") or []:
        os.makedirs(str(folder), exist_ok=True)
    for path, text in (request.get("files") or {}).items():
        os.makedirs(os.path.dirname(str(path)) or ".", exist_ok=True)
        with open(str(path), "w", encoding="utf-8") as handle:
            handle.write(str(text))
    generated = 0
    for entry in request.get("generate") or []:
        path = str(entry.get("path", ""))
        if not path:
            return _fail("у generate нужен path")
        lines = int(entry.get("lines", 0))
        text = str(entry.get("text", "строка"))
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        with open(path, "w", encoding="utf-8") as handle:
            # Кусочками: строка на файл целиком при миллионе строк — лишняя копия
            # в памяти у клиента.
            while lines > 0:
                take = min(lines, 4096)
                handle.write((text + "\n") * take)
                lines -= take
        generated += 1
    return _ok({"dirs": len(request.get("dirs") or []),
                "files": len(request.get("files") or {}),
                "generated": generated})


def run_spawn(request):
    """Чужое окно в том же X: запускаем программу и помним её по имени.

    Имя потом называет `kill`, а окно ищется по заголовку (`window` в самом
    шаге xdotool: `fromWindow`). Процесс живёт до конца сценария.
    """
    env, error = _display_env()
    if error:
        return _fail(error)
    name = str(request.get("name", "")).strip()
    if not name:
        return _fail("нужен name: по нему же kill")
    argv = request.get("argv")
    if not isinstance(argv, (list, tuple)) or not argv:
        return _fail("нужен argv: [программа, аргументы…]")
    argv = [str(item) for item in argv]
    missing = _missing_tool(argv[0], "поставьте программу или поправьте argv")
    if missing:
        return _fail(missing)
    child_env = dict(env)
    for key, value in (request.get("env") or {}).items():
        child_env[str(key)] = str(value)
    log = open(os.devnull, "w")
    proc = subprocess.Popen(argv, env=child_env, stdout=log, stderr=subprocess.STDOUT,
                            start_new_session=True)
    _SPAWNED[name] = (proc, log)
    return _ok({"name": name, "pid": proc.pid})


def run_kill(request):
    """Погасить помощника по имени (и все, если name не задан)."""
    name = str(request.get("name", "")).strip()
    names = [name] if name else list(_SPAWNED)
    killed = []
    for key in names:
        found = _SPAWNED.pop(key, None)
        if not found:
            continue
        proc, log = found
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
        log.close()
        killed.append(key)
    if name and not killed:
        return _fail(f"помощник «{name}» не запускался")
    return _ok({"killed": killed})


def _hex_color(text):
    """#rrggbb или #aarrggbb → (r, g, b); None — не цвет."""
    value = str(text).strip()
    if value.startswith("#"):
        value = value[1:]
    if len(value) == 8:
        # #aarrggbb: кадр уже сложён, альфа на нём не проверяется.
        value = value[2:]
    if len(value) != 6:
        return None
    try:
        return tuple(int(value[index:index + 2], 16) for index in (0, 2, 4))
    except ValueError:
        return None


def run_pixels(request):
    """Сколько пикселей цвета `color` на снимке (`shot`) — глаза для Canvas.

    Направляющие отступов и значки рисуются холстом: в дереве свойств их нет,
    а цвет и количество видны на кадре. `tolerance` — допуск на канал
    (по умолчанию 8: сглаживание и полупрозрачные края), `min`/`max` — сколько
    пикселей ждём; без них шаг только отвечает числом.
    """
    path = str(request.get("path", ""))
    if not path:
        return _fail("нужен path — снимок, сделанный шагом shot")
    if not os.path.isfile(path):
        return _fail(f"снимка нет: {path}")
    color = _hex_color(request.get("color", ""))
    if color is None:
        return _fail(f"color: ждём #rrggbb или #aarrggbb, а не «{request.get('color', '')}»")
    tolerance = max(0, int(request.get("tolerance", 8)))
    try:
        from PIL import Image, ImageChops
    except ImportError:
        return _fail("нужен Pillow (python3-pil)")
    try:
        image = Image.open(path).convert("RGB")
    except OSError as exc:
        return _fail(f"картинка не открылась: {exc}")
    # Максимум по каналам, как у screenshot-diff: полутон канала — не тот цвет.
    red, green, blue = ImageChops.difference(
        image, Image.new("RGB", image.size, color)).split()
    peak = ImageChops.lighter(ImageChops.lighter(red, green), blue)
    mask = peak.point(lambda value: 255 if value <= tolerance else 0)
    count = mask.histogram()[255]
    value = {"path": path, "color": "#%02x%02x%02x" % color, "count": count,
             "width": image.width, "height": image.height}
    if "min" in request and count < int(request["min"]):
        return _fail(f"пикселей {value['color']} (±{tolerance}): {count}, "
                     f"а ждали не меньше {int(request['min'])} — {path}")
    if "max" in request and count > int(request["max"]):
        return _fail(f"пикселей {value['color']} (±{tolerance}): {count}, "
                     f"а ждали не больше {int(request['max'])} — {path}")
    return _ok(value)


def run_diff(request):
    """Кадр до и кадр после: сдвинулось ли (tools/screenshot-diff.py).

    Тот же попиксельный дифф, что сверяет эталоны: «свернулось и развернулось
    без следов» — это одинаковый кадр до и после, а не число в свойстве.
    """
    before = str(request.get("before", ""))
    after = str(request.get("after", ""))
    if not before or not after:
        return _fail("нужны before и after — два снимка шага shot")
    for path in (before, after):
        if not os.path.isfile(path):
            return _fail(f"снимка нет: {path}")
    argv = [sys.executable, os.path.join(HERE, "screenshot-diff.py"), before, after,
            "--threshold", str(int(request.get("threshold", 8))),
            "--allow", str(int(request.get("allow", 0)))]
    proc = _run(argv, dict(os.environ), timeout=60)
    lines = [line for line in (proc.stdout or "").splitlines() if line.strip()]
    changed = 0
    for line in lines:
        if line.startswith("изменено пикселей:"):
            try:
                changed = int(line.split()[2])
            except (IndexError, ValueError):
                pass
    if proc.returncode != 0:
        verdict = lines[-1] if lines else _tool_error(proc, "дифф")
        return _fail(f"кадры разошлись: {verdict}")
    return _ok({"changed": changed, "verdict": lines[-1] if lines else ""})


WHICH_ENV = {
    "find": "CHUI_FIND_JSON",
    "ai": "CHUI_AI_INI",
    "lsp": "CHUI_LSP_INI",
    "editor": "CHUI_EDITOR_INI",
    "python": "CHUI_PYTHON_INI",
    "terminal": "CHUI_TERMINAL_INI",
    "session": "CHUI_SESSION_JSON",
    "tree": "CHUI_TREE_JSON",
}


def run_file(request):
    """Что лежит в файле — то, что приложение записало на диск.

    Экрану этого не видно: снимок сессии (вкладка буфера правок туда не
    попадает) и файл после Ctrl+S в буфере. `contains` — подстрока (регистр не
    важен, как у ocr и find), `absent: true` — её быть не должно.

    `which` — файл состояния прогона по имени (find, ai, lsp, editor, python,
    terminal, session, tree): путь к нему на каждый прогон свой и живёт во
    временном каталоге проводки, сценарию его знать неоткуда.
    """
    # Без path — снимок сессии сценария: путь к нему знает только проводка
    # (CHUI_SESSION_JSON), а спрашивают именно его.
    path = str(request.get("path", "") or "")
    if not path:
        which = str(request.get("which", "")).strip().lower()
        if which:
            env_name = WHICH_ENV.get(which)
            if not env_name:
                return _fail(f"неизвестный which: {which} (" + " | ".join(WHICH_ENV) + ")")
            path = os.environ.get(env_name, "")
            if not path:
                return _fail(f"which={which}: в окружении нет {env_name} "
                             "(сценарий запускается проводкой tools/drive-run.py?)")
        else:
            path = os.environ.get("CHUI_SESSION_JSON", "")
    if not path:
        return _fail("нужен path или which — файл, который читаем "
                     "(или CHUI_SESSION_JSON в окружении)")
    if not os.path.isfile(path):
        return _fail(f"файла нет: {path}")
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            text = handle.read()
    except OSError as exc:
        return _fail(f"файл не прочитался: {exc}")
    value = {"path": path, "bytes": len(text.encode("utf-8"))}
    if "contains" in request:
        needle = str(request["contains"])
        case_sensitive = bool(request.get("caseSensitive", False))
        haystack = text if case_sensitive else text.lower()
        found = (needle if case_sensitive else needle.lower()) in haystack
        absent = bool(request.get("absent", False))
        if found == absent:
            what = "есть" if absent else "не нашлось"
            shown = " ".join(text.split())[:200]
            return _fail(f"в файле {path} {what} «{needle}»; начало файла: «{shown}»")
        value["contains"] = needle
        value["absent"] = absent
    return _ok(value)


def run_local(command, socket_path="", timeout=120.0):
    name = str(command.get("cmd", "")).strip().lower()
    if name == "xdotool":
        return run_xdotool(command, socket_path, timeout)
    if name == "layout":
        return run_layout(command)
    if name == "prepare":
        return run_prepare(command)
    if name == "spawn":
        return run_spawn(command)
    if name == "kill":
        return run_kill(command)
    if name == "pixels":
        return run_pixels(command)
    if name == "diff":
        return run_diff(command)
    if name == "file":
        return run_file(command)
    return _fail(f"неизвестный локальный шаг: {name}")


def _ocr_module():
    """tools/screenshot-ocr.py как модуль: имя файла с дефисом не импортируется."""
    spec = importlib.util.spec_from_file_location(
        "screenshot_ocr", os.path.join(HERE, "screenshot-ocr.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _normalized(text, case_sensitive):
    """Пробелы и переводы строк сжаты: tesseract режет текст по-своему."""
    squeezed = " ".join(str(text).split())
    return squeezed if case_sensitive else squeezed.lower()


def ocr_text(socket_path, request, timeout, recipe):
    """Текст снимка: всего окна или элемента `name`. Возвращает (текст, ошибка)."""
    folder = tempfile.mkdtemp(prefix="chui-drive-ocr-")
    try:
        path = os.path.join(folder, "shot.png")
        shot = {"cmd": "shot", "path": path}
        if request.get("name"):
            shot["name"] = request["name"]
        answer = send_command(socket_path, shot, timeout)
        if not answer.get("ok"):
            return None, f"снимок не сделан: {answer.get('error', '')}"
        return recipe.recognize(path, str(request.get("lang", "rus+eng")),
                                str(request.get("psm", "6")))
    finally:
        shutil.rmtree(folder, ignore_errors=True)


def run_ocr(socket_path, request, timeout):
    """Условие `ocr` у expect/waitFor: текст на снимке (Canvas в дерево не попал).

    `absent: true` переворачивает условие — этого текста на снимке быть не
    должно: спрятанную сворачиванием строку в дереве не отличить (TextEdit
    помнит весь текст), а глазом видно, что её нет.

    `waitFor` тот же цикл, что у окна: снимок и OCR раз в 150 мс до `timeout`.
    """
    needle = str(request.get("ocr", ""))
    if not needle.strip():
        return _fail("нужен ocr: текст, который должен быть виден на снимке")
    waiting = str(request.get("cmd", "")).strip().lower() == "waitfor"
    limit = max(0, int(request.get("timeout", 3000 if waiting else 0))) if waiting else 0
    case_sensitive = bool(request.get("caseSensitive", False))
    equals = bool(request.get("equals", False))
    absent = bool(request.get("absent", False))
    wanted = _normalized(needle, case_sensitive)
    recipe = _ocr_module()
    started = time.monotonic()
    seen = ""
    while True:
        text, error = ocr_text(socket_path, request, timeout, recipe)
        if error:
            return _fail(error)
        seen = text
        haystack = _normalized(text, case_sensitive)
        found = (haystack == wanted) if equals else (wanted in haystack)
        if found != absent:
            return _ok({"ocr": needle, "absent": absent, "text": text,
                        "elapsed": int((time.monotonic() - started) * 1000)})
        if (time.monotonic() - started) * 1000 >= limit:
            break
        time.sleep(0.15)
    shown = _normalized(seen, True)[:400]
    where = f" на снимке «{request['name']}»" if request.get("name") else ""
    waited = f", ждал {int((time.monotonic() - started) * 1000)} мс" if waiting else ""
    if absent:
        return _fail(f"ocr: «{needle}» на снимке есть{where}{waited}, "
                     f"а быть его там не должно; распознано: «{shown}»")
    return _fail(f"ocr: «{needle}» не найден{where}{waited}; распознано: «{shown}»")


def run_command(socket_path, command, timeout):
    """Шаг сценария: локальный — своим кодом, остальные — в сокет окна."""
    name = str(command.get("cmd", "")).strip().lower()
    if name in LOCAL_COMMANDS:
        return run_local(command, socket_path, timeout)
    # expect/waitFor с ocr — не про свойства в дереве, а про текст на экране.
    if name in ("expect", "waitfor") and "ocr" in command:
        return run_ocr(socket_path, command, timeout)
    return send_command(socket_path, command, timeout)


def main():
    parser = argparse.ArgumentParser(
        description="Клиент драйвера окна chui_iDE: JSON-команды в локальный сокет.")
    parser.add_argument("--socket", default=os.environ.get("CHUI_DRIVE_SOCKET", ""),
                        help="путь сокета драйвера (или CHUI_DRIVE_SOCKET)")
    parser.add_argument("--scenario", help="файл сценария: JSON-массив или JSON-строки")
    parser.add_argument("--timeout", type=float, default=120.0,
                        help="сколько ждать ответ на одну команду, с (по умолчанию 120)")
    parser.add_argument("--pretty", action="store_true", help="печатать ответ с отступами")
    parser.add_argument("command", nargs="?",
                        help="одна команда JSON-строкой, например '{\"cmd\":\"dump\"}'")
    args = parser.parse_args()

    if not args.scenario and not args.command:
        print("drive-client: нужен --scenario или команда JSON-строкой", file=sys.stderr)
        return 2

    def show(answer):
        if args.pretty:
            print(json.dumps(answer, ensure_ascii=False, indent=2))
        else:
            print(json.dumps(answer, ensure_ascii=False))

    if args.scenario:
        try:
            commands = load_scenario(args.scenario)
        except (OSError, ValueError) as exc:
            print(f"drive-client: сценарий не прочитан: {exc}", file=sys.stderr)
            return 2
        for index, command in enumerate(commands, 1):
            label = command.get("cmd", "?")
            local = str(label).strip().lower() in LOCAL_COMMANDS
            if not local and not args.socket:
                print("drive-client: нужен --socket или CHUI_DRIVE_SOCKET", file=sys.stderr)
                return 2
            try:
                answer = run_command(args.socket, command, args.timeout)
            except (OSError, subprocess.SubprocessError) as exc:
                print(f"drive-client: шаг #{index} ({label}): {exc}", file=sys.stderr)
                return 2
            print(f"#{index} {label}: ", end="")
            if args.pretty:
                print()
                show(answer)
            else:
                show(answer)
            sys.stdout.flush()
            if not answer.get("ok"):
                print(f"drive-client: сценарий остановлен на шаге #{index}: "
                      f"{answer.get('error', '')}", file=sys.stderr)
                return 1
        return 0

    try:
        command = json.loads(args.command)
    except json.JSONDecodeError as exc:
        print(f"drive-client: команда не JSON: {exc}", file=sys.stderr)
        return 2
    if str(command.get("cmd", "")).strip().lower() in LOCAL_COMMANDS:
        answer = run_local(command)
        show(answer)
        return 0 if answer.get("ok") else 1
    if not args.socket:
        print("drive-client: нужен --socket или CHUI_DRIVE_SOCKET", file=sys.stderr)
        return 2
    try:
        answer = run_command(args.socket, command, args.timeout)
    except OSError as exc:
        print(f"drive-client: сокет {args.socket}: {exc}", file=sys.stderr)
        return 2
    show(answer)
    return 0 if answer.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())
