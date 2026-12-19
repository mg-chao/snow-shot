// Generate the static RGBA desktop used by the offscreen MP4 quality fixture.
import CoreGraphics
import CoreText
import Foundation

let args = CommandLine.arguments
guard args.count == 5, let w = Int(args[1]), let h = Int(args[2]),
  (128...4096).contains(w), (128...4096).contains(h),
  w.isMultiple(of: 2), h.isMultiple(of: 2),
  let provider = CGDataProvider(url: URL(fileURLWithPath: args[3]) as CFURL),
  let test = CGFont(provider)
else {
  FileHandle.standardError.write(Data("expected even WIDTH HEIGHT FONT.ttf OUTPUT.rgba\n".utf8))
  exit(1)
}
let ctx = CGContext(
  data: nil, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
  space: CGColorSpace(name: CGColorSpace.sRGB)!,
  bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
func color(_ n: Int) -> CGColor {
  CGColor(
    red: CGFloat(n >> 16) / 255, green: CGFloat(n >> 8 & 255) / 255,
    blue: CGFloat(n & 255) / 255, alpha: 1)
}
func box(_ x: Int, _ y: Int, _ width: Int, _ height: Int, _ n: Int) {
  ctx.setFillColor(color(n))
  ctx.fill(CGRect(x: x, y: h - y - height, width: width, height: height))
}
func line(_ x: Int, _ y: Int, _ font: CTFont, _ n: Int, _ content: String) {
  let s = NSAttributedString(
    string: content,
    attributes: [
      NSAttributedString.Key(kCTFontAttributeName as String): font,
      NSAttributedString.Key(kCTForegroundColorAttributeName as String): color(n),
    ])
  ctx.textPosition = CGPoint(x: x, y: h - y)
  CTLineDraw(CTLineCreateWithAttributedString(s), ctx)
}
box(0, 0, w, h, 0xfafafc)
box(w / 2, 0, w / 2, h, 0x141922)
let sizes = [10, 11, 12, 13, 14, 16]
let palette = [0x151824, 0x52545a, 0x0844dd, 0xb43821, 0x777a82, 0x00946c]
let dark = [0xeef2ff, 0x7edcff, 0xeea876, 0xe075b4, 0x969eaa, 0x84ddb1]
ctx.setShouldSmoothFonts(false)
for i in 0..<(h / 20) {
  let y = 17 + i * 21
  let s = CGFloat(sizes[(i * 5 + 1) % 6])
  let font = CTFontCreateWithName((i % 2 == 0 ? "Menlo" : "Helvetica") as CFString, s, nil)
  let numbers = CTFontCreateWithGraphicsFont(test, s, nil, nil)
  for x in stride(from: 0, to: w, by: w / 2) {
    let light = x == 0
    ctx.saveGState()
    ctx.clip(to: CGRect(x: x, y: 0, width: w / 2, height: h))
    line(x + 5, y, numbers, light ? 0x727880 : 0x858791, String(format: "%03d", i))
    line(
      x + 33, y, font, (light ? palette : dark)[i % 6],
      (light
        ? "Snow Shot  |  il1I  O0Q  8B   ≥  2ⁿ   24.06 ms   Screen recording  精细文字  "
        : "let pixel_\(i) = sample(x + 1, y) * 0.125;  // RGB → Y'CbCr  ")
        + String(repeating: "  frame_\(i) [1, 2, 1]   {:.03}  ", count: w / 200))
    ctx.restoreGState()
  }
}
let top = 3 * h / 4
box(0, top, w, h - top, 0xeceff2)
for x in 0..<w {
  let v = Double(x)
  let t = (sin(v * 0.03) + cos(v * 0.019) + 2) * 0.25
  let y = top + 6 + Int(t * Double(h / 4 - 14))
  if x < w / 2 {
    if x % 11 == 1 { box(x, top, 1, h - top, 0x8993a2) }
    if x % 17 == 4 { box(x, top, 1, h - top, 0xff3262) }
    if x % 23 < 2 { box(x, y, 2, h - y, 0x3b71df) }
    if x % 5 == 2 { box(x, top + 4, 1, h / 18, 0x212732) }
    box(x, y, 1, 2, 0x0f1828)
  } else {
    for j in top..<h {
      let u = Double(j)
      let fine = sin(0.42 * v + cos(u * 0.21)) * sin(0.38 * u)
      let r = Int(114 + 65 * sin(u * 0.061 + v * 0.034) + 27 * fine)
      let g = Int(38 + 156 * t + 23 * fine)
      let b = Int(128 + 100 * cos(u * 0.022 - v * 0.071))
      box(x, j, 1, 1, (r << 16) + (g << 8) + b)
    }
  }
}
try Data(bytes: ctx.data!, count: w * h * 4).write(to: URL(fileURLWithPath: args[4]))
