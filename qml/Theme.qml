pragma Singleton
import QtQuick

QtObject {
    readonly property color background: "#1e1f22"
    readonly property color panel: "#2b2d30"
    readonly property color surface: "#1e1f22"
    readonly property color accent: "#2f65ca"
    readonly property color accentText: "#ffffff"
    readonly property color text: "#a9b7c6"
    readonly property color textDim: "#6f7785"
    readonly property color border: "#393b40"
    readonly property color modified: "#d5a44c"

    readonly property int radius: 4
    readonly property int spacing: 8
    readonly property int fontSize: 13
    readonly property string monoFont: "Monospace"
}
