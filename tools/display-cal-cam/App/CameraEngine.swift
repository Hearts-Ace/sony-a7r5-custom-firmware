import AVFoundation
import Combine
import CoreMedia
import Foundation
import UIKit

enum FixedFocusTarget: String, CaseIterable, Identifiable {
    case top = "上屏"
    case center = "居中"
    case bottom = "下屏"

    var id: String { rawValue }

    /// Native landscape sensor-space point for Portrait (90 deg CW) top/bottom screens.
    /// In Portrait 90 deg CW: preview y (top->bottom) maps directly to sensor x (0->1), preview x=0.5 maps to sensor y=0.5.
    func devicePoint(forZoom zoom: CGFloat, meterOffset: CGFloat) -> CGPoint {
        let z = max(1.0, zoom)
        let off = max(0.08, min(0.42, meterOffset))
        switch self {
        case .top:    return CGPoint(x: 0.50 - off / z, y: 0.50)
        case .center: return CGPoint(x: 0.50, y: 0.50)
        case .bottom: return CGPoint(x: 0.50 + off / z, y: 0.50)
        }
    }
}

struct MeterReading {
    var leftLumaPct: Double = 0       // Top center (相机屏 上) linear brightness %
    var rightLumaPct: Double = 0      // Bottom center (Mac 屏 下) linear brightness %
    var leftPeakPct: Double = 0       // Top center peak channel %
    var rightPeakPct: Double = 0      // Bottom center peak channel %
    var deltaEV: Double = 0           // log2(top / bottom)

    var isBrightnessMatched: Bool {
        leftLumaPct > 2.0 && rightLumaPct > 2.0 && abs(deltaEV) <= 0.08
    }

    var isClipped: Bool {
        leftPeakPct >= 95.0 || rightPeakPct >= 95.0
    }
}

final class CameraEngine: NSObject, ObservableObject {
    let session = AVCaptureSession()

    @Published var meter = MeterReading()
    @Published var isRunning = false
    @Published var errorMessage: String?

    // Manual exposure, crop & metering geometry controls (main wide camera only)
    // 3.0x portrait center crop with Top/Bottom stacked dual screens (matches 222841 ~45cm sweet spot)
    @Published var zoomFactor: CGFloat = 3.0
    @Published var meterOffset: CGFloat = 0.20    // Vertical half-distance from center (Top = 0.5 - off, Bottom = 0.5 + off)
    @Published var shutterDenom: Double = 50      // 1/50s @ ISO 50 = ~3690/4095 peak ADU (0 clipping)
    @Published var isoValue: Float = 50
    @Published var minISO: Float = 32
    @Published var maxISO: Float = 800

    // Fixed-point autofocus (default ON, targeting top camera screen center; optional manual lock)
    @Published var focusTarget: FixedFocusTarget = .top
    @Published var focusLocked: Bool = false
    @Published var isAdjustingFocus: Bool = false
    @Published var lensPosition: Float = 0.5

    // DNG capture state
    @Published var isCapturing = false
    @Published var lastSavedURL: URL?
    @Published var captureCount = 0
    @Published var statusText = "主摄纯线性 Bayer DNG 就绪"

    private let sessionQueue = DispatchQueue(label: "com.lutgo.displaycalcam.session")
    private let meterQueue = DispatchQueue(label: "com.lutgo.displaycalcam.meter")

    private var videoDevice: AVCaptureDevice?
    private var focusObserver: NSKeyValueObservation?
    private var lensPosObserver: NSKeyValueObservation?
    private let photoOutput = AVCapturePhotoOutput()
    private let videoOutput = AVCaptureVideoDataOutput()
    private var bayerRawFormat: OSType = 0
    private var lastMeterTime: CFTimeInterval = 0
    private var activeMeterOffset: Double = 0.20
    private var activeZoomFactor: Double = 3.0

    func start() {
        switch AVCaptureDevice.authorizationStatus(for: .video) {
        case .authorized:
            sessionQueue.async { [weak self] in self?.configureAndStart() }
        case .notDetermined:
            AVCaptureDevice.requestAccess(for: .video) { [weak self] granted in
                if granted {
                    self?.sessionQueue.async { self?.configureAndStart() }
                } else {
                    DispatchQueue.main.async {
                        self?.errorMessage = "请在系统设置中允许相机权限"
                    }
                }
            }
        default:
            DispatchQueue.main.async {
                self.errorMessage = "相机权限未开启，请在设置中授权"
            }
        }
    }

    func stop() {
        sessionQueue.async { [weak self] in
            guard let self else { return }
            self.focusObserver?.invalidate()
            self.focusObserver = nil
            self.lensPosObserver?.invalidate()
            self.lensPosObserver = nil
            if self.session.isRunning {
                self.session.stopRunning()
            }
            DispatchQueue.main.async { self.isRunning = false }
        }
    }

    private func configureAndStart() {
        guard !session.isRunning else { return }

        // Strictly select physical back main wide-angle camera ONLY (no virtual multi-cam / macro switch)
        guard let device = AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .back) else {
            DispatchQueue.main.async { self.errorMessage = "未找到后置主摄像头" }
            return
        }
        videoDevice = device

        focusObserver = device.observe(\.isAdjustingFocus, options: [.new]) { [weak self] dev, _ in
            let adjusting = dev.isAdjustingFocus
            DispatchQueue.main.async { self?.isAdjustingFocus = adjusting }
        }
        lensPosObserver = device.observe(\.lensPosition, options: [.new]) { [weak self] dev, _ in
            let pos = dev.lensPosition
            DispatchQueue.main.async {
                if self?.focusLocked == false {
                    self?.lensPosition = pos
                }
            }
        }

        session.beginConfiguration()
        session.sessionPreset = .photo

        do {
            let input = try AVCaptureDeviceInput(device: device)
            if session.canAddInput(input) {
                session.addInput(input)
            } else {
                throw NSError(domain: "DisplayCalCam", code: 1, userInfo: [NSLocalizedDescriptionKey: "无法添加主摄输入"])
            }

            // Video output for real-time Top/Bottom center luminance metering (rotated 90 deg to Portrait)
            videoOutput.videoSettings = [
                kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA
            ]
            videoOutput.alwaysDiscardsLateVideoFrames = true
            videoOutput.setSampleBufferDelegate(self, queue: meterQueue)
            if session.canAddOutput(videoOutput) {
                session.addOutput(videoOutput)
                if let vConn = videoOutput.connection(with: .video), vConn.isVideoRotationAngleSupported(90) {
                    vConn.videoRotationAngle = 90
                }
            }

            // Photo output for pure linear Bayer RAW DNG
            if session.canAddOutput(photoOutput) {
                session.addOutput(photoOutput)
                if photoOutput.isAppleProRAWSupported {
                    photoOutput.isAppleProRAWEnabled = false
                }
            }

        } catch {
            session.commitConfiguration()
            DispatchQueue.main.async { self.errorMessage = error.localizedDescription }
            return
        }

        session.commitConfiguration()

        // Query availableRawPhotoPixelFormatTypes AFTER commitConfiguration (iOS requirement)
        bayerRawFormat = resolveBayerRawFormat()

        let fmtMinISO = device.activeFormat.minISO
        let fmtMaxISO = min(device.activeFormat.maxISO, 1600)
        let startISO = max(fmtMinISO, min(50, fmtMaxISO))

        DispatchQueue.main.async {
            self.minISO = fmtMinISO
            self.maxISO = fmtMaxISO
            self.isoValue = startISO
            if self.bayerRawFormat == 0 {
                self.errorMessage = "当前设备主摄不支持 Bayer RAW 输出"
            }
        }

        applyDeviceControls(
            shutterDenom: shutterDenom,
            iso: startISO,
            target: focusTarget,
            lockFocus: focusLocked,
            lensPos: lensPosition,
            triggerSingleAF: false,
            lockWB: true
        )
        session.startRunning()
        DispatchQueue.main.async { self.isRunning = true }
    }

    private func resolveBayerRawFormat() -> OSType {
        let formats = photoOutput.availableRawPhotoPixelFormatTypes
        if let pureBayer = formats.first(where: {
            AVCapturePhotoOutput.isBayerRAWPixelFormat($0) && !AVCapturePhotoOutput.isAppleProRAWPixelFormat($0)
        }) {
            return pureBayer
        }
        return formats.first ?? 0
    }

    func setZoom(_ factor: CGFloat) {
        let clamped = max(1.0, min(4.0, factor))
        self.zoomFactor = clamped
        meterQueue.async { [weak self] in
            self?.activeZoomFactor = Double(clamped)
        }
        sessionQueue.async { [weak self] in
            guard let self else { return }
            self.applyDeviceControls(
                shutterDenom: self.shutterDenom,
                iso: self.isoValue,
                target: self.focusTarget,
                lockFocus: self.focusLocked,
                lensPos: self.lensPosition,
                triggerSingleAF: !self.focusLocked,
                lockWB: false
            )
        }
    }

    func setMeterOffset(_ offset: CGFloat) {
        let clamped = max(0.10, min(0.40, offset))
        self.meterOffset = clamped
        meterQueue.async { [weak self] in
            self?.activeMeterOffset = Double(clamped)
        }
        sessionQueue.async { [weak self] in
            guard let self, !self.focusLocked, self.focusTarget != .center else { return }
            self.applyDeviceControls(
                shutterDenom: self.shutterDenom,
                iso: self.isoValue,
                target: self.focusTarget,
                lockFocus: false,
                lensPos: self.lensPosition,
                triggerSingleAF: false,
                lockWB: false
            )
        }
    }

    func updateExposure(shutterDenom: Double, iso: Float) {
        self.shutterDenom = shutterDenom
        self.isoValue = iso
        sessionQueue.async { [weak self] in
            guard let self else { return }
            self.applyDeviceControls(
                shutterDenom: shutterDenom,
                iso: iso,
                target: self.focusTarget,
                lockFocus: self.focusLocked,
                lensPos: self.lensPosition,
                triggerSingleAF: false,
                lockWB: false
            )
        }
    }

    func selectFocusTarget(_ target: FixedFocusTarget) {
        self.focusTarget = target
        self.focusLocked = false
        sessionQueue.async { [weak self] in
            guard let self else { return }
            self.applyDeviceControls(
                shutterDenom: self.shutterDenom,
                iso: self.isoValue,
                target: target,
                lockFocus: false,
                lensPos: self.lensPosition,
                triggerSingleAF: true,
                lockWB: false
            )
        }
    }

    func toggleFocusLock() {
        let nextLocked = !focusLocked
        self.focusLocked = nextLocked
        sessionQueue.async { [weak self] in
            guard let self else { return }
            let pos = self.videoDevice?.lensPosition ?? self.lensPosition
            self.applyDeviceControls(
                shutterDenom: self.shutterDenom,
                iso: self.isoValue,
                target: self.focusTarget,
                lockFocus: nextLocked,
                lensPos: pos,
                triggerSingleAF: !nextLocked,
                lockWB: false
            )
        }
    }

    func setManualLensPosition(_ pos: Float) {
        self.focusLocked = true
        self.lensPosition = pos
        sessionQueue.async { [weak self] in
            guard let self else { return }
            self.applyDeviceControls(
                shutterDenom: self.shutterDenom,
                iso: self.isoValue,
                target: self.focusTarget,
                lockFocus: true,
                lensPos: pos,
                triggerSingleAF: false,
                lockWB: false
            )
        }
    }

    private func applyDeviceControls(
        shutterDenom: Double,
        iso: Float,
        target: FixedFocusTarget,
        lockFocus: Bool,
        lensPos: Float,
        triggerSingleAF: Bool,
        lockWB: Bool
    ) {
        guard let device = videoDevice else { return }
        do {
            try device.lockForConfiguration()
            defer { device.unlockForConfiguration() }

            // 0. Keep hardware videoZoomFactor at 1.0 ALWAYS! Pure Bayer RAW throws
            // NSInvalidArgumentException if videoZoomFactor > 1.0. The 3.0x crop is
            // applied cleanly in the preview layer + metering ROI + AF sensor point.
            if device.videoZoomFactor != 1.0 {
                device.videoZoomFactor = 1.0
            }
            let previewZoom = max(1.0, zoomFactor)

            // 1. Manual exposure (custom shutter + ISO)
            if device.isExposureModeSupported(.custom) {
                let rawDuration = CMTime(value: 1, timescale: CMTimeScale(max(10, Int32(shutterDenom))))
                let minD = device.activeFormat.minExposureDuration
                let maxD = device.activeFormat.maxExposureDuration
                let clampedD = CMTimeMaximum(minD, CMTimeMinimum(rawDuration, maxD))
                let clampedISO = max(device.activeFormat.minISO, min(iso, device.activeFormat.maxISO))
                device.setExposureModeCustom(duration: clampedD, iso: clampedISO, completionHandler: nil)
            }

            // 2. Fixed-point autofocus (AF pinned to zoomed Top/Center/Bottom sensor point) or manual lock
            if lockFocus {
                if device.isFocusModeSupported(.locked) {
                    let clampedPos = max(0.0, min(1.0, lensPos))
                    device.setFocusModeLocked(lensPosition: clampedPos, completionHandler: nil)
                }
            } else {
                if device.isFocusPointOfInterestSupported {
                    device.focusPointOfInterest = target.devicePoint(forZoom: previewZoom, meterOffset: meterOffset)
                }
                if device.isAutoFocusRangeRestrictionSupported {
                    device.autoFocusRangeRestriction = .near
                }
                if triggerSingleAF && device.isFocusModeSupported(.autoFocus) {
                    device.focusMode = .autoFocus
                } else if device.isFocusModeSupported(.continuousAutoFocus) {
                    device.focusMode = .continuousAutoFocus
                } else if device.isFocusModeSupported(.autoFocus) {
                    device.focusMode = .autoFocus
                }
            }

            // 3. Lock neutral D65 white balance for stable preview (raw Bayer DNG is unaffected)
            if lockWB && device.isWhiteBalanceModeSupported(.locked) {
                let tempTint = AVCaptureDevice.WhiteBalanceTemperatureAndTintValues(temperature: 6500, tint: 0)
                var gains = device.deviceWhiteBalanceGains(for: tempTint)
                let maxG = device.maxWhiteBalanceGain
                gains.redGain = max(1.0, min(gains.redGain, maxG))
                gains.greenGain = max(1.0, min(gains.greenGain, maxG))
                gains.blueGain = max(1.0, min(gains.blueGain, maxG))
                device.setWhiteBalanceModeLocked(with: gains, completionHandler: nil)
            }
        } catch {
            DispatchQueue.main.async {
                self.statusText = "参数设置失败：\(error.localizedDescription)"
            }
        }
    }

    func captureDNG() {
        sessionQueue.async { [weak self] in
            guard let self, self.session.isRunning, !self.isCapturing else { return }
            let liveFormat = self.resolveBayerRawFormat()
            guard liveFormat != 0 else {
                DispatchQueue.main.async {
                    self.statusText = "当前格式不支持 Bayer RAW"
                }
                return
            }
            self.bayerRawFormat = liveFormat
            if let dev = self.videoDevice, dev.videoZoomFactor != 1.0 {
                try? dev.lockForConfiguration()
                dev.videoZoomFactor = 1.0
                dev.unlockForConfiguration()
            }
            DispatchQueue.main.async {
                self.isCapturing = true
                self.statusText = "正在拍摄线性 Bayer DNG…"
            }
            let settings = AVCapturePhotoSettings(rawPixelFormatType: liveFormat, processedFormat: nil)
            settings.photoQualityPrioritization = .speed
            if self.photoOutput.supportedFlashModes.contains(.off) {
                settings.flashMode = .off
            }
            self.photoOutput.capturePhoto(with: settings, delegate: self)
        }
    }
}

// MARK: - Real-Time Top/Bottom Center Luminance Metering (Portrait)
extension CameraEngine: AVCaptureVideoDataOutputSampleBufferDelegate {
    func captureOutput(_ output: AVCaptureOutput, didOutput sampleBuffer: CMSampleBuffer, from connection: AVCaptureConnection) {
        let now = CACurrentMediaTime()
        if now - lastMeterTime < 0.08 { return }
        lastMeterTime = now

        guard let pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }
        CVPixelBufferLockBaseAddress(pixelBuffer, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(pixelBuffer, .readOnly) }

        guard let base = CVPixelBufferGetBaseAddress(pixelBuffer) else { return }
        let width = CVPixelBufferGetWidth(pixelBuffer)
        let height = CVPixelBufferGetHeight(pixelBuffer)
        let bytesPerRow = CVPixelBufferGetBytesPerRow(pixelBuffer)
        let ptr = base.assumingMemoryBound(to: UInt8.self)

        // Scale ROI box and Top/Bottom vertical offset by preview zoom (portrait pixelBuffer: width < height)
        let z = max(1.0, activeZoomFactor)
        let boxSide = max(8, Int(Double(width) / (16.0 * z)))
        let cx = width / 2

        func sampleRegion(cy: Int) -> (linearPct: Double, peakPct: Double) {
            let x0 = max(0, cx - boxSide / 2)
            let x1 = min(width, cx + boxSide / 2)
            let y0 = max(0, cy - boxSide / 2)
            let y1 = min(height, cy + boxSide / 2)
            var sumLin = 0.0
            var peak = 0.0
            var count = 0
            var y = y0
            while y < y1 {
                let row = ptr + y * bytesPerRow
                var x = x0
                while x < x1 {
                    let off = x * 4
                    let b = Double(row[off]) / 255.0
                    let g = Double(row[off + 1]) / 255.0
                    let r = Double(row[off + 2]) / 255.0
                    let mx = max(r, max(g, b))
                    if mx > peak { peak = mx }
                    let lin = 0.2126 * pow(r, 2.2) + 0.7152 * pow(g, 2.2) + 0.0722 * pow(b, 2.2)
                    sumLin += lin
                    count += 1
                    x += 1
                }
                y += 1
            }
            let avgPct = count > 0 ? (sumLin / Double(count)) * 100.0 : 0.0
            return (avgPct, peak * 100.0)
        }

        let off = max(0.10, min(0.40, activeMeterOffset)) / z
        let top = sampleRegion(cy: Int(Double(height) * (0.5 - off)))    // Top screen (相机屏 上)
        let bottom = sampleRegion(cy: Int(Double(height) * (0.5 + off))) // Bottom screen (Mac 屏 下)
        let deltaEV = (top.linearPct > 0.05 && bottom.linearPct > 0.05)
            ? log2(top.linearPct / bottom.linearPct)
            : 0.0

        let reading = MeterReading(
            leftLumaPct: top.linearPct,
            rightLumaPct: bottom.linearPct,
            leftPeakPct: top.peakPct,
            rightPeakPct: bottom.peakPct,
            deltaEV: deltaEV
        )
        DispatchQueue.main.async {
            self.meter = reading
        }
    }
}

// MARK: - Pure Linear Bayer DNG Output
extension CameraEngine: AVCapturePhotoCaptureDelegate {
    func photoOutput(_ output: AVCapturePhotoOutput, didFinishProcessingPhoto photo: AVCapturePhoto, error: Error?) {
        defer {
            DispatchQueue.main.async { self.isCapturing = false }
        }
        if let error {
            DispatchQueue.main.async { self.statusText = "拍摄失败：\(error.localizedDescription)" }
            return
        }
        guard photo.isRawPhoto, let dngData = photo.fileDataRepresentation() else {
            DispatchQueue.main.async { self.statusText = "未获取到 RAW DNG 数据" }
            return
        }

        let df = DateFormatter()
        df.dateFormat = "yyyyMMdd_HHmmss"
        let filename = "DCAL_\(df.string(from: Date())).dng"
        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first!
        let url = docs.appendingPathComponent(filename)

        do {
            try dngData.write(to: url, options: .atomic)
            let mb = Double(dngData.count) / (1024.0 * 1024.0)
            DispatchQueue.main.async {
                self.lastSavedURL = url
                self.captureCount += 1
                self.statusText = String(format: "已保存 %@ (%.1f MB)", filename, mb)
            }
        } catch {
            DispatchQueue.main.async {
                self.statusText = "写入 DNG 失败：\(error.localizedDescription)"
            }
        }
    }
}
