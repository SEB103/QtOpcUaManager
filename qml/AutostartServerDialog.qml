// SPDX-FileCopyrightText: Copyright (C) 2025-2026 OpcUaManager Project
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Base as Base

/*!
    \qmltype AutostartServerDialog
    \inqmlmodule OpcUaManager
    \brief Shows and controls the per-user autostart server host.

    The dialog reflects the \c cppServerHost controller, which keeps the host
    status live while the dialog is open: state, uptime, sessions, the deployed
    project, endpoints, restart count and the last error. It deploys the project
    currently open in Server Studio (also unsaved), starts, stops and restarts the
    host, registers the logon autostart and points out a missing firewall rule for
    remote clients. A recorded fall back to the previous project is shown as a
    warning row that can be dismissed.
*/
Dialog {
    id: root

    /*! Whether the firewall command is shown for copying. */
    property bool commandVisible: false

    title: qsTr("Autostart server")
    modal: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(root.parent ? root.parent.width - 80 : 720, 720)
    standardButtons: Dialog.Close
    closePolicy: Popup.CloseOnEscape

    Material.accent: Material.Teal

    onAboutToShow: {
        root.commandVisible = false
        cppServerHost.open()
    }
    onClosed: cppServerHost.close()

    ColumnLayout {
        anchors.fill: parent
        spacing: 10

        GridLayout {
            Layout.fillWidth: true
            columns: 4
            columnSpacing: 12
            rowSpacing: 6

            Label { text: qsTr("State"); font.bold: true }
            Label {
                Layout.fillWidth: true
                text: cppServerHost.stateText
                elide: Text.ElideRight
            }
            Label { text: qsTr("Uptime"); font.bold: true }
            Label { text: cppServerHost.uptimeText !== "" ? cppServerHost.uptimeText : "-" }

            Label { text: qsTr("Project"); font.bold: true }
            Label {
                Layout.fillWidth: true
                text: cppServerHost.projectName !== ""
                      ? (cppServerHost.deployedAt !== ""
                         ? qsTr("%1, deployed %2").arg(cppServerHost.projectName).arg(cppServerHost.deployedAt)
                         : cppServerHost.projectName)
                      : "-"
                elide: Text.ElideRight
            }
            Label { text: qsTr("Sessions"); font.bold: true }
            Label { text: cppServerHost.hostRunning ? cppServerHost.sessions : "-" }

            Label { text: qsTr("Source"); font.bold: true }
            Label {
                Layout.fillWidth: true
                Layout.columnSpan: 3
                text: cppServerHost.sourcePath !== "" ? cppServerHost.sourcePath : "-"
                elide: Text.ElideMiddle
            }

            Label { text: qsTr("Endpoint"); font.bold: true }
            Label {
                Layout.fillWidth: true
                Layout.columnSpan: 3
                text: cppServerHost.endpoint !== ""
                      ? qsTr("%1 (local: %2)").arg(cppServerHost.endpoint).arg(cppServerHost.localEndpoint)
                      : "-"
                elide: Text.ElideRight
            }

            Label { text: qsTr("Restarts"); font.bold: true }
            Label { text: cppServerHost.hostRunning ? cppServerHost.restartCount : "-" }
            Label { text: qsTr("Last error"); font.bold: true }
            Label {
                Layout.fillWidth: true
                text: cppServerHost.lastError !== "" ? cppServerHost.lastError : "-"
                elide: Text.ElideRight
            }
        }

        // A deploy that fell back to the previous project stays visible until dismissed.
        Frame {
            Layout.fillWidth: true
            visible: cppServerHost.warningText !== ""
            padding: 8

            background: Rectangle {
                radius: 4
                color: Qt.alpha(Material.color(Material.Amber), 0.18)
                border.color: Material.color(Material.Amber)
                border.width: 1
            }

            RowLayout {
                anchors.fill: parent
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    text: cppServerHost.warningText
                    wrapMode: Text.Wrap
                }
                Button {
                    text: qsTr("Dismiss")
                    flat: true
                    onClicked: cppServerHost.clearWarning()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            BusyIndicator {
                running: cppServerHost.busy
                Accessible.name: qsTr("Working")
                visible: running
                Layout.preferredWidth: 28
                Layout.preferredHeight: 28
            }
            Button {
                text: qsTr("Deploy current project")
                highlighted: true
                enabled: !cppServerHost.busy && cppServerStudio.hasProject
                onClicked: cppServerHost.deployCurrentProject()
            }
            Button {
                text: qsTr("Start")
                enabled: !cppServerHost.busy && !cppServerHost.hostRunning
                onClicked: cppServerHost.start()
            }
            Button {
                text: qsTr("Stop")
                enabled: !cppServerHost.busy && cppServerHost.hostRunning
                onClicked: cppServerHost.stop()
            }
            Button {
                text: qsTr("Restart")
                enabled: !cppServerHost.busy && cppServerHost.hostRunning
                onClicked: cppServerHost.restart()
            }
            Button {
                text: qsTr("Open in Client")
                enabled: cppServerHost.localEndpoint !== ""
                onClicked: {
                    cppServerHost.openInClient()
                    root.close()
                }
            }
            Item { Layout.fillWidth: true }
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Trusted client certificates apply after a restart.")
            wrapMode: Text.Wrap
            opacity: 0.7
            font.pixelSize: 12
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 12

            CheckBox {
                text: qsTr("Start at logon")
                checked: cppServerHost.autostartEnabled
                enabled: !cppServerHost.busy
                onToggled: cppServerHost.setAutostart(checked)
            }
            Item { Layout.fillWidth: true }
            Label { text: qsTr("Logs:") }
            Button {
                text: qsTr("Open folder")
                flat: true
                onClicked: cppServerHost.openLogFolder()
            }
        }

        // The registration points at another copy or a missing executable.
        RowLayout {
            Layout.fillWidth: true
            visible: cppServerHost.autostartMismatch
            spacing: 8

            Label {
                Layout.fillWidth: true
                text: qsTr("The logon autostart is registered for another copy of the application or for a file that no longer exists.")
                wrapMode: Text.Wrap
                color: Material.color(Material.Orange)
            }
            Button {
                text: qsTr("Register this copy")
                onClicked: cppServerHost.setAutostart(true)
            }
        }

        // Shown only when no inbound allow rule for the runtime was found.
        ColumnLayout {
            Layout.fillWidth: true
            visible: cppServerHost.firewallHintVisible
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Remote clients need a firewall rule for OpcUaServerRuntime.exe.")
                    wrapMode: Text.Wrap
                }
                Button {
                    text: root.commandVisible ? qsTr("Hide command") : qsTr("Show command")
                    flat: true
                    onClicked: root.commandVisible = !root.commandVisible
                }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: root.commandVisible
                spacing: 8

                TextArea {
                    id: commandArea

                    Layout.fillWidth: true
                    readOnly: true
                    Accessible.name: qsTr("Firewall command")
                    selectByMouse: true
                    wrapMode: TextEdit.WrapAnywhere
                    font.family: "Consolas"
                    font.pixelSize: 12
                    text: cppServerHost.firewallCommand
                    background: Rectangle {
                        radius: 4
                        color: Base.BsTheme.dividerColor
                    }
                }
                Button {
                    Layout.alignment: Qt.AlignTop
                    text: qsTr("Copy")
                    onClicked: {
                        commandArea.selectAll()
                        commandArea.copy()
                    }
                }
            }
        }
    }
}
