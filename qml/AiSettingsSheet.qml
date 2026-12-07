import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Настройки AI-провайдера: ключ, база, модель, размышления, лимиты.
// Правки живут в черновике и уходят в ChatController (а тот — в ai.ini)
// только по кнопке «Сохранить»: ключ не пишется на каждый символ.
AppDialog {
    id: sheet

    title: "Настройки AI"
    acceptText: "Сохранить"
    implicitWidth: 470

    property string draftKey: ""
    property string draftBase: ""
    property string draftModel: ""
    property int draftMaxTokens: 0
    property real draftTemperature: -1
    // Понимает ли модель картинки. Черновик, как и остальные поля: уходит
    // в ChatController только по «Сохранить».
    property bool draftVision: false
    // Тумблер трогали руками. Нетронутый не сохраняется: иначе «Сохранить»
    // затирало бы флаг, выставленный по ответу /models.
    property bool draftVisionTouched: false

    // Список моделей меняется: живой /models отдаёт deepseek-flash и
    // deepseek-v4-pro — эти два запасных, настоящие
    // подтягивает «Проверить» (GET /models).
    readonly property var modelPresets: ["deepseek-flash", "deepseek-v4-pro"]

    readonly property bool deepSeek: draftBase.indexOf("deepseek.com") >= 0
    // Режим размышлений = отдельный id модели. Признак спрашиваем у C++
    // (AiSettings::isReasoningModel через ChatController): своя регулярка
    // расходилась с пилюлей композера на o3-mini — галочка включала, пилюля гасла.
    readonly property bool reasoner: ChatController.isReasoningModel(draftModel)

    // Кандидат на reasoning-модель среди известных имён: серверные важнее пресетов.
    // Признак режима тот же, что у reasoner, — проверка из C++.
    function reasoningCandidate() {
        const all = ChatController.availableModels.length > 0
                    ? ChatController.availableModels : modelPresets;
        for (let i = 0; i < all.length; ++i) {
            if (ChatController.isReasoningModel(String(all[i])))
                return all[i];
        }
        return "";
    }

    readonly property bool reasoningAvailable: reasoningCandidate().length > 0

    // Плотность ленты: раньше была пилюлей композера, теперь — редкая
    // настройка вида. Сохраняется сразу: черновик тут ни к чему.
    readonly property var densityOptions: [
        { key: "compact", title: "Плотная" },
        { key: "balanced", title: "Обычная" },
        { key: "detailed", title: "Подробная" }
    ]

    function reload() {
        draftKey = ChatController.apiKey;
        draftBase = ChatController.baseUrl;
        draftModel = ChatController.modelName;
        draftMaxTokens = ChatController.maxTokens;
        draftTemperature = ChatController.temperature;
        draftVision = ChatController.vision;
        draftVisionTouched = false;
        ChatController.setSettingsNote("");

        // Список моделей ещё не знаем — спрашиваем /models, чтобы не показывать
        // выдуманные id. Без ключа/базы спрашивать нечего.
        if (ChatController.availableModels.length === 0
                && draftBase.length > 0 && draftKey.length > 0)
            ChatController.testConnection();
    }

    function commit() {
        ChatController.applySettings(draftKey, draftBase, draftModel,
                                     draftMaxTokens, draftTemperature);
        // Vision — отдельный флаг, а не поле модели: applySettings пишет
        // настройки целиком, поэтому порядок важен (сначала он, потом флаг).
        // Нетронутый тумблер не переписываем — см. draftVisionTouched.
        if (draftVisionTouched)
            ChatController.vision = draftVision;
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        // —— Ключ ——
        Label {
            text: "Ключ API"
            color: Theme.textTertiary
            font.pixelSize: 11
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            AppTextField {
                id: keyField
                Layout.fillWidth: true
                placeholderText: sheet.deepSeek ? "sk-… (platform.deepseek.com)" : "ключ провайдера"
                text: sheet.draftKey
                echoMode: reveal.checked ? TextInput.Normal : TextInput.Password
                onTextEdited: sheet.draftKey = text
            }

            AppButton {
                id: reveal
                text: checked ? "скрыть" : "показать"
                checkable: true
            }
        }

        // —— База ——
        Label {
            text: "База API"
            color: Theme.textTertiary
            font.pixelSize: 11
        }

        AppTextField {
            Layout.fillWidth: true
            placeholderText: "https://api.deepseek.com"
            text: sheet.draftBase
            onTextEdited: sheet.draftBase = text
        }

        Label {
            Layout.fillWidth: true
                text: sheet.deepSeek
                      ? "Запросы идут в /chat/completions — это OpenAI-совместимый формат DeepSeek."
                      : "Своя база (Ollama, llama.cpp, прокси) — ключ можно оставить пустым."
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }

        // —— Модель ——
        Label {
            text: "Модель"
            color: Theme.textTertiary
            font.pixelSize: 11
        }

        ComboBox {
            id: modelBox
            Layout.fillWidth: true
            editable: true
            // Сначала — что реально ответил {base}/models (после «Проверить»),
            // иначе два документированных id DeepSeek. Любой другой id можно
            // вписать руками: поле редактируемое.
            model: ChatController.availableModels.length > 0
                   ? ChatController.availableModels
                   : sheet.modelPresets
            currentIndex: Math.max(0, model.indexOf(sheet.draftModel))
            // Текст поля держим только через editText: contentItem у ComboBox
            // создаётся позже (в этот момент он ещё null), и обращение к нему
            // отсюда — мёртвый код; ComboBox сам подхватит editText при
            // создании contentItem.
            Component.onCompleted: editText = sheet.draftModel
            onEditTextChanged: {
                // Только ручной ввод: внутренние сбросы ComboBox (смена model)
                // пишут сюда первый пункт списка и без этого затирают черновик.
                const typed = editText.trim();
                if (modelBox.activeFocus && typed.length > 0)
                    sheet.draftModel = typed;
            }

            implicitHeight: 24
            font.pixelSize: 12
            leftPadding: 10
            rightPadding: 28

            // Поле — как AppTextField: тёмная поверхность, тонкая рамка.
            background: Rectangle {
                radius: Theme.radius
                color: Theme.surface
                border.width: 1
                border.color: modelBox.activeFocus ? Theme.accent
                            : modelBox.hovered ? Theme.borderHover : Theme.border
            }

            contentItem: TextInput {
                leftPadding: 10
                // Не биндим text к editText: пользовательский ввод срывает binding,
                // поэтому поле синхронизирует Connections ниже.
                text: modelBox.editText
                color: Theme.text
                font.pixelSize: 12
                verticalAlignment: TextInput.AlignVCenter
                selectByMouse: true
                clip: true

                onTextEdited: modelBox.editText = text
                Keys.onReturnPressed: modelBox.accepted()
                Keys.onEnterPressed: modelBox.accepted()
            }

            indicator: Label {
                x: modelBox.width - 22
                y: (modelBox.height - height) / 2
                text: "⌄"
                color: Theme.textTertiary
                font.pixelSize: 12
            }

            // Попап — в цветах темы: дефолтная синяя подсветка выбивается.
            popup: Popup {
                y: modelBox.height + 2
                width: modelBox.width
                padding: 1

                contentItem: ListView {
                    clip: true
                    implicitHeight: contentHeight
                    model: modelBox.popup.visible ? modelBox.delegateModel : null
                    currentIndex: modelBox.highlightedIndex
                }

                background: Rectangle {
                    radius: Theme.radius
                    color: Theme.panel
                    border.color: Theme.border
                }
            }

            delegate: ItemDelegate {
                width: modelBox.width
                height: 26
                contentItem: Label {
                    leftPadding: 8
                    text: modelData
                    color: Theme.text
                    font.pixelSize: 12
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                }
                background: Rectangle {
                    color: highlighted ? Theme.controlHover : "transparent"
                }
                onClicked: {
                    modelBox.currentIndex = index;
                    sheet.draftModel = modelData;
                    modelBox.popup.close();
                }
            }

            // Черновик меняется не только руками: шторка подставляет модель из
            // настроек, чекбокс «Размышления» переключает её, а список из
            // /models приезжает позже и сам сбрасывает поле на первый пункт —
            // поэтому currentIndex тоже догоняет черновик, иначе ComboBox
            // перепишет editText дефолтом.
            function syncModelField() {
                const i = modelBox.find(sheet.draftModel);
                if (i !== modelBox.currentIndex && i >= 0)
                    modelBox.currentIndex = i;
                if (modelBox.activeFocus)
                    return;
                modelBox.editText = sheet.draftModel;
            }

            Connections {
                target: sheet
                function onDraftModelChanged() { modelBox.syncModelField(); }
            }

            // Ответ на наш же запрос /models: сначала пересчитываем binding,
            // потом правим поле.
            Connections {
                target: ChatController
                function onAvailableModelsChanged() {
                    Qt.callLater(modelBox.syncModelField);
                }
            }
        }

        // —— Размышления ——
        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Label {
                    text: "Размышления"
                    color: Theme.text
                    font.pixelSize: 12
                }

                Label {
                    Layout.fillWidth: true
                    text: !sheet.reasoningAvailable
                          ? "В списке моделей нет ни одной с режимом размышлений (…pro) — переключать нечего."
                          : sheet.reasoner
                            ? sheet.draftModel + ": думает вслух, отвечает медленнее и дороже."
                            : sheet.draftModel + ": отвечает сразу, без цепочки рассуждений."
                    color: Theme.textTertiary
                    font.pixelSize: 10
                    wrapMode: Text.Wrap
                }
            }

            CheckBox {
                id: reasoningBox
                text: sheet.reasoner ? "включены" : "выключены"
                checked: sheet.reasoner
                // Режим = выбор модели; включатель работает, только если такая модель есть.
                enabled: sheet.reasoner || sheet.reasoningAvailable
                onToggled: {
                    if (checked)
                        sheet.draftModel = sheet.reasoningCandidate();
                    else if (sheet.reasoner)
                        sheet.draftModel = sheet.modelPresets[0];
                }
            }
        }

        // —— Изображения (vision) ——
        // По имени модели это не угадывается: OpenAI-совместимый сервер без
        // vision отвечает 400 на часть image_url, а локальная llava картинки
        // понимает. Пока флаг выключен, вложения-картинки в запрос не уходят.
        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Label {
                    text: "Модель понимает изображения"
                    color: Theme.text
                    font.pixelSize: 12
                }

                Label {
                    Layout.fillWidth: true
                    text: {
                        const state = sheet.draftVision
                                    ? "Картинки из композера уходят в запрос отдельными частями vision."
                                    : "Картинки из композера в запрос не уходят — модель без vision ответит 400.";
                        // Флаг мог прийти из /models: сервер сам сообщил возможности
                        // модели. Ручное переключение его перекрывает.
                        if (ChatController.visionAuto
                                && sheet.draftVision === ChatController.vision)
                            return state + " Выставлено по ответу /models; переключение руками главнее.";
                        return state;
                    }
                    color: Theme.textTertiary
                    font.pixelSize: 10
                    wrapMode: Text.Wrap
                }
            }

            CheckBox {
                text: sheet.draftVision ? "включено" : "выключено"
                checked: sheet.draftVision
                onToggled: {
                    sheet.draftVision = checked;
                    sheet.draftVisionTouched = true;
                }
            }
        }

        // —— Предел ответа и температура ——
        RowLayout {
            Layout.fillWidth: true
            spacing: 12

            ColumnLayout {
                spacing: 2
                Label {
                    text: sheet.draftMaxTokens > 0
                          ? "Предел ответа, токенов"
                          : "Предел ответа: дефолт сервиса"
                    color: Theme.textTertiary
                    font.pixelSize: 11
                }
                SpinBox {
                    id: tokensBox
                    from: 0
                    to: 65536
                    stepSize: 1024
                    editable: true
                    value: sheet.draftMaxTokens
                    onValueModified: sheet.draftMaxTokens = value

                    contentItem: TextInput {
                        text: tokensBox.textFromValue(tokensBox.value, tokensBox.locale)
                        color: Theme.text
                        font.pixelSize: 12
                        leftPadding: 10
                        rightPadding: tokensBox.up.indicator.width + 4
                        selectionColor: Theme.accent
                        selectedTextColor: Theme.text
                        horizontalAlignment: Qt.AlignLeft
                        verticalAlignment: Qt.AlignVCenter
                        readOnly: !tokensBox.editable
                        validator: tokensBox.validator
                        inputMethodHints: Qt.ImhFormattedNumbersOnly
                        // Правка руками ломает биндинг text — возвращаем его, когда ушли из поля.
                        onEditingFinished: {
                            const typed = parseInt(text, 10);
                            if (!isNaN(typed))
                                tokensBox.value = Math.max(tokensBox.from, Math.min(tokensBox.to, typed));
                            text = tokensBox.textFromValue(tokensBox.value, tokensBox.locale);
                        }
                    }

                    Binding {
                        target: tokensBox.contentItem
                        property: "text"
                        value: tokensBox.textFromValue(tokensBox.value, tokensBox.locale)
                        when: !tokensBox.contentItem.activeFocus
                    }

                    up.indicator: Item {
                        x: tokensBox.width - width - 1
                        y: 1
                        width: 18
                        height: tokensBox.height / 2 - 1
                        Label {
                            anchors.centerIn: parent
                            text: "▲"
                            color: tokensBox.up.pressed ? Theme.text : Theme.textTertiary
                            font.pixelSize: 7
                        }
                    }

                    down.indicator: Item {
                        x: tokensBox.width - width - 1
                        y: tokensBox.height / 2
                        width: 18
                        height: tokensBox.height / 2 - 1
                        Label {
                            anchors.centerIn: parent
                            text: "▼"
                            color: tokensBox.down.pressed ? Theme.text : Theme.textTertiary
                            font.pixelSize: 7
                        }
                    }

                    background: Rectangle {
                        implicitWidth: 110
                        implicitHeight: 24
                        radius: Theme.radius
                        color: Theme.surface
                        border.width: 1
                        border.color: tokensBox.activeFocus ? Theme.accent : Theme.border
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                Label {
                    text: "Температура"
                    color: Theme.textTertiary
                    font.pixelSize: 11
                }
                ComboBox {
                    id: tempBox
                    Layout.fillWidth: true
                    enabled: !sheet.reasoner
                    property var values: [-1, 0.0, 0.3, 0.7, 1.0, 1.3]
                    model: ["по умолчанию", "0.0", "0.3", "0.7", "1.0", "1.3"]
                    currentIndex: Math.max(0, values.indexOf(sheet.draftTemperature))

                    implicitHeight: 24
                    font.pixelSize: 12

                    background: Rectangle {
                        radius: Theme.radius
                        color: Theme.surface
                        opacity: tempBox.enabled ? 1 : 0.5
                        border.width: 1
                        border.color: tempBox.activeFocus ? Theme.accent
                                    : tempBox.hovered ? Theme.borderHover : Theme.border
                    }

                    contentItem: Label {
                        leftPadding: 10
                        text: tempBox.displayText
                        color: Theme.text
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                        opacity: tempBox.enabled ? 1 : 0.5
                    }

                    indicator: Label {
                        x: tempBox.width - 22
                        y: (tempBox.height - height) / 2
                        text: "⌄"
                        color: Theme.textTertiary
                        font.pixelSize: 12
                    }
                    onActivated: sheet.draftTemperature = values[currentIndex]

                    popup: Popup {
                        y: tempBox.height + 2
                        width: tempBox.width
                        padding: 1
                        contentItem: ListView {
                            clip: true
                            implicitHeight: contentHeight
                            model: tempBox.popup.visible ? tempBox.delegateModel : null
                            currentIndex: tempBox.highlightedIndex
                        }
                        background: Rectangle {
                            radius: Theme.radius
                            color: Theme.panel
                            border.color: Theme.border
                        }
                    }

                    delegate: ItemDelegate {
                        width: tempBox.width
                        height: 26
                        contentItem: Label {
                            leftPadding: 8
                            text: modelData
                            color: Theme.text
                            font.pixelSize: 12
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            color: highlighted ? Theme.controlHover : "transparent"
                        }
                        onClicked: {
                            tempBox.currentIndex = index;
                            sheet.draftTemperature = tempBox.values[index];
                            tempBox.popup.close();
                        }
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            visible: sheet.reasoner
            text: "Размышляющая модель параметры сэмплирования не учитывает — температура для неё отключена."
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }

        Label {
            Layout.fillWidth: true
            // Список моделей — не выдумка: после «Проверить» здесь то, что отдал /models.
            text: ChatController.availableModels.length > 0
                  ? "Модели взяты из /models — любой другой id можно вписать руками."
                  : "В списке — два документированных id DeepSeek; «Проверить» подтянет те, что отдаёт сервер."
            color: Theme.textTertiary
            font.pixelSize: 10
            wrapMode: Text.Wrap
        }

        // —— Плотность ленты ——
        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            ColumnLayout {
                spacing: 2
                Label {
                    text: "Плотность ленты"
                    color: Theme.textTertiary
                    font.pixelSize: 11
                }
                Label {
                    text: "Плотная — только ответы, Подробная — карточки раскрыты сразу"
                    color: Theme.textTertiary
                    font.pixelSize: 10
                }
            }

            Item { Layout.fillWidth: true }

            Pill {
                options: sheet.densityOptions
                currentKey: ChatController.density
                onPicked: function (key) { ChatController.density = key; }
            }
        }

        // —— Проверка связи и результат ——
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            spacing: 8

            AppButton {
                text: "Проверить"
                onClicked: {
                    // Проверяем именно черновик: сохраняем и сразу дёргаем /models.
                    sheet.commit();
                    ChatController.testConnection();
                }
            }

            Label {
                Layout.fillWidth: true
                text: ChatController.settingsNote
                color: ChatController.settingsNote.indexOf("есть") === 0
                       ? Theme.textTertiary : Theme.warning
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
        }
    }

    onOpened: reload()
    onAccepted: commit()
}
