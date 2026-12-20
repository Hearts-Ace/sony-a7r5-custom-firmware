import AVFoundation
import SwiftUI
import UIKit

struct CameraPreviewView: UIViewRepresentable {
    let session: AVCaptureSession
    let isRunning: Bool

    func makeUIView(context: Context) -> PreviewUIView {
        let view = PreviewUIView()
        view.isUserInteractionEnabled = false
        view.videoPreviewLayer.session = session
        view.videoPreviewLayer.videoGravity = .resizeAspect
        view.applyPortraitRotation()
        return view
    }

    func updateUIView(_ uiView: PreviewUIView, context: Context) {
        uiView.applyPortraitRotation()
    }

    final class PreviewUIView: UIView {
        override class var layerClass: AnyClass { AVCaptureVideoPreviewLayer.self }
        var videoPreviewLayer: AVCaptureVideoPreviewLayer { layer as! AVCaptureVideoPreviewLayer }

        override func didMoveToWindow() {
            super.didMoveToWindow()
            applyPortraitRotation()
        }

        override func layoutSubviews() {
            super.layoutSubviews()
            applyPortraitRotation()
        }

        func applyPortraitRotation() {
            guard let conn = videoPreviewLayer.connection else { return }
            let angle: CGFloat = 90
            if conn.isVideoRotationAngleSupported(angle), conn.videoRotationAngle != angle {
                conn.videoRotationAngle = angle
            }
        }
    }
}

struct ShareSheet: UIViewControllerRepresentable {
    let items: [Any]
    func makeUIViewController(context: Context) -> UIActivityViewController {
        UIActivityViewController(activityItems: items, applicationActivities: nil)
    }
    func updateUIViewController(_ uiViewController: UIActivityViewController, context: UIViewControllerRepresentableContext<ShareSheet>) {}
}

struct ContentView: View {
    @StateObject private var engine = CameraEngine()
    @State private var shareURL: URL?

    private let contactShutterOptions: [Double] = [50, 100, 150, 200, 400, 1000, 2000]
    private let isoOptions: [Float] = [34, 50, 100, 200, 400, 800]
    private let macroZoomPresets: [CGFloat] = [2, 4, 6, 10, 15]

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()

            VStack(spacing: 8) {
                topStatusBar
                    .zIndex(10)

                GeometryReader { geo in
                    let frameW = min(geo.size.width, geo.size.height * (3.0 / 4.0))
                    let frameH = frameW * (4.0 / 3.0)

                    ZStack {
                        CameraPreviewView(session: engine.session, isRunning: engine.isRunning)
                            .frame(width: frameW, height: frameH)
                            .clipped()

                        if engine.appMode == .calibration {
                            contactPreviewOverlay(frameW: frameW, frameH: frameH)
                        } else {
                            magnifierPreviewOverlay(frameW: frameW, frameH: frameH)
                        }

                        RoundedRectangle(cornerRadius: 8)
                            .stroke(Color.white.opacity(0.22), lineWidth: 1)
                            .frame(width: frameW, height: frameH)
                    }
                    .frame(width: frameW, height: frameH)
                    .clipShape(RoundedRectangle(cornerRadius: 8))
                    .allowsHitTesting(false)
                    .position(x: geo.size.width / 2, y: geo.size.height / 2)
                }
                .allowsHitTesting(false)
                .zIndex(0)

                if engine.appMode == .calibration {
                    contactBottomControls
                        .zIndex(10)
                } else {
                    magnifierBottomControls
                        .zIndex(10)
                }
            }
            .padding(.horizontal, 12)
            .padding(.top, 4)
            .padding(.bottom, 8)
        }
        .onAppear { engine.start() }
        .onDisappear { engine.stop() }
        .onChange(of: engine.lastMacroPhotoURL) { _, newURL in
            if let url = newURL {
                shareURL = url
            }
        }
        .sheet(isPresented: Binding(
            get: { shareURL != nil },
            set: { if !$0 { shareURL = nil } }
        )) {
            if let url = shareURL {
                ShareSheet(items: [url])
            }
        }
    }

    // MARK: - Magnifier Preview Overlay
    @ViewBuilder
    private func magnifierPreviewOverlay(frameW: CGFloat, frameH: CGFloat) -> some View {
        ZStack {
            // Subtle center crosshair for subpixel inspection
            Rectangle()
                .fill(Color.yellow.opacity(0.65))
                .frame(width: 24, height: 1)
            Rectangle()
                .fill(Color.yellow.opacity(0.65))
                .frame(width: 1, height: 24)
            Circle()
                .stroke(Color.yellow.opacity(0.55), lineWidth: 1)
                .frame(width: 44, height: 44)
        }
        .position(x: frameW * 0.50, y: frameH * 0.50)

        HStack(spacing: 8) {
            Text("强制微距")
                .font(.system(size: 11, weight: .bold))
                .foregroundStyle(.yellow)
            Text(String(format: "对焦 %.2f · %.1f× · %+.1f EV", engine.macroFocusPosition, Double(engine.macroZoomFactor), engine.macroExposureBias))
                .font(.system(size: 11, weight: .semibold, design: .monospaced))
                .foregroundStyle(.white)
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 5)
        .background(Color.black.opacity(0.75))
        .clipShape(Capsule())
        .position(x: frameW * 0.50, y: 24)
    }

    // MARK: - Calibration Preview Overlay
    @ViewBuilder
    private func contactPreviewOverlay(frameW: CGFloat, frameH: CGFloat) -> some View {
        let roiSide = max(36, min(frameW, frameH) * 0.14)
        let def = ContactPatchDef.all18[max(0, min(17, engine.contactPatchIndex))]
        let clipped = engine.meter.isCenterClipped

        ZStack {
            RoundedRectangle(cornerRadius: 6)
                .stroke(clipped ? Color.red : Color.green, lineWidth: 2.2)
                .frame(width: roiSide, height: roiSide)
            Circle()
                .fill(clipped ? Color.red : Color.green)
                .frame(width: 5, height: 5)
        }
        .overlay(alignment: .top) {
            Text("\(engine.activeLensLabel) · AF ∞ · 4帧连拍")
                .font(.system(size: 10, weight: .bold, design: .monospaced))
                .fixedSize()
                .padding(.horizontal, 8)
                .padding(.vertical, 3)
                .background(Color.black.opacity(0.75))
                .foregroundStyle(.green)
                .clipShape(Capsule())
                .offset(y: -(roiSide / 2 + 16))
        }
        .overlay(alignment: .bottom) {
            Text(String(format: "亮度 %.1f%% · 峰 %.0f%%", engine.meter.centerLumaPct, engine.meter.centerPeakPct))
                .font(.system(size: 10, weight: .semibold, design: .monospaced))
                .fixedSize()
                .padding(.horizontal, 8)
                .padding(.vertical, 3)
                .background(Color.black.opacity(0.75))
                .foregroundStyle(clipped ? .red : .white)
                .clipShape(Capsule())
                .offset(y: roiSide / 2 + 16)
        }
        .position(x: frameW * 0.50, y: frameH * 0.50)

        HStack(spacing: 8) {
            RoundedRectangle(cornerRadius: 4)
                .fill(Color(
                    red: Double(def.rgb[0]) / 255.0,
                    green: Double(def.rgb[1]) / 255.0,
                    blue: Double(def.rgb[2]) / 255.0
                ))
                .overlay(RoundedRectangle(cornerRadius: 4).stroke(Color.white.opacity(0.6), lineWidth: 1))
                .frame(width: 24, height: 24)
            VStack(alignment: .leading, spacing: 1) {
                Text("#\(def.index)/18 \(def.shortLabel)")
                    .font(.system(size: 12, weight: .bold))
                    .foregroundStyle(.white)
                Text("\(def.fileName) · (\(def.rgb[0]),\(def.rgb[1]),\(def.rgb[2]))")
                    .font(.system(size: 9, design: .monospaced))
                    .foregroundStyle(.white.opacity(0.8))
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .background(Color.black.opacity(0.72))
        .clipShape(RoundedRectangle(cornerRadius: 8))
        .position(x: frameW * 0.50, y: 28)
    }

    // MARK: - Top Status Bar
    private var topStatusBar: some View {
        VStack(spacing: 6) {
            HStack(spacing: 6) {
                // Mode switcher: 校色仪 / 放大镜
                HStack(spacing: 2) {
                    ForEach(AppCameraMode.allCases) { mode in
                        let selected = engine.appMode == mode
                        Button {
                            engine.switchAppMode(to: mode)
                        } label: {
                            HStack(spacing: 4) {
                                Image(systemName: mode == .calibration ? "scope" : "magnifyingglass")
                                    .font(.system(size: 10, weight: .bold))
                                Text(mode.rawValue)
                                    .font(.system(size: 11, weight: .bold))
                            }
                            .padding(.horizontal, 9)
                            .padding(.vertical, 5)
                            .background(selected ? (mode == .magnifier ? Color.yellow : Color.green) : Color.clear)
                            .foregroundStyle(selected ? .black : .white.opacity(0.85))
                            .clipShape(Capsule())
                        }
                        .disabled(engine.isCapturing)
                    }
                }
                .padding(2)
                .background(Color.white.opacity(0.14))
                .clipShape(Capsule())

                Spacer(minLength: 4)

                Text(engine.errorMessage ?? engine.statusText)
                    .font(.system(size: 11))
                    .lineLimit(1)
                    .padding(.horizontal, 10)
                    .padding(.vertical, 6)
                    .background(Color.white.opacity(0.10))
                    .foregroundStyle(engine.errorMessage != nil ? .red : .white.opacity(0.9))
                    .clipShape(Capsule())
            }

            if engine.appMode == .calibration {
                contactExposureGuideBar

                if engine.meter.isCenterClipped {
                    Text("高光过曝！请降 ISO 或加快快门（先用 09 白块定曝光）")
                        .font(.caption.bold())
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 5)
                        .background(Color.red.opacity(0.85))
                        .foregroundStyle(.white)
                        .clipShape(Capsule())
                }
            }
        }
    }

    // MARK: - Magnifier Bottom Controls
    private var magnifierBottomControls: some View {
        VStack(spacing: 8) {
            VStack(spacing: 8) {
                // Zoom presets
                HStack(spacing: 5) {
                    Text(String(format: "%.1f×", Double(engine.macroZoomFactor)))
                        .font(.system(size: 11, weight: .bold, design: .monospaced))
                        .foregroundStyle(.yellow)
                        .frame(width: 44, alignment: .leading)
                    ForEach(macroZoomPresets, id: \.self) { z in
                        let clamped = min(z, engine.macroMaxZoomFactor)
                        let active = abs(engine.macroZoomFactor - clamped) < 0.3
                        Button("\(Int(z))×") {
                            engine.updateMacroZoom(clamped)
                        }
                        .font(.system(size: 11, weight: .bold, design: .monospaced))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 6)
                        .background(active ? Color.yellow : Color.white.opacity(0.15))
                        .foregroundStyle(active ? .black : .white)
                        .clipShape(Capsule())
                    }
                }

                // Focus lock slider (default 0.00 = absolute closest macro distance)
                HStack(spacing: 8) {
                    Text("对焦")
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(.white.opacity(0.85))
                        .frame(width: 30, alignment: .leading)
                    Slider(
                        value: Binding(
                            get: { Double(engine.macroFocusPosition) },
                            set: { engine.updateMacroFocus(Float($0)) }
                        ),
                        in: 0.0...0.30
                    )
                    .tint(.yellow)
                    Button("最近") {
                        engine.updateMacroFocus(0.0)
                    }
                    .font(.system(size: 11, weight: .bold))
                    .padding(.horizontal, 9)
                    .padding(.vertical, 5)
                    .background(engine.macroFocusPosition < 0.005 ? Color.yellow : Color.white.opacity(0.16))
                    .foregroundStyle(engine.macroFocusPosition < 0.005 ? .black : .white)
                    .clipShape(Capsule())
                }

                // Exposure bias slider (helps prevent subpixel overexposure)
                HStack(spacing: 8) {
                    Text("曝光")
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(.white.opacity(0.85))
                        .frame(width: 30, alignment: .leading)
                    Slider(
                        value: Binding(
                            get: { Double(engine.macroExposureBias) },
                            set: { engine.updateMacroExposureBias(Float($0)) }
                        ),
                        in: -2.5...1.0
                    )
                    .tint(.cyan)
                    Text(String(format: "%+.1f", engine.macroExposureBias))
                        .font(.system(size: 11, weight: .bold, design: .monospaced))
                        .foregroundStyle(.cyan)
                        .frame(width: 38, alignment: .trailing)
                }
            }
            .padding(10)
            .background(Color.white.opacity(0.08))
            .clipShape(RoundedRectangle(cornerRadius: 14))

            ZStack {
                Button {
                    engine.captureMacroPhoto()
                } label: {
                    ZStack {
                        Circle()
                            .fill(engine.isCapturing ? Color.orange : Color.yellow)
                            .frame(width: 58, height: 58)
                        Image(systemName: "camera.fill")
                            .font(.system(size: 20, weight: .bold))
                            .foregroundStyle(.black)
                    }
                    .overlay(
                        Circle()
                            .stroke(Color.white, lineWidth: 3)
                            .frame(width: 68, height: 68)
                    )
                }
                .disabled(engine.isCapturing || !engine.isRunning)

                HStack {
                    Button {
                        engine.toggleMacroTorch()
                    } label: {
                        Label(engine.macroTorchOn ? "关灯" : "补光", systemImage: engine.macroTorchOn ? "flashlight.on.fill" : "flashlight.off.fill")
                            .font(.caption.bold())
                            .padding(.horizontal, 11)
                            .padding(.vertical, 8)
                            .background(engine.macroTorchOn ? Color.yellow : Color.white.opacity(0.14))
                            .foregroundStyle(engine.macroTorchOn ? .black : .white)
                            .clipShape(Capsule())
                    }

                    Spacer()

                    if let lastPhoto = engine.lastMacroPhotoURL {
                        Button {
                            shareURL = lastPhoto
                        } label: {
                            Label("分享图", systemImage: "square.and.arrow.up")
                                .font(.caption.bold())
                                .padding(.horizontal, 11)
                                .padding(.vertical, 8)
                                .background(Color.blue.opacity(0.9))
                                .foregroundStyle(.white)
                                .clipShape(Capsule())
                        }
                    }
                }
            }
            .frame(height: 70)
        }
    }

    private var contactExposureGuideBar: some View {
        HStack(spacing: 6) {
            if !engine.contactExposureLocked {
                let goodPeak = engine.meter.centerPeakPct >= 55 && engine.meter.centerPeakPct <= 90
                Text("① 09白块定曝光")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(.white.opacity(0.92))
                    .lineLimit(1)
                Spacer(minLength: 2)
                Button("自动调快门") {
                    engine.autoExposeContactWhite()
                }
                .font(.system(size: 11, weight: .bold))
                .padding(.horizontal, 9)
                .padding(.vertical, 5)
                .background(Color.cyan)
                .foregroundStyle(.black)
                .clipShape(Capsule())
                Button("锁定白场基准") {
                    engine.lockContactWhiteReference()
                }
                .font(.system(size: 11, weight: .bold))
                .padding(.horizontal, 9)
                .padding(.vertical, 5)
                .background(goodPeak ? Color.green : Color.orange)
                .foregroundStyle(.black)
                .clipShape(Capsule())
            } else if engine.contactScreen == .lcd {
                Image(systemName: "lock.fill")
                    .font(.system(size: 10, weight: .bold))
                    .foregroundStyle(.green)
                Text(String(format: "② 曝光已锁(1/%d ISO %d) · 采完A7R5 18块", Int(engine.shutterDenom), Int(engine.isoValue)))
                    .font(.system(size: 11, weight: .semibold, design: .monospaced))
                    .foregroundStyle(.green)
                    .lineLimit(1)
                Spacer(minLength: 4)
                Button("重定") {
                    engine.unlockContactExposure()
                }
                .font(.system(size: 10, weight: .bold))
                .padding(.horizontal, 8)
                .padding(.vertical, 4)
                .background(Color.white.opacity(0.16))
                .foregroundStyle(.white)
                .clipShape(Capsule())
            } else {
                let matched = engine.isContactMacBrightnessMatched
                let dEV = engine.contactDeltaEV ?? 0
                Circle()
                    .fill(matched ? Color.green : Color.yellow)
                    .frame(width: 7, height: 7)
                Text(String(format: "③ Mac白块对齐 %+.2f EV", dEV))
                    .font(.system(size: 11, weight: .bold, design: .monospaced))
                    .foregroundStyle(.white)
                Text(matched ? "已对齐" : (dEV > 0 ? "调暗Mac" : "调亮Mac"))
                    .font(.system(size: 11, weight: .bold))
                    .foregroundStyle(matched ? .green : .yellow)
                Spacer(minLength: 4)
                Button("重定") {
                    engine.unlockContactExposure()
                }
                .font(.system(size: 10, weight: .bold))
                .padding(.horizontal, 8)
                .padding(.vertical, 4)
                .background(Color.white.opacity(0.16))
                .foregroundStyle(.white)
                .clipShape(Capsule())
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .background(Color.white.opacity(0.10))
        .clipShape(Capsule())
    }

    // MARK: - Calibration Bottom Controls
    private var contactBottomControls: some View {
        VStack(spacing: 8) {
            VStack(spacing: 8) {
                HStack(spacing: 6) {
                    ForEach(ContactScreen.allCases) { scr in
                        let active = engine.contactScreen == scr
                        let cnt = scr == .lcd ? engine.lcdSamples.count : engine.macSamples.count
                        Button("\(scr.rawValue) (\(cnt)/18)") {
                            engine.contactScreen = scr
                        }
                        .font(.system(size: 12, weight: .bold))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 6)
                        .background(active ? (scr == .lcd ? Color.cyan : Color.orange) : Color.white.opacity(0.14))
                        .foregroundStyle(active ? .black : .white)
                        .clipShape(Capsule())
                    }

                    Button("清空") {
                        engine.clearCurrentContactScreen()
                    }
                    .font(.system(size: 11, weight: .semibold))
                    .padding(.horizontal, 10)
                    .padding(.vertical, 6)
                    .background(Color.red.opacity(0.35))
                    .foregroundStyle(.white)
                    .clipShape(Capsule())
                }

                ScrollViewReader { proxy in
                    ScrollView(.horizontal, showsIndicators: false) {
                        HStack(spacing: 6) {
                            ForEach(ContactPatchDef.all18) { def in
                                let isCurrent = engine.contactPatchIndex == (def.index - 1)
                                let done = engine.currentContactSamples[def.index] != nil
                                Button {
                                    engine.contactPatchIndex = def.index - 1
                                } label: {
                                    VStack(spacing: 3) {
                                        RoundedRectangle(cornerRadius: 4)
                                            .fill(Color(
                                                red: Double(def.rgb[0]) / 255.0,
                                                green: Double(def.rgb[1]) / 255.0,
                                                blue: Double(def.rgb[2]) / 255.0
                                            ))
                                            .overlay(
                                                RoundedRectangle(cornerRadius: 4)
                                                    .stroke(isCurrent ? Color.green : Color.white.opacity(0.4), lineWidth: isCurrent ? 2 : 1)
                                            )
                                            .overlay {
                                                if done {
                                                    Image(systemName: "checkmark")
                                                        .font(.system(size: 10, weight: .black))
                                                        .foregroundStyle(def.rgb[0] + def.rgb[1] + def.rgb[2] > 380 ? .black : .white)
                                                }
                                            }
                                            .frame(width: 28, height: 22)
                                        Text("\(def.index)")
                                            .font(.system(size: 9, weight: isCurrent ? .bold : .regular, design: .monospaced))
                                            .foregroundStyle(isCurrent ? .green : .white.opacity(0.75))
                                    }
                                }
                                .id(def.index)
                            }
                        }
                        .padding(.horizontal, 2)
                    }
                    .onChange(of: engine.contactPatchIndex) { _, newVal in
                        withAnimation(.easeOut(duration: 0.2)) {
                            proxy.scrollTo(newVal + 1, anchor: .center)
                        }
                    }
                }

                HStack(spacing: 4) {
                    Text(String(format: "%@1/%d", engine.contactExposureLocked ? "🔒" : "", Int(engine.shutterDenom)))
                        .font(.system(size: 10, weight: .bold, design: .monospaced))
                        .foregroundStyle(engine.contactExposureLocked ? .green : .white.opacity(0.85))
                        .frame(width: 56, alignment: .leading)
                    ForEach(contactShutterOptions, id: \.self) { denom in
                        let lbl = denom >= 1000 ? "\(Int(denom / 1000))k" : "\(Int(denom))"
                        Button(lbl) {
                            engine.updateExposure(shutterDenom: denom, iso: engine.isoValue)
                        }
                        .font(.system(size: 11, weight: .semibold, design: .monospaced))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 5)
                        .background(abs(engine.shutterDenom - denom) < 1 ? Color.white : Color.white.opacity(0.15))
                        .foregroundStyle(abs(engine.shutterDenom - denom) < 1 ? .black : .white)
                        .clipShape(Capsule())
                    }
                }
                .disabled(engine.contactExposureLocked)
                .opacity(engine.contactExposureLocked ? 0.5 : 1.0)

                HStack(spacing: 4) {
                    Text(String(format: "%@ISO", engine.contactExposureLocked ? "🔒" : ""))
                        .font(.system(size: 10, weight: .bold, design: .monospaced))
                        .foregroundStyle(engine.contactExposureLocked ? .green : .white.opacity(0.85))
                        .frame(width: 56, alignment: .leading)
                    ForEach(isoOptions, id: \.self) { iso in
                        let clamped = max(engine.minISO, min(iso, engine.maxISO))
                        let selected = abs(engine.isoValue - clamped) < 1.0 && iso >= engine.minISO - 1.0
                        Button("\(Int(iso))") {
                            engine.updateExposure(shutterDenom: engine.shutterDenom, iso: clamped)
                        }
                        .font(.system(size: 11, weight: .semibold, design: .monospaced))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 5)
                        .background(selected ? Color.orange : Color.white.opacity(0.15))
                        .foregroundStyle(selected ? .black : .white)
                        .clipShape(Capsule())
                    }
                }
                .disabled(engine.contactExposureLocked)
                .opacity(engine.contactExposureLocked ? 0.5 : 1.0)
            }
            .padding(10)
            .background(Color.white.opacity(0.08))
            .clipShape(RoundedRectangle(cornerRadius: 14))

            ZStack {
                Button {
                    engine.captureContactPatch()
                } label: {
                    ZStack {
                        Circle()
                            .fill(engine.isCapturing ? Color.orange : Color.green)
                            .frame(width: 58, height: 58)
                        Text(engine.burstProgressText ?? "4连")
                            .font(.system(size: engine.burstProgressText != nil ? 10 : 12, weight: .bold, design: .monospaced))
                            .foregroundStyle(.black)
                    }
                    .overlay(
                        Circle()
                            .stroke(Color.white, lineWidth: 3)
                            .frame(width: 68, height: 68)
                    )
                }
                .disabled(engine.isCapturing || !engine.isRunning)

                HStack {
                    Button {
                        if engine.contactPatchIndex > 0 { engine.contactPatchIndex -= 1 }
                    } label: {
                        Image(systemName: "chevron.left")
                            .font(.system(size: 13, weight: .bold))
                            .padding(10)
                            .background(Color.white.opacity(0.14))
                            .foregroundStyle(.white)
                            .clipShape(Circle())
                    }
                    .disabled(engine.contactPatchIndex == 0)

                    Spacer()

                    if engine.contactReadyToExport {
                        Button {
                            if let url = engine.exportContactJSON() {
                                shareURL = url
                            }
                        } label: {
                            Label("导出JSON", systemImage: "square.and.arrow.up")
                                .font(.caption.bold())
                                .padding(.horizontal, 10)
                                .padding(.vertical, 7)
                                .background(Color.blue.opacity(0.9))
                                .foregroundStyle(.white)
                                .clipShape(Capsule())
                        }
                    }
                }
            }
            .frame(height: 70)
        }
    }
}
