#!/usr/bin/env python3
"""Логика «глаз» и драйвера, которой не нужны ни окно, ни X-дисплей.

Проводка сценария (`drive-run.py`) и X-шаги (`xdotool`, `layout`) проверяются
живьём сценариями (`./run.sh --drive`, `./run.sh --drive-x11`), а здесь — то,
что можно проверить без окна: разбор сценария, разбор ответа сокета, эталоны
`tools/baselines/<режим>/<имя>.png`, ошибки X-шагов без дисплея и сборка
аргументов xdotool (подменённый запуск).

    python3 tests/tools/test-drive-tools.py
"""

import importlib.util
import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

TOOLS = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
                     "tools")


def load_tool(name, filename):
    spec = importlib.util.spec_from_file_location(name, os.path.join(TOOLS, filename))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


drive_client = load_tool("drive_client", "drive-client.py")
screenshot_diff = load_tool("screenshot_diff", "screenshot-diff.py")
drive_run = load_tool("drive_run", "drive-run.py")


class ScenarioParsing(unittest.TestCase):
    def write(self, text):
        handle = tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False,
                                             encoding="utf-8")
        handle.write(text)
        handle.close()
        self.addCleanup(os.unlink, handle.name)
        return handle.name

    def test_jsonl_with_comments(self):
        path = self.write('# комментарий\n\n{"cmd":"dump"}\n{"cmd":"wait","ms":10}\n')
        commands = drive_client.load_scenario(path)
        self.assertEqual([c["cmd"] for c in commands], ["dump", "wait"])

    def test_json_array(self):
        path = self.write('[{"cmd":"ping"}, {"cmd":"quit"}]')
        self.assertEqual(len(drive_client.load_scenario(path)), 2)

    def test_broken_json_names_the_line(self):
        path = self.write('{"cmd":"ping"}\n{не json}\n')
        with self.assertRaises(ValueError) as caught:
            drive_client.load_scenario(path)
        self.assertIn(":2:", str(caught.exception))

    def test_command_must_be_object(self):
        path = self.write('["dump"]\n')
        with self.assertRaises(ValueError):
            drive_client.load_scenario(path)


class RunWiring(unittest.TestCase):
    def test_shots_keep_their_allowance(self):
        commands = [{"cmd": "shot", "path": "/tmp/a.png"},
                    {"cmd": "shot", "path": "/tmp/b.png", "allow": 40},
                    {"cmd": "wait", "ms": 10}]
        self.assertEqual(drive_run.scenario_shots(commands), [("/tmp/a.png", 0),
                                                              ("/tmp/b.png", 40)])

    def test_state_files_are_separate_per_run(self):
        env = {}
        state = drive_run.fresh_state(env)
        self.addCleanup(__import__("shutil").rmtree, state, True)
        # Свои пути у всего состояния окна — иначе вкладки одного сценария
        # всплывают в кадре следующего.
        self.assertEqual(set(env), set(drive_run.STATE_FILES))
        self.assertTrue(all(path.startswith(state) for path in env.values()))
        self.assertTrue(os.path.isdir(env["CHUI_HISTORY_DIR"]))

    def test_explicit_env_wins(self):
        env = {"CHUI_AI_INI": "/мой/ai.ini"}
        state = drive_run.fresh_state(env)
        self.addCleanup(__import__("shutil").rmtree, state, True)
        self.assertEqual(env["CHUI_AI_INI"], "/мой/ai.ini")


class LocalSteps(unittest.TestCase):
    def test_without_display_says_where_it_works(self):
        with mock.patch.dict(os.environ, {}, clear=True):
            answer = drive_client.run_xdotool({"action": "key", "keys": "ctrl+a"})
        self.assertFalse(answer["ok"])
        self.assertIn("--drive-x11", answer["error"])

    def test_layout_without_display(self):
        with mock.patch.dict(os.environ, {}, clear=True):
            answer = drive_client.run_layout({"set": "ru"})
        self.assertFalse(answer["ok"])

    def test_unknown_xdotool_action(self):
        with mock.patch.dict(os.environ, {"DISPLAY": ":99"}):
            with mock.patch.object(drive_client, "_missing_tool", return_value=None), \
                    mock.patch.object(drive_client, "app_window", return_value="42"), \
                    mock.patch.object(drive_client, "_run",
                                      return_value=mock.Mock(returncode=0, stdout="", stderr="")):
                answer = drive_client.run_xdotool({"action": "полёт"})
        self.assertFalse(answer["ok"])
        self.assertIn("неизвестное действие", answer["error"])

    def test_unknown_local_step(self):
        self.assertFalse(drive_client.run_local({"cmd": "полёт"})["ok"])


screenshot_ocr = load_tool("screenshot_ocr", "screenshot-ocr.py")


class OcrCondition(unittest.TestCase):
    """Условие `ocr` у expect/waitFor: снимок делает окно, текст читает tesseract.

    Проверено без окна и без tesseract: подменены ответ сокета и распознавание,
    а сверяется то, что решает сам клиент — когда снимок элемента, а когда всего
    окна, как сравнивается текст и что попадает в ошибку.
    """

    def run_ocr(self, request, text="", error=None, socket_answer=None):
        shot_requests = []
        recipe = mock.Mock()
        recipe.recognize.return_value = (text, error)

        def fake_send(socket_path, command, timeout):
            shot_requests.append(command)
            if socket_answer is not None:
                return socket_answer
            return {"ok": True, "value": {"path": command.get("path", "")}}

        with mock.patch.object(drive_client, "send_command", side_effect=fake_send), \
                mock.patch.object(drive_client, "_ocr_module", return_value=recipe):
            answer = drive_client.run_command("/tmp/x.sock", request, 5)
        return answer, shot_requests, recipe

    def test_contains_is_default_and_case_insensitive(self):
        answer, shots, recipe = self.run_ocr(
            {"cmd": "expect", "ocr": "Файлы не правятся"},
            text="доступ работает: файлы не правятся.")
        self.assertTrue(answer["ok"], answer.get("error"))
        # Снимок всего окна: без name резать не на что.
        self.assertNotIn("name", shots[0])
        self.assertEqual(recipe.recognize.call_args[0][1:], ("rus+eng", "6"))

    def test_name_crops_the_shot_to_the_element(self):
        _, shots, _ = self.run_ocr({"cmd": "expect", "name": "pillMode", "ocr": "вопрос"},
                                   text="Вопрос")
        self.assertEqual(shots[0].get("name"), "pillMode")

    def test_lines_and_spaces_are_squeezed(self):
        # tesseract режет текст переносами как ему удобно: строка снимка и
        # искомая фраза сравниваются без разницы в пробелах.
        answer, _, _ = self.run_ocr({"cmd": "expect", "ocr": "нет открытых файлов"},
                                    text="Нет\nоткрытых   файлов\n")
        self.assertTrue(answer["ok"], answer.get("error"))

    def test_equals_whole_text_and_case(self):
        answer, _, _ = self.run_ocr({"cmd": "expect", "ocr": "Вопрос", "equals": True,
                                     "caseSensitive": True}, text="вопрос")
        self.assertFalse(answer["ok"])
        answer, _, _ = self.run_ocr({"cmd": "expect", "ocr": "Вопрос"}, text="вопрос")
        self.assertTrue(answer["ok"])

    def test_error_shows_what_was_recognized(self):
        answer, _, _ = self.run_ocr({"cmd": "expect", "ocr": "готово", "name": "pillMode"},
                                    text="Вопрос")
        self.assertFalse(answer["ok"])
        self.assertIn("«готово»", answer["error"])
        self.assertIn("pillMode", answer["error"])
        self.assertIn("Вопрос", answer["error"])

    def test_absent_inverts_the_condition(self):
        # Спрятанная сворачиванием строка: в дереве текст цел, а на кадре её нет.
        answer, _, _ = self.run_ocr({"cmd": "expect", "ocr": "int doubled", "absent": True},
                                    text="return 0;")
        self.assertTrue(answer["ok"], answer.get("error"))
        self.assertTrue(answer["value"]["absent"])

    def test_absent_fails_when_the_text_is_on_screen(self):
        answer, _, _ = self.run_ocr({"cmd": "expect", "ocr": "int doubled", "absent": True,
                                     "name": "codeEditor"}, text="int doubled = value * 2;")
        self.assertFalse(answer["ok"])
        self.assertIn("быть его там не должно", answer["error"])
        self.assertIn("codeEditor", answer["error"])

    def test_missing_tesseract_is_an_error_not_ok(self):
        answer, _, recipe = self.run_ocr({"cmd": "expect", "ocr": "что-то"},
                                         error="tesseract не найден в PATH")
        self.assertFalse(answer["ok"])
        self.assertIn("tesseract", answer["error"])
        recipe.recognize.assert_called_once()

    def test_failed_shot_stops_before_ocr(self):
        answer, _, recipe = self.run_ocr({"cmd": "expect", "ocr": "что-то"},
                                         socket_answer={"ok": False,
                                                        "error": "«pillKey» не виден"})
        self.assertFalse(answer["ok"])
        self.assertIn("снимок не сделан", answer["error"])
        recipe.recognize.assert_not_called()

    def test_waitfor_polls_until_timeout(self):
        # waitFor с ocr — тот же цикл ожидания: без совпадения упирается в
        # timeout и говорит, сколько ждал, а не молчит.
        answer, shots, _ = self.run_ocr(
            {"cmd": "waitFor", "ocr": "готово", "timeout": 200}, text="ещё нет")
        self.assertFalse(answer["ok"])
        self.assertGreaterEqual(len(shots), 2)
        self.assertIn("мс", answer["error"])
        self.assertIn("«готово»", answer["error"])

    def test_expect_without_ocr_stays_in_the_window(self):
        # Условие ocr — единственное, что клиент берёт на себя: обычный expect
        # идёт в сокет окна, как раньше.
        with mock.patch.object(drive_client, "send_command",
                               return_value={"ok": True, "value": {}}) as sent:
            drive_client.run_command("/tmp/x.sock",
                                     {"cmd": "expect", "name": "a", "prop": "text",
                                      "value": "x"}, 5)
        self.assertEqual(sent.call_args[0][1]["cmd"], "expect")

    def test_empty_ocr_is_a_parse_error(self):
        answer = drive_client.run_ocr("/tmp/x.sock", {"cmd": "expect", "ocr": "  "}, 5)
        self.assertFalse(answer["ok"])
        self.assertIn("нужен ocr", answer["error"])

    def test_ocr_tool_without_tesseract_says_so(self):
        with tempfile.NamedTemporaryFile(suffix=".png") as image, \
                mock.patch.object(screenshot_ocr.shutil, "which", return_value=None):
            text, error = screenshot_ocr.recognize(image.name)
        self.assertIsNone(text)
        self.assertIn("tesseract", error)
        self.assertIn("tesseract-ocr-rus", error)

    def test_ocr_tool_reads_the_file(self):
        with tempfile.NamedTemporaryFile(suffix=".png") as image:
            with mock.patch.object(screenshot_ocr.shutil, "which", return_value="/usr/bin/tesseract"), \
                    mock.patch.object(screenshot_ocr.subprocess, "run",
                                      return_value=mock.Mock(returncode=0, stdout="привет\n",
                                                             stderr="")) as ran:
                text, error = screenshot_ocr.recognize(image.name, "rus+eng", "7")
        self.assertIsNone(error)
        self.assertEqual(text, "привет")
        self.assertIn("--psm", ran.call_args[0][0])
        self.assertEqual(ran.call_args[0][0][-1], "7")


class PixelsAndDiff(unittest.TestCase):
    """Глаза по готовому кадру: сколько пикселей цвета и сдвинулось ли.

    Пиксели — для того, что рисует Canvas (направляющие отступов), его в дереве
    свойств нет; дифф — «до и после» двух снимков одного сценария.
    """

    def setUp(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest("нет Pillow")
        self.folder = tempfile.mkdtemp(prefix="chui-pixels-")
        self.addCleanup(__import__("shutil").rmtree, self.folder, True)
        self.Image = Image

    def shot(self, name, color, size=(20, 10)):
        path = os.path.join(self.folder, name)
        self.Image.new("RGB", size, color).save(path)
        return path

    def test_pixels_counts_only_that_color(self):
        # Тёмный фон и три пикселя-линии: считаем только свой цвет.
        path = os.path.join(self.folder, "guide.png")
        image = self.Image.new("RGB", (10, 10), (0x1e, 0x1e, 0x1e))
        for y in range(3):
            image.putpixel((2, y), (0x2f, 0x2f, 0x34))
        image.save(path)
        answer = drive_client.run_local({"cmd": "pixels", "path": path,
                                         "color": "#2f2f34", "tolerance": 0, "min": 3})
        self.assertTrue(answer["ok"], answer.get("error"))
        self.assertEqual(answer["value"]["count"], 3)

    def test_pixels_min_and_max_say_how_many(self):
        path = self.shot("dark.png", (0x1e, 0x1e, 0x1e))
        answer = drive_client.run_local({"cmd": "pixels", "path": path,
                                         "color": "#2f2f34", "min": 1})
        self.assertFalse(answer["ok"])
        self.assertIn("не меньше 1", answer["error"])
        answer = drive_client.run_local({"cmd": "pixels", "path": path,
                                         "color": "#1e1e1e", "max": 10})
        self.assertFalse(answer["ok"])
        self.assertIn("не больше 10", answer["error"])

    def test_pixels_wants_a_color_and_a_shot(self):
        path = self.shot("dark.png", (0, 0, 0))
        self.assertIn("нужен path", drive_client.run_local({"cmd": "pixels"})["error"])
        answer = drive_client.run_local({"cmd": "pixels", "path": path + ".нет",
                                         "color": "#2f2f34"})
        self.assertIn("снимка нет", answer["error"])
        answer = drive_client.run_local({"cmd": "pixels", "path": path, "color": "серый"})
        self.assertIn("color", answer["error"])

    def test_pixels_accepts_alpha_form(self):
        # #aarrggbb — цвет как его пишет Qt; альфа кадра уже сложена.
        path = self.shot("guide.png", (0x2f, 0x2f, 0x34))
        answer = drive_client.run_local({"cmd": "pixels", "path": path,
                                         "color": "#ff2f2f34", "tolerance": 0, "min": 200})
        self.assertTrue(answer["ok"], answer.get("error"))
        self.assertEqual(answer["value"]["color"], "#2f2f34")

    def test_pixels_tolerance_covers_antialiasing(self):
        path = self.shot("edge.png", (0x31, 0x31, 0x36))
        strict = drive_client.run_local({"cmd": "pixels", "path": path,
                                         "color": "#2f2f34", "tolerance": 0, "min": 1})
        self.assertFalse(strict["ok"])
        loose = drive_client.run_local({"cmd": "pixels", "path": path,
                                        "color": "#2f2f34", "tolerance": 8, "min": 1})
        self.assertTrue(loose["ok"], loose.get("error"))

    def test_diff_compares_two_shots(self):
        before = self.shot("before.png", (0x1e, 0x1e, 0x1e))
        same = self.shot("same.png", (0x1e, 0x1e, 0x1e))
        other = self.shot("other.png", (0xd4, 0xd4, 0xd4))
        answer = drive_client.run_local({"cmd": "diff", "before": before, "after": same})
        self.assertTrue(answer["ok"], answer.get("error"))
        self.assertEqual(answer["value"]["changed"], 0)
        answer = drive_client.run_local({"cmd": "diff", "before": before, "after": other,
                                         "allow": 40})
        self.assertFalse(answer["ok"])
        self.assertIn("разошлись", answer["error"])

    def test_diff_needs_both_shots(self):
        before = self.shot("before.png", (0, 0, 0))
        answer = drive_client.run_local({"cmd": "diff", "before": before})
        self.assertIn("before и after", answer["error"])
        answer = drive_client.run_local({"cmd": "diff", "before": before,
                                         "after": before + ".нет"})
        self.assertIn("снимка нет", answer["error"])


class FileStep(unittest.TestCase):
    """Шаг `file`: что приложение записало на диск (снимок сессии, файл после Ctrl+S)."""

    def setUp(self):
        self.folder = tempfile.mkdtemp(prefix="chui-file-")
        self.addCleanup(__import__("shutil").rmtree, self.folder, True)

    def write(self, text, name="session.json"):
        path = os.path.join(self.folder, name)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(text)
        return path

    def test_contains_and_absent(self):
        path = self.write('{"entries": []}')
        answer = drive_client.run_local({"cmd": "file", "path": path,
                                         "contains": '\"entries\": []'})
        self.assertTrue(answer["ok"], answer.get("error"))
        answer = drive_client.run_local({"cmd": "file", "path": path,
                                         "contains": "Поиск: needle", "absent": True})
        self.assertTrue(answer["ok"], answer.get("error"))
        self.assertTrue(answer["value"]["absent"])

    def test_found_when_absent_says_what_is_there(self):
        path = self.write('{"entries": [{"name": "Поиск: needle"}]}')
        answer = drive_client.run_local({"cmd": "file", "path": path,
                                         "contains": "Поиск: needle", "absent": True})
        self.assertFalse(answer["ok"])
        self.assertIn("есть «Поиск: needle»", answer["error"])
        self.assertIn("entries", answer["error"])

    def test_case_insensitive_by_default(self):
        path = self.write("Alpha One")
        answer = drive_client.run_local({"cmd": "file", "path": path,
                                         "contains": "alpha one"})
        self.assertTrue(answer["ok"], answer.get("error"))
        answer = drive_client.run_local({"cmd": "file", "path": path,
                                         "contains": "alpha one", "caseSensitive": True})
        self.assertFalse(answer["ok"])

    def test_needs_path_and_a_file(self):
        self.assertIn("нужен path", drive_client.run_local({"cmd": "file"})["error"])
        answer = drive_client.run_local({"cmd": "file",
                                         "path": os.path.join(self.folder, "нет.json"),
                                         "contains": "x"})
        self.assertIn("файла нет", answer["error"])

    def test_which_reads_the_run_state_file(self):
        # Файл состояния прогона лежит во временном каталоге проводки, и путь
        # к нему сценарию неоткуда знать: имя (`which`) находит его по окружению.
        path = self.write('{"entries": ["needle"]}', name="lsp.ini")
        saved = os.environ.get("CHUI_LSP_INI")
        os.environ["CHUI_LSP_INI"] = path
        self.addCleanup(lambda: os.environ.pop("CHUI_LSP_INI", None)
                        if saved is None else os.environ.__setitem__("CHUI_LSP_INI", saved))
        answer = drive_client.run_local({"cmd": "file", "which": "lsp",
                                         "contains": "needle"})
        self.assertTrue(answer["ok"], answer.get("error"))
        self.assertEqual(answer["value"]["path"], path)

    def test_unknown_which_names_the_known_ones(self):
        answer = drive_client.run_local({"cmd": "file", "which": "нет-такого"})
        self.assertFalse(answer["ok"])
        self.assertIn("неизвестный which", answer["error"])
        self.assertIn("find", answer["error"])

    def test_which_without_env_says_where_to_run(self):
        saved = os.environ.pop("CHUI_TREE_JSON", None)
        self.addCleanup(lambda: os.environ.__setitem__("CHUI_TREE_JSON", saved)
                        if saved is not None else None)
        answer = drive_client.run_local({"cmd": "file", "which": "tree"})
        self.assertFalse(answer["ok"])
        self.assertIn("CHUI_TREE_JSON", answer["error"])


class XdotoolArgs(unittest.TestCase):
    """Какие именно команды уходят xdotool — подменённым запуском."""

    def run_action(self, request, geometry=None):
        calls = []

        def fake_run(argv, env, timeout=60):
            calls.append(argv)
            if argv[1] == "getwindowgeometry":
                lines = "".join(f"{key}={value}\n" for key, value in
                                (geometry or {"X": 100, "Y": 50, "WIDTH": 1280, "HEIGHT": 800}).items())
                return mock.Mock(returncode=0, stdout=lines, stderr="")
            return mock.Mock(returncode=0, stdout="", stderr="")

        with mock.patch.dict(os.environ, {"DISPLAY": ":99", "CHUI_DRIVE_PID": "7"}), \
                mock.patch.object(drive_client, "_missing_tool", return_value=None), \
                mock.patch.object(drive_client, "app_window", return_value="42"), \
                mock.patch.object(drive_client, "_run", side_effect=fake_run):
            answer = drive_client.run_xdotool(request)
        return answer, [" ".join(call) for call in calls]

    def test_click_adds_window_origin(self):
        answer, calls = self.run_action({"action": "click", "point": [10, 20], "button": "right"})
        self.assertTrue(answer["ok"])
        # Координаты — в окне приложения: +100/+50 из геометрии окна.
        self.assertIn("xdotool mousemove 110 70", calls)
        self.assertIn("xdotool click --repeat 1 3", calls)
        self.assertEqual(calls[0], "xdotool windowfocus --sync 42")

    def test_absolute_skips_window_origin(self):
        _, calls = self.run_action({"action": "move", "point": [10, 20], "absolute": True})
        self.assertIn("xdotool mousemove 10 20", calls)

    def test_key_uses_clearmodifiers(self):
        answer, calls = self.run_action({"action": "key", "keys": "ctrl+Cyrillic_a"})
        self.assertTrue(answer["ok"])
        self.assertIn("xdotool key --clearmodifiers ctrl+Cyrillic_a", calls)

    def test_drag_is_press_moves_release(self):
        answer, calls = self.run_action({"action": "drag", "from": [0, 0], "to": [30, 0], "steps": 3})
        self.assertTrue(answer["ok"])
        joined = "\n".join(calls)
        self.assertIn("xdotool mousedown 1", joined)
        self.assertIn("xdotool mouseup 1", joined)
        self.assertEqual(sum("xdotool mousemove" in call for call in calls), 4)  # старт + 3 шага

    def test_window_geometry(self):
        answer, _ = self.run_action({"action": "window"})
        self.assertTrue(answer["ok"])
        self.assertEqual(answer["value"], {"id": 42, "x": 100, "y": 50, "w": 1280, "h": 800})

    def test_drag_from_foreign_window_to_named_target(self):
        # Бросок из чужого окна в элемент приложения: старт — в координатах
        # окна помощника (77), цель — точка из dump (300,400).
        calls = []

        def fake_run(argv, env, timeout=60):
            calls.append(argv)
            if argv[1] == "getwindowgeometry":
                return mock.Mock(returncode=0, stdout="X=0\nY=0\nWIDTH=190\nHEIGHT=120\n",
                                 stderr="")
            return mock.Mock(returncode=0, stdout="", stderr="")

        with mock.patch.dict(os.environ, {"DISPLAY": ":99", "CHUI_DRIVE_PID": "7"}), \
                mock.patch.object(drive_client, "_missing_tool", return_value=None), \
                mock.patch.object(drive_client, "app_window", return_value="42"), \
                mock.patch.object(drive_client, "wait_window", return_value="77") as waited, \
                mock.patch.object(drive_client, "_named_point",
                                  return_value=((300, 400), None)) as named, \
                mock.patch.object(drive_client, "_run", side_effect=fake_run):
            answer = drive_client.run_xdotool(
                {"action": "drag", "fromWindow": "chuiDragSource", "from": [90, 55],
                 "to": {"name": "treeDropArea"}, "steps": 3}, "/tmp/x.sock", 5)
        self.assertTrue(answer["ok"], answer.get("error"))
        waited.assert_called_once()
        self.assertEqual(named.call_args[0][4], "treeDropArea")
        self.assertEqual(named.call_args[0][3], "42")  # окно приложения — цель броска
        lines = [" ".join(call) for call in calls]
        self.assertIn("xdotool mousemove 90 55", lines)
        self.assertIn("xdotool mousemove 300 400", lines)
        self.assertEqual(answer["value"]["from"], [90, 55])
        self.assertEqual(answer["value"]["to"], [300, 400])

    def test_drag_from_missing_window_says_so(self):
        with mock.patch.dict(os.environ, {"DISPLAY": ":99", "CHUI_DRIVE_PID": "7"}), \
                mock.patch.object(drive_client, "_missing_tool", return_value=None), \
                mock.patch.object(drive_client, "app_window", return_value="42"), \
                mock.patch.object(drive_client, "wait_window", return_value=None), \
                mock.patch.object(drive_client, "_run",
                                  return_value=mock.Mock(returncode=0, stdout="", stderr="")):
            answer = drive_client.run_xdotool({"action": "drag", "fromWindow": "нет-такого",
                                               "from": [1, 2], "to": [3, 4]})
        self.assertFalse(answer["ok"])
        self.assertIn("окно-источник", answer["error"])


class ForeignWindowSteps(unittest.TestCase):
    """Чужое окно сценария: prepare, spawn/kill, точка элемента по имени."""

    def test_prepare_writes_files_and_dirs(self):
        with tempfile.TemporaryDirectory() as folder:
            project = os.path.join(folder, "project")
            target = os.path.join(folder, "source.txt")
            answer = drive_client.run_prepare({"dirs": [project],
                                               "files": {target: "строка из чужого окна\n"}})
            self.assertTrue(answer["ok"])
            self.assertEqual(answer["value"], {"dirs": 1, "files": 1, "generated": 0})
            self.assertTrue(os.path.isdir(project))
            with open(target, encoding="utf-8") as handle:
                self.assertEqual(handle.read(), "строка из чужого окна\n")

    def test_prepare_generate_repeats_line(self):
        # Файла на мегабайты в JSON не напишешь: строка повторяется lines раз —
        # на таком файле пачка вызовов считается заметное время.
        with tempfile.TemporaryDirectory() as folder:
            target = os.path.join(folder, "big.txt")
            answer = drive_client.run_prepare({"generate": [{"path": target, "lines": 5,
                                                            "text": "строка"}]})
            self.assertTrue(answer["ok"], answer.get("error"))
            self.assertEqual(answer["value"]["generated"], 1)
            with open(target, encoding="utf-8") as handle:
                self.assertEqual(handle.read(), "строка\n" * 5)

    def test_prepare_generate_needs_path(self):
        answer = drive_client.run_prepare({"generate": [{"lines": 3}]})
        self.assertFalse(answer["ok"])
        self.assertIn("path", answer["error"])

    def test_spawn_needs_name_and_program(self):
        with mock.patch.dict(os.environ, {"DISPLAY": ":99"}):
            self.assertFalse(drive_client.run_spawn({"argv": ["qml6"]})["ok"])
            self.assertFalse(drive_client.run_spawn({"name": "x", "argv": []})["ok"])
            missing = drive_client.run_spawn({"name": "x", "argv": ["программы-нет-такой"]})
        self.assertFalse(missing["ok"])
        self.assertIn("не установлен", missing["error"])

    def test_spawn_needs_display(self):
        with mock.patch.dict(os.environ, {}, clear=True):
            answer = drive_client.run_spawn({"name": "x", "argv": ["qml6"]})
        self.assertFalse(answer["ok"])
        self.assertIn("--drive-x11", answer["error"])

    def test_spawn_remembers_and_kill_stops(self):
        proc = mock.MagicMock()
        proc.poll.return_value = None
        with mock.patch.dict(os.environ, {"DISPLAY": ":99"}), \
                mock.patch.object(drive_client, "_missing_tool", return_value=None), \
                mock.patch.object(drive_client.subprocess, "Popen", return_value=proc) as popen:
            answer = drive_client.run_spawn({"name": "dragSource",
                                             "argv": ["qml6", "drag-source.qml"],
                                             "env": {"CHUI_X": "1"}})
            self.assertTrue(answer["ok"])
            self.assertEqual(answer["value"]["name"], "dragSource")
            self.assertEqual(popen.call_args[0][0], ["qml6", "drag-source.qml"])
            self.assertEqual(popen.call_args[1]["env"]["CHUI_X"], "1")
            killed = drive_client.run_kill({"name": "dragSource"})
        self.assertEqual(killed["value"]["killed"], ["dragSource"])
        proc.terminate.assert_called_once()
        # Второй раз — уже нечего гасить, и это сказано словами.
        self.assertFalse(drive_client.run_kill({"name": "dragSource"})["ok"])

    def test_named_point_adds_the_window_origin(self):
        dump = {"ok": True, "value": [
            {"name": "dup", "x": 420, "y": 300, "w": 20, "h": 20, "visible": False},
            {"name": "treeDropArea", "x": 0, "y": 40, "w": 258, "h": 700, "visible": True}]}
        with mock.patch.object(drive_client, "send_command", return_value=dump), \
                mock.patch.object(drive_client, "window_geometry",
                                  return_value={"X": 100, "Y": 50, "WIDTH": 1280, "HEIGHT": 800}):
            point, error = drive_client._named_point("/tmp/x.sock", 5,
                                                     {"DISPLAY": ":99"}, "42", "treeDropArea")
        self.assertIsNone(error)
        # Центр прямоугольника (129, 390) плюс положение окна (100, 50).
        self.assertEqual(point, (229, 440))

    def test_named_point_reports_missing_element(self):
        with mock.patch.object(drive_client, "send_command",
                               return_value={"ok": True, "value": []}):
            point, error = drive_client._named_point("/tmp/x.sock", 5, {}, "42", "нет-такого")
        self.assertIsNone(point)
        self.assertIn("не найден", error)


class SocketReply(unittest.TestCase):
    def test_empty_reply_is_error(self):
        with mock.patch.object(drive_client, "socket") as fake_socket:
            conn = mock.MagicMock()
            conn.recv.return_value = b""
            fake_socket.socket.return_value.__enter__.return_value = conn
            with mock.patch.object(drive_client.socket, "socket", return_value=conn), \
                    mock.patch.object(conn, "__enter__", return_value=conn):
                answer = drive_client.send_command("/tmp/нет.sock", {"cmd": "ping"}, 1)
        self.assertFalse(answer["ok"])
        self.assertIn("пустой ответ", answer["error"])


class Baselines(unittest.TestCase):
    """Эталон лежит по режиму: offscreen и Xvfb рисуют по-разному."""

    def test_mode_is_part_of_the_path(self):
        self.assertEqual(screenshot_diff.baseline_path("tools/baselines", "offscreen", "smoke"),
                         os.path.join("tools/baselines", "offscreen", "smoke.png"))
        self.assertNotEqual(screenshot_diff.baseline_path("tools/baselines", "x11", "smoke"),
                            screenshot_diff.baseline_path("tools/baselines", "offscreen", "smoke"))

    def test_update_and_compare(self):
        try:
            from PIL import Image, ImageDraw
        except ImportError:
            self.skipTest("нет Pillow")
        with tempfile.TemporaryDirectory() as folder:
            shot = os.path.join(folder, "shot.png")
            Image.new("RGB", (40, 30), (20, 20, 20)).save(shot)
            argv = ["screenshot-diff.py", "--name", "демо", "--shot", shot,
                    "--store", folder, "--mode", "offscreen"]
            with mock.patch.object(sys, "argv", argv + ["--update"]), \
                    redirect_stdout(io.StringIO()) as out:
                self.assertEqual(screenshot_diff.main(), 0)  # первый эталон
            self.assertIn("эталон обновлён", out.getvalue())
            self.assertTrue(os.path.isfile(os.path.join(folder, "offscreen", "демо.png")))

            with mock.patch.object(sys, "argv", argv), redirect_stdout(io.StringIO()):
                self.assertEqual(screenshot_diff.main(), 0)  # тот же кадр — одинаково

            changed = os.path.join(folder, "changed.png")
            image = Image.new("RGB", (40, 30), (20, 20, 20))
            ImageDraw.Draw(image).rectangle([5, 5, 15, 10], fill=(255, 0, 0))
            image.save(changed)
            with mock.patch.object(sys, "argv", ["screenshot-diff.py", "--name", "демо", "--shot",
                                                 changed, "--store", folder, "--mode",
                                                 "offscreen"]), \
                    redirect_stdout(io.StringIO()) as out:
                self.assertEqual(screenshot_diff.main(), 1)  # сдвинулось
            self.assertIn("сдвинулось", out.getvalue())

            with mock.patch.object(sys, "argv", ["screenshot-diff.py", "--name", "нет-такого",
                                                 "--shot", shot, "--store", folder, "--mode",
                                                 "x11"]), redirect_stderr(io.StringIO()) as err:
                self.assertEqual(screenshot_diff.main(), 2)  # режим другой — эталона нет
            self.assertIn("эталона нет", err.getvalue())


if __name__ == "__main__":
    unittest.main(verbosity=2)
