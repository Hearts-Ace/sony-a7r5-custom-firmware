import AVFoundation
import Combine
import CoreMedia
import Foundation
import Photos
import UIKit

enum AppCameraMode: String, CaseIterable, Identifiable {
    case calibration = "校色仪"
    case magnifier = "放大镜"

    var id: String { rawValue }
}

enum ContactScreen: String, CaseIterable, Identifiable, Codable {
    case lcd = "A7R5 屏"
    case mac = "Mac 屏"

    var id: String { rawValue }
    var key: String { self == .lcd ? "lcd" : "mac" }
}

struct ContactPatchDef: Identifiable {
    let index: Int          // 1..18
    let fileName: String    // DSC09001.JPG .. DSC09018.JPG
    let name: String        // 01_Black .. 18_Foliage
    let shortLabel: String  // 黑 0%, 灰 10%, ...
    let rgb: [Int]

    var id: Int { index }

    static let all18: [ContactPatchDef] = [
        .init(index: 1,  fileName: "DSC09001.JPG", name: "01_Black",       shortLabel: "黑 0%",    rgb: [0, 0, 0]),
        .init(index: 2,  fileName: "DSC09002.JPG", name: "02_Gray_10",     shortLabel: "灰 10%",   rgb: [26, 26, 26]),
        .init(index: 3,  fileName: "DSC09003.JPG", name: "03_Gray_25",     shortLabel: "灰 25%",   rgb: [64, 64, 64]),
        .init(index: 4,  fileName: "DSC09004.JPG", name: "04_Gray_40",     shortLabel: "灰 40%",   rgb: [102, 102, 102]),
        .init(index: 5,  fileName: "DSC09005.JPG", name: "05_Gray_50",     shortLabel: "灰 50%",   rgb: [128, 128, 128]),
        .init(index: 6,  fileName: "DSC09006.JPG", name: "06_Gray_65",     shortLabel: "灰 65%",   rgb: [166, 166, 166]),
        .init(index: 7,  fileName: "DSC09007.JPG", name: "07_Gray_75",     shortLabel: "灰 75%",   rgb: [191, 191, 191]),
        .init(index: 8,  fileName: "DSC09008.JPG", name: "08_Gray_90",     shortLabel: "灰 90%",   rgb: [230, 230, 230]),
        .init(index: 9,  fileName: "DSC09009.JPG", name: "09_White_100",   shortLabel: "白 100%",  rgb: [255, 255, 255]),
        .init(index: 10, fileName: "DSC09010.JPG", name: "10_Red_255",     shortLabel: "红 R",     rgb: [255, 0, 0]),
        .init(index: 11, fileName: "DSC09011.JPG", name: "11_Green_255",   shortLabel: "绿 G",     rgb: [0, 255, 0]),
        .init(index: 12, fileName: "DSC09012.JPG", name: "12_Blue_255",    shortLabel: "蓝 B",     rgb: [0, 0, 255]),
        .init(index: 13, fileName: "DSC09013.JPG", name: "13_Cyan_255",    shortLabel: "青 C",     rgb: [0, 255, 255]),
        .init(index: 14, fileName: "DSC09014.JPG", name: "14_Magenta_255", shortLabel: "品红 M",   rgb: [255, 0, 255]),
        .init(index: 15, fileName: "DSC09015.JPG", name: "15_Yellow_255",  shortLabel: "黄 Y",     rgb: [255, 255, 0]),
        .init(index: 16, fileName: "DSC09016.JPG", name: "16_SkyBlue",     shortLabel: "天空蓝",   rgb: [98, 122, 157]),
        .init(index: 17, fileName: "DSC09017.JPG", name: "17_LightSkin",   shortLabel: "浅肤色",   rgb: [194, 150, 130]),
        .init(index: 18, fileName: "DSC09018.JPG", name: "18_Foliage",     shortLabel: "树叶绿",   rgb: [87, 108, 67]),
    ]
}

struct ContactSample: Codable {
    let index: Int
    let name: String
    let targetRGB: [Int]
    let rADU: Double
    let gADU: Double
    let bADU: Double
    let maxADU: Int
    let shutterDenom: Double
    let iso: Float
    let bayerOrder: String
    let burstCount: Int
    let spreadPct: Double
    let cameraLens: String
}

struct ContactExportPayload: Codable {
    let format: String
    let timestamp: String
    let roiFraction: Double
    let lensPosition: Float
    let cameraLens: String
    let burstFrames: Int
    let lcd: [ContactSample]
    let mac: [ContactSample]
}

struct MeterReading {
    var centerLumaPct: Double = 0     // Dead-center 10% linear brightness %
    var centerPeakPct: Double = 0     // Dead-center 10% linearized max-channel %

    var isCenterClipped: Bool {
        centerPeakPct >= 95.0
    }
}

final class CameraEngine: NSObject, ObservableObject {
    let session = AVCaptureSession()

    @Published var appMode: AppCameraMode = .calibration
    @Published var meter = MeterReading()
    @Published var isRunning = false
    @Published var errorMessage: String?

    // Manual exposure controls (calibration mode, locked once white reference is set)
    @Published var shutterDenom: Double = 50
    @Published var isoValue: Float = 34
    @Published var minISO: Float = 34
    @Published var maxISO: Float = 800
    @Published var lensPosition: Float = 1.0

    // Magnifier (forced macro ultra-wide, closest focus 0.0) controls
    @Published var macroZoomFactor: CGFloat = 6.0
    @Published var macroMaxZoomFactor: CGFloat = 15.0
    @Published var macroFocusPosition: Float = 0.0   // 0.0 = absolute closest focus distance
    @Published var macroExposureBias: Float = -0.7   // Slightly underexposed to avoid subpixel blowout
    @Published var macroTorchOn: Bool = false
    @Published var lastMacroPhotoURL: URL?

    // Contact-mode (5x telephoto, AF ∞, 4-frame burst) state
    @Published var isCapturing = false
    @Published var statusText = "正在初始化 5× 长焦贴屏校色仪…"
    @Published var contactScreen: ContactScreen = .lcd
    @Published var contactPatchIndex: Int = 0   // 0..17
    @Published var lcdSamples: [Int: ContactSample] = [:]
    @Published var macSamples: [Int: ContactSample] = [:]
    @Published var lastContactExportURL: URL?
    @Published var contactExposureLocked: Bool = false
    @Published var refWhiteLumaPct: Double? = nil
    @Published var refWhitePeakPct: Double? = nil
    @Published var activeLensLabel: String = "5× 长焦"
    @Published var burstProgressText: String? = nil

    var contactDeltaEV: Double? {
        guard let ref = refWhiteLumaPct, ref > 0.5, meter.centerLumaPct > 0.1 else { return nil }
        return log2(meter.centerLumaPct / ref)
    }

    var isContactMacBrightnessMatched: Bool {
        guard let dEV = contactDeltaEV else { return false }
        return abs(dEV) <= 0.08
    }

    var currentContactSamples: [Int: ContactSample] {
        contactScreen == .lcd ? lcdSamples : macSamples
    }

    var contactReadyToExport: Bool {
        !lcdSamples.isEmpty || !macSamples.isEmpty
    }

    private let sessionQueue = DispatchQueue(label: "com.lutgo.displaycalcam.session")
    private let meterQueue = DispatchQueue(label: "com.lutgo.displaycalcam.meter")
    private let contactBurstCount = 4

    private var videoDevice: AVCaptureDevice?
    private var currentInput: AVCaptureDeviceInput?
    private let photoOutput = AVCapturePhotoOutput()
    private let videoOutput = AVCaptureVideoDataOutput()
    private var bayerRawFormat: OSType = 0
    private var lastMeterTime: CFTimeInterval = 0
    private var pendingMacroPhoto: Bool = false

    private struct BurstFrame {
        let r: Double
        let g: Double
        let b: Double
        let maxADU: Int
        let order: String
    }

    private struct PendingContactJob {
        let screen: ContactScreen
        let patchIdx: Int
        let shutterDenom: Double
        let iso: Float
        let cameraLens: String
        let totalFrames: Int
        var frames: [BurstFrame]
    }
    private var pendingContactJob: PendingContactJob?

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
            self.setTorchInternal(false)
            if self.session.isRunning {
                self.session.stopRunning()
            }
            DispatchQueue.main.async {
                self.macroTorchOn = false
                self.isRunning = false
            }
        }
    }

    func switchAppMode(to mode: AppCameraMode) {
        guard mode != appMode, !isCapturing else { return }
        appMode = mode
        let targetZoom = macroZoomFactor
        let targetFocus = macroFocusPosition
        let targetBias = macroExposureBias
        let calShutter = shutterDenom
        let calISO = isoValue
        sessionQueue.async { [weak self] in
            guard let self else { return }
            self.reconfigureForMode(
                mode,
                calShutter: calShutter,
                calISO: calISO,
                macroZoom: targetZoom,
                macroFocus: targetFocus,
                macroBias: targetBias
            )
        }
    }

    func updateMacroZoom(_ zoom: CGFloat) {
        let clamped = max(1.0, min(zoom, macroMaxZoomFactor))
        macroZoomFactor = clamped
        guard appMode == .magnifier else { return }
        sessionQueue.async { [weak self] in
            guard let self, let dev = self.videoDevice else { return }
            do {
                try dev.lockForConfiguration()
                defer { dev.unlockForConfiguration() }
                let maxZ = min(dev.activeFormat.videoMaxZoomFactor, 20.0)
                dev.videoZoomFactor = max(1.0, min(clamped, maxZ))
                // Re-assert closest locked focus so zoom never triggers AF hunt
                if dev.isFocusModeSupported(.locked) {
                    dev.setFocusModeLocked(lensPosition: self.macroFocusPosition, completionHandler: nil)
                }
            } catch {}
        }
    }

    func updateMacroFocus(_ position: Float) {
        let clamped = max(0.0, min(position, 0.5))
        macroFocusPosition = clamped
        guard appMode == .magnifier else { return }
        sessionQueue.async { [weak self] in
            guard let self, let dev = self.videoDevice else { return }
            do {
                try dev.lockForConfiguration()
                defer { dev.unlockForConfiguration() }
                if dev.isFocusModeSupported(.locked) {
                    dev.setFocusModeLocked(lensPosition: clamped, completionHandler: nil)
                }
            } catch {}
        }
    }

    func updateMacroExposureBias(_ bias: Float) {
        let clamped = max(-3.0, min(bias, 2.0))
        macroExposureBias = clamped
        guard appMode == .magnifier else { return }
        sessionQueue.async { [weak self] in
            guard let self, let dev = self.videoDevice else { return }
            do {
                try dev.lockForConfiguration()
                defer { dev.unlockForConfiguration() }
                let lo = dev.minExposureTargetBias
                let hi = dev.maxExposureTargetBias
                dev.setExposureTargetBias(max(lo, min(clamped, hi)), completionHandler: nil)
            } catch {}
        }
    }

    func toggleMacroTorch() {
        guard appMode == .magnifier else { return }
        let next = !macroTorchOn
        macroTorchOn = next
        sessionQueue.async { [weak self] in
            self?.setTorchInternal(next)
        }
    }

    private func setTorchInternal(_ on: Bool) {
        guard let dev = videoDevice, dev.hasTorch, dev.isTorchAvailable else { return }
        do {
            try dev.lockForConfiguration()
            defer { dev.unlockForConfiguration() }
            if on && dev.isTorchModeSupported(.on) {
                try dev.setTorchModeOn(level: 0.35)
            } else if dev.isTorchModeSupported(.off) {
                dev.torchMode = .off
            }
        } catch {}
    }

    func captureMacroPhoto() {
        guard appMode == .magnifier, !isCapturing else { return }
        let focus = macroFocusPosition
        sessionQueue.async { [weak self] in
            guard let self, self.session.isRunning, !self.isCapturing else { return }
            if let dev = self.videoDevice {
                try? dev.lockForConfiguration()
                if dev.isFocusModeSupported(.locked) {
                    dev.setFocusModeLocked(lensPosition: focus, completionHandler: nil)
                }
                dev.unlockForConfiguration()
            }
            self.pendingMacroPhoto = true
            DispatchQueue.main.async {
                self.isCapturing = true
                self.statusText = "正在拍摄微距放大图…"
            }
            let settings = AVCapturePhotoSettings()
            settings.photoQualityPrioritization = self.photoOutput.maxPhotoQualityPrioritization
            if self.photoOutput.supportedFlashModes.contains(.off) {
                settings.flashMode = .off
            }
            self.photoOutput.capturePhoto(with: settings, delegate: self)
        }
    }

    func autoExposeContactWhite() {
        guard !contactExposureLocked else { return }
        let peak = meter.centerPeakPct
        let nextDenom: Double
        if peak >= 92.0 {
            nextDenom = min(32000, max(shutterDenom * 2.0, 200))
        } else if peak <= 2.0 {
            nextDenom = max(50, shutterDenom * 0.5)
        } else {
            let raw = shutterDenom * (peak / 70.0)
            let rounded = raw >= 200 ? (raw / 50.0).rounded() * 50.0 : (raw / 10.0).rounded() * 10.0
            nextDenom = min(32000, max(50, rounded))
        }
        updateExposure(shutterDenom: nextDenom, iso: minISO)
        statusText = String(format: "自动调曝光：1/%d · ISO %d（线性峰%.0f%%）", Int(nextDenom), Int(minISO), peak)
    }

    func lockContactWhiteReference() {
        let curLuma = meter.centerLumaPct
        let curPeak = meter.centerPeakPct
        guard curLuma > 2.0 else {
            statusText = "请先让相机显示 09 白块并贴紧屏幕"
            return
        }
        guard curPeak < 95.0 else {
            statusText = "白块过曝(峰≥95%)，请先加快快门再锁定"
            return
        }
        refWhiteLumaPct = curLuma
        refWhitePeakPct = curPeak
        contactExposureLocked = true
        contactScreen = .lcd
        contactPatchIndex = 0
        statusText = String(format: "已锁曝光(1/%d ISO %d · 峰%.0f%%)，请从 #1 采 A7R5", Int(shutterDenom), Int(isoValue), curPeak)
    }

    func unlockContactExposure() {
        contactExposureLocked = false
        refWhiteLumaPct = nil
        refWhitePeakPct = nil
        statusText = "已解锁曝光：请用 A7R5 09 白块重新定基准"
    }

    func clearCurrentContactScreen() {
        if contactScreen == .lcd {
            lcdSamples.removeAll()
        } else {
            macSamples.removeAll()
        }
        contactPatchIndex = 0
        statusText = "已清空 \(contactScreen.rawValue) 采集数据"
    }

    func exportContactJSON() -> URL? {
        let df = DateFormatter()
        df.dateFormat = "yyyyMMdd_HHmmss"
        let ts = df.string(from: Date())
        let payload = ContactExportPayload(
            format: "DCAL_CONTACT_V2",
            timestamp: ts,
            roiFraction: 0.10,
            lensPosition: lensPosition,
            cameraLens: activeLensLabel,
            burstFrames: contactBurstCount,
            lcd: lcdSamples.values.sorted { $0.index < $1.index },
            mac: macSamples.values.sorted { $0.index < $1.index }
        )
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        do {
            let data = try encoder.encode(payload)
            let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first!
            let url = docs.appendingPathComponent("DCAL_CONTACT_\(ts).json")
            try data.write(to: url, options: .atomic)
            self.lastContactExportURL = url
            self.statusText = "已导出 \(url.lastPathComponent) (A7R5:\(lcdSamples.count)/18 Mac:\(macSamples.count)/18)"
            return url
        } catch {
            self.statusText = "导出 JSON 失败：\(error.localizedDescription)"
            return nil
        }
    }

    func updateExposure(shutterDenom: Double, iso: Float) {
        guard appMode == .calibration, !contactExposureLocked else { return }
        self.shutterDenom = shutterDenom
        self.isoValue = iso
        sessionQueue.async { [weak self] in
            guard let self else { return }
            self.applyDeviceControls(shutterDenom: shutterDenom, iso: iso, lockWB: false)
        }
    }

    private func selectDevice(for mode: AppCameraMode) -> (AVCaptureDevice, String)? {
        switch mode {
        case .calibration:
            if let tele = AVCaptureDevice.default(.builtInTelephotoCamera, for: .video, position: .back) {
                return (tele, "5× 长焦")
            } else if let wide = AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .back) {
                return (wide, "1× 主摄")
            }
            return nil
        case .magnifier:
            // Ultra Wide camera IS the physical macro lens on iPhone Pro (~2 cm min focus)
            if let ultra = AVCaptureDevice.default(.builtInUltraWideCamera, for: .video, position: .back) {
                return (ultra, "微距 0.5×")
            } else if let wide = AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .back) {
                return (wide, "主摄微距")
            }
            return nil
        }
    }

    private func configureAndStart() {
        guard !session.isRunning else { return }

        guard let (targetDevice, label) = selectDevice(for: .calibration) else {
            DispatchQueue.main.async { self.errorMessage = "未找到可用后置摄像头" }
            return
        }
        videoDevice = targetDevice

        session.beginConfiguration()
        session.sessionPreset = .photo

        do {
            let input = try AVCaptureDeviceInput(device: targetDevice)
            if session.canAddInput(input) {
                session.addInput(input)
                currentInput = input
            } else {
                throw NSError(domain: "DisplayCalCam", code: 1, userInfo: [NSLocalizedDescriptionKey: "无法添加摄像头输入"])
            }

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

            if session.canAddOutput(photoOutput) {
                session.addOutput(photoOutput)
                photoOutput.maxPhotoQualityPrioritization = .quality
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
        bayerRawFormat = resolveBayerRawFormat()

        let fmtMinISO = targetDevice.activeFormat.minISO
        let fmtMaxISO = min(targetDevice.activeFormat.maxISO, 1600)
        let startISO = fmtMinISO

        applyDeviceControls(shutterDenom: shutterDenom, iso: startISO, lockWB: true)
        session.startRunning()

        DispatchQueue.main.async {
            self.activeLensLabel = label
            self.minISO = fmtMinISO
            self.maxISO = fmtMaxISO
            self.isoValue = startISO
            self.lensPosition = 1.0
            self.isRunning = true
            if self.bayerRawFormat == 0 {
                self.errorMessage = "\(label) 不支持 Bayer RAW 输出"
            } else {
                self.statusText = String(format: "%@ · AF ∞ · 4帧连拍 · 1/%d ISO %d", label, Int(self.shutterDenom), Int(startISO))
            }
        }
    }

    private func reconfigureForMode(
        _ mode: AppCameraMode,
        calShutter: Double,
        calISO: Float,
        macroZoom: CGFloat,
        macroFocus: Float,
        macroBias: Float
    ) {
        setTorchInternal(false)
        guard let (targetDevice, label) = selectDevice(for: mode) else {
            DispatchQueue.main.async { self.errorMessage = "未找到目标镜头" }
            return
        }

        session.beginConfiguration()
        if let oldInput = currentInput {
            session.removeInput(oldInput)
            currentInput = nil
        }
        do {
            let newInput = try AVCaptureDeviceInput(device: targetDevice)
            if session.canAddInput(newInput) {
                session.addInput(newInput)
                currentInput = newInput
                videoDevice = targetDevice
            } else {
                throw NSError(domain: "DisplayCalCam", code: 2, userInfo: [NSLocalizedDescriptionKey: "无法切换摄像头输入"])
            }
            if let vConn = videoOutput.connection(with: .video), vConn.isVideoRotationAngleSupported(90) {
                vConn.videoRotationAngle = 90
            }
        } catch {
            session.commitConfiguration()
            DispatchQueue.main.async { self.errorMessage = error.localizedDescription }
            return
        }
        session.commitConfiguration()

        switch mode {
        case .calibration:
            bayerRawFormat = resolveBayerRawFormat()
            let fmtMinISO = targetDevice.activeFormat.minISO
            let fmtMaxISO = min(targetDevice.activeFormat.maxISO, 1600)
            let clampedISO = max(fmtMinISO, min(calISO, fmtMaxISO))
            applyDeviceControls(shutterDenom: calShutter, iso: clampedISO, lockWB: true)
            DispatchQueue.main.async {
                self.activeLensLabel = label
                self.minISO = fmtMinISO
                self.maxISO = fmtMaxISO
                self.isoValue = clampedISO
                self.lensPosition = 1.0
                self.macroTorchOn = false
                self.errorMessage = nil
                self.statusText = String(format: "%@ · AF ∞ · 4帧连拍 · 1/%d ISO %d", label, Int(calShutter), Int(clampedISO))
            }

        case .magnifier:
            let maxZ = min(targetDevice.activeFormat.videoMaxZoomFactor, 20.0)
            let appliedZoom = max(1.0, min(macroZoom, maxZ))
            applyMacroControls(zoom: appliedZoom, focusPosition: macroFocus, exposureBias: macroBias)
            DispatchQueue.main.async {
                self.activeLensLabel = label
                self.macroMaxZoomFactor = maxZ
                self.macroZoomFactor = appliedZoom
                self.macroTorchOn = false
                self.errorMessage = nil
                self.statusText = String(format: "强制微距 · 最近对焦 %.2f · %.1f×", macroFocus, Double(appliedZoom))
            }
        }
    }

    private func applyMacroControls(zoom: CGFloat, focusPosition: Float, exposureBias: Float) {
        guard let device = videoDevice else { return }
        do {
            try device.lockForConfiguration()
            defer { device.unlockForConfiguration() }

            let maxZ = min(device.activeFormat.videoMaxZoomFactor, 20.0)
            device.videoZoomFactor = max(1.0, min(zoom, maxZ))

            // Force-lock focus at closest distance (0.0 = absolute minimum focusing distance)
            if device.isFocusModeSupported(.locked) {
                device.setFocusModeLocked(lensPosition: max(0.0, min(focusPosition, 1.0)), completionHandler: nil)
            }

            if device.isExposureModeSupported(.continuousAutoExposure) {
                device.exposureMode = .continuousAutoExposure
            }
            let lo = device.minExposureTargetBias
            let hi = device.maxExposureTargetBias
            device.setExposureTargetBias(max(lo, min(exposureBias, hi)), completionHandler: nil)

            if device.isWhiteBalanceModeSupported(.continuousAutoWhiteBalance) {
                device.whiteBalanceMode = .continuousAutoWhiteBalance
            }
        } catch {
            DispatchQueue.main.async {
                self.statusText = "微距参数设置失败：\(error.localizedDescription)"
            }
        }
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

    private func applyDeviceControls(shutterDenom: Double, iso: Float, lockWB: Bool) {
        guard let device = videoDevice else { return }
        do {
            try device.lockForConfiguration()
            defer { device.unlockForConfiguration() }

            if device.videoZoomFactor != 1.0 {
                device.videoZoomFactor = 1.0
            }

            if device.isExposureModeSupported(.custom) {
                let rawDuration = CMTime(value: 1, timescale: CMTimeScale(max(10, Int32(shutterDenom))))
                let minD = device.activeFormat.minExposureDuration
                let maxD = device.activeFormat.maxExposureDuration
                let clampedD = CMTimeMaximum(minD, CMTimeMinimum(rawDuration, maxD))
                let clampedISO = max(device.activeFormat.minISO, min(iso, device.activeFormat.maxISO))
                device.setExposureModeCustom(duration: clampedD, iso: clampedISO, completionHandler: nil)

                let actualSec = CMTimeGetSeconds(clampedD)
                if actualSec > 0 {
                    let actualDenom = (1.0 / actualSec).rounded()
                    DispatchQueue.main.async {
                        if abs(self.shutterDenom - actualDenom) > 2.0 {
                            self.shutterDenom = actualDenom
                        }
                        if abs(self.isoValue - clampedISO) > 0.5 {
                            self.isoValue = clampedISO
                        }
                    }
                }
            }

            if device.isFocusModeSupported(.locked) {
                device.setFocusModeLocked(lensPosition: 1.0, completionHandler: nil)
            }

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

    private func fireNextContactFrame(liveFormat: OSType) {
        let settings = AVCapturePhotoSettings(rawPixelFormatType: liveFormat, processedFormat: nil)
        settings.photoQualityPrioritization = .speed
        if photoOutput.supportedFlashModes.contains(.off) {
            settings.flashMode = .off
        }
        photoOutput.capturePhoto(with: settings, delegate: self)
    }

    func captureContactPatch() {
        guard appMode == .calibration else { return }
        let screen = contactScreen
        let pIdx = max(0, min(ContactPatchDef.all18.count - 1, contactPatchIndex))
        let sh = shutterDenom
        let iso = isoValue
        let lens = activeLensLabel
        let total = contactBurstCount
        sessionQueue.async { [weak self] in
            guard let self, self.session.isRunning, !self.isCapturing else { return }
            let liveFormat = self.resolveBayerRawFormat()
            guard liveFormat != 0 else {
                DispatchQueue.main.async { self.statusText = "当前格式不支持 Bayer RAW" }
                return
            }
            self.bayerRawFormat = liveFormat
            if let dev = self.videoDevice {
                try? dev.lockForConfiguration()
                if dev.videoZoomFactor != 1.0 { dev.videoZoomFactor = 1.0 }
                if dev.isFocusModeSupported(.locked) {
                    dev.setFocusModeLocked(lensPosition: 1.0, completionHandler: nil)
                }
                dev.unlockForConfiguration()
            }
            self.pendingContactJob = PendingContactJob(
                screen: screen,
                patchIdx: pIdx,
                shutterDenom: sh,
                iso: iso,
                cameraLens: lens,
                totalFrames: total,
                frames: []
            )
            DispatchQueue.main.async {
                self.isCapturing = true
                let def = ContactPatchDef.all18[pIdx]
                self.burstProgressText = "连拍 1/\(total)"
                self.statusText = "正在连拍 1/\(total) · \(screen.rawValue) #\(def.index) \(def.shortLabel)…"
            }
            self.fireNextContactFrame(liveFormat: liveFormat)
        }
    }
}

// MARK: - Real-Time Center-10% Luminance Metering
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

        let side = max(16, Int(Double(min(width, height)) * 0.10))
        let x0 = max(0, width / 2 - side / 2)
        let x1 = min(width, width / 2 + side / 2)
        let y0 = max(0, height / 2 - side / 2)
        let y1 = min(height, height / 2 + side / 2)

        var sumLin = 0.0
        var sumPeakLin = 0.0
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
                let rLin = pow(r, 2.2)
                let gLin = pow(g, 2.2)
                let bLin = pow(b, 2.2)
                sumPeakLin += max(rLin, max(gLin, bLin))
                sumLin += 0.2126 * rLin + 0.7152 * gLin + 0.0722 * bLin
                count += 1
                x += 1
            }
            y += 1
        }
        let d = Double(max(1, count))
        let reading = MeterReading(
            centerLumaPct: (sumLin / d) * 100.0,
            centerPeakPct: (sumPeakLin / d) * 100.0
        )
        DispatchQueue.main.async {
            self.meter = reading
        }
    }
}

// MARK: - 4-Frame Burst Linear Bayer RAW Sampler & Macro Photo Capture
extension CameraEngine: AVCapturePhotoCaptureDelegate {
    private static func sampleCenterBayer10Pct(pixelBuffer: CVPixelBuffer) -> (r: Double, g: Double, b: Double, maxADU: Int, order: String) {
        CVPixelBufferLockBaseAddress(pixelBuffer, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(pixelBuffer, .readOnly) }

        let width = CVPixelBufferGetWidth(pixelBuffer)
        let height = CVPixelBufferGetHeight(pixelBuffer)
        let bytesPerRow = CVPixelBufferGetBytesPerRow(pixelBuffer)
        let fmt = CVPixelBufferGetPixelFormatType(pixelBuffer)

        let order: String
        switch fmt {
        case kCVPixelFormatType_14Bayer_RGGB: order = "RGGB"
        case kCVPixelFormatType_14Bayer_GRBG: order = "GRBG"
        case kCVPixelFormatType_14Bayer_GBRG: order = "GBRG"
        default:                              order = "BGGR"
        }

        guard let base = CVPixelBufferGetBaseAddress(pixelBuffer) else {
            return (0, 0, 0, 0, order)
        }
        let u16Stride = bytesPerRow / MemoryLayout<UInt16>.stride
        let ptr = base.assumingMemoryBound(to: UInt16.self)

        let roiW = max(16, (Int(Double(width) * 0.10) / 2) * 2)
        let roiH = max(16, (Int(Double(height) * 0.10) / 2) * 2)
        let x0 = ((width - roiW) / 2) & ~1
        let y0 = ((height - roiH) / 2) & ~1
        let x1 = min(width - 1, x0 + roiW)
        let y1 = min(height - 1, y0 + roiH)

        var sumR = 0.0
        var sumG = 0.0
        var sumB = 0.0
        var maxADU = 0
        var quads = 0

        var y = y0
        while y < y1 {
            let row0 = ptr + y * u16Stride
            let row1 = ptr + (y + 1) * u16Stride
            var x = x0
            while x < x1 {
                let p00 = Int(row0[x])
                let p01 = Int(row0[x + 1])
                let p10 = Int(row1[x])
                let p11 = Int(row1[x + 1])
                let mx = max(max(p00, p01), max(p10, p11))
                if mx > maxADU { maxADU = mx }

                let rVal: Double
                let gVal: Double
                let bVal: Double
                switch order {
                case "RGGB":
                    rVal = Double(p00); gVal = 0.5 * Double(p01 + p10); bVal = Double(p11)
                case "GRBG":
                    rVal = Double(p01); gVal = 0.5 * Double(p00 + p11); bVal = Double(p10)
                case "GBRG":
                    rVal = Double(p10); gVal = 0.5 * Double(p00 + p11); bVal = Double(p01)
                default:
                    bVal = Double(p00); gVal = 0.5 * Double(p01 + p10); rVal = Double(p11)
                }
                sumR += rVal
                sumG += gVal
                sumB += bVal
                quads += 1
                x += 2
            }
            y += 2
        }

        let denom = Double(max(1, quads))
        return (sumR / denom, sumG / denom, sumB / denom, maxADU, order)
    }

    func photoOutput(_ output: AVCapturePhotoOutput, didFinishProcessingPhoto photo: AVCapturePhoto, error: Error?) {
        if let error {
            self.pendingContactJob = nil
            self.pendingMacroPhoto = false
            DispatchQueue.main.async {
                self.burstProgressText = nil
                self.isCapturing = false
                self.statusText = "拍摄失败：\(error.localizedDescription)"
            }
            return
        }

        if self.pendingMacroPhoto {
            self.pendingMacroPhoto = false
            if let data = photo.fileDataRepresentation() {
                let df = DateFormatter()
                df.dateFormat = "yyyyMMdd_HHmmss"
                let ts = df.string(from: Date())
                let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first!
                let url = docs.appendingPathComponent("MACRO_\(ts).jpg")
                try? data.write(to: url, options: .atomic)
                self.saveMacroDataToPhotos(data: data, localURL: url)
                return
            }
            DispatchQueue.main.async {
                self.isCapturing = false
                self.statusText = "未获取到微距照片数据"
            }
            return
        }

        guard var job = self.pendingContactJob else {
            DispatchQueue.main.async { self.isCapturing = false }
            return
        }
        guard photo.isRawPhoto, let pb = photo.pixelBuffer else {
            self.pendingContactJob = nil
            DispatchQueue.main.async {
                self.burstProgressText = nil
                self.isCapturing = false
                self.statusText = "未获取到线性 Bayer 像素缓存"
            }
            return
        }

        let res = Self.sampleCenterBayer10Pct(pixelBuffer: pb)
        job.frames.append(BurstFrame(r: res.r, g: res.g, b: res.b, maxADU: res.maxADU, order: res.order))
        let def = ContactPatchDef.all18[job.patchIdx]

        if job.frames.count < job.totalFrames {
            self.pendingContactJob = job
            let nextNum = job.frames.count + 1
            let fmt = self.bayerRawFormat
            DispatchQueue.main.async {
                self.burstProgressText = "连拍 \(nextNum)/\(job.totalFrames)"
                self.statusText = "正在连拍 \(nextNum)/\(job.totalFrames) · \(job.screen.rawValue) #\(def.index) \(def.shortLabel)…"
            }
            self.sessionQueue.async { [weak self] in
                guard let self else { return }
                self.fireNextContactFrame(liveFormat: fmt)
            }
            return
        }

        self.pendingContactJob = nil
        let n = Double(job.frames.count)
        let meanR = job.frames.reduce(0.0) { $0 + $1.r } / n
        let meanG = job.frames.reduce(0.0) { $0 + $1.g } / n
        let meanB = job.frames.reduce(0.0) { $0 + $1.b } / n
        let maxADU = job.frames.map(\.maxADU).max() ?? 0
        let meanMax = max(meanR, max(meanG, meanB))
        let fullScale: Double = maxADU > 4200 ? 16383.0 : 4095.0
        let isReallyClipped = meanMax >= (fullScale * 0.96)
        let gMin = job.frames.map(\.g).min() ?? meanG
        let gMax = job.frames.map(\.g).max() ?? meanG
        let blackEst: Double = maxADU > 4200 ? 2112.0 : 528.0
        let spreadPct = (meanG > blackEst + 80.0) ? ((gMax - gMin) / max(meanG - blackEst, 1.0)) * 100.0 : 0.0
        let roundedSpread = (spreadPct * 100.0).rounded() / 100.0

        let sample = ContactSample(
            index: def.index,
            name: def.name,
            targetRGB: def.rgb,
            rADU: (meanR * 100.0).rounded() / 100.0,
            gADU: (meanG * 100.0).rounded() / 100.0,
            bADU: (meanB * 100.0).rounded() / 100.0,
            maxADU: maxADU,
            shutterDenom: job.shutterDenom,
            iso: job.iso,
            bayerOrder: res.order,
            burstCount: job.frames.count,
            spreadPct: roundedSpread,
            cameraLens: job.cameraLens
        )

        DispatchQueue.main.async {
            self.burstProgressText = nil
            self.isCapturing = false
            if job.screen == .lcd {
                self.lcdSamples[def.index] = sample
            } else {
                self.macSamples[def.index] = sample
            }
            let haptic = UIImpactFeedbackGenerator(style: isReallyClipped ? .heavy : .light)
            haptic.impactOccurred()

            if isReallyClipped {
                self.statusText = String(
                    format: "⚠️ #%d 真过曝(R:%.0f G:%.0f B:%.0f /%.0f)，请加快快门",
                    def.index, meanR, meanG, meanB, fullScale
                )
            } else {
                self.statusText = String(
                    format: "✓ %@ #%d %@ R:%.0f G:%.0f B:%.0f /%.0f (波动%.1f%%)",
                    job.screen.rawValue, def.index, def.shortLabel, meanR, meanG, meanB, fullScale, roundedSpread
                )
                if self.contactPatchIndex < ContactPatchDef.all18.count - 1 {
                    self.contactPatchIndex += 1
                }
            }
        }
    }
}

private extension CameraEngine {
    func saveMacroDataToPhotos(data: Data, localURL: URL) {
        let finish: (String, Bool) -> Void = { msg, ok in
            DispatchQueue.main.async {
                self.isCapturing = false
                self.lastMacroPhotoURL = localURL
                self.statusText = msg
                UIImpactFeedbackGenerator(style: ok ? .light : .heavy).impactOccurred()
            }
        }
        PHPhotoLibrary.requestAuthorization(for: .addOnly) { status in
            guard status == .authorized || status == .limited else {
                finish("✓ 已存App目录（相册无权限，点右下角分享）", true)
                return
            }
            PHPhotoLibrary.shared().performChanges({
                let req = PHAssetCreationRequest.forAsset()
                req.addResource(with: .photo, data: data, options: nil)
            }) { success, err in
                if success {
                    finish("✓ 微距图已保存到系统相册", true)
                } else {
                    finish("存相册失败（可点右下角分享）：\(err?.localizedDescription ?? "")", false)
                }
            }
        }
    }
}
