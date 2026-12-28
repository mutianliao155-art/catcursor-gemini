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

// Live2D-style Hybrid 8-Layer Articulated Rig + WIC Sprite Skin Renderer (v1.1):
// - Unlocks all 5 previously unmapped action groups:
//     1) Roll (360-deg directional forward/back tumble + landing squash)
//     2) Sit / LieDown / Wake (folded IK legs, sweeping tail, smooth sleep transition, shiver-stretch wake)
//     3) Stretch (standalone vertical elongation + head lift + high tail, decoupled from push)
//     4) PawLeft / PawRight / PawBoth (tap hop / playful tilt hop / combo high flip)
//     5) Loading (tiptoe sway + spin chase-tail)
// - Physics micro-motions & 8-layer rig:
//     1) High-speed braking lean-back skid + Squash & Stretch + Canvas2D foot dust pool
//     2) Pre-Dash 0.12s anticipation crouch & micro-jitter -> elastic pounce launch
//     3) Idle cursor-tracking head tilt & gaze pitch
//     4) 8 layers: Spring Tail -> Back Arm -> Back IK Leg -> Front IK Leg ->
//        Maid Torso -> Front Arm -> Head + Blink/Mood -> Independent Left/Right Cat Ears
// - Optional 4 new full-frame sprites (stretch/startle/pounce/happy.png) with graceful
//   procedural 8-layer fallback when assets are absent (zero crash, zero black box).
class SpriteSkin {
public:
    enum Frame : int {
        Idle    = 0,
        Run1    = 1,
        Run2    = 2,
        Paw     = 3,
        Sleep   = 4,
        Dizzy   = 5,
        Purr    = 6,
        Push    = 7,
        Stretch = 8,
        Startle = 9,
        Pounce  = 10,
        Happy   = 11,
        Count   = 12
    };

    struct DrawExtra {
        double cursorDipX = 0.0;
        double cursorDipY = 0.0;
        bool hasCursor = false;
        double rollDir = 1.0;
        double rollProgress = 0.0;
        double stateTime = 0.0;
        double dashWindup = 0.0; // >0..1 during 0.12s pre-dash crouch
        bool dashActive = false;
        bool pawCombo = false;
        double pawTime = 0.0;
        bool startled = false;
    };

    static inline DrawExtra defaultExtra() { return DrawExtra{}; }

    struct Bitmap {
        int w = 0;
        int h = 0;
        std::vector<uint32_t> pbgra;
        bool valid() const { return w > 0 && h > 0 && pbgra.size() == static_cast<size_t>(w) * h; }
    };

    bool loadFromExeDir(const std::wstring& exeDir) {
        loaded_ = false;
        rigReady_ = false;
        hasExternalEars_ = false;
        hasExternalArms_ = false;
        for (auto& f : frames_) f = {};
        headBmp_ = {};
        headNoEarsBmp_ = {};
        torsoBmp_ = {};
        torsoNoArmsBmp_ = {};
        earLBmp_ = {};
        earRBmp_ = {};
        armLBmp_ = {};
        armRBmp_ = {};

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
            L"sleep.png", L"dizzy.png", L"purr.png", L"push.png",
            L"stretch.png", L"startle.png", L"pounce.png", L"happy.png"
        };

        int okCount = 0;
        for (int i = 0; i < Count; ++i) {
            frames_[i] = loadPngScaled(factory, dir + L"\\" + kNames[i], 256);
            if (frames_[i].valid()) ++okCount;
        }

        // Load high-res Live2D cutout parts (6-layer base + optional 8-layer split parts)
        headBmp_  = loadPngScaled(factory, dir + L"\\rig\\head.png", 256);
        torsoBmp_ = loadPngScaled(factory, dir + L"\\rig\\torso.png", 256);

        Bitmap extHeadBase  = loadPngScaled(factory, dir + L"\\rig\\head_base.png", 256);
        Bitmap extEarL      = loadPngScaled(factory, dir + L"\\rig\\ear_l.png", 256);
        Bitmap extEarR      = loadPngScaled(factory, dir + L"\\rig\\ear_r.png", 256);
        Bitmap extTorsoBase = loadPngScaled(factory, dir + L"\\rig\\torso_base.png", 256);
        Bitmap extArmL      = loadPngScaled(factory, dir + L"\\rig\\arm_l.png", 256);
        Bitmap extArmR      = loadPngScaled(factory, dir + L"\\rig\\arm_r.png", 256);

        factory->Release();
        if (needUninit) CoUninitialize();

        if (extHeadBase.valid() && extEarL.valid() && extEarR.valid()) {
            headNoEarsBmp_ = std::move(extHeadBase);
            earLBmp_ = std::move(extEarL);
            earRBmp_ = std::move(extEarR);
            hasExternalEars_ = true;
        } else if (headBmp_.valid()) {
            buildProceduralEarParts(headBmp_, headNoEarsBmp_, earLBmp_, earRBmp_);
        }

        if (extTorsoBase.valid() && extArmL.valid() && extArmR.valid()) {
            torsoNoArmsBmp_ = std::move(extTorsoBase);
            armLBmp_ = std::move(extArmL);
            armRBmp_ = std::move(extArmR);
            hasExternalArms_ = true;
        } else if (torsoBmp_.valid()) {
            buildTorsoWithoutArms(torsoBmp_, torsoNoArmsBmp_);
        }

        rigReady_ = (headBmp_.valid() && torsoBmp_.valid());
        loaded_ = (okCount > 0 && frames_[Idle].valid());
        return loaded_;
    }

    bool ready() const { return loaded_; }
    bool completeV11() const {
        return rigReady_ && hasExternalEars_ && hasExternalArms_
            && frames_[Stretch].valid() && frames_[Startle].valid()
            && frames_[Pounce].valid() && frames_[Happy].valid();
    }

    // Bake the existing native rig in its neutral pose. Legs and tail remain
    // dynamic IK/spring geometry. All six raster layers use the same UV space.
    template<class Save> bool exportRig(Save save) const {
        if (!rigReady_ || hasExternalEars_ || hasExternalArms_) return false;
        auto part = [&](const wchar_t* name, const Bitmap& bmp) {
            return bmp.valid() && save(name,bmp.pbgra.data(),bmp.w,bmp.h);
        };
        if (!part(L"head_base.png",headNoEarsBmp_) || !part(L"torso_base.png",torsoNoArmsBmp_)
            || !part(L"ear_l.png",earLBmp_) || !part(L"ear_r.png",earRBmp_)) return false;
        constexpr int n = 512;
        for (bool back : {false,true}) {
            Canvas2D c;
            c.resize(n,n,nullptr);
            c.clear();
            RigPoseParams pose{};
            pose.isWake = true; // upper arm at .25 rad; undo at the shoulder
            const double x = (back ? .44 : .59)*n, y = .71*n;
            drawArmLayer(c,x,y,n/116.0,1,1,1,0,back,0,pose,.25,x,y);
            if (!save(back ? L"arm_r.png" : L"arm_l.png",c.pixels(),n,n)) return false;
        }
        return true;
    }

    bool rigReady() const { return rigReady_; }
    bool hasOptionalFrame(Frame f) const {
        int idx = static_cast<int>(f);
        return idx >= 0 && idx < Count && frames_[idx].valid();
    }
    int rigLayerCount() const { return rigReady_ ? 8 : 0; }

    int loadedCount() const {
        int n = 0;
        for (const auto& f : frames_) if (f.valid()) ++n;
        return n;
    }

    // Reset transient animation/particle state (useful for deterministic offline sample captures)
    void resetMotionState() const {
        inited_ = false;
        flipInited_ = false;
        facingLeft_ = false;
        velX_ = velY_ = 0.0;
        peakSpeed_ = 0.0;
        flipScale_ = 1.0;
        tiltRad_ = 0.0;
        moveBlend_ = 0.0;
        stridePhase_ = 0.0;
        tailPhase_ = 0.0;
        headRot_ = 0.0;
        headDipY_ = 0.0;
        gazeTilt_ = 0.0;
        gazePitchY_ = 0.0;
        earPitchL_ = earPitchR_ = 0.0;
        earSplay_ = 0.0;
        prevIsPaw_ = false;
        pawAnimStartMs_ = -1.0;
        pawKind_ = 0;
        prevIsRoll_ = false;
        rollAngle_ = 0.0;
        rollDirSmooth_ = 1.0;
        landSquash_ = 0.0;
        brakeTimer_ = 0.0;
        brakeDir_ = 1.0;
        prevDashActive_ = false;
        happyFlashTimer_ = 0.0;
        dustCount_ = 0;
        for (auto& d : dust_) d.life = 0.0;
    }

    // Composites the Gemini character onto ctx's Premultiplied-BGRA buffer and marks dirty rows.
    void draw(Canvas2D& ctx,
              double anchorDipX, double anchorDipY,
              double catScale, double dpiScale,
              const char* state, const CatPose& pose,
              bool gripping, double nowMs,
              double worldX = 0.0, double worldY = 0.0,
              bool hasWorld = false) const {
        draw(ctx, anchorDipX, anchorDipY, catScale, dpiScale,
             state, pose, gripping, nowMs, worldX, worldY, hasWorld, defaultExtra());
    }

    void draw(Canvas2D& ctx,
              double anchorDipX, double anchorDipY,
              double catScale, double dpiScale,
              const char* state, const CatPose& pose,
              bool gripping, double nowMs,
              double worldX, double worldY,
              bool hasWorld,
              const DrawExtra& extra) const {
        if (!loaded_) return;

        constexpr double kPi = 3.14159265358979323846;

        // 1) Update dt, velocity, acceleration, braking skid & dust particle pool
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

        // 3) State classification (all 5 newly mapped action groups + 4 optional new sprites)
        const char* st = state ? state : "idle";
        bool isRunState  = (std::strcmp(st, "run") == 0);
        bool isWalkState = (std::strcmp(st, "walk") == 0);
        bool isDashState = (std::strcmp(st, "dash") == 0 || extra.dashActive);
        bool isMovingState = (isRunState || isWalkState || isDashState);
        bool isDizzy   = (std::strcmp(st, "spinFall") == 0 || pose.fx.stars > 0.05);
        bool isSleep   = (std::strcmp(st, "sleep") == 0 || pose.fx.zzz > 0.05);
        bool isLieDown = (std::strcmp(st, "lieDown") == 0);
        bool isSit     = (std::strcmp(st, "sit") == 0);
        bool isWake    = (std::strcmp(st, "wake") == 0);
        bool isRoll    = (std::strcmp(st, "roll") == 0);
        bool isLoading = (std::strcmp(st, "loading") == 0 || (!isSleep && !isDizzy && pose.spinner.alpha > 0.12));
        bool isPurr    = (std::strcmp(st, "purr360") == 0 || std::strcmp(st, "meow") == 0 ||
                          pose.fx.hearts > 0.05 || pose.fx.purr > 0.05);
        bool isPush    = gripping; // Yarn / file / window drag strictly stays on push rig
        bool isStretch = (std::strcmp(st, "stretch") == 0 && !gripping);
        bool isPawLeft = (std::strcmp(st, "pawLeft") == 0);
        bool isPawRight= (std::strcmp(st, "pawRight") == 0);
        bool isPawBoth = (std::strcmp(st, "pawBoth") == 0);
        bool isPaw     = (isPawLeft || isPawRight || isPawBoth);
        bool isStartle = (std::strcmp(st, "startle") == 0 || extra.startled);
        bool isPounce  = (std::strcmp(st, "pounce") == 0 || (extra.dashActive && (speed > 210.0 || !hasWorld)));
        bool isBrakeSample = (std::strcmp(st, "brake") == 0);
        bool isHappyState  = (std::strcmp(st, "happy") == 0);
        double dashWindup  = std::clamp(extra.dashWindup, 0.0, 1.0);

        // Track high-speed braking skid + foot dust emission
        if (speed > peakSpeed_) {
            peakSpeed_ = speed;
            if (std::fabs(velX_) > 40.0) brakeDir_ = (velX_ >= 0.0) ? 1.0 : -1.0;
        } else {
            peakSpeed_ *= std::exp(-dt * 2.8);
        }
        bool abruptStop = hasWorld && (peakSpeed_ > 210.0) &&
                          (speed < peakSpeed_ * 0.45 || (velX_ * brakeDir_ < -20.0)) &&
                          !isRoll && !isSleep && !isDizzy && dashWindup <= 0.01;
        if (abruptStop && brakeTimer_ <= 0.02) {
            brakeTimer_ = 0.28;
            peakSpeed_ = speed;
            spawnDustBurst(anchorDipX + brakeDir_ * 10.0 * catScale, anchorDipY + 13.0 * catScale, brakeDir_, catScale * 1.22, 5);
        }
        if (isBrakeSample) {
            brakeTimer_ = 0.24;
            brakeDir_ = facingLeft_ ? -1.0 : 1.0;
            if (dustCount_ == 0) {
                spawnDustBurst(anchorDipX + brakeDir_ * 12.0 * catScale, anchorDipY + 13.0 * catScale, brakeDir_, catScale * 1.25, 5);
            }
        }
        if (brakeTimer_ > 0.0) {
            brakeTimer_ = std::max(0.0, brakeTimer_ - dt);
        }

        // Launch dust burst when Dash windup finishes and pounce triggers
        if (extra.dashActive && !prevDashActive_) {
            double dirLaunch = facingLeft_ ? -1.0 : 1.0;
            spawnDustBurst(anchorDipX - dirLaunch * 6.0 * catScale, anchorDipY + 11.0 * catScale, -dirLaunch, catScale, 4);
        }
        prevDashActive_ = extra.dashActive;

        // Advance dust particles
        updateDust(dt);

        // Landing elastic squash decay
        if (landSquash_ > 0.0) {
            landSquash_ = std::max(0.0, landSquash_ - dt * 4.5);
        }
        if (happyFlashTimer_ > 0.0) {
            happyFlashTimer_ = std::max(0.0, happyFlashTimer_ - dt);
        }

        // Track Roll (360-deg directional tumble + landing squash)
        if (isRoll) {
            rollDirSmooth_ = (extra.rollDir < 0.0) ? -1.0 : 1.0;
            if (!hasWorld) {
                // Deterministic mid-tumble angle for offline sample capture
                double p = (extra.rollProgress != 0.0) ? extra.rollProgress : 0.35;
                if (p > 0.0 && rollDirSmooth_ < 0.0) p = -p;
                rollAngle_ = p * 2.0 * kPi;
            } else {
                // Controller drives continuous signed turns settling cleanly at integer +/-k (360 deg * k)
                rollAngle_ = extra.rollProgress * 2.0 * kPi;
            }
        } else if (prevIsRoll_) {
            landSquash_ = 1.0;
            rollAngle_ = 0.0;
            spawnDustBurst(anchorDipX, anchorDipY + 11.0 * catScale, 0.0, catScale, 3);
        }
        prevIsRoll_ = isRoll;

        // Track Paw click differentiation:
        //   kind 1 = Left (light hop + forward tap)
        //   kind 2 = Right (playful tilt + side hop)
        //   kind 3 = Both / Double-click / Combo (high double hop + 360-deg air flip)
        int curPawKind = 0;
        if (isPaw) {
            if (isPawBoth || extra.pawCombo) curPawKind = 3;
            else if (isPawRight) curPawKind = 2;
            else curPawKind = 1;
        }
        if (isPaw && (!prevIsPaw_ || curPawKind != pawKind_)) {
            pawAnimStartMs_ = nowMs;
            pawKind_ = curPawKind;
        }
        prevIsPaw_ = isPaw;

        double pawNorm = 0.0;
        double pawT = 0.0;
        double pawDurationMs = (pawKind_ == 3) ? 420.0 : 280.0;
        if (!hasWorld && isPaw) {
            pawNorm = (extra.pawTime > 0.01) ? std::clamp(extra.pawTime, 0.0, 1.0) : 0.45;
            pawT = std::sin(pawNorm * kPi);
            pawKind_ = curPawKind;
        } else if (pawAnimStartMs_ > 0.0) {
            double elapsed = nowMs - pawAnimStartMs_;
            if (elapsed >= 0.0 && elapsed < pawDurationMs) {
                pawNorm = elapsed / pawDurationMs;
                pawT = std::sin(pawNorm * kPi);
            } else {
                if (pawKind_ == 3) {
                    landSquash_ = std::max(landSquash_, 0.9);
                    happyFlashTimer_ = 0.35;
                }
                if (!isPaw) {
                    pawAnimStartMs_ = -1.0;
                    pawKind_ = 0;
                }
            }
        }
        bool isHappy = isHappyState || (happyFlashTimer_ > 0.01 && !isMovingState && !isRoll && !isSleep && !isDizzy);

        // Smooth LieDown -> Sleep crossfade: early LieDown uses articulated rig crouching down;
        // over lieT in [0.62, 0.96], smoothly crossfade into sleep.png (no abrupt threshold cut)
        double lieT = isLieDown ? std::clamp(extra.stateTime > 0.0 ? extra.stateTime : 0.45, 0.0, 1.0) : 0.0;
        double lieSleepBlend = 0.0;
        if (isLieDown && frames_[Sleep].valid()) {
            double u = std::clamp((lieT - 0.62) / 0.34, 0.0, 1.0);
            lieSleepBlend = u * u * (3.0 - 2.0 * u);
        }
        bool lieToSleepFrame = isLieDown && (lieSleepBlend >= 0.995) && frames_[Sleep].valid();
        bool lieCrossfading  = isLieDown && (lieSleepBlend > 0.005) && !lieToSleepFrame && frames_[Sleep].valid() && rigReady_;

        // Check whether a dedicated optional/core full-frame PNG should be used
        Frame specialIdx = Idle;
        bool useSpecialFrame = false;
        if (isDizzy) {
            useSpecialFrame = true;
            specialIdx = frames_[Dizzy].valid() ? Dizzy : Idle;
        } else if (isSleep || lieToSleepFrame) {
            useSpecialFrame = frames_[Sleep].valid() || !rigReady_;
            specialIdx = frames_[Sleep].valid() ? Sleep : Idle;
        } else if (isPurr) {
            useSpecialFrame = true;
            specialIdx = frames_[Purr].valid() ? Purr : Idle;
        } else if (isStretch && frames_[Stretch].valid()) {
            useSpecialFrame = true;
            specialIdx = Stretch;
        } else if (isStartle && frames_[Startle].valid()) {
            useSpecialFrame = true;
            specialIdx = Startle;
        } else if (isPounce && frames_[Pounce].valid()) {
            useSpecialFrame = true;
            specialIdx = Pounce;
        } else if (isHappy && frames_[Happy].valid()) {
            useSpecialFrame = true;
            specialIdx = Happy;
        }

        // Smooth blend between standing (0) and moving gait (1)
        bool pushingMove = isPush && speed > 8.0;
        bool allowGait = !isSit && !isLieDown && !isWake && !isRoll && !isStretch && !isStartle && dashWindup <= 0.01;
        double targetMove = (allowGait && (isMovingState || pushingMove || speed > 22.0))
                          ? std::clamp(0.45 + speed / 240.0, 0.55, 1.0)
                          : 0.0;
        if (!hasWorld && isMovingState) {
            moveBlend_ = 1.0;
            stridePhase_ = 0.22;
        } else {
            double moveAlpha = 1.0 - std::exp(-dt * 12.0);
            moveBlend_ += (targetMove - moveBlend_) * moveAlpha;
        }

        if (moveBlend_ > 0.02) {
            bool isRun = (isRunState || isDashState || speed > 140.0 || pushingMove);
            double hz = std::clamp(1.6 + speed / 155.0 + (isRun ? 0.65 : 0.0), 1.7, 4.8);
            stridePhase_ += dt * hz;
        }

        // 4) Independent secondary spring for head, gaze-tracking tilt, ears & tail
        double tailHz = 1.2 + moveBlend_ * 2.2 + (isPush ? 0.9 : 0.0) + pawT * 1.8
                      + (isLoading ? 1.8 : 0.0) + (isHappy ? 2.4 : 0.0) + (dashWindup > 0.0 ? 3.5 : 0.0);
        if (isSit || isLieDown) tailHz = 0.72;
        tailPhase_ += dt * tailHz;

        // Idle cursor-tracking head tilt & pitch (盯光标歪头杀)
        double targetGazeTilt = 0.0;
        double targetGazePitchY = 0.0;
        bool gazeActive = extra.hasCursor && !isRoll && !isSleep && !isDizzy && !isStretch && !isLoading && moveBlend_ < 0.35;
        if (gazeActive) {
            double headRefX = anchorDipX;
            double headRefY = anchorDipY - 34.0 * catScale;
            double gdx = extra.cursorDipX - headRefX;
            double gdy = extra.cursorDipY - headRefY;
            double dist = std::hypot(gdx, gdy);
            if (dist > 6.0) {
                double relX = std::clamp(gdx / (85.0 * catScale), -1.0, 1.0);
                double relY = std::clamp(gdy / (85.0 * catScale), -1.0, 1.0);
                // Cute head tilt responding to cursor quadrant + gentle look up/down
                targetGazeTilt = std::clamp(relX * 0.19 - relY * (facingLeft_ ? -0.10 : 0.10), -0.26, 0.26);
                targetGazePitchY = std::clamp(relY * 2.6, -2.6, 2.6);
            }
        }
        double gazeAlpha = hasWorld ? (1.0 - std::exp(-dt * 10.0)) : 1.0;
        gazeTilt_ += (targetGazeTilt - gazeTilt_) * gazeAlpha;
        gazePitchY_ += (targetGazePitchY - gazePitchY_) * gazeAlpha;

        // Ear mood targets (independent 8th layer):
        //   pitch > 0 => alert perked up; pitch < 0 => droopy/sleepy
        //   splay > 0 => airplane ears flattened outward
        double targetEarPitch = 0.0;
        double targetEarSplay = 0.0;
        if (isStartle || dashWindup > 0.01) {
            targetEarPitch = isStartle ? 0.24 : -0.10;
            targetEarSplay = isStartle ? -0.06 : 0.42; // pounce crouch = sleek hunter airplane ears
        } else if (isPounce || isDashState || speed > 220.0) {
            targetEarPitch = -0.06;
            targetEarSplay = 0.36;
        } else if (isPurr || isHappy) {
            targetEarPitch = 0.06;
            targetEarSplay = 0.26;
        } else if (isLieDown || isSleep) {
            targetEarPitch = -0.32;
            targetEarSplay = 0.22;
        } else if (isSit) {
            targetEarPitch = -0.14;
            targetEarSplay = 0.10;
        } else if (isWake) {
            double wt = std::clamp(extra.stateTime > 0.0 ? extra.stateTime : 0.5, 0.0, 1.0);
            targetEarPitch = -0.25 + 0.42 * wt;
            targetEarSplay = 0.18 * (1.0 - wt);
        } else if (isStretch) {
            targetEarPitch = 0.18;
            targetEarSplay = 0.12;
        } else if (isPaw || isLoading || gazeActive) {
            targetEarPitch = 0.14 + 0.05 * std::sin(nowMs * 0.008);
            targetEarSplay = 0.04;
        } else {
            targetEarPitch = std::clamp(pose.earL.pitch * -0.4, -0.2, 0.2);
            targetEarSplay = std::clamp(pose.earL.splay * 0.4, 0.0, 0.3);
        }
        double earAlpha = hasWorld ? (1.0 - std::exp(-dt * 12.0)) : 1.0;
        earPitchL_ += (targetEarPitch - earPitchL_) * earAlpha;
        earPitchR_ += (targetEarPitch - earPitchR_) * earAlpha;
        earSplay_  += (targetEarSplay - earSplay_) * earAlpha;

        // Head spring follows inertia + delayed stride bob + click tilt + gaze tilt
        double dirSign = facingLeft_ ? -1.0 : 1.0;
        double pawHeadTilt = (pawKind_ == 2) ? (-dirSign * pawT * 0.34)
                           : (pawKind_ == 1 ? (dirSign * pawT * 0.16) : 0.0);
        double stretchT = isStretch ? std::sin(std::clamp(extra.stateTime > 0.0 ? extra.stateTime : 0.5, 0.0, 1.0) * kPi) : 0.0;
        double targetHeadRot = std::clamp(velX_ / 900.0 - accX / 16000.0, -0.18, 0.18)
                             + std::sin(nowMs * 0.0022) * 0.032 * (1.0 - moveBlend_)
                             + std::sin((stridePhase_ - 0.12) * kPi * 2.0) * 0.045 * moveBlend_
                             + pawHeadTilt
                             + gazeTilt_
                             - dirSign * stretchT * 0.22; // head lifts up in stretch
        double targetHeadDipY = -std::fabs(std::sin((stridePhase_ - 0.14) * kPi * 2.0)) * 2.6 * moveBlend_
                              + std::sin(nowMs * 0.0028) * 1.1 * (1.0 - moveBlend_)
                              + (isPush ? 1.6 : 0.0)
                              - pawT * (pawKind_ == 3 ? 4.0 : 2.4)
                              + gazePitchY_
                              - stretchT * 3.5;
        double headAlpha = hasWorld ? (1.0 - std::exp(-dt * 14.0)) : 1.0;
        headRot_ += (targetHeadRot - headRot_) * headAlpha;
        headDipY_ += (targetHeadDipY - headDipY_) * headAlpha;

        // Live natural blinking every 2.8 ~ 4.4s + sleepy / happy eyelid overrides
        double blinkT = 0.0;
        if (nowMs >= nextBlinkMs_) {
            double elapsed = nowMs - nextBlinkMs_;
            if (elapsed < 150.0) {
                blinkT = (elapsed < 55.0) ? (elapsed / 55.0) : (1.0 - (elapsed - 55.0) / 95.0);
            } else {
                double jitter = std::fmod(nowMs * 0.37, 1600.0);
                nextBlinkMs_ = nowMs + 2800.0 + jitter;
            }
        }
        if (isLieDown) blinkT = std::max(blinkT, std::clamp(lieT * 0.95, 0.25, 0.95));
        else if (isWake) {
            double wt = std::clamp(extra.stateTime > 0.0 ? extra.stateTime : 0.3, 0.0, 1.0);
            blinkT = std::max(blinkT, (1.0 - wt) * 0.75);
        } else if (isStretch && stretchT > 0.35) {
            blinkT = std::max(blinkT, 0.70 * stretchT);
        } else if (isStartle) {
            blinkT = 0.0; // wide-eyed shock
        }

        double effFlip = flipScale_;
        if (isLoading) {
            // Chase-tail playful 2.5D turnaround with smooth non-paper-thin flip
            double loadPh = (extra.stateTime > 0.0) ? extra.stateTime : (nowMs * 0.0012);
            double spinWave = std::cos(loadPh * 2.0 * kPi * 0.85);
            double sgn = (spinWave >= 0.0) ? 1.0 : -1.0;
            effFlip = sgn * (0.48 + 0.52 * std::fabs(spinWave));
        }
        if (std::fabs(effFlip) < 0.22) effFlip = (effFlip < 0.0) ? -0.22 : 0.22;

        // Render foot dust behind character (and foreground puffs on brake/pounce)
        drawDust(ctx, dpiScale);

        // 5) 8-layer Live2D articulated rig handles Idle/Walk/Run/Dash/Push/Paw/Roll/Sit/LieDown/Wake/Stretch/Loading/Startle/Pounce/Happy!
        if (!useSpecialFrame && rigReady_) {
            RigPoseParams rp{};
            rp.isPushing = isPush;
            rp.isStretch = isStretch;
            rp.stretchAmt = stretchT;
            rp.isSit = isSit;
            rp.isLieDown = isLieDown;
            rp.lieT = lieT;
            rp.isWake = isWake;
            rp.wakeT = isWake ? std::clamp(extra.stateTime > 0.0 ? extra.stateTime : 0.45, 0.0, 1.0) : 0.0;
            rp.isRoll = isRoll;
            rp.rollAngle = rollAngle_;
            rp.isLoading = isLoading;
            rp.loadPhase = (extra.stateTime > 0.0) ? extra.stateTime : (nowMs * 0.0014);
            rp.pawKind = pawKind_;
            rp.pawT = pawT;
            rp.pawNorm = pawNorm;
            rp.brakeAmt = std::clamp(brakeTimer_ / 0.28, 0.0, 1.0);
            rp.brakeDir = brakeDir_;
            rp.dashWindup = dashWindup;
            rp.isPounce = isPounce;
            rp.isStartle = isStartle;
            rp.isHappy = isHappy;
            rp.landSquash = landSquash_;
            rp.hasWorld = hasWorld;

            if (lieCrossfading) {
                // True alpha crossfade from crouched 8-layer rig to sleep.png without fading ground shadow
                // and with zero GDI/USER handle allocations.
                Canvas2D rigTmp;
                rigTmp.resize(ctx.width(), ctx.height(), nullptr);
                rigTmp.clear();
                drawArticulatedRig(rigTmp, anchorDipX, anchorDipY, catScale, dpiScale,
                                   effFlip, speed, pose, nowMs, blinkT, rp);
                compositeCanvasWithOpacity(ctx, rigTmp, 1.0 - lieSleepBlend);

                double drawPx = 114.0 * catScale * dpiScale;
                if (drawPx >= 4.0) {
                    double breath = std::sin(nowMs * 0.0022);
                    double sx = (0.96 + 0.04 * lieSleepBlend) * (1.0 + 0.028 * breath * lieSleepBlend);
                    double sy = (0.94 + 0.06 * lieSleepBlend) * (1.0 - 0.025 * breath * lieSleepBlend);
                    double settleY = (1.0 - lieSleepBlend) * 2.5 * catScale;
                    double pivotX = anchorDipX * dpiScale;
                    double pivotY = (anchorDipY + 13.0 * catScale + settleY - pose.root.y * 0.22 * catScale) * dpiScale;
                    blitTransformPbgra(ctx, frames_[Sleep], pivotX, pivotY, drawPx, drawPx,
                                       0.5, 1.0, effFlip * sx, sy, 0.0, lieSleepBlend);
                }
            } else {
                drawArticulatedRig(ctx, anchorDipX, anchorDipY, catScale, dpiScale,
                                   effFlip, speed, pose, nowMs, blinkT, rp);
                if (rp.brakeAmt > 0.05 || rp.isPounce) {
                    drawDust(ctx, dpiScale);
                }
            }
            return;
        }

        // 6) Dedicated full-frame expressive states (Sleep / Dizzy / Purr / optional Stretch/Startle/Pounce/Happy) or fallback
        double bounceDip = 0.0;
        double scaleX = 1.0, scaleY = 1.0, targetTilt = 0.0;

        if (isDizzy) {
            targetTilt = std::sin(nowMs * 0.014) * 0.16;
            scaleX = 1.0 + 0.04 * std::sin(nowMs * 0.018);
            scaleY = 1.0 - 0.04 * std::sin(nowMs * 0.018);
        } else if (isSleep || lieToSleepFrame) {
            double breath = std::sin(nowMs * 0.0022);
            scaleX = 1.0 + 0.028 * breath;
            scaleY = 1.0 - 0.025 * breath;
        } else if (isPurr) {
            double happy = std::sin(nowMs * 0.009);
            targetTilt = happy * 0.07;
            scaleX = 1.0 + 0.035 * std::fabs(happy);
            scaleY = 1.0 - 0.025 * std::fabs(happy);
        } else if (isStretch) {
            scaleX = 1.0 - 0.07 * stretchT;
            scaleY = 1.0 + 0.13 * stretchT;
            targetTilt = -dirSign * 0.08 * stretchT;
        } else if (isStartle) {
            double vib = std::sin(nowMs * 0.085);
            scaleX = 0.94 + 0.04 * std::fabs(vib);
            scaleY = 1.10 - 0.04 * std::fabs(vib);
            bounceDip = 8.0;
            targetTilt = vib * 0.10;
        } else if (isPounce) {
            scaleX = 1.08;
            scaleY = 0.90;
            targetTilt = dirSign * 0.22;
            bounceDip = 6.0;
        } else if (isHappy) {
            double h = std::fabs(std::sin(nowMs * 0.014));
            bounceDip = h * 7.5;
            scaleX = 1.0 - 0.04 * h;
            scaleY = 1.0 + 0.06 * h;
            targetTilt = std::sin(nowMs * 0.012) * 0.09;
        }

        double tiltAlpha = hasWorld ? (1.0 - std::exp(-dt * 15.0)) : 1.0;
        tiltRad_ += (targetTilt - tiltRad_) * tiltAlpha;

        const Bitmap& bmp = frames_[specialIdx].valid() ? frames_[specialIdx] : frames_[Idle];
        if (!bmp.valid()) return;

        double drawPx = 114.0 * catScale * dpiScale;
        if (drawPx < 4.0) return;

        double pivotX = anchorDipX * dpiScale;
        double pivotY = (anchorDipY + 13.0 * catScale - bounceDip * catScale - pose.root.y * 0.22 * catScale) * dpiScale;
        blitTransformPbgra(ctx, bmp, pivotX, pivotY, drawPx, drawPx,
                           0.5, 1.0, effFlip * scaleX, scaleY, tiltRad_);
    }

private:
    struct RigPoseParams {
        bool isPushing = false;
        bool isStretch = false;
        double stretchAmt = 0.0;
        bool isSit = false;
        bool isLieDown = false;
        double lieT = 0.0;
        bool isWake = false;
        double wakeT = 0.0;
        bool isRoll = false;
        double rollAngle = 0.0;
        bool isLoading = false;
        double loadPhase = 0.0;
        int pawKind = 0; // 0=none, 1=left, 2=right, 3=both/combo
        double pawT = 0.0;
        double pawNorm = 0.0;
        double brakeAmt = 0.0;
        double brakeDir = 1.0;
        double dashWindup = 0.0;
        bool isPounce = false;
        bool isStartle = false;
        bool isHappy = false;
        double landSquash = 0.0;
        bool hasWorld = false;
    };

    struct DustPuff {
        double x = 0.0, y = 0.0;
        double vx = 0.0, vy = 0.0;
        double r = 3.0;
        double life = 0.0, maxLife = 0.35;
    };

    void spawnDustBurst(double x, double y, double dirX, double catScale, int count) const {
        for (int i = 0; i < count; ++i) {
            int slot = -1;
            for (int k = 0; k < kMaxDust; ++k) {
                if (dust_[k].life <= 0.0) { slot = k; break; }
            }
            if (slot < 0) slot = i % kMaxDust;
            double spread = (static_cast<double>(i) - 0.5 * (count - 1));
            DustPuff& p = dust_[slot];
            p.x = x + spread * 4.2 * catScale;
            p.y = y - std::fabs(spread) * 1.1 * catScale;
            p.vx = (dirX * (28.0 + i * 9.0) + spread * 14.0) * catScale;
            p.vy = (-18.0 - (i % 3) * 9.0) * catScale;
            p.r = (3.0 + (i % 3) * 1.1) * catScale;
            p.maxLife = 0.30 + (i % 3) * 0.06;
            p.life = p.maxLife;
        }
        dustCount_ = kMaxDust;
    }

    void updateDust(double dt) const {
        int alive = 0;
        for (auto& p : dust_) {
            if (p.life <= 0.0) continue;
            p.life = std::max(0.0, p.life - dt);
            p.x += p.vx * dt;
            p.y += p.vy * dt;
            p.vx *= std::exp(-dt * 4.5);
            p.vy *= std::exp(-dt * 3.0);
            p.r += dt * 4.5;
            if (p.life > 0.0) ++alive;
        }
        dustCount_ = alive;
    }

    void drawDust(Canvas2D& ctx, double dpiScale) const {
        if (dustCount_ <= 0) return;
        ctx.save();
        ctx.scale(dpiScale, dpiScale);
        for (const auto& p : dust_) {
            if (p.life <= 0.0 || p.maxLife <= 1e-4) continue;
            double a = std::clamp(p.life / p.maxLife, 0.0, 1.0);
            ctx.beginPath();
            ctx.arc(p.x, p.y, p.r, 0.0, TAU);
            ctx.setFillStyle(RGBA::fromFloatAlpha(246, 240, 255, a * 0.72));
            ctx.fill();
            ctx.setStrokeStyle(RGBA::fromFloatAlpha(168, 152, 212, a * 0.45));
            ctx.setLineWidth(1.0);
            ctx.stroke();
        }
        ctx.restore();
    }

    // 8-layer Live2D-style articulated character renderer:
    // 1) Multi-segment spring tail
    // 2) Back articulated arm
    // 3) Back 2-bone IK leg
    // 4) Front 2-bone IK leg
    // 5) Maid torso PNG (arm-cleaned or torso_base.png)
    // 6) Front articulated arm
    // 7) High-res head PNG (ear-separated or head_base.png) + live blinking / mood eyes
    // 8) Independent Left & Right cat ears (extracted from head.png / ear_*.png / procedural fallback)
    void drawArticulatedRig(Canvas2D& ctx,
                            double anchorDipX, double anchorDipY,
                            double catScale, double dpiScale,
                            double effFlip, double speed,
                            const CatPose& pose, double nowMs,
                            double blinkT, const RigPoseParams& rp) const {
        constexpr double kPi = 3.14159265358979323846;

        double unitDip = 116.0 * catScale;
        double unitPx = unitDip * dpiScale;
        if (unitPx < 6.0) return;

        double dir = (effFlip >= 0.0) ? 1.0 : -1.0;
        double flipAbs = std::fabs(effFlip);

        // Stride cycle & vertical bounce
        double phi = stridePhase_ * 2.0 * kPi;
        double hop = std::fabs(std::sin(phi));

        // Paw hop heights by click type
        double pawHopDip = 0.0;
        double airFlipRot = 0.0;
        if (rp.pawKind == 1) {
            pawHopDip = rp.pawT * 10.0 * catScale;
        } else if (rp.pawKind == 2) {
            pawHopDip = rp.pawT * 8.0 * catScale;
        } else if (rp.pawKind == 3) {
            // Double-click / combo / middle-click: high jump + 360-deg air flip
            pawHopDip = std::pow(std::max(0.0, rp.pawT), 0.78) * 21.0 * catScale;
            airFlipRot = dir * rp.pawNorm * 2.0 * kPi;
        }

        // Loading tiptoe bounce
        double loadBounce = rp.isLoading ? (std::fabs(std::sin(rp.loadPhase * 2.0 * kPi * 2.0)) * 4.2 * catScale) : 0.0;
        // Startle hop + jitter
        double startleHop = rp.isStartle ? (9.5 * catScale) : 0.0;
        double startleJitterX = rp.isStartle ? (std::sin(nowMs * 0.095) * 2.2 * catScale) : 0.0;
        // Happy bounce
        double happyBounce = rp.isHappy ? (std::fabs(std::sin(nowMs * 0.015)) * 6.5 * catScale) : 0.0;
        // Dash windup crouch & micro-jitter
        double windupCrouch = rp.dashWindup * 7.2 * catScale;
        double windupJitterX = (rp.dashWindup > 0.01) ? (std::sin(nowMs * 0.115) * 1.9 * rp.dashWindup * catScale) : 0.0;
        // Wake shiver -> stretch -> bounce
        double wakeShiverX = 0.0;
        double wakeStretch = 0.0;
        double wakeBounce = 0.0;
        if (rp.isWake) {
            if (rp.wakeT < 0.32) {
                double u = rp.wakeT / 0.32;
                wakeShiverX = std::sin(nowMs * 0.09) * 2.2 * (1.0 - u * 0.3) * catScale;
            } else if (rp.wakeT < 0.72) {
                double u = (rp.wakeT - 0.32) / 0.40;
                wakeStretch = std::sin(u * kPi);
            } else {
                double u = (rp.wakeT - 0.72) / 0.28;
                wakeBounce = std::sin(u * kPi) * 5.0 * catScale;
            }
        }
        // Sit / LieDown lowering (aligned with sleep.png head height for seamless crossfade)
        double sitDrop = rp.isSit ? (5.5 * catScale) : 0.0;
        double lieDrop = rp.isLieDown ? ((5.5 + rp.lieT * 3.8) * catScale) : 0.0;
        double wakeDrop = rp.isWake ? ((1.0 - std::min(1.0, rp.wakeT / 0.65)) * 9.0 * catScale) : 0.0;
        // Roll lift follows smooth sin-arc envelope: 0 at 0/360 deg landing, peaks mid-tumble to avoid clipping
        double rollArc = rp.isRoll ? std::fabs(std::sin(rp.rollAngle * 0.5)) : 0.0;
        double rollLift = rp.isRoll ? (std::pow(rollArc, 0.65) * 15.0 * catScale) : 0.0;
        // Pounce low aerodynamic leap
        double pounceLift = rp.isPounce ? (5.5 * catScale) : 0.0;

        double bodyBounceDip = hop * 5.2 * moveBlend_ * catScale
                             + pawHopDip + loadBounce + startleHop + happyBounce
                             + wakeBounce + rollLift + pounceLift
                             - sitDrop - lieDrop - wakeDrop - windupCrouch;
        double breath = std::sin(nowMs * 0.0028) * (1.0 - moveBlend_) * (rp.isRoll ? 0.0 : 1.0);

        // Body lean: motion + push + brake lean-back + lieDown forward pitch + dash pounce + paw tilt
        double pushLean   = rp.isPushing ? (dir * 0.15) : 0.0;
        double brakeLean  = -rp.brakeDir * 0.28 * rp.brakeAmt;
        double lieLean    = rp.isLieDown ? (dir * 0.28 * rp.lieT) : 0.0;
        double pounceLean = rp.isPounce ? (dir * 0.24) : (rp.dashWindup > 0.01 ? (dir * 0.16 * rp.dashWindup) : 0.0);
        double stretchLean = rp.isStretch ? (-dir * 0.10 * rp.stretchAmt) : 0.0;
        double loadSway   = rp.isLoading ? (std::sin(rp.loadPhase * 2.0 * kPi * 1.5) * 0.12) : 0.0;
        double pawTilt    = (rp.pawKind == 2) ? (-dir * rp.pawT * 0.16)
                          : ((rp.pawKind == 1) ? (dir * rp.pawT * 0.10) : 0.0);

        double targetBodyTilt = std::clamp(velX_ / 560.0 + pushLean + brakeLean + lieLean + pounceLean + stretchLean, -0.38, 0.38)
                              + std::sin(phi) * 0.035 * moveBlend_
                              + pawTilt + loadSway;
        tiltRad_ += (targetBodyTilt - tiltRad_) * (rp.hasWorld ? 0.24 : 1.0);

        // Full-body rotation for Roll or Double-Click Air Flip
        double wholeBodyRot = rp.isRoll ? rp.rollAngle : airFlipRot;

        // Ground center & hip joint in DIP
        double groundX = anchorDipX + startleJitterX + windupJitterX + wakeShiverX;
        double groundY = anchorDipY + 12.0 * catScale - pose.root.y * 0.20 * catScale;
        double hipX = groundX;
        double hipY = groundY - (13.0 * catScale) - bodyBounceDip + breath * 0.9 * catScale;

        // Squash & Stretch composition (stride + landing bounce + brake skid + dash windup + stretch + wake)
        double landWave = (rp.landSquash > 0.01) ? std::sin(rp.landSquash * kPi) : 0.0;
        double squashY = 1.0
                       + (hop - 0.40) * 0.075 * moveBlend_
                       + breath * 0.022
                       + rp.pawT * (rp.pawKind == 3 ? 0.11 : 0.065)
                       + rp.stretchAmt * 0.15
                       + wakeStretch * 0.12
                       + (rp.isStartle ? 0.12 : 0.0)
                       - rp.dashWindup * 0.17
                       - rp.brakeAmt * 0.10
                       - landWave * 0.17
                       - (rp.isLieDown ? 0.10 * rp.lieT : 0.0);
        double squashX = 1.0
                       - (hop - 0.40) * 0.050 * moveBlend_
                       - breath * 0.014
                       - rp.pawT * (rp.pawKind == 3 ? 0.07 : 0.045)
                       - rp.stretchAmt * 0.08
                       - wakeStretch * 0.07
                       - (rp.isStartle ? 0.06 : 0.0)
                       + rp.dashWindup * 0.16
                       + rp.brakeAmt * 0.11
                       + landWave * 0.18
                       + (rp.isLieDown ? 0.09 * rp.lieT : 0.0);
        squashX = std::clamp(squashX, 0.78, 1.24);
        squashY = std::clamp(squashY, 0.78, 1.24);

        // Compute neck & shoulder joints (rotated around character center during 360-deg Roll / Air Flip)
        double bodyTilt = tiltRad_;
        double bodyRotTotal = bodyTilt + wholeBodyRot;
        double rollPivotX = hipX;
        double rollPivotY = hipY - 16.0 * catScale;

        auto applyWholeRot = [&](double x, double y, double& ox, double& oy) {
            if (std::fabs(wholeBodyRot) < 1e-4) { ox = x; oy = y; return; }
            double dx = x - rollPivotX, dy = y - rollPivotY;
            double cs = std::cos(wholeBodyRot), sn = std::sin(wholeBodyRot);
            ox = rollPivotX + dx * cs - dy * sn;
            oy = rollPivotY + dx * sn + dy * cs;
        };

        double hipDrawX, hipDrawY;
        applyWholeRot(hipX, hipY, hipDrawX, hipDrawY);

        // --- Layer 1: Multi-segment physics spring cat tail ---
        drawSpringTail(ctx, hipX, hipY, catScale, dpiScale, dir, flipAbs, speed, rp, wholeBodyRot, rollPivotX, rollPivotY);

        // Shoulder joints (emerging cleanly below the torso PNG's puff sleeves)
        double shUpDip = 14.5 * catScale * squashY;
        double shBaseX = hipX + std::sin(bodyTilt) * shUpDip;
        double shBaseY = (hipY + 1.5 * catScale) - std::cos(bodyTilt) * shUpDip;
        double shSpread = 9.0 * flipAbs * catScale * squashX;
        double shBackX0 = shBaseX - dir * shSpread * std::cos(bodyTilt);
        double shBackY0 = shBaseY - dir * shSpread * std::sin(bodyTilt);
        double shFrontX0 = shBaseX + dir * shSpread * std::cos(bodyTilt);
        double shFrontY0 = shBaseY + dir * shSpread * std::sin(bodyTilt);

        const bool useOriginalTorso = torsoBmp_.valid();

        // --- Layer 2: Back articulated arm (only when falling back to arm-cleaned torso) ---
        if (!useOriginalTorso) {
            drawArmLayer(ctx, shBackX0, shBackY0, catScale, dpiScale, dir, flipAbs,
                         phi + kPi, true, bodyRotTotal, rp, wholeBodyRot, rollPivotX, rollPivotY);
        }

        // --- Layer 3 & 4: Back & Front 2-bone IK legs ---
        double legOff = 3.6 * flipAbs * catScale;
        drawIkLeg(ctx, hipX - dir * legOff, hipY - 1.5 * catScale,
                  catScale, dpiScale, dir, flipAbs, phi + kPi, true, rp, wholeBodyRot, rollPivotX, rollPivotY);
        drawIkLeg(ctx, hipX + dir * legOff, hipY - 1.0 * catScale,
                  catScale, dpiScale, dir, flipAbs, phi, false, rp, wholeBodyRot, rollPivotX, rollPivotY);

        // --- Layer 5: High-res Maid Torso PNG (prefer clean original artwork with natural maid hands) ---
        const Bitmap& activeTorso = useOriginalTorso ? torsoBmp_ : torsoNoArmsBmp_;
        double torsoPivX, torsoPivY;
        applyWholeRot(hipX, hipY + 1.5 * catScale, torsoPivX, torsoPivY);
        blitTransformPbgra(ctx, activeTorso,
                           torsoPivX * dpiScale, torsoPivY * dpiScale,
                           unitPx, unitPx,
                           0.515, 0.845,
                           effFlip * squashX, squashY,
                           bodyRotTotal);

        // --- Layer 6: Front articulated arm (only when falling back to arm-cleaned torso) ---
        if (!useOriginalTorso) {
            drawArmLayer(ctx, shFrontX0, shFrontY0, catScale, dpiScale, dir, flipAbs,
                         phi, false, bodyRotTotal, rp, wholeBodyRot, rollPivotX, rollPivotY);
        }

        // --- Layer 7: High-res Head PNG (ear-separated) + Live Blinking & Mood Eyes ---
        double neckDistDip = 26.2 * catScale * squashY;
        double neckRawX = hipX + std::sin(bodyTilt) * neckDistDip + dir * 1.2 * moveBlend_ * catScale;
        double neckRawY = (hipY + 1.5 * catScale) - std::cos(bodyTilt) * neckDistDip + headDipY_ * catScale;
        double neckX, neckY;
        applyWholeRot(neckRawX, neckRawY, neckX, neckY);

        double totalHeadRot = bodyRotTotal * 0.55 + wholeBodyRot * 0.45 + headRot_;
        double headScaleX = effFlip * (1.0 - (hop - 0.45) * 0.03 * moveBlend_ + landWave * 0.06 - rp.stretchAmt * 0.03);
        double headScaleY = 1.0 + (hop - 0.45) * 0.04 * moveBlend_ + breath * 0.012 - landWave * 0.06 + rp.stretchAmt * 0.05;

        const Bitmap& activeHead = (headNoEarsBmp_.valid() && earLBmp_.valid() && earRBmp_.valid())
                                 ? headNoEarsBmp_ : headBmp_;
        blitTransformPbgra(ctx, activeHead,
                           neckX * dpiScale, neckY * dpiScale,
                           unitPx, unitPx,
                           0.520, 0.612,
                           headScaleX, headScaleY,
                           totalHeadRot);

        // Eyelids / happy / yawn face accents
        if (rp.isHappy) {
            drawHappyEyesOverlay(ctx, neckX, neckY, unitDip, dpiScale, headScaleX, headScaleY, totalHeadRot);
        } else if (blinkT > 0.02) {
            drawBlinkOverlay(ctx, neckX, neckY, unitDip, dpiScale,
                             headScaleX, headScaleY, totalHeadRot, blinkT);
        }
        if (rp.isStretch && rp.stretchAmt > 0.35) {
            drawYawnMouthOverlay(ctx, neckX, neckY, unitDip, dpiScale, headScaleX, headScaleY, totalHeadRot, rp.stretchAmt);
        }

        // --- Layer 8: Independent Left & Right Cat Ears (perked / airplane / droopy) ---
        drawIndependentEars(ctx, neckX, neckY, unitDip, unitPx, dpiScale,
                            headScaleX, headScaleY, totalHeadRot, nowMs, rp);
    }

    // Layer 1: Multi-segment physics spring cat tail (with Sit ground sweep, Stretch high curl, Loading circle chase)
    void drawSpringTail(Canvas2D& ctx,
                        double hipX, double hipY,
                        double catScale, double dpiScale,
                        double dir, double flipAbs,
                        double speed, const RigPoseParams& rp,
                        double wholeRot, double rpx, double rpy) const {
        constexpr int N = 7;
        double pts[N][2];
        double baseX = hipX - dir * 12.0 * flipAbs * catScale;
        double baseY = hipY + 1.5 * catScale;
        double segLen = (rp.isRoll ? 4.8 : 6.2) * catScale;
        double wagAmp = (0.28 + 0.24 * moveBlend_ + (rp.isHappy ? 0.35 : 0.0)) * (0.7 + 0.3 * flipAbs);
        if (rp.isSit || rp.isLieDown) wagAmp = 0.22;
        if (rp.dashWindup > 0.01) wagAmp = 0.14;
        double windBack = std::clamp(speed / 450.0, 0.0, 0.55);

        double cx = baseX, cy = baseY;
        pts[0][0] = cx; pts[0][1] = cy;
        for (int i = 1; i < N; ++i) {
            double t = static_cast<double>(i) / (N - 1);
            double baseAngle = 0.22 - t * (1.35 - windBack * 0.50);
            if (rp.isSit || rp.isLieDown) {
                // Sweep gracefully along the ground
                baseAngle = 0.55 - t * 0.65;
            } else if (rp.isStretch) {
                // High celebratory stretch curl upward
                baseAngle = -0.35 - t * (1.25 + 0.45 * rp.stretchAmt);
            } else if (rp.isPounce || rp.dashWindup > 0.01) {
                // Taut horizontal hunting tail
                baseAngle = 0.08 - t * 0.30;
            } else if (rp.isStartle) {
                // Puffed straight upright tail
                baseAngle = -0.75 - t * 0.85;
            } else if (rp.isLoading) {
                baseAngle = -0.20 - t * 1.55;
            }
            double wave = std::sin(tailPhase_ * 6.2831853 - t * 2.4) * wagAmp * t;
            double ang = baseAngle + wave;
            cx += (-dir * std::cos(ang) * flipAbs) * segLen;
            cy += (std::sin(ang)) * segLen;
            pts[i][0] = cx;
            pts[i][1] = cy;
        }

        if (std::fabs(wholeRot) > 1e-4) {
            double cs = std::cos(wholeRot), sn = std::sin(wholeRot);
            for (int i = 0; i < N; ++i) {
                double dx = pts[i][0] - rpx, dy = pts[i][1] - rpy;
                pts[i][0] = rpx + dx * cs - dy * sn;
                pts[i][1] = rpy + dx * sn + dy * cs;
            }
        }

        double fluff = rp.isStartle ? 1.32 : 1.0;
        auto strokeTail = [&](RGBA col, double widthDip) {
            ctx.save();
            ctx.scale(dpiScale, dpiScale);
            ctx.beginPath();
            ctx.moveTo(pts[0][0], pts[0][1]);
            for (int i = 1; i < N; ++i) ctx.lineTo(pts[i][0], pts[i][1]);
            ctx.setStrokeStyle(col);
            ctx.setLineWidth(widthDip * fluff);
            ctx.stroke();
            ctx.restore();
        };

        strokeTail(RGBA::fromHex(0xFFFFFF), 7.8 * catScale);
        strokeTail(RGBA::fromHex(0x3B254A), 5.2 * catScale);
        strokeTail(RGBA::fromHex(0x9583F2), 3.4 * catScale);
    }

    // Layer 2 & 6: Articulated Arms (supports rig/arm_*.png or matching chibi maid sleeve + hand)
    void drawArmLayer(Canvas2D& ctx,
                      double shX, double shY,
                      double catScale, double dpiScale,
                      double dir, double flipAbs,
                      double legPhase, bool isBack,
                      double bodyRot, const RigPoseParams& rp,
                      double wholeRot, double rpx, double rpy) const {
        // Determine shoulder swing angle (0 = straight down, + = forward/up toward facing dir)
        // and elbow bend (+ = bends forward/up)
        double shAng = 0.0;
        double elBend = 0.18;
        double armReach = 1.0;

        if (rp.isRoll) {
            // Smoothly tuck arms against chest mid-tumble, uncurling cleanly at 0/360 deg landing
            double rollCurl = std::pow(std::fabs(std::sin(rp.rollAngle * 0.5)), 0.45);
            shAng = 0.55 * rollCurl;
            elBend = 0.18 + 0.97 * rollCurl;
            armReach = 1.0 - 0.22 * rollCurl;
        } else if (rp.isPushing) {
            // Both arms extended firmly forward pushing yarn / file / window
            shAng = isBack ? 1.18 : 1.32;
            elBend = 0.22;
            armReach = 1.12;
        } else if (rp.isStretch) {
            // Arms reach high & forward in a big lazy stretch
            shAng = (isBack ? 2.15 : 2.35) * rp.stretchAmt + 0.15 * (1.0 - rp.stretchAmt);
            elBend = 0.15;
            armReach = 1.0 + 0.18 * rp.stretchAmt;
        } else if (rp.isHappy || (rp.pawKind == 3 && rp.pawT > 0.1)) {
            // Cheerful arms raised high!
            double cheer = rp.isHappy ? 1.0 : rp.pawT;
            shAng = (isBack ? 2.35 : 2.55) * cheer + 0.15 * (1.0 - cheer);
            elBend = -0.15 * cheer;
            armReach = 1.08;
        } else if (rp.isStartle) {
            shAng = isBack ? 1.85 : 2.15;
            elBend = 0.55;
        } else if (rp.dashWindup > 0.01) {
            // Hunter crouch: arms coiled ready to spring
            shAng = 0.55 * rp.dashWindup;
            elBend = 0.85 * rp.dashWindup;
        } else if (rp.isPounce) {
            // Pouncing forward with outstretched paws
            shAng = isBack ? 1.45 : 1.65;
            elBend = 0.12;
            armReach = 1.16;
        } else if (rp.pawKind == 1 && rp.pawT > 0.02) {
            // Left click: front arm reaches forward to swat/tap, back arm balances
            if (!isBack) { shAng = 1.55 * rp.pawT; elBend = 0.25 * rp.pawT; armReach = 1.15; }
            else         { shAng = -0.35 * rp.pawT; elBend = 0.35; }
        } else if (rp.pawKind == 2 && rp.pawT > 0.02) {
            // Right click: playful side pose, cute raised paw
            if (!isBack) { shAng = 1.10 * rp.pawT; elBend = 0.75 * rp.pawT; }
            else         { shAng = 0.65 * rp.pawT; elBend = 0.60 * rp.pawT; }
        } else if (rp.brakeAmt > 0.05) {
            // Braking skid: arms flung slightly forward/out for balance
            shAng = (isBack ? -0.45 : 0.75) * rp.brakeAmt;
            elBend = 0.35;
        } else if (rp.isSit || rp.isLieDown) {
            // Gently folded near lap
            shAng = 0.32 + (rp.isLieDown ? 0.35 * rp.lieT : 0.0);
            elBend = 0.58;
            armReach = 0.88;
        } else if (rp.isWake) {
            double up = (rp.wakeT > 0.30 && rp.wakeT < 0.72) ? std::sin(((rp.wakeT - 0.30) / 0.42) * PI) : 0.0;
            shAng = 0.25 + up * 1.95;
            elBend = 0.35 * (1.0 - up);
        } else if (rp.isLoading) {
            double sw = std::sin(rp.loadPhase * 2.0 * PI * 2.0 + (isBack ? PI : 0.0));
            shAng = 0.45 + sw * 0.55;
            elBend = 0.45;
        } else {
            // Natural counter-swing with opposite leg during walk/run + gentle idle sway
            double swing = -std::sin(legPhase) * 0.82 * moveBlend_;
            double idleWave = std::sin(tailPhase_ * 1.6 + (isBack ? 1.4 : 0.0)) * 0.06 * (1.0 - moveBlend_);
            shAng = swing + idleWave + (isBack ? -0.06 : 0.08);
            elBend = 0.16 + 0.35 * std::max(0.0, swing) * moveBlend_;
        }

        // If external arm PNG parts are supplied, blit them directly around shoulder pivot
        const Bitmap& extArm = isBack ? armRBmp_ : armLBmp_;
        if (hasExternalArms_ && extArm.valid()) {
            double sxP = shX, syP = shY;
            if (std::fabs(wholeRot) > 1e-4) {
                double dx = sxP - rpx, dy = syP - rpy;
                double cs = std::cos(wholeRot), sn = std::sin(wholeRot);
                sxP = rpx + dx * cs - dy * sn;
                syP = rpy + dx * sn + dy * cs;
            }
            double unitPx = 116.0 * catScale * dpiScale;
            blitTransformPbgra(ctx, extArm,
                               sxP * dpiScale, syP * dpiScale,
                               unitPx, unitPx,
                               isBack ? 0.44 : 0.59, 0.71,
                               dir * flipAbs, armReach,
                               bodyRot - dir * shAng);
            return;
        }

        // Procedural chibi maid arm emerging cleanly from torso's existing puff sleeves:
        // slender skin forearm + ruffled white wrist cuff + dainty hand
        double upperLen = 4.6 * catScale * armReach;
        double lowerLen = 5.2 * catScale * armReach;

        double elX = shX + dir * std::sin(shAng) * upperLen * flipAbs;
        double elY = shY + std::cos(shAng) * upperLen;

        double loAng = shAng + elBend;
        double hdX = elX + dir * std::sin(loAng) * lowerLen * flipAbs;
        double hdY = elY + std::cos(loAng) * lowerLen;

        auto rotPt = [&](double& x, double& y) {
            if (std::fabs(wholeRot) < 1e-4) return;
            double dx = x - rpx, dy = y - rpy;
            double cs = std::cos(wholeRot), sn = std::sin(wholeRot);
            x = rpx + dx * cs - dy * sn;
            y = rpy + dx * sn + dy * cs;
        };
        double p0x = shX, p0y = shY;
        double p1x = elX, p1y = elY;
        double p2x = hdX, p2y = hdY;
        rotPt(p0x, p0y);
        rotPt(p1x, p1y);
        rotPt(p2x, p2y);

        RGBA rimCol    = RGBA::fromHex(0xFFFFFF);
        RGBA inkCol    = RGBA::fromHex(0x3B254A);
        RGBA skinCol   = isBack ? RGBA::fromHex(0xF5E0DA) : RGBA::fromHex(0xFFF1EB);
        RGBA cuffCol   = isBack ? RGBA::fromHex(0xE8E2F0) : RGBA::fromHex(0xFFF9FD);

        ctx.save();
        ctx.scale(dpiScale, dpiScale);

        // Soft white outer sticker rim (subtle so it integrates cleanly over apron)
        ctx.beginPath();
        ctx.moveTo(p0x, p0y); ctx.lineTo(p1x, p1y); ctx.lineTo(p2x, p2y);
        ctx.setStrokeStyle(rimCol);
        ctx.setLineWidth(5.4 * catScale);
        ctx.stroke();

        // Crisp dark ink outline
        ctx.beginPath();
        ctx.moveTo(p0x, p0y); ctx.lineTo(p1x, p1y); ctx.lineTo(p2x, p2y);
        ctx.setStrokeStyle(inkCol);
        ctx.setLineWidth(3.9 * catScale);
        ctx.stroke();

        // Warm skin forearm + hand fill
        ctx.beginPath();
        ctx.moveTo(p0x, p0y); ctx.lineTo(p1x, p1y); ctx.lineTo(p2x, p2y);
        ctx.setStrokeStyle(skinCol);
        ctx.setLineWidth(2.4 * catScale);
        ctx.stroke();

        // Crisp ruffled white maid wrist cuff near hand
        double cuffX = p1x + (p2x - p1x) * 0.60;
        double cuffY = p1y + (p2y - p1y) * 0.60;
        ctx.beginPath();
        ctx.arc(cuffX, cuffY, 1.9 * catScale, 0.0, TAU);
        ctx.setFillStyle(cuffCol);
        ctx.fill();
        ctx.setStrokeStyle(inkCol);
        ctx.setLineWidth(0.85 * catScale);
        ctx.stroke();

        ctx.restore();
    }

    // Layer 3 & 4: 2-bone IK leg (supports stride, Sit fold, LieDown tuck, Roll curl, Brake brace, Loading tiptoe)
    void drawIkLeg(Canvas2D& ctx,
                   double hipX, double hipY,
                   double catScale, double dpiScale,
                   double dir, double flipAbs,
                   double phase, bool isBack,
                   const RigPoseParams& rp,
                   double wholeRot, double rpx, double rpy) const {
        double s = std::sin(phase);
        double c = std::cos(phase);

        double hopTuck = rp.pawT * (rp.pawKind == 3 ? (isBack ? -0.55 : 0.55) : (isBack ? -0.35 : 0.28));
        double swing = s * 0.78 * moveBlend_ + hopTuck;
        double lift = std::max(0.0, c) * moveBlend_;
        double kneeBend = (0.12 + 0.72 * lift + 0.20 * std::max(0.0, -s) * moveBlend_ + rp.pawT * 0.55);

        if (rp.isSit || rp.isLieDown) {
            // Folded IK legs tucked gracefully beneath the maid skirt
            double fold = rp.isLieDown ? (0.85 + 0.15 * rp.lieT) : 0.85;
            swing = (isBack ? 0.65 : 0.88) * fold;
            kneeBend = 1.68 * fold;
        } else if (rp.isRoll) {
            // Tight acrobatic curl mid-tumble, unfolding cleanly into standing stance at 0/360 deg landing
            double rollCurl = std::pow(std::fabs(std::sin(rp.rollAngle * 0.5)), 0.45);
            swing = (isBack ? 0.95 : 1.10) * rollCurl;
            kneeBend = 0.12 + 1.63 * rollCurl;
        } else if (rp.dashWindup > 0.01) {
            // Deep crouch before pounce
            swing = (isBack ? -0.25 : 0.42) * rp.dashWindup;
            kneeBend = 0.20 + 1.15 * rp.dashWindup;
        } else if (rp.isPounce) {
            // Hind legs kicking straight back in midair leap
            swing = isBack ? -0.88 : -0.62;
            kneeBend = 0.18;
        } else if (rp.brakeAmt > 0.05) {
            // Bracing forward into the skid!
            swing = (isBack ? 0.35 : 0.78) * rp.brakeAmt;
            kneeBend = 0.15;
        } else if (rp.isLoading) {
            // Alternating tiptoe bounce
            double tip = std::sin(rp.loadPhase * 2.0 * 3.14159265 * 2.0 + (isBack ? 3.14159 : 0.0));
            swing = tip * 0.24;
            kneeBend = 0.16 + std::max(0.0, tip) * 0.45;
        } else if (rp.isStretch) {
            // Straightened elongated stance during stretch
            swing = isBack ? -0.22 * rp.stretchAmt : 0.16 * rp.stretchAmt;
            kneeBend = 0.06;
        }

        double upperLen = 6.8 * catScale;
        double lowerLen = 7.2 * catScale;

        double thAng = swing;
        double kneeX = hipX + dir * std::sin(thAng) * upperLen * flipAbs;
        double kneeY = hipY + std::cos(thAng) * upperLen;

        double shAng = thAng - kneeBend;
        double footX = kneeX + dir * std::sin(shAng) * lowerLen * flipAbs;
        double footY = kneeY + std::cos(shAng) * lowerLen;

        double toeX = footX + dir * (3.6 * flipAbs) * catScale;
        double toeY = footY + 0.5 * catScale;

        auto rotPt = [&](double& x, double& y) {
            if (std::fabs(wholeRot) < 1e-4) return;
            double dx = x - rpx, dy = y - rpy;
            double cs = std::cos(wholeRot), sn = std::sin(wholeRot);
            x = rpx + dx * cs - dy * sn;
            y = rpy + dx * sn + dy * cs;
        };
        rotPt(hipX, hipY);
        rotPt(kneeX, kneeY);
        rotPt(footX, footY);
        rotPt(toeX, toeY);

        RGBA sockCol = isBack ? RGBA::fromHex(0xE8DFEC) : RGBA::fromHex(0xFFF8FC);
        RGBA shoeCol = isBack ? RGBA::fromHex(0x231E2E) : RGBA::fromHex(0x322A42);
        RGBA inkCol  = RGBA::fromHex(0x3B254A);
        RGBA rimCol  = RGBA::fromHex(0xFFFFFF);

        ctx.save();
        ctx.scale(dpiScale, dpiScale);

        ctx.beginPath();
        ctx.moveTo(hipX, hipY); ctx.lineTo(kneeX, kneeY); ctx.lineTo(footX, footY); ctx.lineTo(toeX, toeY);
        ctx.setStrokeStyle(rimCol);
        ctx.setLineWidth(8.6 * catScale);
        ctx.stroke();

        ctx.beginPath();
        ctx.moveTo(hipX, hipY); ctx.lineTo(kneeX, kneeY); ctx.lineTo(footX, footY);
        ctx.setStrokeStyle(inkCol);
        ctx.setLineWidth(6.2 * catScale);
        ctx.stroke();

        ctx.beginPath();
        ctx.moveTo(hipX, hipY); ctx.lineTo(kneeX, kneeY); ctx.lineTo(footX, footY);
        ctx.setStrokeStyle(sockCol);
        ctx.setLineWidth(4.4 * catScale);
        ctx.stroke();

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

    // Layer 8: Independent Left & Right Cat Ears (perked / airplane / droopy / twitch)
    void drawIndependentEars(Canvas2D& ctx,
                             double neckX, double neckY,
                             double unitDip, double unitPx, double dpiScale,
                             double headScaleX, double headScaleY,
                             double headRot, double nowMs,
                             const RigPoseParams& rp) const {
        if (!earLBmp_.valid() || !earRBmp_.valid()) return;

        double cs = std::cos(headRot);
        double sn = std::sin(headRot);
        double dir = (headScaleX >= 0.0) ? 1.0 : -1.0;

        // Subtle involuntary cat-ear twitch every ~4.5s or during startle/windup
        double twitch = 0.0;
        double twCycle = std::fmod(nowMs, 4600.0);
        if (twCycle < 140.0) {
            twitch = std::sin((twCycle / 140.0) * 3.14159265) * 0.14;
        }
        if (rp.isStartle || rp.dashWindup > 0.01) {
            twitch += std::sin(nowMs * 0.07) * 0.07;
        }

        // Convert mood pitch/splay into ear rotation + vertical scale around each ear root pivot
        // Left ear sits on -u side of head; outward airplane rotation is CCW (-), perked is CW (+)
        double rotL = dir * (earPitchL_ * 0.45 - earSplay_ * 0.95 + twitch);
        double rotR = dir * (-earPitchR_ * 0.45 + earSplay_ * 0.95 - twitch * 0.6);
        double earScaleY = std::clamp(1.0 + earPitchL_ * 0.25 - earSplay_ * 0.22, 0.72, 1.18);

        auto mapPivot = [&](double u, double v, double& ox, double& oy) {
            double lx = (u - 0.520) * unitDip * headScaleX;
            double ly = (v - 0.612) * unitDip * headScaleY;
            ox = neckX + lx * cs - ly * sn;
            oy = neckY + lx * sn + ly * cs;
        };

        double lx, ly, rx, ry;
        mapPivot(0.355, 0.235, lx, ly);
        mapPivot(0.680, 0.235, rx, ry);

        blitTransformPbgra(ctx, earLBmp_,
                           lx * dpiScale, ly * dpiScale,
                           unitPx, unitPx,
                           0.355, 0.235,
                           headScaleX, headScaleY * earScaleY,
                           headRot + rotL);
        blitTransformPbgra(ctx, earRBmp_,
                           rx * dpiScale, ry * dpiScale,
                           unitPx, unitPx,
                           0.680, 0.235,
                           headScaleX, headScaleY * earScaleY,
                           headRot + rotR);
    }

    // Closing eyelids over heterochromia eyes
    void drawBlinkOverlay(Canvas2D& ctx,
                          double neckX, double neckY,
                          double unitDip, double dpiScale,
                          double headScaleX, double headScaleY,
                          double headRot, double blinkT) const {
        double cs = std::cos(headRot);
        double sn = std::sin(headRot);

        struct EyeUv { double u0, u1, v0, v1; };
        static constexpr EyeUv kEyes[2] = {
            {0.408, 0.488, 0.452, 0.542},
            {0.598, 0.678, 0.452, 0.542}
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

            ctx.beginPath();
            ctx.moveTo(x0, y0); ctx.lineTo(x1, y1); ctx.lineTo(x2, y2); ctx.lineTo(x3, y3);
            ctx.closePath();
            ctx.setFillStyle(RGBA::fromHex(0xFFF1EB));
            ctx.fill();

            ctx.beginPath();
            ctx.moveTo(x3, y3); ctx.lineTo(x2, y2);
            ctx.setStrokeStyle(RGBA::fromHex(0x3B254A));
            ctx.setLineWidth(std::max(1.2, unitDip * 0.016));
            ctx.stroke();
        }
        ctx.restore();
    }

    // Starry / happy curved eyes overlay for procedural Happy fallback
    void drawHappyEyesOverlay(Canvas2D& ctx,
                              double neckX, double neckY,
                              double unitDip, double dpiScale,
                              double headScaleX, double headScaleY,
                              double headRot) const {
        drawBlinkOverlay(ctx, neckX, neckY, unitDip, dpiScale, headScaleX, headScaleY, headRot, 1.0);
        double cs = std::cos(headRot);
        double sn = std::sin(headRot);
        auto mapPt = [&](double u, double v, double& ox, double& oy) {
            double lx = (u - 0.520) * unitDip * headScaleX;
            double ly = (v - 0.612) * unitDip * headScaleY;
            ox = neckX + lx * cs - ly * sn;
            oy = neckY + lx * sn + ly * cs;
        };
        static constexpr double kEyeU[2] = {0.448, 0.638};
        ctx.save();
        ctx.scale(dpiScale, dpiScale);
        for (double cu : kEyeU) {
            double xL, yL, xM, yM, xR, yR;
            mapPt(cu - 0.036, 0.510, xL, yL);
            mapPt(cu,         0.468, xM, yM);
            mapPt(cu + 0.036, 0.510, xR, yR);
            ctx.beginPath();
            ctx.moveTo(xL, yL);
            ctx.quadraticCurveTo(xM, yM, xR, yR);
            ctx.setStrokeStyle(RGBA::fromHex(0x3B254A));
            ctx.setLineWidth(std::max(1.6, unitDip * 0.020));
            ctx.stroke();
        }
        ctx.restore();
    }

    // Cute tiny yawn mouth during procedural Stretch
    void drawYawnMouthOverlay(Canvas2D& ctx,
                              double neckX, double neckY,
                              double unitDip, double dpiScale,
                              double headScaleX, double headScaleY,
                              double headRot, double stretchAmt) const {
        double cs = std::cos(headRot);
        double sn = std::sin(headRot);
        double lx = (0.545 - 0.520) * unitDip * headScaleX;
        double ly = (0.578 - 0.612) * unitDip * headScaleY;
        double mx = neckX + lx * cs - ly * sn;
        double my = neckY + lx * sn + ly * cs;
        double r = std::max(1.6, unitDip * 0.026 * stretchAmt);
        ctx.save();
        ctx.scale(dpiScale, dpiScale);
        ctx.beginPath();
        ctx.arc(mx, my, r, 0.0, TAU);
        ctx.setFillStyle(RGBA::fromHex(0xF294A8));
        ctx.fill();
        ctx.setStrokeStyle(RGBA::fromHex(0x3B254A));
        ctx.setLineWidth(std::max(1.0, unitDip * 0.011));
        ctx.stroke();
        ctx.restore();
    }

    // One-time load-time separation of head.png into earless head + left/right cat ears.
    // Preserves the central ahoge (u in [0.445, 0.595]) and avoids double-ear ghosting.
    static void buildProceduralEarParts(const Bitmap& src, Bitmap& headNoEars, Bitmap& earL, Bitmap& earR) {
        if (!src.valid()) return;
        headNoEars = src;
        earL.w = src.w; earL.h = src.h; earL.pbgra.assign(src.pbgra.size(), 0);
        earR.w = src.w; earR.h = src.h; earR.pbgra.assign(src.pbgra.size(), 0);

        auto scalePbgra = [](uint32_t px, double f) -> uint32_t {
            if (f <= 0.001) return 0;
            if (f >= 0.999) return px;
            uint32_t b = static_cast<uint32_t>(std::clamp(std::lround((px & 0xFFu) * f), 0L, 255L));
            uint32_t g = static_cast<uint32_t>(std::clamp(std::lround(((px >> 8) & 0xFFu) * f), 0L, 255L));
            uint32_t r = static_cast<uint32_t>(std::clamp(std::lround(((px >> 16) & 0xFFu) * f), 0L, 255L));
            uint32_t a = static_cast<uint32_t>(std::clamp(std::lround(((px >> 24) & 0xFFu) * f), 0L, 255L));
            if (b > a) b = a;
            if (g > a) g = a;
            if (r > a) r = a;
            return b | (g << 8) | (r << 16) | (a << 24);
        };

        const double invW = 1.0 / static_cast<double>(src.w);
        const double invH = 1.0 / static_cast<double>(src.h);

        for (int y = 0; y < src.h; ++y) {
            double v = (y + 0.5) * invH;
            if (v > 0.34) continue;
            for (int x = 0; x < src.w; ++x) {
                uint32_t px = src.pbgra[static_cast<size_t>(y) * src.w + x];
                if ((px >> 24) == 0) continue;
                double u = (x + 0.5) * invW;

                // Left ear wedge (outside diagonal from (0.24, 0.30) to (0.460, 0.155), keeping ahoge intact above v<0.125 when u>0.435)
                if (u < 0.458 && !(u > 0.432 && v < 0.125)) {
                    double cutV = 0.300 - (u - 0.240) * 0.665;
                    double dist = cutV - v; // >0 inside ear
                    if (dist > -0.022) {
                        double earW = std::clamp((dist + 0.022) / 0.024, 0.0, 1.0);
                        earL.pbgra[static_cast<size_t>(y) * src.w + x] = scalePbgra(px, earW);
                    }
                    if (dist > 0.0) {
                        double headKeep = std::clamp(1.0 - dist / 0.016, 0.0, 1.0);
                        headNoEars.pbgra[static_cast<size_t>(y) * src.w + x] = scalePbgra(px, headKeep);
                    }
                }
                // Right ear wedge (outside diagonal from (0.585, 0.155) to (0.80, 0.30))
                else if (u > 0.585) {
                    double cutV = 0.155 + (u - 0.585) * 0.675;
                    double dist = cutV - v;
                    if (dist > -0.022) {
                        double earW = std::clamp((dist + 0.022) / 0.024, 0.0, 1.0);
                        earR.pbgra[static_cast<size_t>(y) * src.w + x] = scalePbgra(px, earW);
                    }
                    if (dist > 0.0) {
                        double headKeep = std::clamp(1.0 - dist / 0.016, 0.0, 1.0);
                        headNoEars.pbgra[static_cast<size_t>(y) * src.w + x] = scalePbgra(px, headKeep);
                    }
                }
            }
        }
    }

    // One-time load-time inpainting of static hanging skin arms in torso.png's apron region
    // so the new independent 8-layer arms never produce duplicate 4-arm ghosting.
    static void buildTorsoWithoutArms(const Bitmap& src, Bitmap& dst) {
        if (!src.valid()) return;
        dst = src;
        const int w = src.w, h = src.h;
        std::vector<uint8_t> mask(static_cast<size_t>(w) * h, 0);

        int x0 = static_cast<int>(w * 0.425);
        int x1 = static_cast<int>(w * 0.640);
        int y0 = static_cast<int>(h * 0.715);
        int y1 = static_cast<int>(h * 0.855);

        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                uint32_t px = src.pbgra[static_cast<size_t>(y) * w + x];
                uint32_t a = px >> 24;
                if (a < 32) continue;
                uint32_t r = std::min<uint32_t>(255, ((px >> 16) & 0xFFu) * 255 / a);
                uint32_t g = std::min<uint32_t>(255, ((px >> 8) & 0xFFu) * 255 / a);
                uint32_t b = std::min<uint32_t>(255, (px & 0xFFu) * 255 / a);
                // Detect warm skin-tone pixels of the static folded arms/hands
                if (r > 205 && g > 158 && b > 135 && r > b + 12) {
                    mask[static_cast<size_t>(y) * w + x] = 1;
                }
            }
        }

        // Dilate mask by 2px to also clean the dark ink outline immediately bordering the skin arms
        std::vector<uint8_t> mask2 = mask;
        for (int y = y0 + 2; y < y1 - 2; ++y) {
            for (int x = x0 + 2; x < x1 - 2; ++x) {
                if (mask[static_cast<size_t>(y) * w + x]) continue;
                bool nearSkin = false;
                for (int dy = -2; dy <= 2 && !nearSkin; ++dy) {
                    for (int dx = -2; dx <= 2; ++dx) {
                        if (mask[static_cast<size_t>(y + dy) * w + (x + dx)]) { nearSkin = true; break; }
                    }
                }
                if (nearSkin) {
                    uint32_t px = src.pbgra[static_cast<size_t>(y) * w + x];
                    uint32_t a = px >> 24;
                    if (a < 32) continue;
                    uint32_t r = std::min<uint32_t>(255, ((px >> 16) & 0xFFu) * 255 / a);
                    uint32_t g = std::min<uint32_t>(255, ((px >> 8) & 0xFFu) * 255 / a);
                    uint32_t b = std::min<uint32_t>(255, (px & 0xFFu) * 255 / a);
                    // Only absorb warm/brownish arm outlines or bright cuff highlights, keep dark maid skirt edges intact
                    if ((r + g + b) > 210 || (r > b + 6)) {
                        mask2[static_cast<size_t>(y) * w + x] = 1;
                    }
                }
            }
        }

        // Fill cleaned arm pixels with soft maid-apron white-lavender tone matching surrounding fabric
        for (int y = y0; y < y1; ++y) {
            double vNorm = static_cast<double>(y - y0) / std::max(1, y1 - y0);
            for (int x = x0; x < x1; ++x) {
                if (!mask2[static_cast<size_t>(y) * w + x]) continue;
                uint32_t orig = src.pbgra[static_cast<size_t>(y) * w + x];
                uint32_t a = orig >> 24;
                if (a == 0) continue;
                double shade = 1.0 - 0.05 * vNorm - 0.03 * std::fabs((static_cast<double>(x) / w) - 0.53) * 8.0;
                uint32_t r = static_cast<uint32_t>(std::clamp(std::lround(246.0 * shade), 0L, 255L));
                uint32_t g = static_cast<uint32_t>(std::clamp(std::lround(240.0 * shade), 0L, 255L));
                uint32_t b = static_cast<uint32_t>(std::clamp(std::lround(252.0 * shade), 0L, 255L));
                uint32_t pr = (r * a + 127) / 255;
                uint32_t pg = (g * a + 127) / 255;
                uint32_t pb = (b * a + 127) / 255;
                dst.pbgra[static_cast<size_t>(y) * w + x] = pb | (pg << 8) | (pr << 16) | (a << 24);
            }
        }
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

    static void compositeCanvasWithOpacity(Canvas2D& dstCtx, const Canvas2D& srcCtx, double opacity) {
        if (opacity <= 0.001) return;
        int w = std::min(dstCtx.width(), srcCtx.width());
        int h = std::min(dstCtx.height(), srcCtx.height());
        uint32_t* dst = dstCtx.pixels();
        const uint32_t* src = srcCtx.pixels();
        if (!dst || !src || w <= 0 || h <= 0) return;
        uint32_t op255 = static_cast<uint32_t>(std::clamp(std::lround(opacity * 255.0), 0L, 255L));
        if (op255 == 0) return;

        int minY = h, maxY = -1;
        for (int y = 0; y < h; ++y) {
            uint32_t* dRow = dst + static_cast<size_t>(y) * dstCtx.width();
            const uint32_t* sRow = src + static_cast<size_t>(y) * srcCtx.width();
            bool rowTouched = false;
            for (int x = 0; x < w; ++x) {
                uint32_t sp = sRow[x];
                uint32_t sa = sp >> 24;
                if (sa == 0) continue;
                rowTouched = true;
                if (op255 < 255) {
                    uint32_t sb = ((sp & 0xFFu) * op255 + 127u) / 255u;
                    uint32_t sg = (((sp >> 8) & 0xFFu) * op255 + 127u) / 255u;
                    uint32_t sr = (((sp >> 16) & 0xFFu) * op255 + 127u) / 255u;
                    sa = (sa * op255 + 127u) / 255u;
                    if (sa == 0) continue;
                    if (sb > sa) sb = sa;
                    if (sg > sa) sg = sa;
                    if (sr > sa) sr = sa;
                    sp = sb | (sg << 8) | (sr << 16) | (sa << 24);
                }
                if (sa == 255) {
                    dRow[x] = sp;
                    continue;
                }
                uint32_t dp = dRow[x];
                uint32_t invA = 255u - sa;
                uint32_t ob = std::min<uint32_t>(255u, (sp & 0xFFu) + (((dp & 0xFFu) * invA + 127u) / 255u));
                uint32_t og = std::min<uint32_t>(255u, ((sp >> 8) & 0xFFu) + ((((dp >> 8) & 0xFFu) * invA + 127u) / 255u));
                uint32_t or_ = std::min<uint32_t>(255u, ((sp >> 16) & 0xFFu) + ((((dp >> 16) & 0xFFu) * invA + 127u) / 255u));
                uint32_t oa = std::min<uint32_t>(255u, sa + (((dp >> 24) * invA + 127u) / 255u));
                dRow[x] = ob | (og << 8) | (or_ << 16) | (oa << 24);
            }
            if (rowTouched) {
                if (y < minY) minY = y;
                maxY = y;
            }
        }
        if (minY <= maxY) dstCtx.markDirtyRows(minY, maxY);
    }

    static void blitTransformPbgra(Canvas2D& ctx, const Bitmap& bmp,
                                   double pivotX, double pivotY,
                                   double baseW, double baseH,
                                   double pivU, double pivV,
                                   double sx, double sy, double rotRad,
                                   double opacity = 1.0) {
        int cw = ctx.width();
        int ch = ctx.height();
        uint32_t* dst = ctx.pixels();
        if (!dst || cw <= 0 || ch <= 0 || baseW <= 0.0 || baseH <= 0.0) return;
        if (std::fabs(sx) < 1e-4 || std::fabs(sy) < 1e-4 || opacity <= 0.001) return;
        uint32_t op255 = static_cast<uint32_t>(std::clamp(std::lround(opacity * 255.0), 0L, 255L));
        if (op255 == 0) return;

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
                if (op255 < 255) {
                    uint32_t sb = ((sp & 0xFFu) * op255 + 127u) / 255u;
                    uint32_t sg = (((sp >> 8) & 0xFFu) * op255 + 127u) / 255u;
                    uint32_t sr = (((sp >> 16) & 0xFFu) * op255 + 127u) / 255u;
                    sa = (sa * op255 + 127u) / 255u;
                    if (sa == 0) continue;
                    if (sb > sa) sb = sa;
                    if (sg > sa) sg = sa;
                    if (sr > sa) sr = sa;
                    sp = sb | (sg << 8) | (sr << 16) | (sa << 24);
                }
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

    static constexpr int kMaxDust = 12;

    std::array<Bitmap, Count> frames_{};
    Bitmap headBmp_{};
    Bitmap headNoEarsBmp_{};
    Bitmap torsoBmp_{};
    Bitmap torsoNoArmsBmp_{};
    Bitmap earLBmp_{};
    Bitmap earRBmp_{};
    Bitmap armLBmp_{};
    Bitmap armRBmp_{};
    bool loaded_ = false;
    bool rigReady_ = false;
    bool hasExternalEars_ = false;
    bool hasExternalArms_ = false;

    mutable bool inited_ = false;
    mutable bool flipInited_ = false;
    mutable bool facingLeft_ = false;
    mutable double prevWorldX_ = 0.0;
    mutable double prevWorldY_ = 0.0;
    mutable double velX_ = 0.0;
    mutable double velY_ = 0.0;
    mutable double peakSpeed_ = 0.0;
    mutable double lastNowMs_ = 0.0;
    mutable double flipScale_ = 1.0;
    mutable double tiltRad_ = 0.0;
    mutable double moveBlend_ = 0.0;
    mutable double stridePhase_ = 0.0;
    mutable double tailPhase_ = 0.0;
    mutable double headRot_ = 0.0;
    mutable double headDipY_ = 0.0;
    mutable double gazeTilt_ = 0.0;
    mutable double gazePitchY_ = 0.0;
    mutable double earPitchL_ = 0.0;
    mutable double earPitchR_ = 0.0;
    mutable double earSplay_ = 0.0;
    mutable double nextBlinkMs_ = 2800.0;

    mutable bool prevIsPaw_ = false;
    mutable double pawAnimStartMs_ = -1.0;
    mutable int pawKind_ = 0;

    mutable bool prevIsRoll_ = false;
    mutable double rollAngle_ = 0.0;
    mutable double rollDirSmooth_ = 1.0;
    mutable double landSquash_ = 0.0;

    mutable double brakeTimer_ = 0.0;
    mutable double brakeDir_ = 1.0;
    mutable bool prevDashActive_ = false;
    mutable double happyFlashTimer_ = 0.0;

    mutable std::array<DustPuff, kMaxDust> dust_{};
    mutable int dustCount_ = 0;
};

} // namespace cat
