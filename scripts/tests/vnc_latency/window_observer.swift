import AppKit
import Foundation
import ScreenCaptureKit
import CoreMedia
import CoreVideo
import QuartzCore
import Darwin

// Emit only the two test-marker colours and their receipt times. No desktop frames are saved.
final class Observer: NSObject, SCStreamOutput, SCStreamDelegate {
    var pos: (Int, Int)?
    var previous = "?"
    var bits: [(Int, Int)] = []
    var markerSamples: [(Int, Int)] = []
    var previousWhole = "?"
    var lastNumber = -1
    var lastHealth = 0.0
    func stream(_ stream: SCStream, didStopWithError error: Error) {
        print("OBSERVER_STOP", (error as NSError).domain, (error as NSError).code)
        fflush(stdout)
    }
    func stream(_ stream: SCStream, didOutputSampleBuffer sample: CMSampleBuffer, of outputType: SCStreamOutputType) {
        let now = Date().timeIntervalSince1970
        if now - lastHealth >= 1 {
            print("CAPTURE_CALLBACK", Int64(now*1e9), sample.imageBuffer != nil)
            fflush(stdout)
            lastHealth = now
        }
        guard let pb = sample.imageBuffer else { return }
        CVPixelBufferLockBaseAddress(pb, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(pb,.readOnly) }
        guard let addr = CVPixelBufferGetBaseAddress(pb) else { return }
        let w = CVPixelBufferGetWidth(pb), h = CVPixelBufferGetHeight(pb), stride = CVPixelBufferGetBytesPerRow(pb)
        let bytes = addr.assumingMemoryBound(to: UInt8.self)
        func color(_ x: Int, _ y: Int) -> String {
            let i = y*stride + x*4
            let b=bytes[i], g=bytes[i+1], r=bytes[i+2]
            if r>180 && b>180 && g<70 { return "M" }
            if g>180 && b<70 && r<70 { return "G" }
            return "?"
        }
        if pos == nil {
            // The fixture starts magenta. Select the widest solid magenta run with a solid interior.
            var width = 7
            for y in 5..<(h-5) {
                var x=1
                while x<w {
                    if color(x,y) != "M" { x+=1; continue }
                    let start=x
                    while x<w && color(x,y)=="M" { x+=1 }
                    let mid=(x+start)/2
                    if x-start>width && color(mid,y-3)=="M" && color(mid,y+3)=="M" {
                        width=x-start; pos=(mid,y)
                    }
                }
            }
            if let (x,y)=pos {
                var l=x,r=x,t=y,b=y
                while l>0 && color(l-1,y)=="M" {l-=1}
                while r+1<w && color(r+1,y)=="M" {r+=1}
                while t>0 && color(x,t-1)=="M" {t-=1}
                while b+1<h && color(x,b+1)=="M" {b+=1}
                for iy in [1, 2, 3] {
                    for ix in [1, 2, 3] {
                        markerSamples.append((l + (r-l)*ix/4, t + (b-t)*iy/4))
                    }
                }
                let scale=Double(r-l+1)/128.0
                let by=Int((Double(t+b)/2 + 80*scale).rounded())
                bits=(0..<8).map { (Int((Double(l)+Double(8+$0*16)*scale).rounded()),by) }
                print("MARK",x,y,w,h);fflush(stdout)
            }
        }
        if bits.count==8 {
            var value=0,valid=true
            for (j,pt) in bits.enumerated() {
                let (px,py)=pt
                if px<0 || py<0 || px>=w || py>=h {valid=false;break}
                let i=py*stride+px*4
                let bg=[bytes[i],bytes[i+1],bytes[i+2]]
                if bg.min()! >= 170 {value |= 1<<j}
                else if bg.max()! > 85 {valid=false;break}
            }
            if valid && value != lastNumber {
                print("FRAME",value,Int64(Date().timeIntervalSince1970*1e9))
                fflush(stdout);lastNumber=value
            }
        }
        if let (x,y)=pos {
            let c=color(x,y)
            if c != previous {
                print("COLOR",c,Int64(Date().timeIntervalSince1970 * 1e9))
                fflush(stdout); previous=c
            }
            guard (c == "M" || c == "G"), markerSamples.count == 9 else { return }
            if previousWhole != c && markerSamples.allSatisfy({ point in
                let (px, py) = point
                return px >= 0 && py >= 0 && px < w && py < h && color(px, py) == c
            }) {
                print("WHOLE_COLOR", c, Int64(Date().timeIntervalSince1970 * 1e9))
                fflush(stdout)
                previousWhole = c
            }
        }
    }
}
@main struct Main {
    @MainActor static var retainedStream: SCStream?
    @MainActor static var retainedObserver: Observer?

    @MainActor static func main() {
        let app = NSApplication.shared
        app.setActivationPolicy(.prohibited)
        Task {
            do { try await start() }
            catch { print("OBSERVER_ERROR",error.localizedDescription); fflush(stdout); exit(2) }
        }
        app.run()
    }

    @MainActor static func start() async throws {
        _ = CGMainDisplayID()
        let content = try await SCShareableContent.excludingDesktopWindows(true,onScreenWindowsOnly:false)
        let windows = content.windows.filter { w in
            w.owningApplication?.applicationName.lowercased().contains("emulator") == true &&
            (w.title == "Emulator" || w.title?.contains("FoldReview1024") == true) &&
            w.frame.width > 600
        }
        guard windows.count == 1, let w = windows.first else {
            throw NSError(domain: "Expected one visible QA emulator", code: 1)
        }
        print("WINDOW",w.windowID,w.title ?? "",w.frame)
        fflush(stdout)
        guard let owner = w.owningApplication, let app = NSRunningApplication(processIdentifier: owner.processID) else { throw NSError(domain:"Missing emulator process",code:2) }
        app.activate(options: [])
        try await Task.sleep(nanoseconds: 250_000_000)
        let filter=SCContentFilter(desktopIndependentWindow:w)
        let config=SCStreamConfiguration()
        config.width=Int(w.frame.width);config.height=Int(w.frame.height)
        config.minimumFrameInterval=CMTime(value:1,timescale:60);config.queueDepth=3;config.showsCursor=false
        config.ignoreShadowsSingleWindow=true;config.pixelFormat=kCVPixelFormatType_32BGRA
        let observer=Observer();let stream=SCStream(filter:filter,configuration:config,delegate:observer)
        try stream.addStreamOutput(observer,type:.screen,sampleHandlerQueue:DispatchQueue(label:"test-marker"))
        try await stream.startCapture()
        retainedStream = stream
        retainedObserver = observer
    }
}
