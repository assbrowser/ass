// Generates the branded monochrome Liquid-Glass/turned-mark DMG background
// matching docs/DESIGN.md (two-color monochrome ink + ground, subtle dot grid,
// superellipse wells for ass.app and Applications, tapered dot trail, zero
// hard arrows or decorative bloat). Outputs both @1x/@2x PNGs and combined HiDPI TIFF.

import AppKit
import Foundation

struct Args {
    var outTiff: String = ""
    var previewPng: String?
    var version: String = "0.1.0"
}

func parseArgs() -> Args {
    var args = Args()
    let raw = CommandLine.arguments
    var i = 1
    while i < raw.count {
        switch raw[i] {
        case "--out":
            i += 1
            if i < raw.count { args.outTiff = raw[i] }
        case "--preview-png":
            i += 1
            if i < raw.count { args.previewPng = raw[i] }
        case "--version":
            i += 1
            if i < raw.count { args.version = raw[i] }
        default:
            break
        }
        i += 1
    }
    if args.outTiff.isEmpty {
        fputs("usage: dmg-bg.swift --out <dmg-bg.tiff> [--preview-png <2x.png>] [--version <ver>]\n", stderr)
        exit(2)
    }
    return args
}

func powSigned(_ v: Double, _ p: Double) -> Double {
    let s = v < 0 ? -1.0 : 1.0
    return s * pow(abs(v), 2.0 / p)
}

func buildTurnedMarkPath(center: CGPoint, radius: Double) -> CGPath {
    // Canonical turned mark geometry (matches webui/about/about.js + design/app-icon/icon.html).
    let path = CGMutablePath()
    let hTotal = 2.0 / 1.18
    let lobeH = 0.4 * hTotal
    let bowlB = hTotal - lobeH
    let pt = 2.4
    let pb = 2.5
    let depth = 0.15
    let ratio = pow(1.0 - pow(1.0 - depth / 0.4, pt), 1.0 / pt)
    let c = ratio / (1.0 + ratio)
    let a = 1.0 - c
    let y0 = lobeH - hTotal / 2.0
    let steps = 72
    var started = false

    func addPoint(_ x: Double, _ y: Double) {
        let p = CGPoint(x: center.x + x * radius, y: center.y + y * radius)
        if !started {
            path.move(to: p)
            started = true
        } else {
            path.addLine(to: p)
        }
    }

    for i in 0..<steps {
        let u = (Double(i) / Double(steps)) * Double.pi
        addPoint(powSigned(cos(u), pb), y0 + bowlB * powSigned(sin(u), pb))
    }
    let endAngle = acos(-pow(c / a, pt / 2.0))
    var lobe: [(Double, Double)] = []
    for i in 0...steps {
        let t = (Double(i) / Double(steps)) * endAngle
        let dx = a * powSigned(cos(t), pt)
        let y = y0 - lobeH * powSigned(sin(t), pt)
        lobe.append((dx, y))
        addPoint(-c - dx, y)
    }
    for (dx, y) in lobe.reversed() {
        addPoint(c + dx, y)
    }
    path.closeSubpath()
    return path
}

func makeBitmap(scale: Int, version: String) -> (NSBitmapImageRep, Data) {
    let wPts = 720
    let hPts = 460
    let pxW = wPts * scale
    let pxH = hPts * scale
    let rep = NSBitmapImageRep(
        bitmapDataPlanes: nil,
        pixelsWide: pxW,
        pixelsHigh: pxH,
        bitsPerSample: 8,
        samplesPerPixel: 4,
        hasAlpha: true,
        isPlanar: false,
        colorSpaceName: .deviceRGB,
        bytesPerRow: 0,
        bitsPerPixel: 0
    )!
    rep.size = NSSize(width: wPts, height: hPts)

    NSGraphicsContext.saveGraphicsState()
    let ctxWrap = NSGraphicsContext(bitmapImageRep: rep)!
    ctxWrap.imageInterpolation = .high
    NSGraphicsContext.current = ctxWrap
    let ctx = ctxWrap.cgContext

    let H = CGFloat(hPts)
    let W = CGFloat(wPts)
    func y(_ top: CGFloat) -> CGFloat { H - top }

    let cs = CGColorSpaceCreateDeviceRGB()
    let topCol = CGColor(colorSpace: cs, components: [0.985, 0.985, 0.985, 1.0])!
    let botCol = CGColor(colorSpace: cs, components: [0.945, 0.945, 0.945, 1.0])!
    let grad = CGGradient(colorsSpace: cs, colors: [topCol, botCol] as CFArray, locations: [0.0, 1.0])!
    ctx.drawLinearGradient(grad, start: CGPoint(x: W / 2, y: H), end: CGPoint(x: W / 2, y: 0), options: [])

    ctx.setFillColor(CGColor(colorSpace: cs, components: [0.0, 0.0, 0.0, 0.055])!)
    var gx: CGFloat = 18
    while gx <= W - 18 {
        var gy: CGFloat = 18
        while gy <= H - 18 {
            ctx.fillEllipse(in: CGRect(x: gx - 0.65, y: gy - 0.65, width: 1.3, height: 1.3))
            gy += 18
        }
        gx += 18
    }

    let markCenter = CGPoint(x: 318, y: y(68))
    let markPath = buildTurnedMarkPath(center: markCenter, radius: 13.0)
    ctx.addPath(markPath)
    ctx.setFillColor(CGColor(colorSpace: cs, components: [0.05, 0.05, 0.05, 1.0])!)
    ctx.fillPath()

    let titleAttr: [NSAttributedString.Key: Any] = [
        .font: NSFont.systemFont(ofSize: 22, weight: .semibold),
        .foregroundColor: NSColor(calibratedWhite: 0.06, alpha: 1.0),
        .kern: -0.55,
    ]
    let titleStr = NSAttributedString(string: "ass", attributes: titleAttr)
    let titleSize = titleStr.size()
    titleStr.draw(at: NSPoint(x: 339, y: y(68) - titleSize.height / 2 + 1))

    let pillStr = NSAttributedString(
        string: "v\(version)",
        attributes: [
            .font: NSFont.monospacedDigitSystemFont(ofSize: 12, weight: .medium),
            .foregroundColor: NSColor(calibratedWhite: 0.42, alpha: 1.0),
        ]
    )
    pillStr.draw(at: NSPoint(x: 339 + titleSize.width + 8, y: y(68) - titleSize.height / 2 + 3))

    let subAttr: [NSAttributedString.Key: Any] = [
        .font: NSFont.systemFont(ofSize: 12.5, weight: .regular),
        .foregroundColor: NSColor(calibratedWhite: 0.40, alpha: 1.0),
    ]
    let subStr = NSAttributedString(string: "Drag ass into Applications", attributes: subAttr)
    let subSize = subStr.size()
    subStr.draw(at: NSPoint(x: (W - subSize.width) / 2, y: y(104) - subSize.height / 2))

    let wellYTop: CGFloat = 240
    let wellSize: CGFloat = 148
    for cx in [CGFloat(200), CGFloat(520)] {
        let rect = CGRect(
            x: cx - wellSize / 2,
            y: y(wellYTop) - wellSize / 2,
            width: wellSize,
            height: wellSize
        )
        let rounded = CGPath(roundedRect: rect, cornerWidth: 26, cornerHeight: 26, transform: nil)
        ctx.saveGState()
        ctx.addPath(rounded)
        ctx.setFillColor(CGColor(colorSpace: cs, components: [1.0, 1.0, 1.0, 0.56])!)
        ctx.fillPath()
        ctx.addPath(rounded)
        ctx.setStrokeColor(CGColor(colorSpace: cs, components: [0.0, 0.0, 0.0, 0.10])!)
        ctx.setLineWidth(1.0)
        ctx.strokePath()
        ctx.restoreGState()
    }

    let dotY = y(wellYTop)
    let dotCount = 9
    for idx in 0..<dotCount {
        let t = Double(idx) / Double(dotCount - 1)
        let dx = 304.0 + t * 100.0
        let alpha = 0.14 + 0.24 * t
        let r = 1.4 + 0.7 * t
        ctx.setFillColor(CGColor(colorSpace: cs, components: [0.05, 0.05, 0.05, CGFloat(alpha)])!)
        ctx.fillEllipse(in: CGRect(x: dx - r, y: dotY - r, width: r * 2, height: r * 2))
    }
    let chev = CGMutablePath()
    chev.move(to: CGPoint(x: 416, y: dotY + 6))
    chev.addLine(to: CGPoint(x: 422, y: dotY))
    chev.addLine(to: CGPoint(x: 416, y: dotY - 6))
    ctx.addPath(chev)
    ctx.setStrokeColor(CGColor(colorSpace: cs, components: [0.05, 0.05, 0.05, 0.48])!)
    ctx.setLineWidth(1.6)
    ctx.setLineCap(.round)
    ctx.setLineJoin(.round)
    ctx.strokePath()

    let footAttr: [NSAttributedString.Key: Any] = [
        .font: NSFont.monospacedDigitSystemFont(ofSize: 11, weight: .regular),
        .foregroundColor: NSColor(calibratedWhite: 0.45, alpha: 1.0),
    ]
    let footStr = NSAttributedString(
        string: "Double-locked · ML-DSA-87 + SLH-DSA · Chromium sandbox on",
        attributes: footAttr
    )
    let footSize = footStr.size()
    footStr.draw(at: NSPoint(x: (W - footSize.width) / 2, y: y(424) - footSize.height / 2))

    NSGraphicsContext.restoreGraphicsState()
    let png = rep.representation(using: .png, properties: [:])!
    return (rep, png)
}

let cfg = parseArgs()
let outUrl = URL(fileURLWithPath: cfg.outTiff)
let tmpDir = FileManager.default.temporaryDirectory.appendingPathComponent("ass-dmg-bg-\(getpid())")
try FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
defer { try? FileManager.default.removeItem(at: tmpDir) }

let (_, png1x) = makeBitmap(scale: 1, version: cfg.version)
let (_, png2x) = makeBitmap(scale: 2, version: cfg.version)
let p1 = tmpDir.appendingPathComponent("bg@1x.png")
let p2 = tmpDir.appendingPathComponent("bg@2x.png")
try png1x.write(to: p1)
try png2x.write(to: p2)

if let preview = cfg.previewPng {
    let prevUrl = URL(fileURLWithPath: preview)
    try FileManager.default.createDirectory(at: prevUrl.deletingLastPathComponent(), withIntermediateDirectories: true)
    try png2x.write(to: prevUrl)
}

try FileManager.default.createDirectory(at: outUrl.deletingLastPathComponent(), withIntermediateDirectories: true)
let tiffTask = Process()
tiffTask.executableURL = URL(fileURLWithPath: "/usr/bin/tiffutil")
tiffTask.arguments = ["-cathidpicheck", p1.path, p2.path, "-out", outUrl.path]
try tiffTask.run()
tiffTask.waitUntilExit()
if tiffTask.terminationStatus != 0 {
    fputs("dmg-bg.swift: tiffutil failed\n", stderr)
    exit(1)
}
