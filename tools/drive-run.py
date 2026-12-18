#!/usr/bin/env python3
"""Проводка драйвера окна: поднять окно, прогнать сценарий, погасить.

То, что раньше было блоком `--drive` в run.sh, вынесено сюда: тем же кодом
гоняет сценарий и ctest (`chui_drive_smoke`), не пересобирая проект из теста.

    python3 tools/drive-run.py --app build/chui_smoke --root . \\
        --scenario tools/scenarios/smoke.jsonl            # offscreen
    python3 tools/drive-run.py --app build/chui_smoke --root . \\
        --scenario tools/scenarios/layout-ru.jsonl --mode x11 --display :99

Режимы:
    offscreen — QT_QPA_PLATFORM=offscreen, дисплей не нужен (по умолчанию);
    x11       — настоящий X: свой Xvfb на `--display` (по умолчанию :99), если
                дисплей ещё не поднят, и QT_QPA_PLATFORM=xcb. Wayland из
                окружения выключается: иначе Qt уходит в wayland и окна в X нет
                (проверено: с WAYLAND_DISPLAY в сессии xvfb-run давал wayland).

Дисплей и pid окна уходят клиенту (CHUI_DRIVE_DISPLAY, CHUI_DRIVE_PID,
CHUI_DRIVE_MODE): по ним шаги `xdotool`/`layout` находят окно и X.

`--compare ИМЯ` после успешного сценария сверяет последний кадр `shot` с
эталоном tools/baselines/<режим>/ИМЯ.png (tools/screenshot-diff.py);
`--update-baseline ИМЯ` кладёт кадр на место эталона.

Код возврата: 0 — сценарий прошёл (и кадр совпал), 1 — шаг сценария или
сверка не прошла, 2 — не удалось поднять окно/дисплей.
"""

import argparse
import importlib.util
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
CLIENT = os.path.join(HERE, "drive-client.py")
DIFF = os.path.join(HERE, "screenshot-diff.py")


def load_client():
    """tools/drive-client.py как модуль: имя файла с дефисом не импортируется."""
    spec = importlib.util.spec_from_file_location("drive_client", CLIENT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def display_alive(display):
    if not shutil.which("xdpyinfo"):
        return False
    proc = subprocess.run(["xdpyinfo", "-display", display],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return proc.returncode == 0


def start_xvfb(display, size="1280x800x24"):
    """Поднять Xvfb на дисплее. Возвращает процесс или (None, ошибка)."""
    if not shutil.which("Xvfb"):
        return None, "Xvfb не установлен: sudo apt install xvfb"
    proc = subprocess.Popen(["Xvfb", display, "-screen", "0", size, "-nolisten", "tcp"],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(100):
        if proc.poll() is not None:
            return None, f"Xvfb на {display} завершился (код {proc.returncode})"
        if display_alive(display):
            return proc, None
        time.sleep(0.1)
    proc.terminate()
    return None, f"Xvfb на {display} не поднялся за 10 с"


def scenario_shots(commands):
    shots = []
    for command in commands:
        if str(command.get("cmd", "")).strip().lower() == "shot" and command.get("path"):
            # allow — допуск эталона в пикселях (мигающий курсор ввода); его
            # пишут рядом с shot, которому он нужен.
            shots.append((str(command["path"]), int(command.get("allow", 0))))
    return shots


def focus_window(env):
    """Отдать окну фокус ввода в X — работа оконного менеджера, которого в Xvfb нет.

    Без фокуса Qt считает окно неактивным: клавиши, посланные драйвером
    (QTest), тогда не доходят до Popup — Escape не закрывает лист, хотя в
    offscreen закрывает. Настоящий X-фокус включается один раз на старте.
    """
    client = load_client()
    window = None
    for _ in range(50):
        window = client.app_window(env)
        if window:
            break
        time.sleep(0.1)
    if not window:
        print("drive-run: окно приложения в X не найдено — шаги xdotool и фокус "
              "не сработают", file=sys.stderr)
        return False
    if not shutil.which("xdotool"):
        return False
    proc = subprocess.run(["xdotool", "windowfocus", "--sync", window], env=env,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return proc.returncode == 0


# Файлы состояния окна: на каждый прогон свои. Иначе сценарий, открывший
# файл (layout-ru), оставляет вкладку в снимке сессии, и следующий прогон
# (smoke) снимает кадр уже с ней — эталон расходится на 9% пикселей.
STATE_FILES = {
    "CHUI_HISTORY_DIR": "history",
    "CHUI_AI_INI": "ai.ini",
    "CHUI_LSP_INI": "lsp.ini",
    "CHUI_PYTHON_INI": "python.ini",
    "CHUI_EDITOR_INI": "editor.ini",
    "CHUI_TERMINAL_INI": "terminal.ini",
    "CHUI_LAYOUT_INI": "layout.ini",
    "CHUI_FIND_JSON": "find.json",
    "CHUI_SESSION_JSON": "session.json",
    "CHUI_TREE_JSON": "tree.json",
}


def fresh_state(env):
    """Свой каталог состояния на прогон; заданное снаружи не трогаем."""
    state = tempfile.mkdtemp(prefix="chui-drive-state-")
    for name, relative in STATE_FILES.items():
        if env.get(name):
            continue
        env[name] = os.path.join(state, relative)
    os.makedirs(env["CHUI_HISTORY_DIR"], exist_ok=True)
    return state


def main():
    parser = argparse.ArgumentParser(
        description="Поднять окно драйвера, прогнать сценарий и погасить его.")
    parser.add_argument("--app", required=True, help="бинарник с драйвером (chui_smoke)")
    parser.add_argument("--root", default=".", help="корень проекта — аргумент chui_smoke")
    parser.add_argument("--scenario", required=True, help="файл сценария")
    parser.add_argument("--mode", choices=("offscreen", "x11"), default="offscreen")
    parser.add_argument("--display", default=":99", help="X-дисплей для режима x11")
    parser.add_argument("--log", default="", help="куда писать вывод приложения")
    parser.add_argument("--socket", default="", help="путь сокета (по умолчанию свой в /tmp)")
    parser.add_argument("--timeout", type=float, default=120.0,
                        help="сколько ждать ответ на одну команду, с")
    parser.add_argument("--compare", default="",
                        help="имя эталона: сверить последний кадр после сценария")
    parser.add_argument("--update-baseline", default="",
                        help="имя эталона: положить последний кадр на место эталона")
    args = parser.parse_args()

    if not os.path.isfile(args.app):
        print(f"drive-run: нет приложения: {args.app} (собрать: cmake --build build "
              f"--target chui_smoke)", file=sys.stderr)
        return 2
    if not os.path.isfile(args.scenario):
        print(f"drive-run: сценарий не найден: {args.scenario}", file=sys.stderr)
        return 2
    try:
        commands = load_client().load_scenario(args.scenario)
    except ValueError as exc:
        print(f"drive-run: сценарий не прочитан: {exc}", file=sys.stderr)
        return 2

    app = os.path.abspath(args.app)
    root = os.path.abspath(args.root)
    # Корень проекта создаётся, если его ещё нет: сценарию с чужим проектом
    # (бросок файла извне) нужна пустая папка, а не папка репозитория.
    os.makedirs(root, exist_ok=True)
    log_path = os.path.abspath(args.log or os.path.join(os.path.dirname(app), "drive.log"))
    socket_path = args.socket or f"/tmp/chui-drive-{os.getpid()}.sock"
    if os.path.exists(socket_path):
        os.unlink(socket_path)

    env = dict(os.environ)
    state_dir = fresh_state(env)
    xvfb = None
    display = ""
    if args.mode == "x11":
        display = args.display or ":99"
        if not display_alive(display):
            xvfb, error = start_xvfb(display)
            if error:
                print(f"drive-run: {error}", file=sys.stderr)
                return 2
        env["DISPLAY"] = display
        env["QT_QPA_PLATFORM"] = "xcb"
        env.pop("WAYLAND_DISPLAY", None)
        env["CHUI_DRIVE_DISPLAY"] = display
    else:
        env["QT_QPA_PLATFORM"] = "offscreen"
        # Дисплея у offscreen нет вовсе — и у шагов сценария тоже: иначе
        # `spawn` помощника ушёл бы в X сессии человека, а `xdotool` искал бы
        # там окно приложения, которого в X нет.
        env.pop("CHUI_DRIVE_DISPLAY", None)
        env.pop("DISPLAY", None)
    env["CHUI_DRIVE_MODE"] = args.mode

    os.makedirs(os.path.dirname(log_path), exist_ok=True)
    log = open(log_path, "w", encoding="utf-8")
    print(f"==> окно ({args.mode}{', ' + display if display else ''}), лог: {log_path}",
          flush=True)
    app_proc = subprocess.Popen([app, root, "--driver", socket_path],
                                cwd=os.path.dirname(app), env=env,
                                stdout=log, stderr=subprocess.STDOUT,
                                start_new_session=True)
    # По этим переменным клиент находит окно среди X-окон (шаги xdotool).
    env["CHUI_DRIVE_PID"] = str(app_proc.pid)
    env["CHUI_DRIVE_WINDOW"] = "chui_iDE"
    os.environ["CHUI_DRIVE_PID"] = env["CHUI_DRIVE_PID"]
    os.environ["CHUI_DRIVE_WINDOW"] = env["CHUI_DRIVE_WINDOW"]

    def stop_app():
        nonlocal app_proc, xvfb
        if app_proc and app_proc.poll() is None:
            # Гасим тем же входом, что и сценарий: quit по сокету, затем SIGTERM.
            try:
                load_client().send_command(socket_path, {"cmd": "quit"}, 5)
            except OSError:
                pass
            for _ in range(30):
                if app_proc.poll() is not None:
                    break
                time.sleep(0.1)
            if app_proc.poll() is None:
                try:
                    os.killpg(app_proc.pid, signal.SIGTERM)
                except OSError:
                    pass
                try:
                    app_proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    try:
                        os.killpg(app_proc.pid, signal.SIGKILL)
                    except OSError:
                        pass
        if xvfb and xvfb.poll() is None:
            xvfb.terminate()
            try:
                xvfb.wait(timeout=5)
            except subprocess.TimeoutExpired:
                xvfb.kill()
            xvfb = None
        if os.path.exists(socket_path):
            os.unlink(socket_path)
        shutil.rmtree(state_dir, ignore_errors=True)
        log.close()

    rc = 0
    try:
        ready = False
        # Сокет появляется только после загрузки QML: ждём файл, а не спим.
        for _ in range(300):
            if os.path.exists(socket_path):
                ready = True
                break
            if app_proc.poll() is not None:
                break
            time.sleep(0.1)
        if not ready:
            print(f"drive-run: драйвер не поднялся (лог: {log_path})", file=sys.stderr)
            print("".join(open(log_path, encoding="utf-8", errors="replace").readlines()[-20:]),
                  file=sys.stderr)
            return 2

        client_env = dict(env)
        if args.mode == "x11":
            focus_window(client_env)
        client_proc = subprocess.run(
            [sys.executable, CLIENT, "--socket", socket_path, "--scenario", args.scenario,
             "--timeout", str(args.timeout)], env=client_env)
        rc = client_proc.returncode
        if rc != 0:
            print(f"==> сценарий не прошёл: {args.scenario} (лог приложения: {log_path})",
                  file=sys.stderr)
            tail = open(log_path, encoding="utf-8", errors="replace").readlines()[-30:]
            print("".join(tail), file=sys.stderr)
            return rc

        print(f"==> сценарий прошёл: {args.scenario} (лог приложения: {log_path})", flush=True)

        baseline_name = args.update_baseline or args.compare
        if baseline_name:
            shots = scenario_shots(commands)
            if not shots:
                print("drive-run: в сценарии нет ни одного shot — сверять нечего",
                      file=sys.stderr)
                return 2
            shot, allow = shots[-1]
            diff_args = [sys.executable, DIFF, "--name", baseline_name, "--shot", shot,
                         "--mode", args.mode]
            if allow:
                diff_args += ["--allow", str(allow)]
            if args.update_baseline:
                diff_args.append("--update")
            diff_proc = subprocess.run(diff_args, env=client_env)
            rc = diff_proc.returncode
            if rc != 0:
                print(f"==> кадр не совпал с эталоном «{baseline_name}» ({args.mode}): {shot}",
                      file=sys.stderr)
        return rc
    finally:
        stop_app()


if __name__ == "__main__":
    sys.exit(main())
