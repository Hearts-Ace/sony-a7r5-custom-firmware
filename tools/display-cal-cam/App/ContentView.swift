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

    private let dualShutterOptions: [Double] = [30, 50, 60, 100, 200]
    private let contactShutterOptions: [Double] = [50, 100, 150, 200, 400, 1000, 2000]
    private let isoOptions: [Float] = [34, 50, 100, 200, 400, 800]
    private let zoomOptions: [CGFloat] = [1.0, 2.0, 3.0]

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()

            VStack(spacing: 8) {
                modePickerBar
                    .zIndex(10)
                topStatusBar
                    .zIndex(10)

                GeometryReader { geo in
                    let frameW = min(geo.size.width, geo.size.height * (3.0 / 4.0))
                    let frameH = frameW * (4.0 / 3.0)

                    ZStack {
                        CameraPreviewView(session: engine.session, isRunning: engine.isRunning)
                            .frame(width: frameW, height: frameH)
                            .scaleEffect(engine.mode == .contactPatches ? 1.0 : engine.zoomFactor)
                            .clipped()

                        if engine.mode == .contactPatches {
                            contactPreviewOverlay(frameW: frameW, frameH: frameH)
                        } else {
                            dualChartPreviewOverlay(frameW: frameW, frameH: frameH)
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

                Group {
                    if engine.mode == .contactPatches {
                        contactBottomControls
                    } else {
                        dualBottomControls
                    }
                }
                .zIndex(10)
            }
            .padding(.horizontal, 12)
            .padding(.top, 4)
            .padding(.bottom, 8)
        }
        .onAppear { engine.start() }
        .onDisappear { engine.stop() }
        .sheet(isPresented: Binding(
            get: { shareURL != nil },
            set: { if !$0 { shareURL = nil } }
        )) {
            if let url = shareURL {
                ShareSheet(items: [url])
            }
        }
    }

    // MARK: - Mode Switcher
    private var modePickerBar: some View {
        HStack(spacing: 6) {
            ForEach(CaptureMode.allCases) { m in
                let active = engine.mode == m
                Button {
                    engine.setMode(m)
                } label: {
                    Text(m.rawValue)
                        .font(.system(size: 13, weight: .bold))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 8)
                        .background(active ? Color.white : Color.white.opacity(0.14))
                        .foregroundStyle(active ? .black : .white)
                        .clipShape(Capsule())
                        .contentShape(Capsule())
                }
                .buttonStyle(.plain)
            }
        }
    }

    // MARK: - Preview Overlays
    @ViewBuilder
    private func contactPreviewOverlay(frameW: CGFloat, frameH: CGFloat) -> some View {
        let roiSide = max(36, min(frameW, frameH) * 0.14)
        let def = ContactPatchDef.all18[max(0, min(17, engine.contactPatchIndex))]
        let clipped = engine.meter.isCenterClipped

        // Center 10% RAW sampling reticle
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

        // Top-left current target patch card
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

    @ViewBuilder
    private func dualChartPreviewOverlay(frameW: CGFloat, frameH: CGFloat) -> some View {
        let guideW = min(frameW * 0.92, frameW * 0.146 * engine.zoomFactor)
        let guideH = min(frameH * 0.44, frameH * 0.078 * engine.zoomFactor)
        let boxSide = max(22, frameW * 0.075)

        Rectangle()
            .fill(Color.white.opacity(0.55))
            .frame(width: frameW, height: 1)
            .position(x: frameW / 2, y: frameH / 2)

        RoundedRectangle(cornerRadius: 4)
            .stroke(Color.cyan.opacity(0.6), style: StrokeStyle(lineWidth: 1.3, dash: [5, 4]))
            .frame(width: guideW, height: guideH)
            .position(x: frameW * 0.50, y: frameH * (0.50 - engine.meterOffset))

        RoundedRectangle(cornerRadius: 4)
            .stroke(Color.orange.opacity(0.6), style: StrokeStyle(lineWidth: 1.3, dash: [5, 4]))
            .frame(width: guideW, height: guideH)
            .position(x: frameW * 0.50, y: frameH * (0.50 + engine.meterOffset))

        if engine.focusTarget == .center && !engine.focusLocked {
            RoundedRectangle(cornerRadius: 4)
                .stroke(engine.isAdjustingFocus ? Color.yellow : Color.green, lineWidth: 2)
                .frame(width: 40, height: 40)
                .position(x: frameW * 0.50, y: frameH * 0.50)
        }

        reticleView(
            title: "相机屏 (上)",
            lumaPct: engine.meter.leftLumaPct,
            peakPct: engine.meter.leftPeakPct,
            accent: .cyan,
            isAFPoint: !engine.focusLocked && engine.focusTarget == .top,
            boxSide: boxSide
        )
        .position(x: frameW * 0.50, y: frameH * (0.50 - engine.meterOffset))

        reticleView(
            title: "Mac 屏 (下)",
            lumaPct: engine.meter.rightLumaPct,
            peakPct: engine.meter.rightPeakPct,
            accent: .orange,
            isAFPoint: !engine.focusLocked && engine.focusTarget == .bottom,
            boxSide: boxSide
        )
        .position(x: frameW * 0.50, y: frameH * (0.50 + engine.meterOffset))
    }

    private func reticleView(title: String, lumaPct: Double, peakPct: Double, accent: Color, isAFPoint: Bool, boxSide: CGFloat) -> some View {
        ZStack {
            RoundedRectangle(cornerRadius: 4)
                .stroke(peakPct >= 95 ? Color.red : (isAFPoint ? Color.green : accent), lineWidth: isAFPoint ? 2 : 1.5)
                .frame(width: boxSide, height: boxSide)
            Circle()
                .fill(peakPct >= 95 ? Color.red : accent)
                .frame(width: 4, height: 4)
        }
        .overlay(alignment: .top) {
            HStack(spacing: 3) {
                Text(title)
                    .font(.system(size: 10, weight: .bold))
                    .foregroundStyle(accent)
                if isAFPoint {
                    Text(engine.isAdjustingFocus ? "AF…" : "AF")
                        .font(.system(size: 8, weight: .bold, design: .monospaced))
                        .padding(.horizontal, 4)
                        .padding(.vertical, 1)
                        .background(engine.isAdjustingFocus ? Color.yellow : Color.green)
                        .foregroundStyle(.black)
                        .clipShape(Capsule())
                }
            }
            .fixedSize()
            .padding(.horizontal, 6)
            .padding(.vertical, 2)
            .background(Color.black.opacity(0.68))
            .clipShape(Capsule())
            .offset(y: -(boxSide / 2 + 14))
        }
        .overlay(alignment: .bottom) {
            Text(String(format: "%.1f%% · 峰%.0f%%", lumaPct, peakPct))
                .font(.system(size: 10, weight: .semibold, design: .monospaced))
                .fixedSize()
                .padding(.horizontal, 6)
                .padding(.vertical, 2)
                .background(Color.black.opacity(0.72))
                .foregroundStyle(peakPct >= 95 ? .red : .white)
                .clipShape(Capsule())
                .offset(y: boxSide / 2 + 14)
        }
    }

    // MARK: - Top Status Bar
    private var topStatusBar: some View {
        VStack(spacing: 6) {
            HStack(spacing: 8) {
                if engine.mode == .contactPatches {
                    HStack(spacing: 5) {
                        Circle()
                            .fill(Color.green)
                            .frame(width: 7, height: 7)
                        Text("A7R5 \(engine.lcdSamples.count)/18 · Mac \(engine.macSamples.count)/18")
                            .font(.system(size: 11, weight: .bold, design: .monospaced))
                            .foregroundStyle(.white)
                    }
                    .padding(.horizontal, 10)
                    .padding(.vertical, 6)
                    .background(Color.white.opacity(0.12))
                    .clipShape(Capsule())
                } else {
                    let matched = engine.meter.isBrightnessMatched
                    HStack(spacing: 5) {
                        Circle()
                            .fill(matched ? Color.green : Color.yellow)
                            .frame(width: 7, height: 7)
                        Text(String(format: "上/下 %+.2f EV", engine.meter.deltaEV))
                            .font(.system(size: 12, weight: .bold, design: .monospaced))
                        Text(matched ? "亮度匹配" : (engine.meter.deltaEV > 0 ? "调亮Mac" : "调暗Mac"))
                            .font(.system(size: 11, weight: .bold))
                            .foregroundStyle(matched ? .green : .yellow)
                    }
                    .padding(.horizontal, 10)
                    .padding(.vertical, 6)
                    .background(Color.white.opacity(0.12))
                    .clipShape(Capsule())
                }

                Spacer()

                Text(engine.errorMessage ?? engine.statusText)
                    .font(.system(size: 11))
                    .lineLimit(1)
                    .padding(.horizontal, 10)
                    .padding(.vertical, 6)
                    .background(Color.white.opacity(0.10))
                    .foregroundStyle(engine.errorMessage != nil ? .red : .white.opacity(0.9))
                    .clipShape(Capsule())
            }

            if engine.mode == .contactPatches {
                contactExposureGuideBar
            }

            let showClip = engine.mode == .contactPatches ? engine.meter.isCenterClipped : engine.meter.isClipped
            if showClip {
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

    // MARK: - Contact Mode Controls
    private var contactBottomControls: some View {
        VStack(spacing: 8) {
            VStack(spacing: 8) {
                // Row 1: Screen selector (A7R5 vs Mac) + Clear button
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

                // Row 2: Scrollable 18-patch progress strip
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

                // Row 3: High-speed shutter pills (up to 1/8000s, plus auto-expose up to 1/32000s)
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

                // Row 4: Discrete ISO pills (locked once white reference is set)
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

            // Row 5: Prev/Next + Big Shutter + Export JSON
            ZStack {
                Button {
                    engine.captureAction()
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

    // MARK: - Dual Chart Mode Controls (Original 45-Patch Mode)
    private var dualBottomControls: some View {
        VStack(spacing: 10) {
            VStack(spacing: 8) {
                HStack(spacing: 5) {
                    ForEach(FixedFocusTarget.allCases) { target in
                        let active = !engine.focusLocked && engine.focusTarget == target
                        Button(target.rawValue) {
                            engine.selectFocusTarget(target)
                        }
                        .font(.system(size: 11, weight: .semibold))
                        .padding(.horizontal, 8)
                        .padding(.vertical, 5)
                        .background(active ? Color.green : Color.white.opacity(0.15))
                        .foregroundStyle(active ? .black : .white)
                        .clipShape(Capsule())
                    }

                    Button {
                        engine.toggleFocusLock()
                    } label: {
                        Text(engine.focusLocked ? "已锁焦" : "锁焦")
                            .font(.system(size: 11, weight: .bold))
                            .padding(.horizontal, 8)
                            .padding(.vertical, 5)
                            .background(engine.focusLocked ? Color.orange : Color.white.opacity(0.15))
                            .foregroundStyle(engine.focusLocked ? .black : .white)
                            .clipShape(Capsule())
                    }

                    Spacer(minLength: 2)

                    ForEach(zoomOptions, id: \.self) { z in
                        let active = abs(engine.zoomFactor - z) < 0.05
                        Button(String(format: "%.0f×", z)) {
                            engine.setZoom(z)
                        }
                        .font(.system(size: 11, weight: .bold, design: .monospaced))
                        .padding(.horizontal, 8)
                        .padding(.vertical, 5)
                        .background(active ? Color.cyan : Color.white.opacity(0.15))
                        .foregroundStyle(active ? .black : .white)
                        .clipShape(Capsule())
                    }
                }

                HStack(spacing: 6) {
                    Text("快门")
                        .font(.caption.bold())
                        .foregroundStyle(.white.opacity(0.75))
                        .frame(width: 34, alignment: .leading)
                    ForEach(dualShutterOptions, id: \.self) { denom in
                        Button("1/\(Int(denom))") {
                            engine.updateExposure(shutterDenom: denom, iso: engine.isoValue)
                        }
                        .font(.system(size: 12, weight: .semibold, design: .monospaced))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 5)
                        .background(engine.shutterDenom == denom ? Color.white : Color.white.opacity(0.15))
                        .foregroundStyle(engine.shutterDenom == denom ? .black : .white)
                        .clipShape(Capsule())
                    }
                }

                // Row 3: Discrete ISO pills
                HStack(spacing: 4) {
                    Text("ISO")
                        .font(.caption.bold())
                        .foregroundStyle(.white.opacity(0.75))
                        .frame(width: 34, alignment: .leading)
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

                // Row 4: Top/Bottom guide spacing slider
                HStack(spacing: 6) {
                    Text(String(format: "上下 %d%%", Int(round(engine.meterOffset * 200))))
                        .font(.system(size: 11, weight: .bold, design: .monospaced))
                        .foregroundStyle(.cyan)
                        .frame(width: 58, alignment: .leading)
                    Slider(
                        value: Binding(
                            get: { Double(engine.meterOffset) },
                            set: { engine.setMeterOffset(CGFloat($0)) }
                        ),
                        in: 0.12...0.38
                    )
                    .tint(.cyan)
                }

                if engine.focusLocked {
                    HStack(spacing: 8) {
                        Text(String(format: "焦距 %.2f", engine.lensPosition))
                            .font(.system(size: 11, weight: .semibold, design: .monospaced))
                            .foregroundStyle(.orange)
                            .frame(width: 60, alignment: .leading)
                        Slider(
                            value: Binding(
                                get: { Double(engine.lensPosition) },
                                set: { engine.setManualLensPosition(Float($0)) }
                            ),
                            in: 0.0...1.0
                        )
                        .tint(.orange)
                    }
                }
            }
            .padding(10)
            .background(Color.white.opacity(0.08))
            .clipShape(RoundedRectangle(cornerRadius: 14))

            ZStack {
                Button {
                    engine.captureAction()
                } label: {
                    Circle()
                        .fill(engine.isCapturing ? Color.gray : Color.white)
                        .frame(width: 58, height: 58)
                        .overlay(
                            Circle()
                                .stroke(Color.white, lineWidth: 3)
                                .frame(width: 68, height: 68)
                        )
                }
                .disabled(engine.isCapturing || !engine.isRunning)

                HStack {
                    Text(String(format: "%.0f× 裁切 · 上下虚线框对齐", engine.zoomFactor))
                        .font(.system(size: 10))
                        .foregroundStyle(.white.opacity(0.6))
                    Spacer()
                    if let url = engine.lastSavedURL {
                        Button {
                            shareURL = url
                        } label: {
                            Label("传图(\(engine.captureCount))", systemImage: "square.and.arrow.up")
                                .font(.caption.bold())
                                .padding(.horizontal, 10)
                                .padding(.vertical, 7)
                                .background(Color.blue.opacity(0.88))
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
