////////////////////////////////////////////////////////////////////////////
//  Created     : 19.06.2018
//  Authors     : Xottab_DUTY (OpenXRay project)
//                FozeSt
//                Unfainthful
//
//  Copyright (C) GSC Game World - 2018
////////////////////////////////////////////////////////////////////////////
#pragma once

#include "xrEngine/ILoadingScreen.h"
#include "xrUICore/Static/UIStatic.h"
#include "xrUICore/Windows/UIWindow.h"
#include "xrSound/Sound.h"
#include <array>
#include <chrono>

class CApplication;

class UILoadingScreen final : public ILoadingScreen, public CUIWindow
{
    Lock loadingLock;
    bool alwaysShowStage;

    CUIProgressBar* loadingProgress;
    CUIStatic* loadingProgressPercent;
    CUIStatic* loadingLogo;

    CUIStatic* loadingStage;
    CUIStatic* loadingHeader;
    CUIStatic* loadingTipNumber;
    CUIStatic* loadingTip;

    bool finalStyle{};
    bool sessionActive{};
    bool worldReady{};
    float progressFraction{};
    u32 layoutWidth{}, layoutHeight{};
    struct ControlLayout
    {
        CUIWindow* window;
        Fvector2 position;
        Fvector2 size;
        bool root;
    };
    struct TextSpacing
    {
        CUIStatic* control;
        float spacing;
    };
    xr_vector<ControlLayout> originalLayout;
    xr_vector<TextSpacing> textSpacing;
    std::chrono::steady_clock::time_point animationStart;
    std::chrono::steady_clock::time_point readyStart;
    CUIStatic* backdrop{};
    CUIStatic* letters{};
    CUIStatic* readyVignette{};
    CUIStatic* label{};
    CUIStatic* hint{};
    CUIStatic* barFill{};
    CUIStatic* barGlow{};
    CUIStatic* barMarker{};
    CUIStatic* barMarkerGlow{};
    std::array<CUIStatic*, 4> dots{};
    Frect barBounds{};
    Frect glowBounds{};
    Frect markerBounds{};
    Frect markerGlowBounds{};
    shared_str destination;
    shared_str loadingCaption;
    shared_str readyCaption;
    shared_str continueCaption;
    std::array<shared_str, 6> phaseCaptions{};
    struct StageCaption
    {
        shared_str text;
        unsigned phase;
    };
    xr_vector<StageCaption> stageCaptions;
    unsigned phase{1};
    ref_sound loadingMusic;

    void CaptureLayout(CUIWindow* window, bool root);
    void RefreshLayout();
    void Animate(float elapsed);
    void RefreshLevelName();
    void RefreshCaptions();
    void SetPhase(unsigned value);
    void UpdateProgress(float fraction);

public:
    UILoadingScreen();
    ~UILoadingScreen() override;

    void Initialize() override;

    void Show(bool show) override;

    [[nodiscard]]
    bool IsShown() const override;

    void Update(const int stagesCompleted, const int stagesTotal) override;
    void Draw() override;

    void SetLevelLogo(const char* name) override;
    void SetStageTitle(const char* title) override;
    void SetStageTip(const char* header, const char* tipNumber, const char* tip) override;

    pcstr GetDebugType() override { return "UILoadingScreen"; }
};

class NullLoadingScreen : public ILoadingScreen
{
public:
    void Initialize() override {}

    [[nodiscard]]
    bool IsShown() const override { return false; }
    void Show(bool /*status*/) override {}

    void Update(int /*stagesCompleted*/, int /*stagesTotal*/) override {}
    void Draw() override {}

    void SetLevelLogo(cpcstr /*name*/) override {}
    void SetStageTitle(cpcstr /*title*/) override {}
    void SetStageTip(cpcstr /*header*/, cpcstr /*tipNumber*/, cpcstr /*tip*/) override {}
};
