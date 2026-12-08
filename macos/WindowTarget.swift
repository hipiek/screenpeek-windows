import Foundation
import CoreGraphics

func fail(_ text: String) -> Never {
    FileHandle.standardError.write(Data((text + "\n").utf8))
    exit(1)
}
let args = CommandLine.arguments
if args.count == 2 && args[1] == "permission" {
    print(CGPreflightScreenCaptureAccess() ? "PERMISSION_GRANTED" : "PERMISSION_NEEDED")
    exit(0)
}
guard args.count == 3, args[1] == "window" else { fail("Usage: window-target window NAME") }
guard CGPreflightScreenCaptureAccess() else { fail("macOS Screen Recording permission is required.") }
let requested = args[2]
guard let windows = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID)
    as? [[String: Any]] else { fail("macOS did not report eligible windows.") }
func equal(_ a: String, _ b: String) -> Bool { a.compare(b, options: [.caseInsensitive, .diacriticInsensitive]) == .orderedSame }
var best = 0
var ids: Set<UInt32> = []
for w in windows {
    guard (w[kCGWindowLayer as String] as? NSNumber)?.intValue == 0,
          let number = (w[kCGWindowNumber as String] as? NSNumber)?.uint32Value,
          number != 0 else { continue }
    let owner = (w[kCGWindowOwnerName as String] as? String) ?? ""
    let title = (w[kCGWindowName as String] as? String) ?? ""
    if equal(owner, "ChatGPT") && requested.range(of: "ChatGPT", options: .caseInsensitive) == nil { continue }
    let rank = equal(title, requested) ? 3 : equal(owner, requested) ? 2 :
        (title.range(of: requested, options: [.caseInsensitive, .diacriticInsensitive]) != nil ? 1 : 0)
    if rank > best { best = rank; ids = [number] } else if rank != 0 && rank == best { ids.insert(number) }
}
guard ids.count == 1, let id = ids.first else { fail("No unique eligible window. Name its exact title; no display was captured.") }
print(id)
