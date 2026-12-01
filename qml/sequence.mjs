// 转视频工作台的纯逻辑（不依赖 QML 对象，可用 node 直接测试）：清单拖动排序、成片时间轴、预览画布。

// 时长未知（无延时块的单帧静态 GIF，探测为 N/A）的片段，预览时每遍按此时长展示
export const UNKNOWN_SEG_MS = 100

// ---- 拖动排序 ----

// 指针落点 → 「插到原下标 k 之前」的 k（0..n）。centers 为各卡片中心 y（原顺序，与指针同一坐标系）
export function insertBefore(centers, y) {
    let k = 0
    while (k < centers.length && centers[k] < y)
        k++
    return k
}

// 把 from 插到「原下标 k 之前」后，它的新下标；k 为 from 或 from+1 时即原位
export function targetIndex(from, k) {
    return k > from ? k - 1 : k
}

// 返回移动后的新数组（不改原数组）
export function moved(arr, from, to) {
    const a = arr.slice()
    const item = a.splice(from, 1)[0]
    a.splice(to, 0, item)
    return a
}

// 移动 from→to 后，原先选中的下标 sel 应变成多少（选中项跟着它的卡片走）
export function followIndex(sel, from, to) {
    if (sel === from)
        return to
    if (from < sel && sel <= to)
        return sel - 1
    if (to <= sel && sel < from)
        return sel + 1
    return sel
}

// ---- 成片时间轴 ----

// 单遍时长（毫秒）：优先逐帧延时之和（ffmpeg 实际按包时长定时；头部 Duration 对无 GCE 帧等
// 少数文件不准，且预览换帧也用同一份延时，两者须一致），其次探测时长，都没有用兜底值
export function passMs(seg) {
    if (seg.delays && seg.delays.length > 0) {
        let s = 0
        for (const d of seg.delays)
            s += d
        if (s > 0)
            return s
    }
    return seg.durationMs > 0 ? seg.durationMs : UNKNOWN_SEG_MS
}

// 各段起点、单遍时长与总长：{ segs, starts: [], passes: [], total }。
// 带上 segs 本身：下游一律从同一份时间轴取数，避免 QML 绑定先后求值时新旧清单错配
export function timeline(segs) {
    const starts = [], passes = []
    let t = 0
    for (const s of segs) {
        const p = passMs(s)
        starts.push(t)
        passes.push(p)
        t += p * Math.max(1, s.loops)
    }
    return { segs: segs, starts: starts, passes: passes, total: t }
}

// 时间点 ms 落在第几段（越界夹到首/末段）；空清单返回 -1
export function locate(line, ms) {
    const n = line.starts.length
    if (n === 0)
        return -1
    let i = 0
    while (i + 1 < n && line.starts[i + 1] <= ms)
        i++
    return i
}

// 全片位置 pos → 当前段、第几遍（0 起）、遍内时间。pos 到达总长时停在末段末遍的末尾
export function cursor(line, pos) {
    const i = locate(line, pos)
    if (i < 0)
        return { index: -1, loop: 0, intra: 0 }
    const loops = Math.max(1, line.segs[i].loops)
    const pass = line.passes[i]
    const local = Math.max(0, pos - line.starts[i])
    const loop = Math.min(loops - 1, Math.floor(local / pass))
    return { index: i, loop: loop, intra: Math.min(pass, local - loop * pass) }
}

// 遍内 t 毫秒处应显示第几帧：有逐帧延时按累计延时定位；没有则按帧数均分
export function frameAt(delays, t, frameCount, pass) {
    if (delays && delays.length > 0) {
        let acc = 0
        for (let i = 0; i < delays.length; i++) {
            acc += delays[i]
            if (t < acc)
                return i
        }
        return delays.length - 1
    }
    if (!(frameCount > 1) || !(pass > 0))
        return 0
    return Math.min(frameCount - 1, Math.floor(t / pass * frameCount))
}

// ---- 预览画布 ----

// 与导出一致的输出画布：预设分辨率为等比缩进（fit）；「原始」档（w<=0）取各段最大宽高并取偶、不缩放。
// 导出侧同一规则在 core/videoexporter.cpp 的 exportConcat 中，改动需两边同步。
export function outputCanvas(preset, segs) {
    if (preset.w > 0 && preset.h > 0)
        return { w: preset.w, h: preset.h, fit: true }
    let w = 0, h = 0
    for (const s of segs) {
        w = Math.max(w, s.width || 0)
        h = Math.max(h, s.height || 0)
    }
    if (w <= 0 || h <= 0)
        return { w: 16, h: 9, fit: false }
    return { w: Math.ceil(w / 2) * 2, h: Math.ceil(h / 2) * 2, fit: false }
}

// 时长读数：<10s 两位小数，否则一位；未知显示 —
export function fmtSec(ms) {
    if (!(ms > 0))
        return "—"
    const s = ms / 1000
    return (s >= 10 ? s.toFixed(1) : s.toFixed(2)) + "s"
}
