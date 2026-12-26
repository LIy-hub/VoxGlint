// macOS diagnostics for 1280x720 captures. Reads only the rendered PNGs.
// swift tools/voxel_gi_images.swift <benchmark directory> [matched reference directory]
import Foundation
import CoreGraphics
import ImageIO

let width = 1280, height = 720
let srgb = CGColorSpace(name: CGColorSpace.sRGB)!
guard (2...3).contains(CommandLine.arguments.count) else { fatalError("Expected a benchmark folder and optional reference") }
let root = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
let passes = try FileManager.default.contentsOfDirectory(atPath: root.path)
    .filter { $0.hasPrefix("clean-") }.sorted()

func rgba(_ pass: String, _ row: Int, _ directory: URL = root) -> [UInt8] {
    let name = String(format: "frame_%05d.png", row)
    let path = directory.appendingPathComponent(pass).appendingPathComponent(name)
    guard let source = CGImageSourceCreateWithURL(path as CFURL, nil),
          let image = CGImageSourceCreateImageAtIndex(source, 0, nil),
          image.width == width, image.height == height else { fatalError("Missing 720p frame \(path)") }
    var pixels = [UInt8](repeating: 0, count: width * height * 4)
    pixels.withUnsafeMutableBytes { bytes in
        let context = CGContext(data: bytes.baseAddress, width: width, height: height, bitsPerComponent: 8,
            bytesPerRow: width * 4, space: srgb, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
        context.draw(image, in: CGRect(x: 0, y: 0, width: width, height: height))
    }
    return pixels
}

func luma(_ pass: String, _ row: Int, _ directory: URL = root) -> [Float] {
    let pixels = rgba(pass, row, directory)
    return stride(from: 0, to: pixels.count, by: 4).map { i in
        let rgb = Float(pixels[i]) * 0.2126 + Float(pixels[i+1]) * 0.7152 + Float(pixels[i+2]) * 0.0722
        return rgb
    }
}

func average(_ series: [[Float]]) -> [Float] {
    var mean = [Float](repeating: 0, count: width * height)
    for frame in series {
        for i in mean.indices { mean[i] += frame[i] / Float(series.count) }
    }
    return mean
}

func frames(_ pass: String, _ index: Int, _ count: Int = 72, _ directory: URL = root) -> [[Float]] {
    let end = (index + 1) * count
    return ((end-4)..<end).map { luma(pass, $0, directory) }
}

// The smooth white back wall is deliberately away from silhouettes and the gold block.
// Remove its slow illumination gradient with a symmetric second difference.
func wallResidual(_ a: [Float], _ distance: Int) -> Double {
    var n = 0, sum = 0.0
    for y in 106..<254 {
        for x in 444..<678 {
            let i = y * width + x, d = width * distance
            let local = (a[i - distance] + a[i + distance] + a[i - d] + a[i + d]) * 0.25
            sum += Double(abs(a[i] - local))
            n += 1
        }
    }
    return sum / Double(n)
}

// Build a single, mode-independent mask from the reference. High-contrast
// texture lines count as well as silhouette and lighting edges.
func edgePixels(_ image: [Float]) -> [Int] {
    var result: [Int] = []
    for y in 4..<(height - 4) {
        for x in 4..<(width - 4) {
            let i = y * width + x
            let gradientX = abs(image[i + 4] - image[i - 4])
            let gradientY = abs(image[i + 4 * width] - image[i - 4 * width])
            if max(gradientX, gradientY) >= 16 { result.append(i) }
        }
    }
    return result
}

let config = try JSONSerialization.jsonObject(with: Data(contentsOf: root.appendingPathComponent("benchmark.json"))) as? [String: Any]
let other = CommandLine.arguments.count == 3 ? URL(fileURLWithPath: CommandLine.arguments[2], isDirectory: true) : root
var poseWindows = [[Int]]()
if other != root {
    let suite = config?["suite"] as? String
    let source = try JSONSerialization.jsonObject(with: Data(contentsOf: other.appendingPathComponent("benchmark.json"))) as? [String: Any]
    let frozen = suite == "noise" && source?["suite"] as? String == "poses"
    guard frozen || ((suite == "sky" || suite == "filter" || suite == "noise") && source?["suite"] as? String == suite) else {
        fatalError("Use an external baseline from the same sky, filter or noise suite")
    }
    for name in (frozen ? ["requested.txt", "launch.txt"] : ["views.csv", "requested.txt", "launch.txt"]) {
        let first = try Data(contentsOf: root.appendingPathComponent(name))
        let second = try Data(contentsOf: other.appendingPathComponent(name))
        guard first == second else { fatalError("Runs use different \(name)") }
    }
    if frozen {
        // The camera file is a numeric CSV without quoted fields. Verify even
        // the uncaptured lead-in to every fixed pose against the motion run.
        func trajectory(_ folder: URL) throws -> [[Substring]] {
            try String(contentsOf: folder.appendingPathComponent("views.csv"), encoding: .utf8)
                .split(whereSeparator: { $0.isNewline }).map { $0.split(separator: ",") }
        }
        let live = try trajectory(root), fixed = try trajectory(other)
        guard live.count == 4 * 216, fixed.count == 4 * 16 * 40,
              source?["modes"] as? [String] == ["glossy16"] else { fatalError("Missing pose reference") }
        for index in 0..<(4 * 16) {
            let row = live[(index / 16) * 216 + 128 + index % 16]
            let begin = index * 40
            for i in begin..<(begin + 40) {
                guard row.count == 21, row.last == "1", fixed[i].count == 21,
                      fixed[i][1..<20].elementsEqual(row[1..<20]), Int(fixed[i][0]) == i,
                      fixed[i].last == (i - begin >= 36 ? "1" : "0") else { fatalError("Pose mismatch at \(i)") }
            }
            poseWindows.append(Array((begin + 36)..<(begin + 40)))
        }
    }
}
// Measure whole frames and the tail of the distribution. During translation,
// compare the changes in two matched sequences rather than penalizing all
// edges just because the camera is moving. The reference also has residual noise.
if config?["suite"] as? String == "noise" {
    let turning = config?["turn"] as? Bool ?? false
    if turning && other != root { fatalError("Turning reference must be in the same capture") }
    let dirs = try FileManager.default.contentsOfDirectory(atPath: other.path)
    guard let ref = dirs.first(where: { $0.hasPrefix("clean-") && $0.hasSuffix("-glossy16") }) else {
        fatalError("Noise metrics require 8 diffuse and 16 glossy samples, optionally in the second directory")
    }
    let tile = 40, cols = width / 40, rows = height / 40
    // Time averaging alone can hide sparkling pixels, and frame differences
    // alone miss stable grain. Measure both against the same 16-frame target.
    func floorGrain(_ a: [Float], _ ref: [Float]) -> Double {
        var total = 0.0
        for y in 420..<540 {
            for x in 604..<764 {
                let p = y * width + x, dy = width * 4
                let horizontal = (a[p - 4] - ref[p - 4]) + (a[p + 4] - ref[p + 4])
                let vertical = (a[p - dy] - ref[p - dy]) + (a[p + dy] - ref[p + dy])
                total += Double(abs((a[p] - ref[p]) - (horizontal + vertical) * 0.25))
            }
        }
        return total / (160 * 120)
    }
    func delta(_ pass: String, _ label: String, _ phase: String, _ frames: [[Float]], _ target: [[Float]],
               previous: [Float]? = nil, settled: [Float]? = nil) {
        let moving = phase == "move"
        var bins = [Int](repeating: 0, count: 510 * 16 + 1)
        var tiles = [Float](repeating: 0, count: cols * rows)
        var sum = 0.0, brightness = 0.0, large = 0, flashes = 0, error = 0.0
        var edge = 0.0, contrast = 0.0, contrastRef = 0.0, nEdge = 0
        var reflected = 0, reflectedError = 0.0, reflectedGrad = 0.0, reflectedRef = 0.0
        var mirrorLag = 0.0, mirrorEnergy = 0.0, nMirrorMotion = 0
        var trail = 0.0, energy = 0.0, trailMAE = 0.0, nTrail = 0
        for f in frames.indices {
            let a = frames[f], b = target[moving ? f : 0]
            for i in a.indices {
                brightness += Double(a[i])
                error += Double(abs(a[i] - b[i]))
            }
            // Regress residuals on a reference-only motion template. Positive
            // correlation means the error preserves some of the earlier image.
            // Use a centered difference to reduce the bias from spatial blur.
            if moving && f > 0 && f+1 < frames.count {
                let past = target[f-1], next = target[f+1]
                for i in a.indices {
                    let motion = Double(past[i] - next[i]) * 0.5
                    if abs(motion) < 24 { continue }
                    let diff = Double(a[i] - b[i])
                    trail += diff * motion
                    energy += motion * motion
                    trailMAE += abs(diff)
                    nTrail += 1
                }
            } else if let past = previous, let rest = settled {
                // Subtract each mode's *own* steady image at the identical
                // pose. A permanently softer reflection is not a ghost.
                for i in a.indices {
                    let motion = Double(past[i] - b[i])
                    if abs(motion) < 32 { continue }
                    let diff = Double(a[i] - rest[i])
                    trail += diff * motion
                    energy += motion * motion
                    trailMAE += abs(diff)
                    nTrail += 1
                }
            }
            if f > 0 {
                let prev = frames[f - 1], prevRef = target[moving ? f - 1 : 0]
                for i in a.indices {
                    let d = abs((a[i] - prev[i]) - (moving ? (b[i] - prevRef[i]) : 0))
                    bins[min(510 * 16, Int(d * 16 + 0.5))] += 1
                    sum += Double(d)
                    if d > 4 { large += 1 }
                    if d > 16 { flashes += 1 }
                    tiles[(i / width / tile) * cols + i % width / tile] += d
                }
            }
        }
        // Use the time average on a fixed camera to avoid rewarding noise as detail.
        let evaluated = moving ? frames : [average(frames)]
        for f in evaluated.indices {
            let a = evaluated[f], b = target[f]
            // The iron wall is ~12 blocks away in the camera's forward
            // direction. The last 16 movement frames approach the static
            // pose from 1 to 1/16 block to its right. Shift the interior
            // mask by f_pixels * offset / depth (~43 px per block); the
            // inset covers the small variation in depth along this wall.
            let shift = moving ? Int((43.0 * Double(frames.count - f) / 16.0).rounded()) : 0
            // Pure camera rotation has a depth-independent warp. Rotate each
            // current pixel ray back to the original metal camera (pitch 4°).
            let angle = 1.5 * Double(frames.count - f) * .pi / 180.0
            let sinYaw = sin(angle), cosYaw = cos(angle)
            let sinP = sin(4 * Double.pi / 180), cosP = cos(4 * Double.pi / 180)
            let focal = 360.0 / tan(35 * Double.pi / 180)
            for i in edgePixels(b) {
                let dx = b[i + 4] - b[i - 4], dy = b[i + 4 * width] - b[i - 4 * width]
                let jump = abs(dx) >= abs(dy) ? 4 : 4 * width
                let d = b[i + jump] - b[i - jump]
                // Signed projection: reversed or unrelated gradients do not get credit.
                contrast += Double((a[i + jump] - a[i - jump]) * d)
                contrastRef += Double(d * d)
                edge += Double(abs(a[i] - b[i]))
                nEdge += 1
                // Back of the iron display, away from the frame and foreground
                // sign. The mask follows the receiver, not the moving reflection.
                if label == "metal" {
                    var x = i % width + shift, y = i / width
                    if moving && turning {
                        let u = (Double(i % width) + 0.5 - 640) / focal
                        let v = (360 - Double(y) - 0.5) / focal
                        let vertical = cosP * v - sinP
                        let forward = cosYaw * (cosP + v * sinP) - sinYaw * u
                        let scale = focal / (cosP * forward - sinP * vertical)
                        x = Int(640 + scale * (cosYaw * u + sinYaw * (cosP + v * sinP)))
                        y = Int(360 - scale * (sinP * forward + cosP * vertical))
                    }
                    if (593..<700).contains(x) && (196..<379).contains(y)
                        && !((611..<676).contains(x) && (308..<350).contains(y)) {
                        reflectedError += Double(abs(a[i] - b[i]))
                        reflectedGrad += Double((a[i + jump] - a[i - jump]) * d)
                        reflectedRef += Double(d * d)
                        reflected += 1
                        // Use a lower motion threshold for low-contrast reflected
                        // edges. Large foreground signs dominate the full frame.
                        if moving && f > 0 && f + 1 < target.count {
                            let motion = Double(target[f - 1][i] - target[f + 1][i]) * 0.5
                            if abs(motion) >= 8 {
                                mirrorLag += Double(a[i] - b[i]) * motion
                                mirrorEnergy += motion * motion
                                nMirrorMotion += 1
                            }
                        }
                    }
                }
            }
        }
        let count = Double(max(1, (frames.count - 1) * width * height))
        let pixels = Double(frames.count * width * height)
        let peak = tiles.max()!, pos = tiles.firstIndex(of: peak)!
        func quantile(_ q: Double) -> Double {
            var n = 0
            for i in bins.indices {
                n += bins[i]
                if Double(n) >= q * count { return Double(i) / 16.0 }
            }
            return 0
        }
        let change = frames.count > 1 ? String(format: "%.4f,%.3f,%.3f,%.5f,%.5f,%.4f,%d,%d",
            sum / count, quantile(0.99), quantile(0.999), 100 * Double(large) / count,
            100 * Double(flashes) / count, Double(peak) / Double(tile * tile * (frames.count - 1)),
            pos % cols * tile, pos / cols * tile) : ",,,,,,,"
        let lag = nTrail > 0 ? String(format: "%.5f,%.4f,%d", trail / energy, trailMAE / Double(nTrail), nTrail) : ",,"
        let mirror = reflected > 0 ? String(format: "%.4f,%.4f,%d", reflectedError / Double(reflected),
            reflectedGrad / reflectedRef, reflected) : ",,"
        // Keep the locations of the fluctuations, not just the worst tile.
        // Write one space-delimited field so the offline viewer can render
        // both runs with one fixed scale, without reading PNGs into a canvas.
        let tileMeans = (moving || phase == "static") ? tiles.map {
            String(format: "%.4f", Double($0) / Double(tile * tile * (frames.count - 1)))
        }.joined(separator: " ") : ""
        var floor = ","
        if label == "gallery" && phase == "static" {
            let single = frames.reduce(0.0) { $0 + floorGrain($1, target[0]) } / Double(frames.count)
            floor = String(format: "%.4f,%.4f", single, floorGrain(evaluated[0], target[0]))
        }
        let motion = nMirrorMotion > 0 ? String(format: "%.5f,%d", mirrorLag / mirrorEnergy, nMirrorMotion) : ","
        print(String(format: "%@,%@,%@,%.3f,%@,%.4f,%.4f,%.4f,%@,%@,%@,%@,%@,%@", label, pass, phase,
            brightness / pixels, change, error / pixels, edge / Double(max(1,nEdge)), contrast / max(1,contrastRef),
            lag, mirror, other.lastPathComponent, floor, motion, tileMeans))
    }
    print("view,mode,phase,mean_y,delta,p99,p999,pct_gt4,pct_gt16,worst40,x,y,mae_vs_reference,edge_mae,edge_contrast,lag_projection,lag_mae,lag_n,reflection_edge_mae,reflection_contrast,reflection_n,reference_run,floor_grain,floor_fixed,mirror_lag,mirror_lag_n,tile_deltas")
    for (view, name) in ["gallery", "aisle", "skylight", "metal"].enumerated() {
        let start = view * 216
        if !poseWindows.isEmpty {
            let fixed = (0..<16).map { f in
                average(poseWindows[view * 16 + f].map { luma(ref, $0, other) })
            }
            for pass in passes {
                delta(pass, name, "move", (128..<144).map { luma(pass, start + $0) }, fixed)
            }
            continue
        }
        let target = [average((80..<96).map { luma(ref, start + $0, other) })]
        let travel = (128..<144).map { luma(ref, start + $0, other) }
        let stop = [average((212..<216).map { luma(ref, start + $0, other) })]
        for pass in passes {
            delta(pass, name, "static", (80..<96).map { luma(pass, start + $0) }, target)
            delta(pass, name, "move", (128..<144).map { luma(pass, start + $0) }, travel)
            let late = (212..<216).map { luma(pass, start + $0) }
            let rest = average(late)
            for n in [0,1,2,4,8,16,24] {
                delta(pass, name, "stop" + String(n), [luma(pass, start + 144 + n)], stop,
                      previous: travel.last, settled: rest)
            }
            delta(pass, name, "settled", late, stop)
        }
    }
    exit(0)
}
if config?["suite"] as? String == "shore" {
    // First three masks are registered only to the initial view. Measure
    // the other three views full frame. Neither reference is ground truth.
    let areas = [("building",625..<705,278..<365), ("sky",320..<470,281..<390),
                 ("shore",535..<941,280..<436), ("frame",0..<width,0..<height)]
    let names = ["water", "right", "near", "open"]
    let reference = passes.first { $0.hasSuffix("-lumen") }!
    print("mode,view,area,mean_y,mae_vs_lumen,frame_delta,pct_gt16")
    for (view, name) in names.enumerated() {
        let end = (view + 1) * 136
        let rows = (end-8)..<end
        let target = average(rows.map { luma(reference, $0) })
        for pass in passes {
            let frames = rows.map { luma(pass, $0) }
            for (area, xs, ys) in areas where view == 0 || area == "frame" {
                var sum = 0.0, error = 0.0, delta = 0.0, changed = 0.0
                for (index, frame) in frames.enumerated() {
                    for y in ys {
                        for x in xs {
                            let p = y * width + x
                            sum += Double(frame[p])
                            error += Double(abs(target[p] - frame[p]))
                            if index > 0 {
                                let d = abs(frame[p] - frames[index-1][p])
                                delta += Double(d)
                                if d > 16 { changed += 1 }
                            }
                        }
                    }
                }
                let n = Double(xs.count * ys.count * frames.count)
                let pairs = Double(xs.count * ys.count * (frames.count - 1))
                let values = [sum/n, error/n, delta/pairs, changed*100/pairs]
                print("\(pass),\(name),\(area)," + values.map { String(format: "%.5f", $0) }.joined(separator: ","))
            }
        }
    }
    exit(0)
}
if config?["suite"] as? String == "optics" {
    // The front of each lamp at Z=-2 reflects through the iron face at Z=10.
    // At a Z=3.5 eye its virtual image is 18.5 blocks away. The nearer masks
    // are 16.5–17.5 blocks from the eye along this reflected optical path.
    let focal = 360.0 / tan(32.0 * Double.pi / 180)
    let spots = [("opaque",10,0), ("red",5,0), ("gap",0,-8),
                 ("slab",0,8), ("pane",-5,0), ("open",-10,0)]
    print("mode,spot,x,y,red,green,blue,luma")
    for pass in passes {
        let images = (124..<128).map { rgba(pass, $0) }
        for (name, dx, dy) in spots {
            let cx = Int((640.0 - focal * Double(dx) / 18.5).rounded()), cy = 360 + dy
            let halfHeight = dx == 0 ? 3 : 12
            var r = 0, g = 0, b = 0, n = 0
            for image in images {
                for y in (cy - halfHeight)..<(cy + halfHeight) {
                    for x in (cx - 16)..<(cx + 16) {
                        let p = 4 * (width * y + x)
                        r += Int(image[p])
                        g += Int(image[p+1])
                        b += Int(image[p+2])
                        n += 1
                    }
                }
            }
            let rgb = [r,g,b].map { Double($0) / Double(n) }
            let l = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]
            print(String(format: "%@,%@,%d,%d,%.3f,%.3f,%.3f,%.3f", pass, name, cx, cy, rgb[0], rgb[1], rgb[2], l))
        }
    }
    exit(0)
}
if config?["suite"] as? String == "edit" {
    print("pass,row,mean_y,wall_y")
    for pass in passes {
        let files = try FileManager.default.contentsOfDirectory(atPath: root.appendingPathComponent(pass).path)
        for file in files.sorted() where file.hasPrefix("frame_") && file.hasSuffix(".png") {
            guard let row = Int(file.dropFirst(6).dropLast(4)) else { fatalError("Invalid frame name") }
            let a = luma(pass, row)
            let light = a.reduce(0.0) { $0 + Double($1) } / Double(a.count)
            var wall = 0.0
            for y in 106..<254 {
                for x in 444..<678 { wall += Double(a[y * width + x]) }
            }
            print(String(format: "%@,%d,%.3f,%.3f", pass, row, light, wall / (148 * 234)))
        }
    }
    exit(0)
}
if config?["suite"] as? String == "sky" {
    guard let baseline = passes.first(where: { $0.hasSuffix("-native") }) else { fatalError("Missing native baseline") }
    print("view,mode,area,mean_y,frame_delta,mae_vs_native,p95_abs_error")
    for (view, name) in ["clouds", "plaza", "water"].enumerated() {
        let target = average(frames(baseline, view, 144, other))
        for pass in passes {
            let series = frames(pass, view, 144)
            let mean = average(series)
            for (area, rows) in [("all", height), ("top", height/3)] {
                var histogram = [Int](repeating: 0, count: 256)
                var light = 0.0, diff = 0.0, error = 0.0
                let n = width * rows
                for i in 0..<n {
                    light += Double(mean[i])
                    for t in 1..<series.count { diff += Double(abs(series[t][i] - series[t-1][i])) }
                    let e = abs(target[i] - mean[i])
                    error += Double(e)
                    histogram[min(255, Int(e.rounded()))] += 1
                }
                var p95 = 0, count = 0
                while p95 < 255 && count + histogram[p95] < n * 95 / 100 {
                    count += histogram[p95]
                    p95 += 1
                }
                let delta = diff / Double(n * (series.count - 1))
                print(String(format: "%@,%@,%@,%.3f,%.3f,%.3f,%d", name, pass, area,
                             light / Double(n), delta, error / Double(n), p95))
            }
        }
    }
    exit(0)
}
if config?["suite"] as? String == "tunnel" {
    print("view,mode,wall_y,frame_delta,max_y,bright_pixels")
    for (view, name) in ["closed_24", "closed_44", "closed_54", "closed_66",
                         "open_24", "open_44", "open_54", "open_66",
                         "dim_24", "dim_44", "dim_54", "dim_66"].enumerated() {
        for pass in passes {
            let a = frames(pass, view, 96)
            var light = 0.0, delta = 0.0
            // Keep the central area inside the white back wall at all distances.
            for y in 330..<390 {
                for x in 610..<670 {
                    let i = y * width + x
                    for f in a { light += Double(f[i]) }
                    for j in 1..<4 { delta += Double(abs(a[j][i] - a[j-1][i])) }
                }
            }
            // The center can be black while a single corner leaks light. Also
            // inspect the peak and the worst frame's count above 32 / 255.
            let peak = a.map { $0.max()! }.max()!
            let bright = a.map { frame in frame.reduce(0) { $0 + ($1 > 32 ? 1 : 0) } }.max()!
            print(String(format: "%@,%@,%.3f,%.3f,%.3f,%d", name, pass, light / 14400, delta / 10800, peak, bright))
        }
    }
    exit(0)
}
if config?["suite"] as? String == "settle" {
    guard let reference = passes.first(where: { $0.hasSuffix("-reference") }) else { fatalError("Missing reference pass") }
    print("view,mode,offset,mae_vs_settled,mae_vs_8spp_settled,center_vs_8spp_settled")
    for (view, name) in ["skylight", "forge", "metal"].enumerated() {
        let start = view * 168 + 72
        let target = average(frames(reference, view, 168))
        for pass in passes {
            let settled = average(frames(pass, view, 168))
            for offset in [0, 1, 2, 4, 8, 16, 24, 95] {
                let a = luma(pass, start + offset)
                var error = 0.0, bias = 0.0, center = 0.0
                for i in a.indices {
                    error += Double(abs(a[i] - settled[i]))
                    let e = Double(abs(a[i] - target[i]))
                    bias += e
                    // The central area includes the edge of the moving occluder.
                    if (240..<1040).contains(i % width) && (100..<620).contains(i / width) { center += e }
                }
                let count = Double(a.count)
                print(String(format: "%@,%@,%d,%.3f,%.3f,%.3f", name, pass, offset,
                             error / count, bias / count, center / (800 * 520)))
            }
        }
    }
    exit(0)
}
let bounce = config?["suite"] as? String == "bounce"
guard bounce || config?["suite"] as? String == "filter" else { fatalError("Unsupported image fixture") }
let targets = try FileManager.default.contentsOfDirectory(atPath: other.path).filter { $0.hasPrefix("clean-") }.sorted()
let ref = targets.first { $0.hasSuffix(bounce ? "-perhit8" : "-reference") }
if other != root && ref == nil { fatalError("Baseline has no reference pass") }
let frameCount = bounce ? 128 : 72
print("view,mode,mean_y,frame_delta,mae_vs_8spp,wall_delta_4px,wall_delta_20px,edge_mae,edge_pixels")
for (view, name) in ["skylight", "lantern", "forge", "metal"].enumerated() {
    let reference = ref.map { average(frames($0, view, frameCount, other)) }
    let edges = reference.map(edgePixels) ?? []
    for pass in passes {
        let series = frames(pass, view, frameCount)
        let mean = average(series)
        var diff = 0.0, error = 0.0
        for i in mean.indices {
            for t in 1..<series.count { diff += Double(abs(series[t][i] - series[t-1][i])) }
            if let target = reference { error += Double(abs(target[i] - mean[i])) }
        }
        let n = Double(mean.count)
        let light = mean.reduce(0.0) { $0 + Double($1) } / n
        let delta = diff / n / Double(series.count - 1)
        let mae = reference == nil ? "" : String(format: "%.3f", error / n)
        let wall = view < 2 ? String(format: "%.3f,%.3f", wallResidual(mean, 4), wallResidual(mean, 20)) : ","
        var edge = ""
        if let target = reference, !edges.isEmpty {
            var sum = 0.0
            for i in edges { sum += Double(abs(target[i] - mean[i])) }
            edge = String(format: "%.3f", sum / Double(edges.count))
        }
        print(String(format: "%@,%@,%.3f,%.3f,%@,%@,%@,%d", name, pass, light, delta, mae, wall, edge, edges.count))
    }
}
