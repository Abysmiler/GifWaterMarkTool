pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls.Basic
import QtQuick.Effects
import GifWaterMarkTool

// 更新弹窗：新版本说明 → 下载（进度、可取消）→ 安装并重启；出错时给原因与「打开发布页」兜底。
// 状态全部来自 AppUpdater；本组件只负责展示与转发操作。外观与 SettingsDialog 同构（纯色面板 + 投影 + 标题栏拖动）。
Item {
    id: dlg
    anchors.fill: parent
    visible: false
    z: 110

    required property AppUpdater updater
    property bool busy: false            // 导出进行中：不允许安装（安装会关闭程序）

    readonly property int st: updater.state
    readonly property bool downloading: st === AppUpdater.Downloading
    readonly property bool unpacking: downloading && updater.progress >= 100

    function open() {
        panel.x = (dlg.width - panel.width) / 2
        panel.y = Math.max(24, (dlg.height - panel.height) / 2)
        dlg.visible = true
    }
    // 关闭时若在下载则取消；已下载完成的保留，下次打开可直接安装
    function close() {
        if (dlg.downloading) dlg.updater.cancel()
        dlg.visible = false
    }
    function mb(bytes) { return (bytes / 1048576).toFixed(1) + " MB" }

    Shortcut { sequences: ["Esc"]; enabled: dlg.visible; onActivated: dlg.close() }

    // 透明遮罩：拦截背后点击（不点外关闭，免得误触中断下载）
    MouseArea { anchors.fill: parent }

    Item {
        id: panel
        width: Math.min(460, parent.width - 48)
        height: col.implicitHeight
        opacity: dlg.visible ? 1.0 : 0.0
        scale: dlg.visible ? 1.0 : 0.97
        Behavior on opacity { NumberAnimation { duration: Theme.slide } }
        Behavior on scale { NumberAnimation { duration: Theme.slide; easing.type: Easing.OutCubic } }

        Rectangle {
            id: panelShadow
            anchors.fill: parent
            radius: 16; color: "#000000"
            visible: false; layer.enabled: true
        }
        MultiEffect {
            anchors.fill: parent
            source: panelShadow
            blurEnabled: true; blur: 1.0; blurMax: 32
            opacity: 0.18
            transform: Translate { y: 7 }
        }
        Rectangle {
            anchors.fill: parent
            radius: 16
            color: Theme.panel
            border.width: 1; border.color: Theme.line
        }

        ColumnLayout {
            id: col
            width: parent.width
            spacing: 0

            // ===== 标题栏（可拖动）=====
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: 54
                MouseArea {
                    anchors.fill: parent
                    drag.target: panel
                    drag.minimumX: 0
                    drag.maximumX: Math.max(0, dlg.width - panel.width)
                    drag.minimumY: 0
                    drag.maximumY: Math.max(0, dlg.height - panel.height)
                }
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16; anchors.rightMargin: 8
                    spacing: 10
                    AppMark { size: 24 }
                    Text {
                        Layout.fillWidth: true
                        text: dlg.st === AppUpdater.Error ? qsTr("更新遇到问题")
                            : qsTr("发现新版本 v%1").arg(dlg.updater.latestVersion)
                        color: Theme.text
                        font.family: Theme.fontUI
                        font.pixelSize: 15; font.bold: true
                        elide: Text.ElideRight
                    }
                    AppButton {
                        text: "×"
                        kind: "ghost"
                        implicitHeight: 32
                        enabled: dlg.st !== AppUpdater.Installing
                        onClicked: dlg.close()
                    }
                }
                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.lineSoft }
            }

            // ===== 正文 =====
            ColumnLayout {
                Layout.fillWidth: true
                Layout.margins: Theme.pad
                spacing: 10

                // 版本读数
                Text {
                    visible: dlg.updater.latestVersion !== ""
                    text: qsTr("当前 v%1 → 新版 v%2%3 · 约 %4")
                          .arg(dlg.updater.currentVersion).arg(dlg.updater.latestVersion)
                          .arg(dlg.updater.releaseDate !== "" ? qsTr("（%1）").arg(dlg.updater.releaseDate) : "")
                          .arg(dlg.mb(dlg.updater.downloadSize))
                    color: Theme.textDim
                    font.family: Theme.fontMono
                    font.pixelSize: 11
                }

                // 更新内容
                Rectangle {
                    visible: dlg.updater.notes.length > 0
                    Layout.fillWidth: true
                    implicitHeight: Math.min(notesCol.implicitHeight + 20, 200)
                    radius: Theme.radiusSm
                    color: Theme.panelHi
                    border.width: 1; border.color: Theme.lineSoft
                    clip: true
                    Flickable {
                        anchors.fill: parent
                        anchors.margins: 10
                        contentHeight: notesCol.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                        Column {
                            id: notesCol
                            width: parent.width
                            spacing: 4
                            Repeater {
                                model: dlg.updater.notes
                                Text {
                                    required property string modelData
                                    width: notesCol.width
                                    text: "· " + modelData
                                    color: Theme.text
                                    font.family: Theme.fontUI
                                    font.pixelSize: 12
                                    wrapMode: Text.WordWrap
                                }
                            }
                        }
                    }
                }

                // 下载进度
                ColumnLayout {
                    visible: dlg.downloading
                    Layout.fillWidth: true
                    spacing: 6
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 8
                        radius: 4
                        color: Theme.panelHi
                        border.width: 1; border.color: Theme.line
                        Rectangle {
                            width: parent.width * dlg.updater.progress / 100
                            height: parent.height
                            radius: 4
                            color: Theme.seal
                            Behavior on width { NumberAnimation { duration: 120 } }
                        }
                    }
                    Text {
                        text: dlg.unpacking ? qsTr("校验通过，正在解压…")
                            : qsTr("正在下载 %1%").arg(dlg.updater.progress)
                        color: Theme.textDim
                        font.family: Theme.fontUI
                        font.pixelSize: 11
                    }
                }

                // 状态说明
                Text {
                    Layout.fillWidth: true
                    visible: text !== ""
                    wrapMode: Text.WordWrap
                    font.family: Theme.fontUI
                    font.pixelSize: 12
                    color: dlg.st === AppUpdater.Error || (dlg.st === AppUpdater.Available && !dlg.updater.canInstall)
                           ? Theme.warn : Theme.textDim
                    text: dlg.st === AppUpdater.Error ? dlg.updater.errorString
                        : dlg.st === AppUpdater.Available && !dlg.updater.canInstall ? dlg.updater.installBlockReason
                        : dlg.st === AppUpdater.Ready && dlg.busy ? qsTr("正在导出，完成后再安装")
                        : dlg.st === AppUpdater.Ready ? qsTr("已下载并校验。安装时会关闭程序，完成后自动重新打开；设置与水印不受影响。")
                        : dlg.st === AppUpdater.Installing ? qsTr("正在安装，程序即将关闭…")
                        : ""
                }
            }

            // ===== 底栏 =====
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: 54
                Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: Theme.lineSoft }
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 14; anchors.rightMargin: 14
                    spacing: 8

                    AppButton {
                        text: qsTr("打开发布页")
                        kind: "ghost"
                        implicitHeight: 34
                        visible: dlg.st === AppUpdater.Error
                                 || (dlg.st === AppUpdater.Available && !dlg.updater.canInstall)
                        onClicked: dlg.updater.openReleasePage()
                    }
                    Item { Layout.fillWidth: true }
                    AppButton {
                        text: dlg.downloading ? qsTr("取消") : qsTr("稍后")
                        kind: "ghost"
                        implicitHeight: 34
                        visible: dlg.st !== AppUpdater.Installing
                        onClicked: dlg.close()
                    }
                    AppButton {
                        objectName: "updatePrimary"
                        kind: "primary"
                        implicitHeight: 34
                        leftPadding: 20; rightPadding: 20
                        visible: (dlg.st === AppUpdater.Available && dlg.updater.canInstall)
                                 || dlg.st === AppUpdater.Ready
                                 || (dlg.st === AppUpdater.Error && dlg.updater.latestVersion !== "")
                        enabled: !(dlg.st === AppUpdater.Ready && dlg.busy)
                        text: dlg.st === AppUpdater.Ready ? qsTr("安装并重启")
                            : dlg.st === AppUpdater.Error ? qsTr("重试")
                            : qsTr("立即更新")
                        onClicked: {
                            if (dlg.st === AppUpdater.Ready) dlg.updater.install()
                            else dlg.updater.download()
                        }
                    }
                }
            }
        }
    }
}
