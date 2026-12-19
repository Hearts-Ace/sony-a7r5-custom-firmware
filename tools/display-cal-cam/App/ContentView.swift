import AVFoundation
import SwiftUI
import UIKit

struct CameraPreviewView: UIViewRepresentable {
    let session: AVCaptureSession
    let isRunning: Bool

    func makeUIView(context: Context) -> PreviewUIView {
        let view = PreviewUIView()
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
    func updateUIViewController(_ uiViewController: UIActivityViewController, context: Context) {}
}

struct ContentView: View {
    @StateObject private var engine = CameraEngine()
    @State private var showShare = false

    private let shutterOptions: [Double] = [30, 50, 60, 100, 200]
    private let zoomOptions: [CGFloat] = [1.0, 2.0, 3.0]

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()

            VStack(spacing: 8) {
                topStatusBar

                // Live 3:4 Portrait main-camera preview with 3.0x center crop & Top/Bottom dual guide boxes
                GeometryReader { geo in
                    let frameW = min(geo.size.width, geo.size.height * (3.0 / 4.0))
                    let frameH = frameW * (4.0 / 3.0)

                    // Target Top/Bottom dual-screen guide size matched to DCAL_20261219_222841 (~45 cm):
                    // In 1.0x portrait sensor (1512x2112), each screen is ~14.6% W x 7.8% H; at 3.0x -> ~44% W x 23.4% H.
                    let guideW = min(frameW * 0.92, frameW * 0.146 * engine.zoomFactor)
                    let guideH = min(frameH * 0.44, frameH * 0.078 * engine.zoomFactor)
                    let boxSide = max(22, frameW * 0.075)

                    ZStack {
                        CameraPreviewView(session: engine.session, isRunning: engine.isRunning)
                            .frame(width: frameW, height: frameH)
                            .scaleEffect(engine.zoomFactor)
                            .clipped()

                        // Horizontal center divider separating Top (相机屏) and Bottom (Mac 屏)
                        Rectangle()
                            .fill(Color.white.opacity(0.55))
                            .frame(width: frameW, height: 1)
                            .position(x: frameW / 2, y: frameH / 2)

                        // Top & Bottom target framing guides (put both screens inside these boxes for ~45 cm zero-vignette distance)
                        RoundedRectangle(cornerRadius: 4)
                            .stroke(Color.cyan.opacity(0.6), style: StrokeStyle(lineWidth: 1.3, dash: [5, 4]))
                            .frame(width: guideW, height: guideH)
                            .position(x: frameW * 0.50, y: frameH * (0.50 - engine.meterOffset))

                        RoundedRectangle(cornerRadius: 4)
                            .stroke(Color.orange.opacity(0.6), style: StrokeStyle(lineWidth: 1.3, dash: [5, 4]))
                            .frame(width: guideW, height: guideH)
                            .position(x: frameW * 0.50, y: frameH * (0.50 + engine.meterOffset))

                        // Center AF crosshair indicator when focus target == .center
                        if engine.focusTarget == .center && !engine.focusLocked {
                            RoundedRectangle(cornerRadius: 4)
                                .stroke(engine.isAdjustingFocus ? Color.yellow : Color.green, lineWidth: 2)
                                .frame(width: 40, height: 40)
                                .position(x: frameW * 0.50, y: frameH * 0.50)
                        }

                        // Top center reticle (相机屏 上 18% 灰)
                        reticleView(
                            title: "相机屏 (上)",
                            lumaPct: engine.meter.leftLumaPct,
                            peakPct: engine.meter.leftPeakPct,
                            accent: .cyan,
                            isAFPoint: !engine.focusLocked && engine.focusTarget == .top,
                            boxSide: boxSide
                        )
                        .position(x: frameW * 0.50, y: frameH * (0.50 - engine.meterOffset))

                        // Bottom center reticle (Mac 屏 下 18% 灰)
                        reticleView(
                            title: "Mac 屏 (下)",
                            lumaPct: engine.meter.rightLumaPct,
                            peakPct: engine.meter.rightPeakPct,
                            accent: .orange,
                            isAFPoint: !engine.focusLocked && engine.focusTarget == .bottom,
                            boxSide: boxSide
                        )
                        .position(x: frameW * 0.50, y: frameH * (0.50 + engine.meterOffset))

                        RoundedRectangle(cornerRadius: 8)
                            .stroke(Color.white.opacity(0.22), lineWidth: 1)
                            .frame(width: frameW, height: frameH)
                    }
                    .frame(width: frameW, height: frameH)
                    .clipShape(RoundedRectangle(cornerRadius: 8))
                    .position(x: geo.size.width / 2, y: geo.size.height / 2)
                }

                bottomControls
            }
            .padding(.horizontal, 12)
            .padding(.top, 4)
            .padding(.bottom, 8)
        }
        .onAppear { engine.start() }
        .onDisappear { engine.stop() }
        .sheet(isPresented: $showShare) {
            if let url = engine.lastSavedURL {
                ShareSheet(items: [url])
            }
        }
    }

    private func reticleView(title: String, lumaPct: Double, peakPct: Double, accent: Color, isAFPoint: Bool, boxSide: CGFloat) -> some View {
        // Pin the metering square dead-center; place labels above/below via overlay so changing numbers NEVER shift the box!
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

    private var topStatusBar: some View {
        VStack(spacing: 6) {
            HStack(spacing: 8) {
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

            if engine.meter.isClipped {
                Text("高光过曝！请降 ISO 或加快快门")
                    .font(.caption.bold())
                    .frame(maxWidth: .infinity)
                    .padding(.vertical, 5)
                    .background(Color.red.opacity(0.85))
                    .foregroundStyle(.white)
                    .clipShape(Capsule())
            }
        }
    }

    private var bottomControls: some View {
        VStack(spacing: 10) {
            VStack(spacing: 8) {
                // Row 1: Fixed AF (上屏/居中/下屏) + Focus Lock + Crop Zoom (1.0x / 2.0x / 3.0x)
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

                // Row 2: Shutter pills
                HStack(spacing: 6) {
                    Text("快门")
                        .font(.caption.bold())
                        .foregroundStyle(.white.opacity(0.75))
                        .frame(width: 34, alignment: .leading)
                    ForEach(shutterOptions, id: \.self) { denom in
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

                // Row 3: Manual ISO + Top/Bottom guide spacing sliders
                HStack(spacing: 10) {
                    HStack(spacing: 4) {
                        Text(String(format: "ISO %d", Int(engine.isoValue)))
                            .font(.system(size: 11, weight: .bold, design: .monospaced))
                            .foregroundStyle(.white)
                            .frame(width: 54, alignment: .leading)
                        Slider(
                            value: Binding(
                                get: { Double(engine.isoValue) },
                                set: { engine.updateExposure(shutterDenom: engine.shutterDenom, iso: Float($0)) }
                            ),
                            in: Double(engine.minISO)...Double(max(engine.minISO + 1, engine.maxISO))
                        )
                        .tint(.orange)
                    }

                    HStack(spacing: 4) {
                        Text(String(format: "上下 %d%%", Int(round(engine.meterOffset * 200))))
                            .font(.system(size: 11, weight: .bold, design: .monospaced))
                            .foregroundStyle(.cyan)
                            .frame(width: 56, alignment: .leading)
                        Slider(
                            value: Binding(
                                get: { Double(engine.meterOffset) },
                                set: { engine.setMeterOffset(CGFloat($0)) }
                            ),
                            in: 0.12...0.38
                        )
                        .tint(.cyan)
                    }
                }

                // Optional manual lens position slider when focus is locked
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

            // Row 4: Centered Shutter Button + AirDrop Share
            ZStack {
                Button {
                    engine.captureDNG()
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
                    if engine.lastSavedURL != nil {
                        Button {
                            showShare = true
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
