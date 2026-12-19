// Scrolling single-window source for animation_window_benchmark. Print the
// window number once it is on screen, then exit after four minutes at most.
import AppKit

let app = NSApplication.shared
app.setActivationPolicy(.accessory)
let frame = NSRect(x: 30, y: 40, width: 640, height: 360)
let window = NSWindow(contentRect: frame, styleMask: .borderless, backing: .buffered, defer: false)
window.hasShadow = false
window.ignoresMouseEvents = true
window.level = .init(rawValue: -2)
let root = NSView(frame: frame)
window.contentView = root
root.wantsLayer = true

let layer = CALayer()
layer.frame = CGRect(x: 0, y: 0, width: 1280, height: 360)
let gradient = CAGradientLayer()
gradient.frame = layer.bounds
gradient.colors = (0...16).map {
    NSColor(calibratedHue: CGFloat($0 % 8) / 8, saturation: 0.76, brightness: 0.87, alpha: 1).cgColor
}
gradient.startPoint = CGPoint(x: 0, y: 0.5)
gradient.endPoint = CGPoint(x: 1, y: 0.5)
layer.addSublayer(gradient)
for i in 0..<40 {
    let text = CATextLayer()
    text.foregroundColor = NSColor.white.cgColor
    text.string = "Snow Shot   0123456789   Playback"
    text.fontSize = 19
    text.contentsScale = 2
    text.frame = CGRect(x: (i % 4) * 320, y: (i / 4) * 36, width: 315, height: 32)
    layer.addSublayer(text)
}
root.layer!.addSublayer(layer)

let motion = CABasicAnimation(keyPath: "transform.translation.x")
motion.fromValue = 0
motion.toValue = -640
motion.duration = 3
motion.repeatCount = Float.infinity
layer.add(motion, forKey: "scroll")
window.orderFrontRegardless()
print(window.windowNumber)
fflush(stdout)
Timer.scheduledTimer(withTimeInterval: 240, repeats: false) { _ in NSApp.terminate(nil) }
app.run()
