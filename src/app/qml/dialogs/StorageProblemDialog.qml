// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import Syntheon

// §4: the saved runs can't be opened at launch (a removed drive, or a history
// from a newer Syntheon). Use the default location, choose another, or quit.
// Nothing is ever downgraded or overwritten.
SbDialog {
    id: dialog

    property string message
    property bool newerVersion: false
    property string error
    signal useDefault()
    signal chooseFolder(string path)
    signal quitClicked()

    width: Math.min(parent ? parent.width - 48 : 520, 520)
    title: newerVersion ? qsTr("These saved runs are from a newer Syntheon") : qsTr("Saved runs can't be opened")

    FolderDialog {
        id: picker
        title: qsTr("Choose a folder for your history")
        onAccepted: dialog.chooseFolder(StorageController.urlToPath(selectedFolder))
    }

    contentItem: ColumnLayout {
        spacing: 10
        SbText {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            kind: "muted"
            text: dialog.message
        }
        SbText {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: dialog.error.length > 0
            text: dialog.error
            color: Theme.bad
            kind: "small"
        }
    }

    footer: DialogButtons {
        SbButton { objectName: "storageQuit"; text: qsTr("Quit"); onClicked: dialog.quitClicked() }
        SbButton { objectName: "storageDefault"; text: qsTr("Use default location"); onClicked: dialog.useDefault() }
        SbButton { objectName: "storageChoose"; primary: true; text: qsTr("Choose another folder…"); onClicked: picker.open() }
    }
}
