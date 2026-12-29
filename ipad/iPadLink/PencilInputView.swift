import QuartzCore
import UIKit

final class PencilInputView: UIView, UIPencilInteractionDelegate {
    override class var layerClass: AnyClass {
        return CAMetalLayer.self
    }

    var metalLayer: CAMetalLayer {
        return layer as! CAMetalLayer
    }

    var onPenEvent: ((IPadLinkProtocol.InputPenPayload) -> Void)?
    var onTouchEvent: ((IPadLinkProtocol.InputTouchPayload) -> Void)?
    var onPencilAction: ((IPadLinkProtocol.InputPencilActionPayload) -> Void)?
    var onToggleQuickMenu: (() -> Void)?

    var pencilOnlyLock: Bool = false
    private var isPencilActive = false
    private var lastPencilActivityUptime: TimeInterval = 0
    private let palmCooldownSec: TimeInterval = 0.35

    private var activeFingerTouch: UITouch?
    private var hoverRecognizer: UIHoverGestureRecognizer?
    private var twoFingerPan: UIPanGestureRecognizer?
    private var pinchRecognizer: UIPinchGestureRecognizer?
    private var threeFingerTap: UITapGestureRecognizer?
    private var lastPanTranslation: CGPoint = .zero
    private var lastPinchScale: CGFloat = 1.0

    override init(frame: CGRect) {
        super.init(frame: frame)
        commonInit()
    }

    required init?(coder: NSCoder) {
        super.init(coder: coder)
        commonInit()
    }

    private func commonInit() {
        isMultipleTouchEnabled = true
        backgroundColor = .black

        // Apple Pencil hover (M2/M3 iPads & Apple Pencil Pro).
        let hover = UIHoverGestureRecognizer(target: self, action: #selector(handleHover(_:)))
        hover.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.pencil.rawValue)]
        addGestureRecognizer(hover)
        hoverRecognizer = hover

        // Apple Pencil hardware interactions (double-tap + Pencil Pro squeeze).
        let pencilInteraction = UIPencilInteraction()
        pencilInteraction.delegate = self
        addInteraction(pencilInteraction)

        // Two-finger pan for scroll.
        let pan = UIPanGestureRecognizer(target: self, action: #selector(handleTwoFingerPan(_:)))
        pan.minimumNumberOfTouches = 2
        pan.maximumNumberOfTouches = 2
        pan.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.direct.rawValue)]
        pan.cancelsTouchesInView = true
        addGestureRecognizer(pan)
        twoFingerPan = pan

        // Two-finger pinch for Ctrl+Scroll zoom.
        let pinch = UIPinchGestureRecognizer(target: self, action: #selector(handlePinch(_:)))
        pinch.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.direct.rawValue)]
        pinch.cancelsTouchesInView = true
        addGestureRecognizer(pinch)
        pinchRecognizer = pinch

        // Three-finger tap toggles floating quick menu.
        let menuTap = UITapGestureRecognizer(target: self, action: #selector(handleThreeFingerTap))
        menuTap.numberOfTouchesRequired = 3
        menuTap.numberOfTapsRequired = 1
        menuTap.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.direct.rawValue)]
        addGestureRecognizer(menuTap)
        threeFingerTap = menuTap
    }

    private func shouldAcceptFinger() -> Bool {
        if pencilOnlyLock { return false }
        if isPencilActive { return false }
        let elapsed = ProcessInfo.processInfo.systemUptime - lastPencilActivityUptime
        if lastPencilActivityUptime > 0 && elapsed < palmCooldownSec {
            return false
        }
        return true
    }

    private func normalizedPoint(_ pt: CGPoint) -> (Float, Float) {
        let w = max(1.0, bounds.width)
        let h = max(1.0, bounds.height)
        let nx = min(1.0, max(0.0, Float(pt.x / w)))
        let ny = min(1.0, max(0.0, Float(pt.y / h)))
        return (nx, ny)
    }

    private func computeTiltDegrees(altitudeAngle: CGFloat, azimuthVector: CGVector) -> (Int16, Int16) {
        let tiltRad = max(0.0, (.pi / 2.0) - altitudeAngle)
        let tiltDeg = min(90.0, Double(tiltRad) * 180.0 / .pi)
        let tx = Int16(max(-90, min(90, Int((tiltDeg * Double(azimuthVector.dx)).rounded()))))
        let ty = Int16(max(-90, min(90, Int((tiltDeg * Double(azimuthVector.dy)).rounded()))))
        return (tx, ty)
    }

    private func sendPencilTouch(_ touch: UITouch, phase: IPadLinkProtocol.PenPhase) {
        lastPencilActivityUptime = ProcessInfo.processInfo.systemUptime
        isPencilActive = (phase != .leave && phase != .cancel)

        let loc = touch.preciseLocation(in: self)
        let (nx, ny) = normalizedPoint(loc)

        let maxForce = max(0.001, touch.maximumPossibleForce)
        let rawForce = (phase == .down || phase == .move) ? min(1.0, max(0.0, touch.force / maxForce)) : 0.0
        let pressure = UInt16((rawForce * 1024.0).rounded())

        let azVec = touch.azimuthUnitVector(in: self)
        let (tiltX, tiltY) = computeTiltDegrees(altitudeAngle: touch.altitudeAngle, azimuthVector: azVec)

        var rotation: UInt16 = 0
        if #available(iOS 17.5, *) {
            let deg = (Double(touch.rollAngle) * 180.0 / .pi).truncatingRemainder(dividingBy: 360.0)
            rotation = UInt16(deg < 0 ? deg + 360.0 : deg)
        }

        let flags: IPadLinkProtocol.PenFlags = (phase == .leave) ? .none : .inRange
        let payload = IPadLinkProtocol.InputPenPayload(
            normX: nx, normY: ny,
            pressure: pressure,
            tiltX: tiltX, tiltY: tiltY,
            rotation: rotation,
            phase: phase,
            flags: flags
        )
        onPenEvent?(payload)
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        for t in touches {
            if t.type == .pencil {
                // Cancel any active finger touch immediately when Pencil touches down.
                if let ft = activeFingerTouch {
                    let (nx, ny) = normalizedPoint(ft.location(in: self))
                    onTouchEvent?(IPadLinkProtocol.InputTouchPayload(
                        normX: nx, normY: ny, deltaX: 0, deltaY: 0, gesture: .tapUp, pointerCount: 1))
                    activeFingerTouch = nil
                }
                sendPencilTouch(t, phase: .down)
                return
            }
        }
        guard shouldAcceptFinger(), activeFingerTouch == nil, touches.count == 1, let ft = touches.first else {
            return
        }
        activeFingerTouch = ft
        let (nx, ny) = normalizedPoint(ft.location(in: self))
        onTouchEvent?(IPadLinkProtocol.InputTouchPayload(
            normX: nx, normY: ny, deltaX: 0, deltaY: 0, gesture: .tapDown, pointerCount: 1))
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        for t in touches where t.type == .pencil {
            let coalesced = event?.coalescedTouches(for: t) ?? [t]
            for ct in coalesced {
                sendPencilTouch(ct, phase: .move)
            }
            return
        }
        guard let ft = activeFingerTouch, touches.contains(ft), shouldAcceptFinger() else {
            return
        }
        let (nx, ny) = normalizedPoint(ft.location(in: self))
        onTouchEvent?(IPadLinkProtocol.InputTouchPayload(
            normX: nx, normY: ny, deltaX: 0, deltaY: 0, gesture: .tapMove, pointerCount: 1))
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        for t in touches where t.type == .pencil {
            sendPencilTouch(t, phase: .up)
            return
        }
        guard let ft = activeFingerTouch, touches.contains(ft) else { return }
        activeFingerTouch = nil
        let (nx, ny) = normalizedPoint(ft.location(in: self))
        onTouchEvent?(IPadLinkProtocol.InputTouchPayload(
            normX: nx, normY: ny, deltaX: 0, deltaY: 0, gesture: .tapUp, pointerCount: 1))
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        for t in touches where t.type == .pencil {
            sendPencilTouch(t, phase: .cancel)
            return
        }
        guard let ft = activeFingerTouch, touches.contains(ft) else { return }
        activeFingerTouch = nil
        let (nx, ny) = normalizedPoint(ft.location(in: self))
        onTouchEvent?(IPadLinkProtocol.InputTouchPayload(
            normX: nx, normY: ny, deltaX: 0, deltaY: 0, gesture: .tapUp, pointerCount: 1))
    }

    @objc private func handleHover(_ rec: UIHoverGestureRecognizer) {
        let loc = rec.location(in: self)
        let (nx, ny) = normalizedPoint(loc)
        let azVec = rec.azimuthUnitVector(in: self)
        let (tiltX, tiltY) = computeTiltDegrees(altitudeAngle: rec.altitudeAngle, azimuthVector: azVec)

        var rotation: UInt16 = 0
        if #available(iOS 17.5, *) {
            let deg = (Double(rec.rollAngle) * 180.0 / .pi).truncatingRemainder(dividingBy: 360.0)
            rotation = UInt16(deg < 0 ? deg + 360.0 : deg)
        }

        switch rec.state {
        case .began, .changed:
            lastPencilActivityUptime = ProcessInfo.processInfo.systemUptime
            isPencilActive = true
            onPenEvent?(IPadLinkProtocol.InputPenPayload(
                normX: nx, normY: ny, pressure: 0,
                tiltX: tiltX, tiltY: tiltY, rotation: rotation,
                phase: .hover, flags: .inRange))
        case .ended, .cancelled:
            lastPencilActivityUptime = ProcessInfo.processInfo.systemUptime
            isPencilActive = false
            onPenEvent?(IPadLinkProtocol.InputPenPayload(
                normX: nx, normY: ny, pressure: 0,
                tiltX: tiltX, tiltY: tiltY, rotation: rotation,
                phase: .leave, flags: .none))
        default:
            break
        }
    }

    @objc private func handleTwoFingerPan(_ rec: UIPanGestureRecognizer) {
        guard shouldAcceptFinger() else { return }
        let loc = rec.location(in: self)
        let (nx, ny) = normalizedPoint(loc)
        let tr = rec.translation(in: self)
        if rec.state == .began {
            lastPanTranslation = tr
            return
        }
        let dx = Float((tr.x - lastPanTranslation.x) / 28.0)
        let dy = Float((tr.y - lastPanTranslation.y) / 28.0)
        lastPanTranslation = tr
        if abs(dx) > 0.01 || abs(dy) > 0.01 {
            onTouchEvent?(IPadLinkProtocol.InputTouchPayload(
                normX: nx, normY: ny, deltaX: dx, deltaY: dy, gesture: .scroll, pointerCount: 2))
        }
    }

    @objc private func handlePinch(_ rec: UIPinchGestureRecognizer) {
        guard shouldAcceptFinger() else { return }
        let loc = rec.location(in: self)
        let (nx, ny) = normalizedPoint(loc)
        if rec.state == .began {
            lastPinchScale = rec.scale
            return
        }
        let delta = Float((rec.scale - lastPinchScale) * 8.0)
        lastPinchScale = rec.scale
        if abs(delta) > 0.05 {
            onTouchEvent?(IPadLinkProtocol.InputTouchPayload(
                normX: nx, normY: ny, deltaX: 0, deltaY: delta, gesture: .pinchZoom, pointerCount: 2))
        }
    }

    @objc private func handleThreeFingerTap() {
        onToggleQuickMenu?()
    }

    // MARK: - UIPencilInteractionDelegate

    func pencilInteractionDidTap(_ interaction: UIPencilInteraction) {
        onPencilAction?(IPadLinkProtocol.InputPencilActionPayload(action: .doubleTap, state: 0))
    }

    @available(iOS 17.5, *)
    func pencilInteraction(_ interaction: UIPencilInteraction, didReceiveSqueeze squeeze: UIPencilInteraction.Squeeze) {
        guard squeeze.phase == .ended else { return }
        onPencilAction?(IPadLinkProtocol.InputPencilActionPayload(action: .squeeze, state: 0))
    }
}
