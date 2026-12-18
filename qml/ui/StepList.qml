pragma ComponentBehavior: Bound

import QtQuick

// «Лестница» шагов: колонка строк на одной рельсе. Так лента показывает
// подряд идущие вызовы инструмента (см. FeedStepRow и ChatFeedModel).
//
// Модель — таблица с ролями (ChatFeedModel отдаёт её ролью stepModel): Repeater
// создаёт делегаты сам, поэтому роли строки приходят в них обычными
// required-свойствами, а номер шага — его index. Число шагов список отдаёт
// наружу (count): по нему делегат понимает, где у рельсы край.
Column {
    id: stepper

    property alias model: repeater.model
    property Component delegate: null
    // Промежуток между шагами: рельса его проходит, не разрываясь.
    spacing: 2

    readonly property int count: repeater.count

    Repeater {
        id: repeater
        delegate: stepper.delegate
    }
}
