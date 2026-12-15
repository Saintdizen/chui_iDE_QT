pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ChuiIde

// Раздел «AI» окна настроек: ключ, база, модель, размышления, лимиты.
// Правки живут в черновике и уходят в ChatController (а тот — в ai.ini)
// только по кнопке «Сохранить» окна: ключ не пишется на каждый символ.
Item {
    id: page

    // Окно «Правила подтверждений» живёт в Main (там же, где остальные окна):
    // страница только сообщает, что его просят — сама она ничего не открывает.
    signal approvalsRequested()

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
    // Системные уведомления о ходе агента — такая же настройка, как остальные:
    // черновик уходит в ChatController (а тот — в ai.ini) по «Сохранить».
    property bool draftNotify: true
    property bool draftNotifyTouched: false
    // Свой заголовок авторизации: шлюзы просят своё вместо «Authorization:
    // Bearer». Тоже черновик: уходит в ChatController по «Сохранить».
    property string draftAuthHeader: ""
    property string draftAuthPrefix: "Bearer "

    // Список моделей меняется: живой /models отдаёт deepseek-flash и
    // deepseek-v4-pro — эти два запасных, настоящие
    // подтягивает «Проверить» (GET /models).
    readonly property var modelPresets: ["deepseek-flash", "deepseek-v4-pro"]

    readonly property bool deepSeek: draftBase.indexOf("deepseek.com") >= 0
    // Подпись текущего профиля: имя и куда оно ведёт. Ключа здесь нет —
    // подпись видно и на скриншоте. Считается от ChatController, а не от
    // черновика: профиль — это то, что уже применено.
    readonly property string profileSummary: {
        const base = ChatController.baseUrl;
        const host = base.replace(/^https?:\/\//, "");
        const where = host.length > 0 ? host : "база не задана";
        return (ChatController.profile.length > 0
                ? ChatController.profile + " · " : "ключ и база вручную · ")
                + where + " · " + ChatController.modelName
    }
    // Режим размышлений = отдельный id модели. Признак спрашиваем у C++
    // (ChatController::isReasoningModel): главный источник — ответ /models,
    // имя — запасной путь. Своя регулярка расходилась с пилюлей композера
    // на o3-mini — галочка включала, пилюля гасла.
    // availableModels читается ради зависимости: isReasoningModel — вызов C++,
    // а не свойство, и без этой строки галочка не пересчиталась бы, когда сервер
    // ответил про возможности модели (признак пришёл из ответа, не из имени).
    readonly property bool reasoner: {
        ChatController.availableModels
        return ChatController.isReasoningModel(draftModel)
    }

    // Проверок, мешающих сохранению, у раздела нет: и «Проверить», и «Сохранить»
    // сами пишут черновик в контроллер и показывают его ответ.
    readonly property bool canSave: true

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

    readonly property bool reasoningAvailable: {
        ChatController.availableModels // та же зависимость, что у reasoner
        return reasoningCandidate().length > 0
    }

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
        draftNotify = ChatController.notify;
        draftNotifyTouched = false;
        draftAuthHeader = ChatController.authHeader;
        draftAuthPrefix = ChatController.authPrefix;
        // Заметка не стирается: её и читают в этом разделе — «сохранено в …»,
        // «уровень размышлений сброшен», «ключ и вопросы идут по открытому http»,
        // «бюджет ответа урезан по окну модели». Раньше reload() её обнулял, и
        // в разделе AI она не показывалась никогда — только разовой подсказкой
        // в композере.

        // Список моделей ещё не знаем — спрашиваем /models тихо, чтобы не
        // показывать выдуманные id. Громкий testConnection здесь затирал бы
        // заметку словами «проверяю …» и «нет связи: …»: для этого есть кнопка
        // «Проверить» рядом.
        if (ChatController.availableModels.length === 0
                && draftBase.length > 0 && draftKey.length > 0)
            ChatController.refreshModelCaps();
    }

    // Черновик после переключения профиля: ключ, база и модель уходят в поля
    // сразу, а заметка контроллера («профиль «X»: хост · модель») остаётся —
    // она и есть подтверждение, что переключение случилось. reload() здесь не
    // годится: он перечитал бы и остальные поля (лимиты, тумблеры), которых
    // переключение не трогает.
    function syncDrafts() {
        draftKey = ChatController.apiKey;
        draftBase = ChatController.baseUrl;
        draftModel = ChatController.modelName;
        draftVision = ChatController.vision;
        draftVisionTouched = false;
        draftAuthHeader = ChatController.authHeader;
        draftAuthPrefix = ChatController.authPrefix;
    }

    function commit() {
        ChatController.applySettings(draftKey, draftBase, draftModel,
                                     draftMaxTokens, draftTemperature);
        // Vision — отдельный флаг, а не поле модели: applySettings пишет
        // настройки целиком, поэтому порядок важен (сначала он, потом флаг).
        // Нетронутый тумблер не переписываем — см. draftVisionTouched.
        if (draftVisionTouched)
            ChatController.vision = draftVision;
        // Уведомления не переписываем, если тумблер не трогали.
        if (draftNotifyTouched)
            ChatController.notify = draftNotify;
        // Заголовок авторизации сохраняется сразу (это не секрет), но только
        // когда его меняли: иначе «Сохранить» трогало бы имя профиля впустую.
        if (draftAuthHeader !== ChatController.authHeader)
            ChatController.authHeader = draftAuthHeader;
        if (draftAuthPrefix !== ChatController.authPrefix)
            ChatController.authPrefix = draftAuthPrefix;
    }

    // Раздел длиннее окна: поля прокручиваются, как в листе, только с полосой.
    Flickable {
        id: flick
        objectName: "aiSettingsFlick"
        anchors.fill: parent
        clip: true
        contentWidth: width
        contentHeight: column.implicitHeight
        boundsBehavior: Flickable.StopAtBounds

        ScrollBar.vertical: AppScrollBar { }

        ColumnLayout {
            id: column
            // Место под полосу прокрутки: она ложится поверх содержимого.
            width: flick.width - 10
            spacing: 12

            // —— Профиль провайдера ——
            // Ключ, база и модель вместе (TASKS.md, P2.6): «DeepSeek ↔ Ollama» —
            // один пункт, а не правка базы руками. Пресета хода это не касается:
            // тот про режим и глубину, этот — про то, к какому серверу идти.
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Label {
                        text: "Профиль провайдера"
                        color: Theme.textTertiary
                        font.pixelSize: 11
                    }
                    Label {
                        objectName: "aiProfileSummary"
                        Layout.fillWidth: true
                        text: page.profileSummary
                        color: Theme.textTertiary
                        font.pixelSize: 10
                        elide: Text.ElideRight
                    }
                }

                Pill {
                    objectName: "aiProfilePill"
                    options: ChatController.profileOptions
                    currentKey: ChatController.profile
                    onPicked: function (key) {
                        ChatController.profile = key;
                        page.syncDrafts();
                    }
                }
            }

            // Сохранённые профили: первый пункт profileOptions — «свои настройки»,
            // это не профиль, поэтому строка скрыта (в Layout невидимая строка
            // места не занимает).
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Repeater {
                    model: ChatController.profileOptions

                    delegate: RowLayout {
                        id: profileRow
                        required property var modelData
                        required property int index

                        objectName: "aiProfileRow"
                        visible: profileRow.index > 0
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            text: String(profileRow.modelData.title)
                            color: ChatController.profile === String(profileRow.modelData.key)
                                   ? Theme.accent : Theme.text
                            font.pixelSize: 12
                        }
                        Label {
                            objectName: "aiProfileHint"
                            Layout.fillWidth: true
                            text: String(profileRow.modelData.hint)
                            color: Theme.textTertiary
                            font.pixelSize: 10
                            elide: Text.ElideRight
                        }
                        AppButton {
                            objectName: "aiProfileApply"
                            text: "Переключить"
                            enabled: ChatController.profile !== String(profileRow.modelData.key)
                            onClicked: {
                                ChatController.profile = String(profileRow.modelData.key);
                                page.syncDrafts();
                            }
                        }
                        AppButton {
                            objectName: "aiProfileRemove"
                            text: "Удалить"
                            onClicked: ChatController.removeProfile(String(profileRow.modelData.key))
                        }
                    }
                }
            }

            // Сохранить текущие ключ, базу и модель под именем. Сначала
            // сохраняем черновик (профиль — это то, что видно в полях), потом
            // запоминаем его: иначе в профиль ушли бы прошлые значения.
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppTextField {
                    id: profileName
                    objectName: "aiProfileName"
                    Layout.fillWidth: true
                    placeholderText: "имя профиля"
                }

                AppButton {
                    objectName: "aiProfileSave"
                    text: "Сохранить профиль"
                    enabled: profileName.text.trim().length > 0
                    onClicked: {
                        page.commit();
                        ChatController.saveProfile(profileName.text);
                        profileName.text = "";
                    }
                }
            }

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
                    objectName: "aiKeyField"
                    Layout.fillWidth: true
                    placeholderText: page.deepSeek ? "sk-… (platform.deepseek.com)" : "ключ провайдера"
                    text: page.draftKey
                    echoMode: reveal.checked ? TextInput.Normal : TextInput.Password
                    onTextEdited: page.draftKey = text
                }

                AppButton {
                    id: reveal
                    text: checked ? "скрыть" : "показать"
                    checkable: true
                }
            }

            // —— Заголовок авторизации ——
            // Шлюзы и корпоративные прокси просят свой заголовок вместо
            // «Authorization: Bearer» (TASKS.md, волна 3).
            Label {
                text: "Заголовок авторизации"
                color: Theme.textTertiary
                font.pixelSize: 11
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppTextField {
                    objectName: "aiAuthHeader"
                    Layout.preferredWidth: 150
                    placeholderText: "Authorization"
                    text: page.draftAuthHeader
                    onTextEdited: page.draftAuthHeader = text
                }

                AppTextField {
                    objectName: "aiAuthPrefix"
                    Layout.fillWidth: true
                    placeholderText: "Bearer "
                    text: page.draftAuthPrefix
                    onTextEdited: page.draftAuthPrefix = text
                }
            }

            Label {
                Layout.fillWidth: true
                text: "Пустое имя — Authorization; пустой префикс — ключ без префикса."
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.Wrap
            }

            // —— База ——
            Label {
                text: "База API"
                color: Theme.textTertiary
                font.pixelSize: 11
            }

            AppTextField {
                objectName: "aiBaseField"
                Layout.fillWidth: true
                placeholderText: "https://api.deepseek.com"
                text: page.draftBase
                onTextEdited: page.draftBase = text
            }

            Label {
                Layout.fillWidth: true
                text: page.deepSeek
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
                objectName: "aiModelBox"
                Layout.fillWidth: true
                editable: true
                // Сначала — что реально ответил {base}/models (после «Проверить»),
                // иначе два документированных id DeepSeek. Любой другой id можно
                // вписать руками: поле редактируемое.
                model: ChatController.availableModels.length > 0
                       ? ChatController.availableModels
                       : page.modelPresets
                currentIndex: Math.max(0, model.indexOf(page.draftModel))
                // Текст поля держим только через editText: contentItem у ComboBox
                // создаётся позже (в этот момент он ещё null), и обращение к нему
                // отсюда — мёртвый код; ComboBox сам подхватит editText при
                // создании contentItem.
                Component.onCompleted: editText = page.draftModel
                onEditTextChanged: {
                    // Только ручной ввод: внутренние сбросы ComboBox (смена model)
                    // пишут сюда первый пункт списка и без этого затирают черновик.
                    const typed = editText.trim();
                    if (modelBox.activeFocus && typed.length > 0)
                        page.draftModel = typed;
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
                    id: modelRow
                    required property var modelData
                    required property int index

                    width: modelBox.width
                    height: 26
                    contentItem: Label {
                        leftPadding: 8
                        text: modelRow.modelData
                        color: Theme.text
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle {
                        color: modelRow.highlighted ? Theme.controlHover : "transparent"
                    }
                    onClicked: {
                        modelBox.currentIndex = modelRow.index;
                        page.draftModel = modelRow.modelData;
                        modelBox.popup.close();
                    }
                }

                // Черновик меняется не только руками: окно подставляет модель из
                // настроек, чекбокс «Размышления» переключает её, а список из
                // /models приезжает позже и сам сбрасывает поле на первый пункт —
                // поэтому currentIndex тоже догоняет черновик, иначе ComboBox
                // перепишет editText дефолтом.
                function syncModelField() {
                    const i = modelBox.find(page.draftModel);
                    if (i !== modelBox.currentIndex && i >= 0)
                        modelBox.currentIndex = i;
                    if (modelBox.activeFocus)
                        return;
                    modelBox.editText = page.draftModel;
                }

                Connections {
                    target: page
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
                        text: !page.reasoningAvailable
                              ? "В списке моделей нет ни одной думающей — ни по ответу сервера, ни по имени (…pro, reason, think) — переключать нечего."
                              : page.reasoner
                                ? page.draftModel + ": думает вслух, отвечает медленнее и дороже."
                                : page.draftModel + ": отвечает сразу, без цепочки рассуждений."
                        color: Theme.textTertiary
                        font.pixelSize: 10
                        wrapMode: Text.Wrap
                    }
                }

                CheckBox {
                    id: reasoningBox
                    text: page.reasoner ? "включены" : "выключены"
                    checked: page.reasoner
                    // Режим = выбор модели; включатель работает, только если такая модель есть.
                    enabled: page.reasoner || page.reasoningAvailable
                    onToggled: {
                        if (checked)
                            page.draftModel = page.reasoningCandidate();
                        else if (page.reasoner)
                            page.draftModel = page.modelPresets[0];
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
                            const state = page.draftVision
                                  ? "Картинки из композера уходят в запрос отдельными частями vision."
                                  : "Картинки из композера в запрос не уходят — модель без vision ответит 400.";
                            // Флаг мог прийти из /models: сервер сам сообщил возможности
                            // модели. Ручное переключение его перекрывает.
                            if (ChatController.visionAuto
                                    && page.draftVision === ChatController.vision)
                                return state + " Выставлено по ответу /models; переключение руками главнее.";
                            return state;
                        }
                        color: Theme.textTertiary
                        font.pixelSize: 10
                        wrapMode: Text.Wrap
                    }
                }

                CheckBox {
                    text: page.draftVision ? "включено" : "выключено"
                    checked: page.draftVision
                    onToggled: {
                        page.draftVision = checked;
                        page.draftVisionTouched = true;
                    }
                }
            }

            // —— Уведомления ОС ——
            // Конец хода и вопрос ask_user — тихий системный сигнал, только
            // когда окно не в фокусе; клик по нему поднимает окно. Выключатель
            // здесь, чтобы не звонило на каждый ход (TASKS.md).
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Label {
                        text: "Уведомлять о конце хода"
                        color: Theme.text
                        font.pixelSize: 12
                    }

                    Label {
                        Layout.fillWidth: true
                        text: "Сигнал приходит, только когда окно не в фокусе: конец хода "
                              + "или вопрос агента ask_user. Клик по уведомлению поднимает окно."
                        color: Theme.textTertiary
                        font.pixelSize: 10
                        wrapMode: Text.Wrap
                    }
                }

                CheckBox {
                    text: page.draftNotify ? "включено" : "выключено"
                    checked: page.draftNotify
                    onToggled: {
                        page.draftNotify = checked;
                        page.draftNotifyTouched = true;
                    }
                }
            }

            // —— Инструменты агента ——
            // Галочка на инструмент (TASKS.md, волна 3): снятая убирает имя из
            // схемы запроса — модель его не видит вовсе. Сохраняется сразу, как
            // и тумблер уведомлений: черновик тут ни к чему.
            Label {
                text: "Инструменты агента"
                color: Theme.textTertiary
                font.pixelSize: 11
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Repeater {
                    model: ChatController.toolOptions

                    delegate: CheckBox {
                        id: toolBox
                        required property var modelData
                        required property int index

                        objectName: "aiToolToggle"
                        text: String(toolBox.modelData.key)
                        checked: Boolean(toolBox.modelData.enabled)
                        onToggled: ChatController.setToolEnabled(
                                       String(toolBox.modelData.key), checked)
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                text: "Выключенный инструмент уходит из схемы запроса: модель его не видит, "
                      + "а вызов, если всё же назовёт его, получает отказ."
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.Wrap
            }

            // —— Предел ответа и температура ——
            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                ColumnLayout {
                    spacing: 2
                    Label {
                        text: page.draftMaxTokens > 0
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
                        value: page.draftMaxTokens
                        onValueModified: page.draftMaxTokens = value

                        contentItem: TextInput {
                            text: tokensBox.textFromValue(tokensBox.value, tokensBox.locale)
                            color: Theme.text
                            font.pixelSize: 12
                            leftPadding: 10
                            rightPadding: tokensBox.up.indicator.width + 4
                            selectionColor: Theme.accent
                            selectedTextColor: Theme.text
                            horizontalAlignment: Qt.AlignLeft
                            verticalAlignment: TextInput.AlignVCenter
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
                        enabled: !page.reasoner
                        property var values: [-1, 0.0, 0.3, 0.7, 1.0, 1.3]
                        model: ["по умолчанию", "0.0", "0.3", "0.7", "1.0", "1.3"]
                        currentIndex: Math.max(0, values.indexOf(page.draftTemperature))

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
                        onActivated: page.draftTemperature = values[currentIndex]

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
                            id: tempRow
                            required property var modelData
                            required property int index

                            width: tempBox.width
                            height: 26
                            contentItem: Label {
                                leftPadding: 8
                                text: tempRow.modelData
                                color: Theme.text
                                font.pixelSize: 12
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                color: tempRow.highlighted ? Theme.controlHover
                                                           : "transparent"
                            }
                            onClicked: {
                                tempBox.currentIndex = tempRow.index;
                                page.draftTemperature = tempBox.values[tempRow.index];
                                tempBox.popup.close();
                            }
                        }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                visible: page.reasoner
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
                    options: page.densityOptions
                    currentKey: ChatController.density
                    onPicked: function (key) { ChatController.density = key; }
                }
            }

            // —— Пресеты хода ——
            // Набор mode|access|model|effort|density (TASKS.md): в композере
            // вместо четырёх пилюль — одна, она переключает набор целиком.
            // Режим и доступ, как и плотность, сохраняются сразу; модель и
            // уровень — по «Сохранить» вместе с остальными полями.
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                ColumnLayout {
                    spacing: 2
                    Label {
                        text: "Режим и доступ"
                        color: Theme.textTertiary
                        font.pixelSize: 11
                    }
                    Label {
                        text: "доступ работает только в режиме «Агент»"
                        color: Theme.textTertiary
                        font.pixelSize: 10
                    }
                }

                Item { Layout.fillWidth: true }

                RowLayout {
                    spacing: 5
                    Pill {
                        options: [
                            { key: "ask", title: "Вопрос" },
                            { key: "agent", title: "Агент" },
                            { key: "plan", title: "План" }
                        ]
                        currentKey: ChatController.mode
                        onPicked: function (key) { ChatController.mode = key; }
                    }
                    Pill {
                        // Те же три ступени, что и в композере: «Спрашивать»
                        // (без правок), «По одному вызову» (каждый вызов ждёт
                        // разрешения) и «Полный доступ» (TASKS.md, P2.6).
                        options: [
                            { key: "ask", title: "Спрашивать" },
                            { key: "confirm", title: "По одному вызову" },
                            { key: "full", title: "Полный доступ" }
                        ]
                        currentKey: ChatController.access
                        onPicked: function (key) { ChatController.access = key; }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                text: "Текущий набор: " + (ChatController.preset.length > 0
                                           ? ChatController.preset + " · " : "")
                      + ChatController.mode + " · " + ChatController.access + " · "
                      + ChatController.modelName + " · " + ChatController.effort + " · "
                      + ChatController.density
                color: Theme.textTertiary
                font.pixelSize: 10
                wrapMode: Text.Wrap
            }

            // —— Правила подтверждений ——
            // В режиме «По одному вызову» одобренный вызов больше не
            // спрашивает; что именно одобрено и что снять — в своём окне
            // (qml/sheets/ApprovalsSheet.qml).
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    text: "Правила подтверждений: что в режиме «По одному вызову» проходит без вопроса"
                    color: Theme.textTertiary
                    font.pixelSize: 10
                    wrapMode: Text.Wrap
                }

                AppButton {
                    objectName: "aiApprovalsButton"
                    text: "Правила подтверждений…"
                    onClicked: page.approvalsRequested()
                }
            }

            // Сохранённые наборы: первый пункт presetOptions — «свой набор»,
            // это не пресет, поэтому строка скрыта (в Layout невидимая строка
            // места не занимает).
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Repeater {
                    model: ChatController.presetOptions

                    delegate: RowLayout {
                        id: presetRow
                        required property var modelData
                        required property int index

                        visible: presetRow.index > 0
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            text: String(presetRow.modelData.title)
                            color: ChatController.preset === String(presetRow.modelData.key)
                                   ? Theme.accent : Theme.text
                            font.pixelSize: 12
                        }
                        Label {
                            Layout.fillWidth: true
                            text: String(presetRow.modelData.hint)
                            color: Theme.textTertiary
                            font.pixelSize: 10
                            elide: Text.ElideRight
                        }
                        AppButton {
                            text: "Применить"
                            enabled: ChatController.preset !== String(presetRow.modelData.key)
                            onClicked: ChatController.preset = String(presetRow.modelData.key)
                        }
                        AppButton {
                            text: "Удалить"
                            onClicked: ChatController.removePreset(String(presetRow.modelData.key))
                        }
                    }
                }
            }

            // Сохранить текущий набор под именем. Перезапись по имени: пресет
            // должен обновляться, а не копиться одинаковыми пунктами в меню.
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppTextField {
                    id: presetName
                    Layout.fillWidth: true
                    placeholderText: "имя набора"
                }

                AppButton {
                    text: "Сохранить набор"
                    enabled: presetName.text.trim().length > 0
                    onClicked: {
                        ChatController.savePreset(presetName.text);
                        presetName.text = "";
                    }
                }
            }

            // —— Проверка связи и результат ——
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 8

                // Пресеты хода живут выше (перед проверкой связи), сюда их
                // кнопки не относятся: здесь только проверка и заметка.

                AppButton {
                    text: "Проверить"
                    onClicked: {
                        // Проверяем именно черновик: сохраняем и сразу дёргаем /models.
                        page.commit();
                        ChatController.testConnection();
                    }
                }

                Label {
                    objectName: "aiSettingsNote"
                    Layout.fillWidth: true
                    text: ChatController.settingsNote
                    color: ChatController.settingsNote.indexOf("есть") === 0
                           ? Theme.textTertiary : Theme.warning
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                }
            }
        }
    }
}
