pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import GifWaterMarkTool
import "sequence.mjs" as Seq

// 成片预览播放器：按清单顺序逐段播放 GIF，每段播完 loops 遍后切下一段；
// 画面按导出构图套进输出画布（预设分辨率等比缩进、「原始」档原尺寸居中，余量补黑边）。
// 由真实时间驱动：每个渲染帧推进播放位置，再按各段逐帧延时（与 ffmpeg 同规则）换算出该显示的帧，
// 不依赖 QMovie 自身计时（Windows 计时器粒度会把 20ms 帧拖成 ~30ms，预览明显偏慢）。
// 只读 segments、不改数据；进入新段时发 segmentEntered，供外部同步清单高亮。
Item {
    id: player

    // ---- 输入 ----
    property var segments: []      // [{sourceUrl, loops, durationMs, delays, width, height}]
    property int canvasW: 1920     // 输出画布（像素）
    property int canvasH: 1080
    property bool fit: true        // true=等比缩进画布；false=「原始」档原尺寸居中

    // ---- 播放状态 ----
    property real position: 0      // 全片播放位置（毫秒）
    property bool playing: false
    signal segmentEntered(int index)

    // 以下全部从同一份时间轴 line（含 line.segs）派生，不直接读 segments：
    // segments 变化时各绑定的求值先后不定，混用新旧两份会越界
    readonly property var line: Seq.timeline(segments)
    readonly property bool ended: line.segs.length > 0 && position >= line.total
    readonly property var cur: Seq.cursor(line, position)
    readonly property int index: cur.index
    readonly property var seg: index >= 0 && index < line.segs.length ? line.segs[index] : null
    readonly property int segLoops: seg ? Math.max(1, seg.loops) : 1
    readonly property int loopsDone: cur.loop       // 当前是第几遍（0 起）
    readonly property real elapsedMs: position
    readonly property int targetFrame: seg ? Seq.frameAt(seg.delays, cur.intra, anim.frameCount, line.passes[index]) : 0

    function play() {
        if (line.segs.length === 0) return
        if (ended) position = 0
        playing = true
    }
    function pause() { playing = false }
    function toggle() { if (playing) pause(); else play() }
    function seekSegment(i) { if (i >= 0 && i < line.segs.length) position = line.starts[i] }
    function seekMs(ms) { position = Math.max(0, Math.min(line.total, ms)) }

    // 把 AnimatedImage 摆到 targetFrame。cache:false 时 QMovie 只能顺序读帧或回到首帧，
    // 故向后跳先回首帧，再逐帧前进（一次 tick 跨多帧或拖进度条时都适用）
    function syncFrame() {
        var n = anim.frameCount
        if (n <= 0) return
        var target = Math.min(targetFrame, n - 1)
        var f = anim.currentFrame
        if (f === target) return
        if (target < f) {
            anim.currentFrame = 0
            f = anim.currentFrame
        }
        while (f < target) {
            anim.currentFrame = f + 1
            if (anim.currentFrame === f) break     // 读帧失败，停在已有画面
            f = anim.currentFrame
        }
    }

    onTargetFrameChanged: syncFrame()
    onIndexChanged: if (index >= 0) segmentEntered(index)
    onVisibleChanged: if (!visible) pause()

    // 清单变动（排序/改循环/增删）：回到「原段位」的段首，保持播放/暂停状态。
    // 原段位按变动前的时间轴算。存的是当时算好的段起点数字快照，而不是片段数组引用：
    // 外部改循环/删除会先原地改任务对象再 slice，拿旧引用重算出来的已是新时间轴
    property var _prevStarts: []
    onSegmentsChanged: {
        var prev = Seq.locate({ starts: _prevStarts }, position)
        var next = Seq.timeline(segments)
        _prevStarts = next.starts
        if (segments.length === 0) { playing = false; position = 0; return }
        position = next.starts[Math.max(0, Math.min(prev, segments.length - 1))]
    }

    FrameAnimation {
        running: player.playing
        onTriggered: {
            player.position = Math.min(player.line.total, player.position + frameTime * 1000)
            if (player.position >= player.line.total) player.playing = false
        }
    }

    // ============ 画面：输出画布（黑边）+ GIF ============
    Item {
        id: viewport
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: transport.top
        anchors.bottomMargin: 10

        Rectangle {
            id: canvas
            objectName: "previewCanvas"
            readonly property real k: Math.min(viewport.width / Math.max(1, player.canvasW),
                                               viewport.height / Math.max(1, player.canvasH))
            anchors.centerIn: parent
            width: player.canvasW * k
            height: player.canvasH * k
            color: Theme.matte
            radius: 4
            clip: true

            AnimatedImage {
                id: anim
                objectName: "previewAnim"
                anchors.centerIn: parent
                // 等比档铺满画布按比例缩放；原始档按源尺寸占画布的比例显示（不缩放，居中）
                width: player.fit || !player.seg || !(player.seg.width > 0)
                       ? canvas.width : canvas.width * player.seg.width / player.canvasW
                height: player.fit || !player.seg || !(player.seg.height > 0)
                        ? canvas.height : canvas.height * player.seg.height / player.canvasH
                fillMode: Image.PreserveAspectFit
                smooth: true
                source: player.seg ? player.seg.sourceUrl : ""   // 同一 GIF 连续两段不重载
                asynchronous: false   // 本地文件同步载入，换段无空白帧
                cache: false          // 不缓存全部帧，大 GIF 也不占大量内存
                playing: true
                paused: true          // 帧由 syncFrame 按真实时间摆放，不让 QMovie 自己走
                // 换段载入新 GIF 后摆到目标帧（延后一拍：不在 QMovie 载入过程中跳帧）
                onSourceChanged: Qt.callLater(player.syncFrame)
                onFrameCountChanged: Qt.callLater(player.syncFrame)
            }
        }
    }

    // ============ 传输条 ============
    RowLayout {
        id: transport
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 32
        spacing: 10

        AppButton {
            text: player.playing ? qsTr("暂停") : player.ended ? qsTr("重播") : qsTr("播放")
            glyph: player.playing ? "❚❚" : player.ended ? "↻" : "▶"
            kind: "primary"
            implicitHeight: 30
            leftPadding: 12; rightPadding: 14
            enabled: player.line.segs.length > 0
            onClicked: player.toggle()
        }
        Text {
            text: Seq.fmtSec(player.elapsedMs) + " / " + Seq.fmtSec(player.line.total)
            color: Theme.textDim
            font.family: Theme.fontMono
            font.pixelSize: 11
        }

        // 进度条：分段刻度 + 当前段底色；点击/拖动定位到任意时间点
        Item {
            id: track
            Layout.fillWidth: true
            Layout.preferredHeight: 22
            readonly property real total: Math.max(1, player.line.total)

            Rectangle {
                id: rail
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width
                height: 6
                radius: 3
                color: Theme.panelHi
                border.width: 1; border.color: Theme.line
                // 当前段区间
                Rectangle {
                    visible: player.seg !== null
                    x: player.seg ? rail.width * player.line.starts[player.index] / track.total : 0
                    width: player.seg ? rail.width * player.line.passes[player.index] * player.segLoops / track.total : 0
                    height: parent.height
                    radius: 3
                    color: Theme.sealWash
                }
                // 已播
                Rectangle {
                    width: rail.width * Math.min(1, player.elapsedMs / track.total)
                    height: parent.height
                    radius: 3
                    color: Theme.seal
                }
                // 段界刻度
                Repeater {
                    model: player.line.starts.length
                    Rectangle {
                        required property int index
                        visible: index > 0
                        x: rail.width * player.line.starts[index] / track.total - 1
                        y: -3
                        width: 2; height: rail.height + 6
                        radius: 1
                        color: Theme.textFaint
                    }
                }
            }
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                enabled: player.line.segs.length > 0
                preventStealing: true
                onPressed: function(mouse) { player.seekMs(mouse.x / width * track.total) }
                onPositionChanged: function(mouse) { if (pressed) player.seekMs(mouse.x / width * track.total) }
            }
        }

        Text {
            visible: player.seg !== null
            text: qsTr("第 %1/%2 段 · 第 %3/%4 遍")
                  .arg(player.index + 1).arg(player.line.segs.length)
                  .arg(player.loopsDone + 1).arg(player.segLoops)
            color: Theme.textFaint
            font.family: Theme.fontMono
            font.pixelSize: 10
        }
    }
}
