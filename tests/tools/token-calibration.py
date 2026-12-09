#!/usr/bin/env python3
"""Живой замер обвязки запроса и сверка оценки токенов с prompt_tokens сервера.

Зачем: `ChatUsage::estimateTokens` считает только текст, а сервер берёт сверх
него обвязку — роль сообщения, наличие `tools` и каждый инструмент в схеме.
Числа, снятые этим скриптом на `deepseek-flash`, стоят константами в
`ContextBudget` (`kRequestOverhead`, `kToolsBase`, `kToolOverhead`); при смене
провайдера или модели их стоит перемерить здесь, а не подбирать в коде.

    DEEPSEEK_API_KEY=sk-... python3 tests/tools/token-calibration.py

Скрипт повторяет `estimateTokens` по весам из `src/ai/ChatUsage.cpp`, иначе
сравнивать живой prompt с оценкой нечем. max_tokens=1 — платим копейки,
нужен только usage.
"""

import json
import os
import urllib.error
import urllib.request

KEY = os.environ.get("DEEPSEEK_API_KEY", "")
URL = os.environ.get("CHUI_AI_BASE_URL", "https://api.deepseek.com/v1").rstrip("/") \
    + "/chat/completions"
MODEL = os.environ.get("CHUI_AI_MODEL", "deepseek-flash")

# Веса из src/ai/ChatUsage.cpp, промилле токена на символ серии.
W = dict(latin_run=848, latin_char=3, latin_char_over8=142, wide_run=683, wide_char=296,
         wide_char_over8=5, digit_run=1594, digit_char=152, punct_run=695, punct_char=51,
         space_run=1093, space_char=21, newline=798)
# Константы из src/ai/ContextBudget.h.
REQUEST_OVERHEAD = 30
MESSAGE_OVERHEAD = 4
TOOLS_BASE = 200
TOOL_OVERHEAD = 13
TOOL_CALL_OVERHEAD = 6
TOOL_RESULT_OVERHEAD = 4


# Серии из одного и того же символа (padding, разделитель): своя цена по живому
# замеру на DeepSeek — см. kRepeat* в src/ai/ChatUsage.cpp.
REPEAT_FROM = 9
REPEAT_PUNCT_FROM = 64
REPEAT = dict(lat=125, wide=1000, digit=334, punct=16)


def kind(ch):
    if ch == "\n":
        return "nl"
    if ch.isspace():
        return "sp"
    if ch.isalpha():
        return "lat" if ord(ch) < 128 else "wide"
    if ch.isdigit():
        return "digit"
    return "punct"


def estimate(text):
    promille = 0
    i, n = 0, len(text)
    while i < n:
        k = kind(text[i])
        i += 1
        length = 1
        while i < n and text[i] != "\n" and kind(text[i]) == k:
            i += 1
            length += 1
        # Один и тот же символ подряд — не слово: цена группы, а не словарные веса.
        if length >= (REPEAT_PUNCT_FROM if k == "punct" else REPEAT_FROM) \
                and k in REPEAT and len(set(text[i - length:i])) == 1:
            promille += REPEAT[k] * length
            continue
        over8 = max(0, length - 8)
        if k == "lat":
            promille += W["latin_run"] + W["latin_char"] * length + W["latin_char_over8"] * over8
        elif k == "wide":
            promille += W["wide_run"] + W["wide_char"] * length + W["wide_char_over8"] * over8
        elif k == "digit":
            promille += W["digit_run"] + W["digit_char"] * length
        elif k == "punct":
            promille += W["punct_run"] + W["punct_char"] * length
        elif k == "sp" and length >= 2:
            promille += W["space_run"] + W["space_char"] * length
        elif k == "nl":
            promille += W["newline"]
    return 0 if promille == 0 else (promille * 102 + 50000) // 100000


def message_tokens(m):
    tokens = MESSAGE_OVERHEAD + estimate(m.get("content") or "")
    for call in m.get("tool_calls") or []:
        # id вызова сервер пишет в запрос дважды — здесь и в tool_call_id
        # ответа; без него шаг с вызовом занижался на 13% (362 против 318).
        tokens += estimate(call.get("id") or "")
        function = call.get("function") or {}
        tokens += estimate(function.get("name") or "") \
            + estimate(function.get("arguments") or "") + TOOL_CALL_OVERHEAD
    if m.get("tool_call_id"):
        tokens += estimate(m["tool_call_id"]) + TOOL_RESULT_OVERHEAD
    return tokens


def estimate_request(messages, tools=None):
    tokens = REQUEST_OVERHEAD + sum(message_tokens(m) for m in messages)
    if tools:
        tokens += estimate(json.dumps(tools, separators=(",", ":"), ensure_ascii=False)) \
            + TOOLS_BASE + TOOL_OVERHEAD * len(tools)
    return tokens


def ask(messages, tools=None):
    body = {"model": MODEL, "messages": messages, "max_tokens": 1, "stream": False}
    if tools:
        body["tools"] = tools
    request = urllib.request.Request(
        URL, data=json.dumps(body).encode(),
        headers={"Content-Type": "application/json", "Authorization": "Bearer " + KEY})
    with urllib.request.urlopen(request, timeout=120) as reply:
        return json.load(reply)["usage"]["prompt_tokens"]


def ask_message(messages, tools):
    """Ответ целиком — чтобы взять из него настоящий tool_call."""
    request = urllib.request.Request(
        URL, data=json.dumps({"model": MODEL, "messages": messages, "tools": tools,
                              "max_tokens": 300}).encode(),
        headers={"Content-Type": "application/json", "Authorization": "Bearer " + KEY})
    with urllib.request.urlopen(request, timeout=120) as reply:
        return json.load(reply)["choices"][0]["message"]


def tool(i, description, args=0):
    properties = {f"arg{j}": {"type": "string", "description": "Аргумент вызова."}
                  for j in range(args)}
    return {"type": "function", "function": {
        "name": f"read_file_{i}", "description": description,
        "parameters": {"type": "object", "properties": properties, "required": []}}}


SHORT = "Читает файл проекта по пути с диска."
LONG = ("Читает файл проекта по пути с диска и отдаёт текст с номерами строк. "
        "Диапазон строк задаётся числами start_line и end_line, шапка ответа "
        "называет, откуда продолжать, если файл не влез в потолок вывода.")


def main():
    if not KEY:
        raise SystemExit("нужен DEEPSEEK_API_KEY")

    # Обвязка: одно короткое сообщение против десяти и одна схема против девятнадцати.
    one = [{"role": "user", "content": "2+2?"}]
    many = one + [{"role": "user", "content": "ok"} for _ in range(10)]
    print(f"запрос из одного сообщения: {ask(one)} токенов (текст ≈{estimate('2+2?')})")
    print(f"одиннадцать таких же:       {ask(many)} "
          f"(обвязка на сообщение ≈{(ask(many) - ask(one)) / 10 - estimate('ok'):.1f})")

    cases = [
        ("одна короткая схема", one, [tool(0, SHORT)]),
        ("одна длинная", one, [tool(0, LONG)]),
        ("шесть аргументов", one, [tool(0, LONG, 6)]),
        ("двенадцать инструментов", one, [tool(i, LONG, 3) for i in range(12)]),
        ("девятнадцать", one, [tool(i, LONG, 3) for i in range(19)]),
    ]
    # Ход с tool-ответом собирается из настоящего вызова: вызов, придуманный
    # руками (свой id), сервер отвергает 400 «reasoning_content must be passed
    # back» — проверено живьём, сообщение об ошибке врёт про причину.
    listing = [tool(0, "Список файлов каталога.")]
    listing[0]["function"]["name"] = "list_dir"
    request = one + [{"role": "user", "content": "Вызови list_dir для текущего каталога."}]
    call = ask_message(request, listing)
    if call and call.get("tool_calls"):
        pair = [{"role": "assistant", "content": call.get("content") or "",
                 "tool_calls": call["tool_calls"]},
                {"role": "tool", "tool_call_id": call["tool_calls"][0]["id"],
                 "content": "src\nqml\ntests\nREADME.md"}]
        cases.append(("ход с tool-ответом", request + pair, listing))
        # Второй такой же ход — прямая цена шага с инструментом: разница между
        # точками не зависит от базы и обвязки схемы. Дублируется пара, а не
        # весь запрос: иначе в дельту попал бы второй user и preamble ответа.
        cases.append(("два хода", request + pair + pair, listing))

    # Длинная однородная серия: у неё своя цена (8 символов латиницы на токен),
    # и живой счёт здесь тоже нужен — оценка завышала её на 18%, а сжатие
    # срабатывало на такой файл раньше срока.
    cases.append(("серия 4000 x", [{"role": "user", "content": "x" * 4000}], None))

    print("\nоценка против живого prompt_tokens:")
    for label, messages, tools in cases:
        live = ask(messages, tools)
        guess = estimate_request(messages, tools)
        print(f"  {label:24s} живой={live:5d} оценка={guess:5d} "
              f"ошибка={100 * (guess - live) // live:+3d}%")


if __name__ == "__main__":
    main()
