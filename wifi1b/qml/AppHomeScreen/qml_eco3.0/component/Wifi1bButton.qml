// WIFI1B_PAYLOAD_260128
// SPDX-FileCopyrightText: 2026 The SCOURGE Project contributors
// SPDX-License-Identifier: AGPL-3.0-only
import QtQuick 2.0
import "common"

Item {
    id: root
    width: 180
    height: 46
    property string label: ""
    property bool selected: false
    property bool buttonEnabled: true
    signal clicked()

    opacity: buttonEnabled ? 1.0 : 0.35

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: root.selected
               ? "#3A3A3A"
               : (mouse.pressed ? "#4A4A4A" : "#2E2E2E")
        border.color: root.selected ? "#8A8A8A" : "#777777"
        border.width: root.selected ? 2 : 1
    }

    QText {
        anchors.centerIn: parent
        text: root.label
        font.pixelSize: 24
        textBold: root.selected
        color: "#FFFFFF"
        horizontalAlignment: Text.AlignHCenter
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        enabled: root.buttonEnabled
        onClicked: root.clicked()
    }
}
