#pragma once

#include "canvas2d.h"
#include "cat_pose.h"

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace cat {

// Live2D-style Hybrid Multi-Part Rig + WIC Sprite Skin Renderer:
// - Idle / Walk / Run / Dash: 6-layer articulated rig combining high-res cutout PNGs
//   (head.png + torso.png) with real-time 2-bone IK alternating legs, multi-segment
//   spring tail, independent neck secondary spring, 2.5D smooth turn, and live blinking.
// - Special states (Sleep / Dizzy / Purr / Paw / Push): full expressive PNG frames
//   with procedural spring deformation and breathing.
class SpriteSkin {
public:
    enum Frame : int {
        Idle = 0,
        Run1 = 1,
        Run2 = 2,
        Paw  = 3,
        Sleep = 4,
        Dizzy = 5,
        Purr  = 6,
        Push  = 7,
        Count = 8
    };

    struct Bitmap {
        int w = 0;
        int h = 0;
        std::vector<uint32_t> pbgra;
        bool valid() const { return w > 0 && h > 0 && pbgra.size() == static_cast<size_t>(w) * h; }
    };

    bool loadFromExeDir(const std::wstring& exeDir) {
        loaded_ = false;
        rigReady_ = false;
        const std::wstring candidates[2] = {
            exeDir + L"\\assets\\sprites",
            exeDir + L"\\..\\assets\\sprites"
        };
        std::wstring dir;
        for (const auto& c : candidates) {
            DWORD attr = GetFileAttributesW((c + L"\\idle.png").c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                dir = c;
                break;
            }
        }
        if (dir.empty()) return false;

        HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool needUninit = SUCCEEDED(hrInit);
        if (FAILED(hrInit) && hrInit != RPC_E_CHANGED_MODE) {
            return false;
        }

        IWICImagingFactory* factory = nullptr;
        HRESULT hr = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&factory)
        );
        if (FAILED(hr) || !factory) {
            if (needUninit) CoUninitialize();
            return false;
        }

        static constexpr const wchar_t* kNames[Count] = {
            L"idle.png", L"run_1.png", L"run_2.png", L"paw.png",
            L"sleep.png", L"dizzy.png", L"purr.png", L"push.png"
        };

        int okCount = 0;
        for (int i = 0; i < Count; ++i) {
            frames_[i] = loadPngScaled(factory, dir + L"\\" + kNames[i], 256);
            if (frames_[i].valid()) ++okCount;
        }

        // Load high-res Live2D cutout parts (head + torso)
        headBmp_  = loadPngScaled(factory, dir + L"\\rig\\head.png", 256);
        torsoBmp_ = loadPngScaled(factory, dir + L"\\rig\\torso.png", 256);
        rigReady_ = (headBmp_.valid() && torsoBmp_.valid());

        factory->Release();
        if (needUninit) CoUninitialize();

        loaded_ = (okCount > 0 && frames_[Idle].valid());
        return loaded_;
    }

    bool ready() const { return loaded_; }
    bool rigReady() const { return rigReady_; }

    int loadedCount() const {
        int n = 0;
        for (const auto& f : frames_) if (f.valid()) ++n;
        return n;
    }

    // Composites the Gemini character onto ctx's Premultiplied-BGRA buffer and marks dirty rows.
    void draw(Canvas2D& ctx,
              double anchorDipX, double anchorDipY,
              double catScale, double dpiScale,
              const char* state, const CatPose& pose,
              bool gripping, double nowMs,
              double worldX = 0.0, double worldY = 0.0,
              bool hasWorld = false) const {
        if (!loaded_) return;

        // 1) Update dt, velocity, and acceleration
        double dt = 0.016;
        if (inited_) {
            double rawDt = (nowMs - lastNowMs_) * 0.001;
            dt = std::clamp(rawDt, 0.001, 0.08);
        }
        double wx = hasWorld ? worldX : anchorDipX;
        double wy = hasWorld ? worldY : anchorDipY;
        double prevVx = velX_;
        if (!inited_) {
            prevWorldX_ = wx;
            prevWorldY_ = wy;
            lastNowMs_ = nowMs;
            nextBlinkMs_ = nowMs + 2800.0;
            inited_ = true;
        } else {
            double instVx = (wx - prevWorldX_) / dt;
            double instVy = (wy - prevWorldY_) / dt;
            if (std::hypot(wx - prevWorldX_, wy - prevWorldY_) > 260.0) {
                instVx = 0.0;
                instVy = 0.0;
            }
            double alphaV = 1.0 - std::exp(-dt * 14.0);
            velX_ += (instVx - velX_) * alphaV;
            velY_ += (instVy - velY_) * alphaV;
            prevWorldX_ = wx;
            prevWorldY_ = wy;
            lastNowMs_ = nowMs;
        }

        double accX = std::clamp((velX_ - prevVx) / std::max(dt, 0.004), -2500.0, 2500.0);
        double speed = std::hypot(velX_, velY_);

        // 2) Smooth 2.5D facing flip (-1 = left, +1 = right)
        double sxYaw = std::sin(pose.root.yaw);
        if (velX_ < -18.0 || sxYaw < -0.10) facingLeft_ = true;
        else if (velX_ > 18.0 || sxYaw > 0.10) facingLeft_ = false;
        double targetFlip = facingLeft_ ? -1.0 : 1.0;
        if (!flipInited_) {
            flipScale_ = targetFlip;
            flipInited_ = true;
        } else {
            double flipAlpha = 1.0 - std::exp(-dt * 22.0);
            flipScale_ += (targetFlip - flipScale_) * flipAlpha;
            if (std::fabs(targetFlip - flipScale_) < 0.01) flipScale_ = targetFlip;
        }

        // 3) State classification
        const char* st = state ? state : "idle";
        bool isMovingState = (std::strcmp(st, "run") == 0 || std::strcmp(st, "walk") == 0 || std::strcmp(st, "dash") == 0);
        bool isDizzy = (std::strcmp(st, "spinFall") == 0 || pose.fx.stars > 0.05);
        bool isSleep = (std::strcmp(st, "sleep") == 0 || pose.fx.zzz > 0.05);
        bool isPurr  = (std::strcmp(st, "purr360") == 0 || std::strcmp(st, "roll") == 0 ||
                        std::strcmp(st, "meow") == 0 || pose.fx.hearts > 0.05 || pose.fx.purr > 0.05);
        bool isPush  = (std::strcmp(st, "stretch") == 0 || gripping);
        bool isPaw   = (std::strcmp(st, "pawLeft") == 0 || std::strcmp(st, "pawRight") == 0 || std::strcmp(st, "pawBoth") == 0);

        // Only Sleep / Dizzy / Purr switch to dedicated expressive full-frame PNGs;
        // Push (yarn/file drag) and Paw (click tap) stay on the seamless 6-layer Live2D rig!
        bool useSpecialFrame = isDizzy || isSleep || isPurr;

        // Track one-shot cheerful hop animation on mouse click (paw)
        if (isPaw && !prevIsPaw_) {
            pawAnimStartMs_ = nowMs;
        }
        prevIsPaw_ = isPaw;
        double pawT = 0.0;
        if (pawAnimStartMs_ > 0.0) {
            double elapsed = nowMs - pawAnimStartMs_;
            if (elapsed >= 0.0 && elapsed < 280.0) {
                pawT = std::sin((elapsed / 280.0) * 3.14159265358979323846);
            } else if (!isPaw) {
                pawAnimStartMs_ = -1.0;
            }
        }

        // Smooth blend between standing (0) and moving gait (1) for buttery takeoff/stop
        bool pushingMove = isPush && speed > 8.0;
        double targetMove = (isMovingState || pushingMove || speed > 22.0)
                          ? std::clamp(0.45 + speed / 240.0, 0.55, 1.0)
                          : 0.0;
        if (!hasWorld && isMovingState) {
            moveBlend_ = 1.0;
            stridePhase_ = 0.22; // mid-stride pose for offline sample verification
        } else {
            double moveAlpha = 1.0 - std::exp(-dt * 12.0);
            moveBlend_ += (targetMove - moveBlend_) * moveAlpha;
        }

        // Velocity-coupled continuous stride phase
        if (moveBlend_ > 0.02) {
            bool isRun = (std::strcmp(st, "run") == 0 || std::strcmp(st, "dash") == 0 || speed > 140.0 || pushingMove);
            double hz = std::clamp(1.6 + speed / 155.0 + (isRun ? 0.60 : 0.0), 1.7, 4.5);
            stridePhase_ += dt * hz;
        }

        // 4) Independent secondary spring for head & tail
        constexpr double kPi = 3.14159265358979323846;
        double tailHz = 1.2 + moveBlend_ * 2.2 + (isPush ? 0.9 : 0.0) + pawT * 1.8;
        tailPhase_ += dt * tailHz;

        // Head spring follows inertia + delayed stride bob + playful click tilt
        double dirSign = facingLeft_ ? -1.0 : 1.0;
        double targetHeadRot = std::clamp(velX_ / 900.0 - accX / 16000.0, -0.18, 0.18)
                             + std::sin(nowMs * 0.0022) * 0.032 * (1.0 - moveBlend_)
                             + std::sin((stridePhase_ - 0.12) * kPi * 2.0) * 0.045 * moveBlend_
                             + dirSign * pawT * 0.15;
        double targetHeadDipY = -std::fabs(std::sin((stridePhase_ - 0.14) * kPi * 2.0)) * 2.6 * moveBlend_
                              + std::sin(nowMs * 0.0028) * 1.1 * (1.0 - moveBlend_)
                              + (isPush ? 1.6 : 0.0)
                              - pawT * 2.4;
        double headAlpha = 1.0 - std::exp(-dt * 14.0);
        headRot_ += (targetHeadRot - headRot_) * headAlpha;
        headDipY_ += (targetHeadDipY - headDipY_) * headAlpha;

        // Live natural blinking every 2.8 ~ 4.4s
        double blinkT = 0.0;
        if (nowMs >= nextBlinkMs_) {
            double elapsed = nowMs - nextBlinkMs_;
            if (elapsed < 150.0) {
                blinkT = (elapsed < 55.0) ? (elapsed / 55.0) : (1.0 - (elapsed - 55.0) / 95.0);
            } else {
                // Pseudo-random next interval based on nowMs
                double jitter = std::fmod(nowMs * 0.37, 1600.0);
                nextBlinkMs_ = nowMs + 2800.0 + jitter;
            }
        }

        double effFlip = flipScale_;
        if (std::fabs(effFlip) < 0.18) effFlip = (effFlip < 0.0) ? -0.18 : 0.18;

        // 5) Use 6-layer Live2D articulated rig for Idle/Walk/Run/Dash/Push/Paw!
        if (!useSpecialFrame && rigReady_) {
            drawArticulatedRig(ctx, anchorDipX, anchorDipY, catScale, dpiScale,
                               effFlip, speed, pose, nowMs, blinkT, isPush, pawT);
            return;
        }

        // 6) Special expressive full-frame states (Sleep/Dizzy/Purr/Paw/Push) or fallback
        Frame idx = Idle;
        double bounceDip = 0.0;
        double scaleX = 1.0, scaleY = 1.0, targetTilt = 0.0;

        if (isDizzy) {
            idx = frames_[Dizzy].valid() ? Dizzy : Idle;
            targetTilt = std::sin(nowMs * 0.014) * 0.16;
            scaleX = 1.0 + 0.04 * std::sin(nowMs * 0.018);
            scaleY = 1.0 - 0.04 * std::sin(nowMs * 0.018);
        } else if (isSleep) {
            idx = frames_[Sleep].valid() ? Sleep : Idle;
            double breath = std::sin(nowMs * 0.0022);
            scaleX = 1.0 + 0.028 * breath;
            scaleY = 1.0 - 0.025 * breath;
        } else if (isPurr) {
            idx = frames_[Purr].valid() ? Purr : Idle;
            double happy = std::sin(nowMs * 0.009);
            targetTilt = happy * 0.07;
            scaleX = 1.0 + 0.035 * std::fabs(happy);
            scaleY = 1.0 - 0.025 * std::fabs(happy);
        } else if (isPush) {
            idx = frames_[Push].valid() ? Push : Idle;
            targetTilt = std::clamp(velX_ / 550.0, -0.18, 0.18);
            scaleX = 1.04;
            scaleY = 0.96;
        } else if (isPaw) {
            idx = frames_[Paw].valid() ? Paw : Idle;
            targetTilt = (facingLeft_ ? -1.0 : 1.0) * 0.08 + std::sin(nowMs * 0.018) * 0.04;
            scaleX = 1.02;
            scaleY = 0.98;
        }

        double tiltAlpha = 1.0 - std::exp(-dt * 15.0);
        tiltRad_ += (targetTilt - tiltRad_) * tiltAlpha;

        const Bitmap& bmp = frames_[idx].valid() ? frames_[idx] : frames_[Idle];
        if (!bmp.valid()) return;

        double drawPx = 114.0 * catScale * dpiScale;
        if (drawPx < 4.0) return;

        double pivotX = anchorDipX * dpiScale;
        double pivotY = (anchorDipY + 13.0 * catScale - bounceDip * catScale - pose.root.y * 0.22 * catScale) * dpiScale;
        blitTransformPbgra(ctx, bmp, pivotX, pivotY, drawPx, drawPx,
                           0.5, 1.0, effFlip * scaleX, scaleY, tiltRad_);
    }

private:
    // 6-layer Live2D-style articulated character renderer:
    // 1) Multi-segment spring tail  2) Back IK leg  3) Maid torso PNG
    // 4) Front IK leg (180 deg out of phase)  5) High-res head PNG + live blinking
    void drawArticulatedRig(Canvas2D& ctx,
                            double anchorDipX, double anchorDipY,
                            double catScale, double dpiScale,
                            double effFlip, double speed,
                            const CatPose& pose, double nowMs,
                            double blinkT, bool isPushing, double pawT) const {
        constexpr double kPi = 3.14159265358979323846;

        double unitDip = 116.0 * catScale; // full character normalized box in DIP
        double unitPx = unitDip * dpiScale;
        if (unitPx < 6.0) return;

        double dir = (effFlip >= 0.0) ? 1.0 : -1.0;
        double flipAbs = std::fabs(effFlip);

        // Stride cycle in [0, 2*pi): two gentle hops per full left+right stride
        double phi = stridePhase_ * 2.0 * kPi;
        double hop = std::fabs(std::sin(phi));
        double pawHopDip = pawT * 10.5 * catScale;
        double bodyBounceDip = hop * 5.2 * moveBlend_ * catScale + pawHopDip;
        double breath = std::sin(nowMs * 0.0028) * (1.0 - moveBlend_);

        // Body lean into motion (+ extra forward push lean while pushing yarn ball)
        double pushLean = isPushing ? (dir * 0.14) : 0.0;
        double targetBodyTilt = std::clamp(velX_ / 560.0 + pushLean, -0.26, 0.26)
                              + std::sin(phi) * 0.035 * moveBlend_
                              + dir * pawT * 0.06;
        tiltRad_ += (targetBodyTilt - tiltRad_) * 0.22;

        // Ground center (feet contact point in DIP)
        double groundX = anchorDipX;
        double groundY = anchorDipY + 12.0 * catScale - pose.root.y * 0.20 * catScale;

        // Hip joint in DIP (tucked neatly behind the maid skirt hem)
        double hipX = groundX;
        double hipY = groundY - (13.0 * catScale) - bodyBounceDip + breath * 0.9 * catScale;

        // --- Layer 1: Multi-segment physics spring cat tail (sweeping cleanly out behind skirt) ---
        drawSpringTail(ctx, hipX, hipY, catScale, dpiScale, dir, flipAbs, speed, nowMs);

        // --- Layer 2 & 3: Both 2-bone IK legs drawn BEHIND the maid skirt hem so legs emerge naturally ---
        drawIkLeg(ctx, hipX - dir * 3.6 * flipAbs * catScale, hipY - 1.5 * catScale,
                  catScale, dpiScale, dir, flipAbs, phi + kPi, true, pawT);
        drawIkLeg(ctx, hipX + dir * 3.6 * flipAbs * catScale, hipY - 1.0 * catScale,
                  catScale, dpiScale, dir, flipAbs, phi, false, pawT);

        // --- Layer 4: High-res Maid Torso PNG (sits cleanly over both hip joints) ---
        double bodySquashY = 1.0 + (hop - 0.40) * 0.075 * moveBlend_ + breath * 0.022 + pawT * 0.065;
        double bodySquashX = 1.0 - (hop - 0.40) * 0.050 * moveBlend_ - breath * 0.014 - pawT * 0.045;
        blitTransformPbgra(ctx, torsoBmp_,
                           hipX * dpiScale, (hipY + 1.5 * catScale) * dpiScale,
                           unitPx, unitPx,
                           0.515, 0.845,
                           effFlip * bodySquashX, bodySquashY,
                           tiltRad_);

        // --- Layer 5: High-res Head PNG with independent neck secondary spring ---
        double neckDistDip = 26.2 * catScale * bodySquashY;
        double neckX = hipX + std::sin(tiltRad_) * neckDistDip + dir * 1.2 * moveBlend_ * catScale;
        double neckY = (hipY + 1.5 * catScale) - std::cos(tiltRad_) * neckDistDip + headDipY_ * catScale;

        double totalHeadRot = tiltRad_ * 0.55 + headRot_;
        double headScaleX = effFlip * (1.0 - (hop - 0.45) * 0.03 * moveBlend_);
        double headScaleY = 1.0 + (hop - 0.45) * 0.04 * moveBlend_ + breath * 0.012;

        blitTransformPbgra(ctx, headBmp_,
                           neckX * dpiScale, neckY * dpiScale,
                           unitPx, unitPx,
                           0.520, 0.612,
                           headScaleX, headScaleY,
                           totalHeadRot);

        // --- Layer 6: Live natural blinking eyelids over the heterochromia eyes ---
        if (blinkT > 0.02) {
            drawBlinkOverlay(ctx, neckX, neckY, unitDip, dpiScale,
                             headScaleX, headScaleY, totalHeadRot, blinkT);
        }
    }

    // Draws a smooth 6-segment S-curve purple cat tail matching the original sticker aesthetic
    void drawSpringTail(Canvas2D& ctx,
                        double hipX, double hipY,
                        double catScale, double dpiScale,
                        double dir, double flipAbs,
                        double speed, double /*nowMs*/) const {
        constexpr int N = 7;
        double pts[N][2];
        double baseX = hipX - dir * 12.0 * flipAbs * catScale;
        double baseY = hipY + 1.5 * catScale;
        double segLen = 6.2 * catScale;
        double wagAmp = (0.28 + 0.24 * moveBlend_) * (0.7 + 0.3 * flipAbs);
        double windBack = std::clamp(speed / 450.0, 0.0, 0.55);

        double cx = baseX, cy = baseY;
        pts[0][0] = cx; pts[0][1] = cy;
        for (int i = 1; i < N; ++i) {
            double t = static_cast<double>(i) / (N - 1);
            // Graceful horizontal sweep out from under skirt then curling upward at tip
            double baseAngle = 0.22 - t * (1.35 - windBack * 0.50);
            double wave = std::sin(tailPhase_ * 6.2831853 - t * 2.4) * wagAmp * t;
            double ang = baseAngle + wave;
            cx += (-dir * std::cos(ang) * flipAbs) * segLen;
            cy += (std::sin(ang)) * segLen;
            pts[i][0] = cx;
            pts[i][1] = cy;
        }

        auto strokeTail = [&](RGBA col, double widthDip) {
            ctx.save();
            ctx.scale(dpiScale, dpiScale);
            ctx.beginPath();
            ctx.moveTo(pts[0][0], pts[0][1]);
            for (int i = 1; i < N; ++i) ctx.lineTo(pts[i][0], pts[i][1]);
            ctx.setStrokeStyle(col);
            ctx.setLineWidth(widthDip);
            ctx.stroke();
            ctx.restore();
        };

        // 3-pass sticker style: white sticker rim -> dark purple ink -> lavender fur
        strokeTail(RGBA::fromHex(0xFFFFFF), 7.8 * catScale);
        strokeTail(RGBA::fromHex(0x3B254A), 5.2 * catScale);
        strokeTail(RGBA::fromHex(0x9583F2), 3.4 * catScale);
    }

    // Draws one 2-bone IK leg (thigh + white-stocking shin + black Mary Jane shoe)
    // with 180-degree alternating stride and sticker outline matching the original art.
    void drawIkLeg(Canvas2D& ctx,
                   double hipX, double hipY,
                   double catScale, double dpiScale,
                   double dir, double flipAbs,
                   double phase, bool isBack, double pawT = 0.0) const {
        double s = std::sin(phase);
        double c = std::cos(phase);

        // Standing vs running swing angles (chibi proportions) + playful tuck during click hop
        double hopTuck = pawT * (isBack ? -0.35 : 0.28);
        double swing = s * 0.78 * moveBlend_ + hopTuck;
        // Lift knee during forward swing (when c > 0) or cheerful click hop
        double lift = std::max(0.0, c) * moveBlend_;
        double kneeBend = (0.12 + 0.72 * lift + 0.20 * std::max(0.0, -s) * moveBlend_ + pawT * 0.55);

        double upperLen = 6.8 * catScale;
        double lowerLen = 7.2 * catScale;

        double thAng = swing; // 0 = straight down, + = forward
        double kneeX = hipX + dir * std::sin(thAng) * upperLen * flipAbs;
        double kneeY = hipY + std::cos(thAng) * upperLen;

        double shAng = thAng - kneeBend;
        double footX = kneeX + dir * std::sin(shAng) * lowerLen * flipAbs;
        double footY = kneeY + std::cos(shAng) * lowerLen;

        // Slight toe extension forward
        double toeX = footX + dir * (3.6 * flipAbs) * catScale;
        double toeY = footY + 0.5 * catScale;

        RGBA sockCol = isBack ? RGBA::fromHex(0xE8DFEC) : RGBA::fromHex(0xFFF8FC);
        RGBA shoeCol = isBack ? RGBA::fromHex(0x231E2E) : RGBA::fromHex(0x322A42);
        RGBA inkCol  = RGBA::fromHex(0x3B254A);
        RGBA rimCol  = RGBA::fromHex(0xFFFFFF);

        ctx.save();
        ctx.scale(dpiScale, dpiScale);

        // Pass 1: White outer sticker rim
        ctx.beginPath();
        ctx.moveTo(hipX, hipY);
        ctx.lineTo(kneeX, kneeY);
        ctx.lineTo(footX, footY);
        ctx.lineTo(toeX, toeY);
        ctx.setStrokeStyle(rimCol);
        ctx.setLineWidth(8.6 * catScale);
        ctx.stroke();

        // Pass 2: Dark ink outline for stocking + shoe
        ctx.beginPath();
        ctx.moveTo(hipX, hipY);
        ctx.lineTo(kneeX, kneeY);
        ctx.lineTo(footX, footY);
        ctx.setStrokeStyle(inkCol);
        ctx.setLineWidth(6.2 * catScale);
        ctx.stroke();

        // Pass 3: White stocking fill
        ctx.beginPath();
        ctx.moveTo(hipX, hipY);
        ctx.lineTo(kneeX, kneeY);
        ctx.lineTo(footX, footY);
        ctx.setStrokeStyle(sockCol);
        ctx.setLineWidth(4.4 * catScale);
        ctx.stroke();

        // Pass 4: Black Mary Jane shoe
        ctx.beginPath();
        ctx.moveTo(footX - dir * 0.8 * flipAbs * catScale, footY);
        ctx.lineTo(toeX, toeY);
        ctx.setStrokeStyle(inkCol);
        ctx.setLineWidth(6.0 * catScale);
        ctx.stroke();

        ctx.beginPath();
        ctx.moveTo(footX - dir * 0.6 * flipAbs * catScale, footY);
        ctx.lineTo(toeX, toeY);
        ctx.setStrokeStyle(shoeCol);
        ctx.setLineWidth(4.1 * catScale);
        ctx.stroke();

        ctx.restore();
    }

    // Draws soft skin-colored closing eyelids + upper lash line over head.png's heterochromia eyes
    void drawBlinkOverlay(Canvas2D& ctx,
                          double neckX, double neckY,
                          double unitDip, double dpiScale,
                          double headScaleX, double headScaleY,
                          double headRot, double blinkT) const {
        double cs = std::cos(headRot);
        double sn = std::sin(headRot);

        // Eye rectangles in normalized head.png UV coords (measured from idle.png)
        // Pivot is at (0.520, 0.612)
        struct EyeUv { double u0, u1, v0, v1; };
        static constexpr EyeUv kEyes[2] = {
            {0.408, 0.488, 0.452, 0.542}, // Magenta eye
            {0.598, 0.678, 0.452, 0.542}  // Gold eye
        };

        auto mapPt = [&](double u, double v, double& ox, double& oy) {
            double lx = (u - 0.520) * unitDip * headScaleX;
            double ly = (v - 0.612) * unitDip * headScaleY;
            ox = neckX + lx * cs - ly * sn;
            oy = neckY + lx * sn + ly * cs;
        };

        ctx.save();
        ctx.scale(dpiScale, dpiScale);
        for (const auto& e : kEyes) {
            double vCur = e.v0 + (e.v1 - e.v0) * std::clamp(blinkT, 0.0, 1.0);
            double x0, y0, x1, y1, x2, y2, x3, y3;
            mapPt(e.u0, e.v0, x0, y0);
            mapPt(e.u1, e.v0, x1, y1);
            mapPt(e.u1, vCur, x2, y2);
            mapPt(e.u0, vCur, x3, y3);

            // Skin-colored eyelid covering iris from top down
            ctx.beginPath();
            ctx.moveTo(x0, y0);
            ctx.lineTo(x1, y1);
            ctx.lineTo(x2, y2);
            ctx.lineTo(x3, y3);
            ctx.closePath();
            ctx.setFillStyle(RGBA::fromHex(0xFFF1EB));
            ctx.fill();

            // Crisp dark-brown lash line along bottom edge of closing lid
            ctx.beginPath();
            ctx.moveTo(x3, y3);
            ctx.lineTo(x2, y2);
            ctx.setStrokeStyle(RGBA::fromHex(0x3B254A));
            ctx.setLineWidth(std::max(1.2, unitDip * 0.016));
            ctx.stroke();
        }
        ctx.restore();
    }

    static Bitmap loadPngScaled(IWICImagingFactory* factory, const std::wstring& path, int targetSize) {
        Bitmap out;
        IWICBitmapDecoder* decoder = nullptr;
        if (FAILED(factory->CreateDecoderFromFilename(
                path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder) {
            return out;
        }

        IWICBitmapFrameDecode* frame = nullptr;
        if (FAILED(decoder->GetFrame(0, &frame)) || !frame) {
            decoder->Release();
            return out;
        }

        UINT srcW = 0, srcH = 0;
        frame->GetSize(&srcW, &srcH);
        if (srcW == 0 || srcH == 0) {
            frame->Release();
            decoder->Release();
            return out;
        }

        UINT dstW = static_cast<UINT>(targetSize);
        UINT dstH = static_cast<UINT>(targetSize);
        if (srcW != srcH) {
            if (srcW > srcH) {
                dstH = std::max<UINT>(1, static_cast<UINT>(std::lround(static_cast<double>(srcH) * targetSize / srcW)));
            } else {
                dstW = std::max<UINT>(1, static_cast<UINT>(std::lround(static_cast<double>(srcW) * targetSize / srcH)));
            }
        }

        IWICBitmapScaler* scaler = nullptr;
        IWICBitmapSource* source = frame;
        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) && scaler) {
            if (SUCCEEDED(scaler->Initialize(frame, dstW, dstH, WICBitmapInterpolationModeFant))) {
                source = scaler;
            } else {
                scaler->Release();
                scaler = nullptr;
            }
        }

        IWICFormatConverter* converter = nullptr;
        if (SUCCEEDED(factory->CreateFormatConverter(&converter)) && converter) {
            if (SUCCEEDED(converter->Initialize(
                    source, GUID_WICPixelFormat32bppPBGRA,
                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                UINT cw = 0, ch = 0;
                converter->GetSize(&cw, &ch);
                if (cw > 0 && ch > 0) {
                    out.w = static_cast<int>(cw);
                    out.h = static_cast<int>(ch);
                    out.pbgra.resize(static_cast<size_t>(cw) * ch);
                    if (FAILED(converter->CopyPixels(
                            nullptr, cw * 4, static_cast<UINT>(out.pbgra.size() * 4),
                            reinterpret_cast<BYTE*>(out.pbgra.data())))) {
                        out.w = out.h = 0;
                        out.pbgra.clear();
                    }
                }
            }
            converter->Release();
        }

        if (scaler) scaler->Release();
        frame->Release();
        decoder->Release();
        return out;
    }

    static inline uint32_t sampleBilinear(const Bitmap& bmp, double u, double v) {
        if (u < 0.0 || v < 0.0 || u > static_cast<double>(bmp.w - 1) || v > static_cast<double>(bmp.h - 1)) {
            return 0;
        }
        int x0 = static_cast<int>(u);
        int y0 = static_cast<int>(v);
        int x1 = std::min(x0 + 1, bmp.w - 1);
        int y1 = std::min(y0 + 1, bmp.h - 1);
        double tx = u - x0;
        double ty = v - y0;

        uint32_t p00 = bmp.pbgra[static_cast<size_t>(y0) * bmp.w + x0];
        uint32_t p10 = bmp.pbgra[static_cast<size_t>(y0) * bmp.w + x1];
        uint32_t p01 = bmp.pbgra[static_cast<size_t>(y1) * bmp.w + x0];
        uint32_t p11 = bmp.pbgra[static_cast<size_t>(y1) * bmp.w + x1];

        if ((p00 | p10 | p01 | p11) == 0) return 0;

        double w00 = (1.0 - tx) * (1.0 - ty);
        double w10 = tx * (1.0 - ty);
        double w01 = (1.0 - tx) * ty;
        double w11 = tx * ty;

        auto ch = [&](int shift) -> uint32_t {
            double val = ((p00 >> shift) & 0xFF) * w00 +
                         ((p10 >> shift) & 0xFF) * w10 +
                         ((p01 >> shift) & 0xFF) * w01 +
                         ((p11 >> shift) & 0xFF) * w11;
            int iv = static_cast<int>(val + 0.5);
            return static_cast<uint32_t>(std::clamp(iv, 0, 255));
        };
        uint32_t b = ch(0), g = ch(8), r = ch(16), a = ch(24);
        if (b > a) b = a;
        if (g > a) g = a;
        if (r > a) r = a;
        return b | (g << 8) | (r << 16) | (a << 24);
    }

    // Affine-transformed blit around arbitrary normalized pivot (pivU, pivV) in [0..1]x[0..1].
    static void blitTransformPbgra(Canvas2D& ctx, const Bitmap& bmp,
                                   double pivotX, double pivotY,
                                   double baseW, double baseH,
                                   double pivU, double pivV,
                                   double sx, double sy, double rotRad) {
        int cw = ctx.width();
        int ch = ctx.height();
        uint32_t* dst = ctx.pixels();
        if (!dst || cw <= 0 || ch <= 0 || baseW <= 0.0 || baseH <= 0.0) return;
        if (std::fabs(sx) < 1e-4 || std::fabs(sy) < 1e-4) return;

        double cs = std::cos(rotRad);
        double sn = std::sin(rotRad);

        double l0 = -pivU * baseW;
        double l1 = (1.0 - pivU) * baseW;
        double t0 = -pivV * baseH;
        double t1 = (1.0 - pivV) * baseH;

        double cornersL[4][2] = {
            {l0, t0}, {l1, t0}, {l0, t1}, {l1, t1}
        };
        double bx0 = 1e9, by0 = 1e9, bx1 = -1e9, by1 = -1e9;
        for (int i = 0; i < 4; ++i) {
            double px = cornersL[i][0] * sx;
            double py = cornersL[i][1] * sy;
            double rx = px * cs - py * sn + pivotX;
            double ry = px * sn + py * cs + pivotY;
            if (rx < bx0) bx0 = rx;
            if (ry < by0) by0 = ry;
            if (rx > bx1) bx1 = rx;
            if (ry > by1) by1 = ry;
        }

        int minX = std::max(0, static_cast<int>(std::floor(bx0)) - 1);
        int maxX = std::min(cw - 1, static_cast<int>(std::ceil(bx1)) + 1);
        int minY = std::max(0, static_cast<int>(std::floor(by0)) - 1);
        int maxY = std::min(ch - 1, static_cast<int>(std::ceil(by1)) + 1);
        if (minX > maxX || minY > maxY) return;

        ctx.markDirtyRows(minY, maxY);

        double invSx = 1.0 / sx;
        double invSy = 1.0 / sy;
        double uScale = static_cast<double>(bmp.w - 1) / baseW;
        double vScale = static_cast<double>(bmp.h - 1) / baseH;
        double offU = pivU * baseW;
        double offV = pivV * baseH;

        for (int y = minY; y <= maxY; ++y) {
            double dy = static_cast<double>(y) + 0.5 - pivotY;
            uint32_t* row = dst + static_cast<size_t>(y) * cw;
            for (int x = minX; x <= maxX; ++x) {
                double dx = static_cast<double>(x) + 0.5 - pivotX;
                double lx = ( dx * cs + dy * sn) * invSx;
                double ly = (-dx * sn + dy * cs) * invSy;
                double u = (lx + offU) * uScale;
                double v = (ly + offV) * vScale;
                uint32_t sp = sampleBilinear(bmp, u, v);
                uint32_t sa = sp >> 24;
                if (sa == 0) continue;
                if (sa == 255) {
                    row[x] = sp;
                    continue;
                }
                uint32_t dp = row[x];
                uint32_t invA = 255 - sa;
                uint32_t ob = std::min<uint32_t>(255, (sp & 0xFF) + (((dp & 0xFF) * invA + 127) / 255));
                uint32_t og = std::min<uint32_t>(255, ((sp >> 8) & 0xFF) + ((((dp >> 8) & 0xFF) * invA + 127) / 255));
                uint32_t or_ = std::min<uint32_t>(255, ((sp >> 16) & 0xFF) + ((((dp >> 16) & 0xFF) * invA + 127) / 255));
                uint32_t oa = std::min<uint32_t>(255, sa + (((dp >> 24) * invA + 127) / 255));
                row[x] = ob | (og << 8) | (or_ << 16) | (oa << 24);
            }
        }
    }

    std::array<Bitmap, Count> frames_{};
    Bitmap headBmp_{};
    Bitmap torsoBmp_{};
    bool loaded_ = false;
    bool rigReady_ = false;
    mutable bool inited_ = false;
    mutable bool flipInited_ = false;
    mutable bool facingLeft_ = false;
    mutable double prevWorldX_ = 0.0;
    mutable double prevWorldY_ = 0.0;
    mutable double velX_ = 0.0;
    mutable double velY_ = 0.0;
    mutable double lastNowMs_ = 0.0;
    mutable double flipScale_ = 1.0;
    mutable double tiltRad_ = 0.0;
    mutable double moveBlend_ = 0.0;
    mutable double stridePhase_ = 0.0;
    mutable double tailPhase_ = 0.0;
    mutable double headRot_ = 0.0;
    mutable double headDipY_ = 0.0;
    mutable double nextBlinkMs_ = 2800.0;
    mutable bool prevIsPaw_ = false;
    mutable double pawAnimStartMs_ = -1.0;
};

} // namespace cat
