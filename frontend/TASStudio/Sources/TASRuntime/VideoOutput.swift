import Foundation
import TASWire

package struct VideoOutput {
    package let destination: URL
    package let ffmpeg: URL

    package init(destination: URL, environment: [String: String]) throws {
        let search = (environment["PATH"] ?? "").split(separator: ":").map(String.init)
        let candidates = (search + ["/opt/homebrew/bin", "/usr/local/bin"]).map { "\($0)/ffmpeg" }
        let paths = environment["MHGU_TAS_FFMPEG"].map { [$0] } ?? candidates
        guard let executable = paths.first(where: FileManager.default.isExecutableFile(atPath:)) else {
            throw ProtocolError.invalidMessage("Install FFmpeg with libx264 or set MHGU_TAS_FFMPEG to its executable path.")
        }
        self.destination = destination
        self.ffmpeg = URL(fileURLWithPath: executable)
    }
}

struct PendingVideo {
    let output: VideoOutput
    let work: URL
    let pending: URL
    let encoderLog: URL
    let encoder: Process

    init(output: VideoOutput, pipe: Pipe) throws {
        let work = output.destination.deletingLastPathComponent()
            .appendingPathComponent(".mhgu-video-\(UUID())", isDirectory: true)
        let pending = work.appendingPathComponent("capture.mp4")
        let encoder = Process()
        encoder.executableURL = output.ffmpeg
        encoder.standardInput = pipe
        encoder.arguments = ["-v", "error", "-xerror", "-nostdin", "-f", "nut", "-i", "pipe:0",
                             "-map", "0:v:0", "-map", "0:a:0", "-fps_mode", "passthrough", "-enc_time_base:v", "1:19200000",
                             "-filter_threads", "1", "-c:v", "libx264", "-preset", "veryfast", "-crf", "18",
                             "-threads", "2", "-bf", "0", "-pix_fmt", "yuv420p", "-video_track_timescale", "19200000",
                             "-c:a", "aac", "-b:a", "192k",
                             "-movie_timescale", "19200000", "-movflags", "+faststart", "-n", pending.path]
        try FileManager.default.createDirectory(at: work, withIntermediateDirectories: false)
        self.output = output
        self.work = work
        self.pending = pending
        self.encoderLog = work.appendingPathComponent("ffmpeg.log")
        self.encoder = encoder
    }

    func failureMessage(gameStatus: Int32) -> String {
        let summary = "Video export failed. The game exited with status \(gameStatus) and FFmpeg with \(encoder.terminationStatus)."
        guard let log = try? FileHandle(forReadingFrom: encoderLog) else { return summary + " See terminal output." }
        defer { try? log.close() }
        let data = (try? log.read(upToCount: 4096)) ?? Data()
        let detail = String(decoding: data, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
        if gameStatus == 0 && detail.contains("No main startcode found") {
            return "FFmpeg found no video stream from the game. Rebuild MHGURecomp-TAS and select the rebuilt native game executable in TAS Studio."
        }
        if detail.contains("Stream map '0:a:0' matches no streams") {
            return "FFmpeg found no audio stream from the game. Rebuild MHGURecomp-TAS and select the rebuilt native game executable in TAS Studio."
        }
        return detail.isEmpty ? summary + " See terminal output." : summary + "\n" + detail
    }
}
