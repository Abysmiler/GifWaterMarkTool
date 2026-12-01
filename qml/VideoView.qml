import QtQuick
import QtQuick.Layouts
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Effects
import QtCore
import GifWaterMarkTool
import "sequence.mjs" as Seq

// 转视频工作台 —— 「剪辑台」左右布局：左竖向胶片清单（媒体池）、右看片台、底部参数条。
// 自包含视图：自带背景层供玻璃采样；只依赖 core/VideoExporter，可整体抽出做独立软件。
Item {
    id: view
    anchors.fill: parent

    // ---- 片段模型：{path, name, durationMs, delays, width, height, previewUrl, sourceUrl, loops, status, err} ----
    // 清单从上到下即成片顺序，全部片段合成一个 MP4。status: "wait" | "fail"（导出前预检不可读）
    property var tasks: []
    readonly property int  failCount: tasks.filter(function(t){ return t.status === "fail" }).length
    readonly property real totalOutSec: tasks.reduce(function(acc, t) {
        return acc + (t.durationMs > 0 ? t.durationMs * t.loops / 1000 : 0)
    }, 0)

    // ---- 输出预设 ----
    readonly property var resPresets: [
        { label: "720p",  w: 1280,  h: 720  },
        { label: "1080p", w: 1920,  h: 1080 },
        { label: "1440p", w: 2560,  h: 1440 },
        { label: "4K",    w: 3840,  h: 2160 },
        { label: qsTr("原始"), w: 0, h: 0 },   // 不缩放，仅取偶
    ]
    readonly property var fpsOptions: [24, 30, 60]
    readonly property var qualityLabels: [qsTr("最高"), qsTr("均衡"), qsTr("较小")]
    readonly property var crfOptions: [18, 20, 23]

    Settings {
        id: vsSettings
        category: "videostudio"
        property int resIndex: 1        // 默认 1080p
        property int fpsIndex: 2        // 默认 60
        property int qualityIndex: 1    // 默认 均衡
        property string outFolder: ""
    }

    // ---- 导出状态 ----
    property bool running: false
    property int selectedIndex: -1

    // ---- 看片台：0=单段（选中的 GIF 循环播放）1=成片预览（按清单连播）----
    property int stageMode: 0
    // 预览画布与导出同规则（预设等比 / 原始取最大取偶）
    readonly property var outCanvas: Seq.outputCanvas(resPresets[vsSettings.resIndex], tasks)

    // ---- 清单拖动排序 ----
    property int dragFrom: -1       // 正在拖的卡片下标；-1 未拖
    property real dragY: 0          // 指针在 filmCol 坐标系的 y（幽灵卡以此居中）
    readonly property int dropBefore: dragFrom < 0 ? -1 : Seq.insertBefore(cardCenters(), dragY)

    // 拖到清单上/下缘时自动滚动
    Timer {
        id: autoScroll
        property int dir: 0
        interval: 16
        repeat: true
        running: view.dragFrom >= 0 && dir !== 0
        onTriggered: {
            var maxY = Math.max(0, filmFlick.contentHeight - filmFlick.height)
            var ny = Math.max(0, Math.min(maxY, filmFlick.contentY + dir * 10))
            var d = ny - filmFlick.contentY
            if (d === 0) return
            filmFlick.contentY = ny
            view.dragY += d   // 指针没动但内容滚了，落点随之移动
        }
    }

    readonly property var activeTask: {
        if (tasks.length === 0) return null
        var i = selectedIndex >= 0 && selectedIndex < tasks.length ? selectedIndex : tasks.length - 1
        return tasks[i]
    }

    VideoExporter {
        id: exporter
        // 回调内一律 view. 前缀访问视图状态：裸名会解析到 exporter 自身属性（如只读 running）
        onFinished: function(ok, status, path, err) {
            view.running = false
            if (status === VideoExporter.ExportCancelled) { toast.show(qsTr("已取消"), false, ""); return }
            if (!ok) {
                console.warn("[video] 合成失败:", err)
                // 提示条只放首行（ffmpeg 原始输出很长，接在首行之后），完整信息见 gwm.log
                var lines = String(err || qsTr("导出失败")).split("\n")
                toast.show(lines[0] + (lines.length > 1 ? qsTr("，详情见 gwm.log") : ""), false, "")
                return
            }
            toast.show(qsTr("视频导出完成 · %1 段 · %2").arg(view.tasks.length)
                       .arg(view.fmtSec(view.totalOutSec * 1000)), true, path)
            stampAnim.restart()
        }
    }

    function fmtSec(ms) { return Seq.fmtSec(ms) }

    // 各卡片中心 y（filmCol 坐标，原顺序），供拖动落点计算
    function cardCenters() {
        var c = []
        for (var i = 0; i < filmRep.count; i++) {
            var it = filmRep.itemAt(i)
            c.push(it ? it.y + it.height / 2 : 0)
        }
        return c
    }

    function beginDrag(i) { dragFrom = i }
    // y 为指针在 filmCol 中的位置；指针贴近可视区上/下缘时自动滚动
    function updateDrag(y) {
        dragY = y
        var vy = y - filmFlick.contentY
        autoScroll.dir = vy < 40 ? -1 : vy > filmFlick.height - 40 ? 1 : 0
    }
    function endDrag() {
        var from = dragFrom, to = Seq.targetIndex(from, dropBefore)
        dragFrom = -1
        autoScroll.dir = 0
        // 延后到松手事件处理完再重排：重排会重建全部卡片，含正在发出事件的这张
        if (from >= 0 && to !== from) Qt.callLater(moveTask, from, to)
    }
    function cancelDrag() { dragFrom = -1; autoScroll.dir = 0 }

    function moveTask(from, to) {
        if (running || from < 0 || from >= tasks.length || to < 0 || to >= tasks.length) return
        var sel = selectedIndex >= 0 && selectedIndex < tasks.length ? selectedIndex : tasks.length - 1
        var playingSeg = stageMode === 1 ? seqPlayer.index : -1
        tasks = Seq.moved(tasks, from, to)
        selectedIndex = Seq.followIndex(sel, from, to)
        // 成片预览中：播放器跟着正在播的那段走（到它新位置的段首），清单高亮随之一致
        if (playingSeg >= 0) {
            var k = Seq.followIndex(playingSeg, from, to)
            seqPlayer.seekSegment(k)
            selectedIndex = k
        }
    }

    // 点卡片：选中；成片预览时同时跳到该段开头
    function selectCard(i) {
        selectedIndex = i
        if (stageMode === 1) seqPlayer.seekSegment(i)
    }

    // 卡片滚入可视区（成片预览时清单跟随播放段）
    function ensureCardVisible(i) {
        var it = filmRep.itemAt(i)
        if (!it) return
        if (it.y < filmFlick.contentY)
            filmFlick.contentY = it.y
        else if (it.y + it.height > filmFlick.contentY + filmFlick.height)
            filmFlick.contentY = Math.min(it.y + it.height - filmFlick.height,
                                          filmFlick.contentHeight - filmFlick.height)
    }

    function addTask(path) {
        // 导出已按开工时的清单快照合成，中途加入的片段不会进成片，故直接拦下
        if (running) { toast.show(qsTr("正在导出，完成后再添加"), false, ""); return }
        // 同一 GIF 允许重复加入（如 A→B→A 穿插），每格各自设循环
        var info = exporter.probeGif(path)
        // 抽帧先于入列，任务一次性构造完成（避免二次 slice 触发清单重建闪烁）
        var previewUrl = exporter.extractPreview(path)
        var task = {
            path: path,
            name: path.replace(/^.*[\\/]/, ""),
            durationMs: info.durationMs,
            delays: info.delays,
            width: info.width,
            height: info.height,
            previewUrl: previewUrl,
            sourceUrl: encodeURI("file:///" + path.replace(/\\/g, "/")),
            // 默认循环：选使成片最接近 2s 的循环数（round(2s/源时长)，≥1；
            // 如 1s→×2、0.64s→×3≈1.92s、1.8s→×1 不硬凑）；源时长未知则 ×1
            loops: info.durationMs > 0 ? Math.max(1, Math.round(2000 / info.durationMs)) : 1,
            status: "wait", err: ""
        }
        tasks.push(task)
        tasks = tasks.slice()
        selectedIndex = tasks.length - 1
    }

    function removeTask(i) {
        tasks.splice(i, 1)
        tasks = tasks.slice()
        if (selectedIndex >= tasks.length)
            selectedIndex = tasks.length - 1
    }

    // 成片文件名：<首段名>_等N段_<分辨率><帧率>.mp4（单段省略「等N段」）；同名由 C++ 侧自动加 _2/_3，不覆盖
    function mergedOutPath() {
        var base = tasks[0].name.replace(/\.gif$/i, "")
        var count = tasks.length > 1 ? "_等" + tasks.length + "段" : ""
        return vsSettings.outFolder + "/" + base + count + "_" + resPresets[vsSettings.resIndex].label
               + fpsOptions[vsSettings.fpsIndex] + ".mp4"
    }

    function startExport() {
        if (running || tasks.length === 0) return
        if (vsSettings.outFolder === "") { toast.show(qsTr("请先选择输出文件夹"), false, ""); return }
        // 预检：添加时读不出 GIF 头尺寸的片段（缺失、损坏或不是 GIF）标红，整片不开工。
        // 不看时长：无延时块的单帧静态 GIF 时长为 N/A 但能正常出片，只是不显示进度
        var bad = 0, changed = false
        for (var i = 0; i < tasks.length; i++) {
            var ok = tasks[i].width > 0
            var st = ok ? "wait" : "fail"
            if (tasks[i].status !== st) {
                tasks[i].status = st
                tasks[i].err = ok ? "" : qsTr("无法读取：文件缺失、损坏或不是 GIF")
                changed = true
            }
            if (!ok) bad++
        }
        // 状态有变才重赋清单：重赋会重建卡片，成片预览也会回到当前段首
        if (changed) tasks = tasks.slice()
        if (bad > 0) { toast.show(qsTr("有 %1 段无法读取，移除后再导出").arg(bad), false, ""); return }

        var segs = tasks.map(function(t) { return { path: t.path, loops: t.loops, durationMs: t.durationMs } })
        var res = resPresets[vsSettings.resIndex]
        running = true   // 先置位：exportConcat 参数校验失败会同步回调 finished 复位
        exporter.exportConcat(segs, res.w, res.h,
                              fpsOptions[vsSettings.fpsIndex], crfOptions[vsSettings.qualityIndex],
                              mergedOutPath())
    }

    // ---- 台面底（独立背景层：玻璃面板采样它，避免面板自采样发灰）----
    Item {
        id: bgLayer
        anchors.fill: parent
        Rectangle {
            anchors.fill: parent
            gradient: Gradient {
                GradientStop { position: 0.0; color: Theme.groundTop }
                GradientStop { position: 0.55; color: Theme.groundMid }
                GradientStop { position: 1.0; color: Theme.groundBot }
            }
        }
    }

    DropArea {
        anchors.fill: parent
        onEntered: function(drag) { drag.accepted = drag.hasUrls }
        onDropped: function(drop) {
            for (var i = 0; i < drop.urls.length; i++) {
                var p = urlToPath(drop.urls[i])
                if (p.toLowerCase().endsWith(".gif")) addTask(p)
            }
        }
    }

    function urlToPath(u) {
        var s = u.toString()
        if (s.startsWith("file:///")) s = s.substring(8)
        try { return decodeURIComponent(s) } catch (e) { return s }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: window.m
        spacing: 14

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            // ============ 左：看片台 ============
            GlassPanel {
                id: stageGlass
                stageItem: bgLayer
                Layout.fillWidth: true
                Layout.fillHeight: true

                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0

                    // 头：眉标 + 选中段名 + 读数（尺寸 · 源时长 → 成片时长）
                    Item {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 42
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 16; anchors.rightMargin: 16
                            spacing: 10
                            Rectangle { width: 3; height: 12; radius: 1.5; color: Theme.seal }
                            Text {
                                text: qsTr("画面")
                                color: Theme.text
                                font.family: Theme.fontUI
                                font.pixelSize: 13; font.bold: true
                            }
                            Text {
                                id: fileNameText
                                Layout.fillWidth: true
                                text: view.activeTask ? view.activeTask.name : ""
                                visible: view.activeTask !== null
                                color: Theme.textDim
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                                elide: Text.ElideMiddle
                            }
                            // 读数胶囊（Layout 按 implicitWidth 分配宽度，勿用 width 绑定——会被 Layout 覆盖）
                            Rectangle {
                                id: capsuleRect
                                visible: view.activeTask !== null
                                implicitWidth: Math.min(metaRow.implicitWidth + 20, 300)
                                implicitHeight: 28
                                radius: Theme.radiusSm
                                color: Theme.panel
                                border.width: 1; border.color: Theme.line
                                RowLayout {
                                    id: metaRow
                                    anchors.centerIn: parent
                                    width: Math.min(implicitWidth, capsuleRect.width - 12)
                                    spacing: 8
                                    Text {
                                        text: view.activeTask && view.activeTask.width > 0
                                              ? view.activeTask.width + "×" + view.activeTask.height : "—"
                                        color: Theme.textDim
                                        font.family: Theme.fontMono
                                        font.pixelSize: 11
                                    }
                                    Rectangle { width: 1; height: 10; color: Theme.line }
                                    Text {
                                        Layout.maximumWidth: 70
                                        text: view.activeTask ? view.fmtSec(view.activeTask.durationMs) : ""
                                        color: Theme.textDim
                                        font.family: Theme.fontMono
                                        font.pixelSize: 11
                                    }
                                    Text { text: "→"; color: Theme.textFaint; font.family: Theme.fontMono; font.pixelSize: 11 }
                                    Text {
                                        Layout.maximumWidth: 70
                                        text: view.activeTask
                                              ? view.fmtSec(view.activeTask.durationMs > 0 ? view.activeTask.durationMs * view.activeTask.loops : -1)
                                              : ""
                                        color: Theme.jade
                                        font.family: Theme.fontMono
                                        font.pixelSize: 11; font.bold: true
                                    }
                                }
                            }
                            Text {
                                visible: view.tasks.length > 1
                                text: qsTr("第 %1 / %2 段")
                                      .arg(view.selectedIndex >= 0 ? view.selectedIndex + 1 : view.tasks.length)
                                      .arg(view.tasks.length)
                                color: Theme.textFaint
                                font.family: Theme.fontMono
                                font.pixelSize: 10
                            }
                            // 看片模式：单段循环看选中的 GIF / 成片按清单连播预览（切到成片即从头自动播放）
                            Segmented {
                                objectName: "stageModeSwitch"
                                Layout.preferredWidth: 128
                                implicitHeight: 28
                                model: [qsTr("单段"), qsTr("成片")]
                                currentIndex: view.stageMode
                                onActivated: function(i) {
                                    if (i === view.stageMode) return
                                    view.stageMode = i   // 切到成片时片段挂入播放器，位置归零
                                    if (i === 1) seqPlayer.play()
                                }
                            }
                        }
                        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.lineSoft }
                    }

                    // 看片区：整片台面铺满（空白处是材质不是死白），相框卡悬浮其上
                    Item {
                        id: cardArea
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        // 台面（发光渐变，水印同语言）
                        Rectangle {
                            id: stagePad
                            anchors.fill: parent
                            anchors.margins: 12
                            radius: Theme.radiusSm
                            color: Theme.stageBg
                            border.width: 1; border.color: Theme.lineSoft
                            Rectangle {
                                anchors.fill: parent
                                radius: parent.radius
                                gradient: Gradient {
                                    GradientStop { position: 0.0; color: Qt.rgba(1,1,1,0.35) }
                                    GradientStop { position: 0.55; color: Qt.rgba(1,1,1,0.08) }
                                    GradientStop { position: 1.0; color: Qt.rgba(1,1,1,0.0) }
                                }
                            }
                        }

                        property real srcW: view.activeTask && view.activeTask.width > 0 ? view.activeTask.width : 16
                        property real srcH: view.activeTask && view.activeTask.height > 0 ? view.activeTask.height : 9
                        property real maxW: stagePad.width - 56
                        property real maxH: stagePad.height - 64
                        property real fit: Math.min(maxW / srcW, maxH / srcH)

                        // 柔投影
                        Rectangle {
                            anchors.horizontalCenter: stagePad.horizontalCenter
                            anchors.verticalCenter: stagePad.verticalCenter
                            anchors.verticalCenterOffset: 8
                            width: frameCard.width; height: frameCard.height
                            radius: frameCard.radius + 2
                            color: Qt.rgba(0.19, 0.31, 0.37, 0.20)
                            visible: frameCard.visible
                        }

                        // 相框卡：AnimatedImage 循环播放原 GIF（非静态首帧）
                        Rectangle {
                            id: frameCard
                            anchors.horizontalCenter: stagePad.horizontalCenter
                            anchors.verticalCenter: stagePad.verticalCenter
                            width: Math.max(140, cardArea.srcW * cardArea.fit)
                            height: Math.max(88, cardArea.srcH * cardArea.fit)
                            radius: 6
                            color: "#ffffff"
                            border.width: 1; border.color: Theme.line
                            clip: true
                            visible: view.activeTask !== null && view.stageMode === 0

                            AnimatedImage {
                                anchors.fill: parent
                                anchors.margins: 8
                                source: view.activeTask ? view.activeTask.sourceUrl : ""
                                playing: frameCard.visible
                                fillMode: Image.PreserveAspectFit
                                mipmap: true; cache: false; asynchronous: true
                            }
                        }

                        // 成片预览：按清单顺序连播，画面套输出画布比例（黑边与导出一致）
                        SequencePlayer {
                            id: seqPlayer
                            objectName: "seqPlayer"
                            anchors.fill: stagePad
                            anchors.margins: 16
                            visible: view.stageMode === 1 && view.tasks.length > 0
                            // 单段模式不挂片段，免得每次增删都在后台载入 GIF
                            segments: view.stageMode === 1 ? view.tasks : []
                            canvasW: view.outCanvas.w
                            canvasH: view.outCanvas.h
                            fit: view.outCanvas.fit
                            onSegmentEntered: function(i) {
                                view.selectedIndex = i
                                view.ensureCardVisible(i)
                            }
                        }

                        // 空态：邀请
                        Column {
                            anchors.centerIn: stagePad
                            anchors.verticalCenterOffset: -12
                            visible: view.tasks.length === 0
                            spacing: 10
                            Text {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: qsTr("把 GIF 拖进来，或点右侧添加")
                                color: Theme.textDim
                                font.family: Theme.fontUI
                                font.pixelSize: 13
                            }
                            Text {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: qsTr("按清单从上到下合成一个视频，同一 GIF 可叠多格、设不同循环")
                                color: Theme.textFaint
                                font.family: Theme.fontUI
                                font.pixelSize: 11
                            }
                            AppButton {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: qsTr("+ 添加 GIF")
                                kind: "primary"
                                implicitHeight: 36
                                leftPadding: 24; rightPadding: 24
                                onClicked: addDialog.open()
                            }
                        }
                    }
                }
            }

            // ============ 右：转换清单（媒体池）===========
            GlassPanel {
                id: listGlass
                stageItem: bgLayer
                Layout.preferredWidth: 300
                Layout.fillHeight: true

                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0

                    // 头部
                    Item {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 46
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14; anchors.rightMargin: 10
                            spacing: 10
                            Rectangle { width: 3; height: 12; radius: 1.5; color: Theme.seal }
                            Text {
                                text: qsTr("转换清单")
                                color: Theme.text
                                font.family: Theme.fontUI
                                font.pixelSize: 13; font.bold: true
                                Layout.fillWidth: true
                            }
                            AppButton {
                                text: qsTr("+ 添加")
                                kind: "primary"
                                implicitHeight: 30
                                onClicked: addDialog.open()
                            }
                        }
                        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.lineSoft }
                    }

                    // 竖向帧格列
                    Flickable {
                        id: filmFlick
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        contentWidth: width
                        contentHeight: Math.max(filmCol.implicitHeight, height)
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        ColumnLayout {
                            id: filmCol
                            objectName: "videoFilmCol"
                            width: filmFlick.width
                            spacing: 10

                            // 空态
                            Item {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                visible: view.tasks.length === 0
                                Column {
                                    anchors.centerIn: parent
                                    spacing: 6
                                    Text {
                                        anchors.horizontalCenter: parent.horizontalCenter
                                        text: qsTr("清单空着")
                                        color: Theme.textDim
                                        font.family: Theme.fontUI
                                        font.pixelSize: 12
                                    }
                                    Text {
                                        anchors.horizontalCenter: parent.horizontalCenter
                                        text: qsTr("点上方添加或直接拖入 GIF")
                                        color: Theme.textFaint
                                        font.family: Theme.fontUI
                                        font.pixelSize: 10
                                    }
                                }
                            }

                            Repeater {
                                id: filmRep
                                model: view.tasks

                                Rectangle {
                                    id: frame
                                    required property var modelData
                                    required property int index
                                    Layout.fillWidth: true
                                    Layout.leftMargin: 10
                                    Layout.rightMargin: 10
                                    implicitHeight: 208
                                    height: implicitHeight
                                    radius: 20
                                    opacity: view.dragFrom === index ? 0.35 : 1.0   // 被拖走的原位淡出
                                    color: view.selectedIndex === index ? Theme.panel : Theme.stageBg
                                    border.width: 1
                                    border.color: view.selectedIndex === index ? Qt.rgba(Theme.seal.r, Theme.seal.g, Theme.seal.b, 0.55) : Theme.line
                                    Behavior on border.color { ColorAnimation { duration: Theme.quick } }
                                    Behavior on color { ColorAnimation { duration: Theme.quick } }
                                    Behavior on color { ColorAnimation { duration: Theme.quick } }

                                    // 选中左竖条
                                    Rectangle {
                                        anchors.left: parent.left
                                        anchors.top: parent.top
                                        anchors.bottom: parent.bottom
                                        width: 3
                                        color: view.selectedIndex === frame.index ? Theme.seal : "transparent"
                                    }

                                    // 整格点击选中 + 按住拖动排序 + 悬停（必须先于可交互子项声明，
                                    // 后声明者在上层会拦截 ±/输入框/删除的鼠标事件）
                                    MouseArea {
                                        id: failMa
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: view.dragFrom >= 0 ? Qt.ClosedHandCursor : Qt.PointingHandCursor
                                        preventStealing: true   // 拖动时不让外层 Flickable 抢走事件去滚动
                                        property real pressY: 0
                                        property bool dragged: false
                                        onPressed: function(mouse) { pressY = mouse.y; dragged = false }
                                        onPositionChanged: function(mouse) {
                                            if (!pressed || view.running || view.tasks.length < 2) return
                                            // 纵向移动超过阈值才算拖动，单击选中不受影响
                                            if (!dragged && Math.abs(mouse.y - pressY) > 6) {
                                                dragged = true
                                                view.beginDrag(frame.index)
                                            }
                                            if (dragged)
                                                view.updateDrag(mapToItem(filmCol, mouse.x, mouse.y).y)
                                        }
                                        onReleased: if (dragged) view.endDrag()
                                        onCanceled: if (dragged) view.cancelDrag()
                                        onClicked: if (!dragged) view.selectCard(frame.index)
                                    }

                                    // 缩略（Fit 完整显示）
                                    Rectangle {
                                        id: thumbClip
                                        anchors.top: parent.top
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.margins: 8
                                        height: 132
                                        radius: Theme.radiusXs
                                        color: Theme.panel
                                        clip: true
                                        Image {
                                            anchors.fill: parent
                                            anchors.margins: 4
                                            source: frame.modelData.previewUrl
                                            fillMode: Image.PreserveAspectFit
                                            mipmap: true
                                            asynchronous: true
                                            opacity: frame.modelData.status === "fail" ? 0.4 : 1.0
                                        }
                                        // 状态角标：失败红；合成中全片同亮
                                        Rectangle {
                                            anchors.top: parent.top
                                            anchors.left: parent.left
                                            anchors.margins: 5
                                            width: 9; height: 9; radius: 4.5
                                            color: frame.modelData.status === "fail" ? Theme.seal
                                                 : view.running ? Theme.sealHi
                                                 : Theme.line
                                        }
                                    }

                                    // 文件名
                                    Text {
                                        id: nameText
                                        anchors.top: thumbClip.bottom
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.leftMargin: 10
                                        anchors.rightMargin: 10
                                        anchors.topMargin: 5
                                        text: frame.modelData.name
                                        color: frame.modelData.status === "fail" ? Theme.seal : Theme.text
                                        font.family: Theme.fontMono
                                        font.pixelSize: 10
                                        elide: Text.ElideMiddle
                                    }

                                    // 失败原因
                                    Text {
                                        visible: frame.modelData.err !== ""
                                        anchors.top: nameText.bottom
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.leftMargin: 10
                                        anchors.rightMargin: 10
                                        anchors.topMargin: 2
                                        text: frame.modelData.err
                                        color: Theme.seal
                                        font.family: Theme.fontUI
                                        font.pixelSize: 9
                                        elide: Text.ElideRight
                                    }

                                    // ×N 步进 + 成片
                                    RowLayout {
                                        anchors.bottom: parent.bottom
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.leftMargin: 10
                                        anchors.rightMargin: 10
                                        anchors.bottomMargin: 7
                                        spacing: 5
                                        NumberField {
                                            implicitWidth: 82
                                            implicitHeight: 26
                                            from: 1; to: 999
                                            value: frame.modelData.loops
                                            enabled: !view.running
                                            onEdited: function(v) {
                                                view.tasks[frame.index].loops = Math.round(v)
                                                view.tasks = view.tasks.slice()
                                            }
                                        }
                                        Text {
                                            text: "="
                                            color: Theme.textFaint
                                            font.family: Theme.fontMono
                                            font.pixelSize: 10
                                        }
                                        Text {
                                            Layout.fillWidth: true
                                            text: view.fmtSec(frame.modelData.durationMs > 0
                                                              ? frame.modelData.durationMs * frame.modelData.loops : -1)
                                            color: Theme.jade
                                            font.family: Theme.fontMono
                                            font.pixelSize: 11; font.bold: true
                                        }
                                    }

                                    // 失败原因（悬停提示）
                                    ToolTip.visible: failMa.containsMouse && frame.modelData.err !== ""
                                    ToolTip.delay: 200
                                    ToolTip.text: frame.modelData.err || ""

                                    // 删除（悬停右上角）
                                    Rectangle {
                                        anchors.top: parent.top
                                        anchors.right: parent.right
                                        anchors.margins: 4
                                        width: 20; height: 20; radius: 10
                                        color: rmMa.containsMouse ? Theme.panelHover : Theme.panel
                                        opacity: failMa.containsMouse || rmMa.containsMouse ? 1 : 0
                                        Behavior on opacity { NumberAnimation { duration: Theme.quick } }
                                        Text { anchors.centerIn: parent; text: "×"; font.pixelSize: 12; color: Theme.textDim }
                                        MouseArea {
                                            id: rmMa
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            enabled: !view.running
                                            onClicked: view.removeTask(frame.index)
                                        }
                                    }
                                }
                            }
                        }

                        // 拖动中：插入线（落点在两卡之间；原位时不显示）
                        Rectangle {
                            visible: view.dragFrom >= 0 && view.dropBefore !== view.dragFrom
                                     && view.dropBefore !== view.dragFrom + 1
                            x: 16
                            width: filmCol.width - 32
                            height: 3
                            radius: 1.5
                            color: Theme.seal
                            z: 9
                            y: {
                                var k = view.dropBefore, n = filmRep.count
                                if (k < 0 || n === 0) return 0
                                if (k < n) {
                                    var it = filmRep.itemAt(k)
                                    return it ? it.y - filmCol.spacing / 2 - height / 2 : 0
                                }
                                var last = filmRep.itemAt(n - 1)
                                return last ? last.y + last.height + filmCol.spacing / 2 - height / 2 : 0
                            }
                        }

                        // 拖动中：幽灵卡跟手（缩略图 + 名称 + 循环）
                        Rectangle {
                            id: dragGhost
                            readonly property var task: view.dragFrom >= 0 && view.dragFrom < view.tasks.length
                                                        ? view.tasks[view.dragFrom] : null
                            visible: task !== null
                            x: 18
                            width: filmCol.width - 36
                            height: 64
                            y: view.dragY - height / 2
                            z: 10
                            radius: Theme.radiusSm
                            color: Theme.panel
                            border.width: 1; border.color: Theme.seal
                            RowLayout {
                                anchors.fill: parent
                                anchors.margins: 8
                                spacing: 10
                                Image {
                                    Layout.preferredWidth: 48
                                    Layout.preferredHeight: 48
                                    source: dragGhost.task ? dragGhost.task.previewUrl : ""
                                    fillMode: Image.PreserveAspectFit
                                    mipmap: true
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: dragGhost.task ? dragGhost.task.name : ""
                                    color: Theme.text
                                    font.family: Theme.fontMono
                                    font.pixelSize: 10
                                    elide: Text.ElideMiddle
                                }
                                Text {
                                    text: dragGhost.task ? "×" + dragGhost.task.loops : ""
                                    color: Theme.jade
                                    font.family: Theme.fontMono
                                    font.pixelSize: 11; font.bold: true
                                }
                            }
                        }
                    }

                    // 底部读数
                    Item {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 40
                        Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: Theme.lineSoft }
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14
                            spacing: 8
                            Text {
                                text: view.tasks.length
                                color: Theme.text
                                font.family: Theme.fontMono
                                font.pixelSize: 15; font.bold: true
                            }
                            Text { text: qsTr("段"); color: Theme.textDim; font.family: Theme.fontUI; font.pixelSize: 11 }
                            Rectangle { width: 1; height: 12; color: Theme.line; Layout.leftMargin: 2; Layout.rightMargin: 2 }
                            Text {
                                text: "≈ " + view.totalOutSec.toFixed(1) + "s"
                                color: Theme.jade
                                font.family: Theme.fontMono
                                font.pixelSize: 15; font.bold: true
                            }
                            Item { Layout.fillWidth: true }
                            Text {
                                visible: view.failCount > 0
                                text: view.failCount + qsTr(" 败")
                                color: Theme.seal
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                            }
                        }
                    }
                }
            }

    }

    // ---- 参数弹层（三份同构：主题面板底 + 单行 Segmented，选中即收起；定位于参数条上方）----
    Popup {
        id: resPopup
        x: 16
        y: view.height - implicitHeight - 92
        width: 300
        padding: 16
        modal: false
        enter: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.quick }
            NumberAnimation { property: "scale"; from: 0.92; to: 1; duration: Theme.quick; easing.type: Easing.OutCubic }
        }
        exit: Transition {
            NumberAnimation { property: "opacity"; to: 0; duration: 100 }
        }
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle { radius: Theme.radius; color: Theme.panel; border.width: 1; border.color: Theme.line }
        contentItem: ColumnLayout {
            spacing: 10
            Text { text: qsTr("分辨率"); color: Theme.textDim; font.family: Theme.fontUI; font.pixelSize: 11; font.bold: true }
            Segmented {
                Layout.fillWidth: true
                model: view.resPresets.map(function(r) { return r.label })
                currentIndex: vsSettings.resIndex
                onActivated: function(i) { vsSettings.resIndex = i; resPopup.close() }
            }
        }
        }
        // ============ 参数条 + 导出（玻璃；全部控件统一 36px 高）============
        GlassPanel {
            id: specGlass
            stageItem: bgLayer
            Layout.fillWidth: true
            Layout.preferredHeight: 60

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16; anchors.rightMargin: 14
                spacing: 10

                // REC 式参数读数（点击弹层调参）
                Rectangle {
                    radius: Theme.radiusSm
                    color: segMa1.containsMouse ? Theme.panelHover : Theme.panelHi
                    border.width: 1; border.color: Theme.line
                    implicitWidth: resRead.implicitWidth + 20
                    implicitHeight: 36
                    RowLayout {
                        id: resRead
                        anchors.centerIn: parent
                        spacing: 6
                        Text { text: qsTr("分辨率"); color: Theme.textFaint; font.family: Theme.fontUI; font.pixelSize: 10 }
                        Text { text: view.resPresets[vsSettings.resIndex].label; color: Theme.text; font.family: Theme.fontMono; font.pixelSize: 12; font.bold: true }
                    }
                    MouseArea {
                        id: segMa1
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: resPopup.open()
                    }
                }
                Rectangle {
                    radius: Theme.radiusSm
                    color: segMa2.containsMouse ? Theme.panelHover : Theme.panelHi
                    border.width: 1; border.color: Theme.line
                    implicitWidth: fpsRead.implicitWidth + 20
                    implicitHeight: 36
                    RowLayout {
                        id: fpsRead
                        anchors.centerIn: parent
                        spacing: 6
                        Text { text: qsTr("帧率"); color: Theme.textFaint; font.family: Theme.fontUI; font.pixelSize: 10 }
                        Text { text: view.fpsOptions[vsSettings.fpsIndex] + "fps"; color: Theme.text; font.family: Theme.fontMono; font.pixelSize: 12; font.bold: true }
                    }
                    MouseArea {
                        id: segMa2
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: fpsPopup.open()
                    }
                }
                Rectangle {
                    radius: Theme.radiusSm
                    color: segMa3.containsMouse ? Theme.panelHover : Theme.panelHi
                    border.width: 1; border.color: Theme.line
                    implicitWidth: qRead.implicitWidth + 20
                    implicitHeight: 36
                    RowLayout {
                        id: qRead
                        anchors.centerIn: parent
                        spacing: 6
                        Text { text: qsTr("画质"); color: Theme.textFaint; font.family: Theme.fontUI; font.pixelSize: 10 }
                        Text { text: view.qualityLabels[vsSettings.qualityIndex]; color: Theme.text; font.family: Theme.fontMono; font.pixelSize: 12; font.bold: true }
                    }
                    MouseArea {
                        id: segMa3
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: qualityPopup.open()
                    }
                }

                Rectangle { Layout.preferredWidth: 1; Layout.preferredHeight: 18; color: Theme.line }

                // 输出文件夹
                FileChip {
                    implicitHeight: 36
                    glyph: "DIR"
                    role: qsTr("输出到")
                    accent: Theme.jade
                    value: vsSettings.outFolder ? vsSettings.outFolder.replace(/^.*[\\/]/, "") : ""
                    hint: qsTr("选择文件夹")
                    maxWidth: 220
                    onClicked: outDialog.open()
                    onCleared: vsSettings.outFolder = ""
                    onOpenFolderRequested: {
                        if (!exporter.openContainingFolder(vsSettings.outFolder))
                            toast.show(qsTr("无法打开文件夹"), false, "")
                    }
                }

                Item { Layout.fillWidth: true }

                // 总时长读数 + 成功勾
                Text {
                    text: "✓"
                    visible: stampAnim.running
                    color: Theme.ok
                    font.pixelSize: 16; font.bold: true
                    Layout.rightMargin: 2
                }
                Text {
                    text: "≈ " + view.totalOutSec.toFixed(1) + "s"
                    color: Theme.jade
                    font.family: Theme.fontMono
                    font.pixelSize: 16; font.bold: true
                }
                Text { text: qsTr("成片"); color: Theme.textDim; font.family: Theme.fontUI; font.pixelSize: 11 }

                // 导出状态/按钮
                Text {
                    visible: view.running
                    text: qsTr("合成中 · %1%").arg(exporter.progress)
                    color: Theme.seal
                    font.family: Theme.fontMono
                    font.pixelSize: 12
                }
                AppButton {
                    text: qsTr("取消")
                    kind: "ghost"
                    implicitHeight: 36
                    visible: view.running
                    onClicked: exporter.cancelExport()
                }
                AppButton {
                    text: view.running ? qsTr("导出中…") : qsTr("导出视频")
                    kind: "primary"
                    implicitHeight: 36
                    leftPadding: 20; rightPadding: 20
                    enabled: !view.running && view.tasks.length > 0 && vsSettings.outFolder !== ""
                    onClicked: view.startExport()
                    ToolTip.visible: hovered && !view.running && vsSettings.outFolder === "" && view.tasks.length > 0
                    ToolTip.text: qsTr("请先选择输出文件夹")
                    ToolTip.delay: 300
                }
            }

            // 成功勾闪现动画
            SequentialAnimation {
                id: stampAnim
                PauseAnimation { duration: 300 }
                NumberAnimation { target: checkMark; property: "scale"; from: 1.8; to: 1.0; duration: 160; easing.type: Easing.OutBack }
                PauseAnimation { duration: 500 }
                NumberAnimation { target: checkMark; property: "opacity"; to: 0; duration: 300 }
            }
            Text {
                id: checkMark
                text: "✓"
                visible: stampAnim.running || opacity > 0
                color: Theme.ok
                font.pixelSize: 18; font.bold: true
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 12
                opacity: 0
                scale: 1.0
            }
        }
    }
    Popup {
        id: fpsPopup
        x: 16
        y: view.height - implicitHeight - 92
        width: 300
        padding: 16
        modal: false
        enter: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.quick }
            NumberAnimation { property: "scale"; from: 0.92; to: 1; duration: Theme.quick; easing.type: Easing.OutCubic }
        }
        exit: Transition {
            NumberAnimation { property: "opacity"; to: 0; duration: 100 }
        }
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle { radius: Theme.radius; color: Theme.panel; border.width: 1; border.color: Theme.line }
        contentItem: ColumnLayout {
            spacing: 10
            Text { text: qsTr("帧率"); color: Theme.textDim; font.family: Theme.fontUI; font.pixelSize: 11; font.bold: true }
            Segmented {
                Layout.fillWidth: true
                model: view.fpsOptions.map(function(f) { return f + " fps" })
                currentIndex: vsSettings.fpsIndex
                onActivated: function(i) { vsSettings.fpsIndex = i; fpsPopup.close() }
            }
        }
    }
    Popup {
        id: qualityPopup
        x: 16
        y: view.height - implicitHeight - 92
        width: 300
        padding: 16
        modal: false
        enter: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.quick }
            NumberAnimation { property: "scale"; from: 0.92; to: 1; duration: Theme.quick; easing.type: Easing.OutCubic }
        }
        exit: Transition {
            NumberAnimation { property: "opacity"; to: 0; duration: 100 }
        }
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle { radius: Theme.radius; color: Theme.panel; border.width: 1; border.color: Theme.line }
        contentItem: ColumnLayout {
            spacing: 10
            Text { text: qsTr("画质"); color: Theme.textDim; font.family: Theme.fontUI; font.pixelSize: 11; font.bold: true }
            Segmented {
                Layout.fillWidth: true
                model: view.qualityLabels
                currentIndex: vsSettings.qualityIndex
                onActivated: function(i) { vsSettings.qualityIndex = i; qualityPopup.close() }
            }
        }
    }

    FolderDialog {
        id: outDialog
        title: qsTr("选择视频输出文件夹")
        currentFolder: vsSettings.outFolder !== "" ? "file:///" + vsSettings.outFolder : ""
        onAccepted: vsSettings.outFolder = urlToPath(selectedFolder)
    }
    FileDialog {
        id: addDialog
        title: qsTr("选择 GIF（可按住 Ctrl 多选）")
        nameFilters: ["GIF (*.gif)"]
        fileMode: FileDialog.OpenFiles
        onAccepted: {
            for (var i = 0; i < selectedFiles.length; i++) addTask(urlToPath(selectedFiles[i]))
        }
    }

    Toast {
        id: toast
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 84
        onOpenFolderRequested: function(p) { exporter.openContainingFolder(p) }
    }
}
