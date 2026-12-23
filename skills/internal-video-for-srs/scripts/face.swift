// face IMAGE...: print the median center of the face as "x y", from 0 to 1, with y from the top.
import Foundation
import ImageIO
import Vision

@main struct Face {
  static func main() {
    var xs = [Double](), ys = [Double]()
    for path in CommandLine.arguments.dropFirst() {
      guard let source = CGImageSourceCreateWithURL(URL(fileURLWithPath: path) as CFURL, nil),
            let image = CGImageSourceCreateImageAtIndex(source, 0, nil) else { continue }
      let request = VNDetectFaceRectanglesRequest()
      try? VNImageRequestHandler(cgImage: image).perform([request])
      guard let box = request.results?.max(by: { $0.boundingBox.width < $1.boundingBox.width })?.boundingBox else { continue }
      xs.append(box.midX)
      ys.append(1 - box.midY)
    }
    if xs.isEmpty { exit(1) }
    print(xs.sorted()[xs.count / 2], ys.sorted()[ys.count / 2])
  }
}
