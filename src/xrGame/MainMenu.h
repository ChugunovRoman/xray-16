#pragma once

class CUIWindow;
class CUIDialogWnd;
class CUICursor;
class CUIMessageBoxEx;
class CGameSpy_HTTP;
class CGameSpy_Full;

class demo_info_loader;

#include "xrEngine/IInputReceiver.h"
#include "xrEngine/IGame_Persistent.h"
#include "UIDialogHolder.h"
#include "xrUICore/Callbacks/UIWndCallback.h"
#include "xrUICore/ui_base.h"
#include "xrUICore/UIMessages.h" // EUIMessages: CUIScriptOverlay::OnMouseAction
#include "DemoInfo.h"
#include "ai_space.h"

#include <functional>

namespace gamespy_gp
{
class account_manager;
class login_manager;

} // namespace gamespy_gp
namespace gamespy_profile
{
class profile_store;
} // namespace gamespy_profile

struct Patch_Dawnload_Progress
{
    bool IsInProgress{};
    float Progress{};
    shared_str Status{ "" };
    shared_str FileName{ "" };

    [[nodiscard]] bool  GetInProgress() const { return IsInProgress; }
    [[nodiscard]] float GetProgress()   const { return Progress; }
    [[nodiscard]] pcstr GetStatus()     const { return Status.c_str(); }
    [[nodiscard]] pcstr GetFlieName()   const { return FileName.c_str(); }
};

// Topmost layer of script windows (notifications, toasts): drawn every frame after the level with its HUD, the main
// menu and every dialog of both, under the tutorial (-2) and the cursor (-3); works the same in the game and in the
// main menu. The windows take no input except the mouse buttons (OnMouseAction). Lua owns the windows: the script
// keeps its reference while the window is in the layer (main_menu.overlay_add / overlay_remove). The layer forgets all
// of them when the Lua state is reset (CMainMenu, EVENT_SCRIPT_ENGINE_RESET comes before the old Lua state closes), so
// it never draws a dead window.
class CUIScriptOverlay final : public pureRender, public pureFrame
{
    xr_vector<CUIWindow*> m_windows;
    bool m_registered = false;
    bool m_mouse_down = false; // a button was pressed over the layer: its release belongs to the layer too

    // In the device sequences only while there is a window: no cost when the layer is empty
    void Register(bool on);

public:
    CUIScriptOverlay() = default;
    CUIScriptOverlay(const CUIScriptOverlay&) = delete;
    CUIScriptOverlay& operator=(const CUIScriptOverlay&) = delete;
    ~CUIScriptOverlay();

    void Add(CUIWindow* window); // on top of the windows already in the layer
    void Remove(CUIWindow* window);
    bool Contains(const CUIWindow* window) const;
    void Clear();

    // A mouse button over the windows of the layer (CDialogHolder gives it the clicks first, while the cursor is
    // shown): the windows get it as in any dialog (OnMouseAction; a button sends BUTTON_CLICKED to its script window).
    // true - the layer took the click: the dialogs under it do not get it. The release of a button pressed over the
    // layer is taken as well
    bool OnMouseAction(float x, float y, EUIMessages action);

    void OnRender() override;
    void OnFrame() override;
};

class CMainMenu : public IMainMenu,
                  public IInputReceiver,
                  public pureRender,
                  public CDialogHolder,
                  public CUIWndCallback,
                  public CDeviceResetNotifier,
                  public CUIResetNotifier
{
    CUIDialogWnd* m_startDialog;

    enum
    {
        flRestoreConsole = (1 << 0),
        flRestorePause = (1 << 1),
        flRestorePauseStr = (1 << 2),
        flActive = (1 << 3),
        flNeedChangeCapture = (1 << 4),
        flRestoreCursor = (1 << 5),
        flGameSaveScreenshot = (1 << 6),
        flNeedVidRestart = (1 << 7),
        flNeedUIRestart = (1 << 8),
    };
    Flags16 m_Flags;
    string_path m_screenshot_name;
    u32 m_screenshotFrame;
    bool m_saveScreenshotCaptured = false;

    xr_vector<CUIWindow*> m_pp_draw_wnds;

    CGameSpy_Full* m_pGameSpyFull{};
    gamespy_gp::account_manager* m_account_mngr{};
    gamespy_gp::login_manager* m_login_mngr{};
    gamespy_profile::profile_store* m_profile_store{};

    demo_info_loader* m_demo_info_loader;

public:
    enum EErrorDlg
    {
        ErrInvalidPassword,
        ErrInvalidHost,
        ErrSessionFull,
        ErrServerReject,
        ErrCDKeyInUse,
        ErrCDKeyDisabled,
        ErrCDKeyInvalid,
        ErrDifferentVersion,
        ErrGSServiceFailed,
        ErrMasterServerConnectFailed,
        NoNewPatch,
        ConnectToMasterServer,
        SessionTerminate,
        LoadingError,
        DownloadMPMap,
        ErrMax,
        ErrNoError = ErrMax,
    };

    Patch_Dawnload_Progress m_sPDProgress;
    Patch_Dawnload_Progress* GetPatchProgress() { return &m_sPDProgress; }
    void CancelDownload();
    gamespy_gp::account_manager* GetAccountMngr() { return m_account_mngr; }
    gamespy_gp::login_manager* GetLoginMngr() { return m_login_mngr; }
    gamespy_profile::profile_store* GetProfileStore() { return m_profile_store; }

    CGameSpy_Full* GetGS() const { return m_pGameSpyFull; }

protected:
    EErrorDlg m_NeedErrDialog;
    u32 m_start_time;

    shared_str m_downloaded_mp_map_url;
    shared_str m_player_name;
    shared_str m_cdkey;

    xr_vector<CUIMessageBoxEx*> m_pMB_ErrDlgs;
    bool ReloadUI();
    bool m_restarting_scripts = false; // RestartScripts
    bool m_pause_capture_pending = false;
    bool m_pause_frame_captured = false;
    void DropStartDialog();

public:
    u32 m_deactivated_frame;
    void DestroyInternal(bool bForce) override;

    CMainMenu();
    virtual ~CMainMenu();

    void Activate(bool bActive) override;
    bool IsActive() const override;
    bool CanSkipSceneRendering() override;

    bool IgnorePause() override { return true; }

    void IR_OnActivate() override;
    void IR_OnDeactivate() override;

    void IR_OnMousePress(int btn) override;
    void IR_OnMouseRelease(int btn) override;
    void IR_OnMouseHold(int btn) override;
    void IR_OnMouseWheel(float x, float y) override;
    void IR_OnMouseMove(int x, int y) override;

    void IR_OnKeyboardPress(int dik) override;
    void IR_OnKeyboardRelease(int dik) override;
    void IR_OnKeyboardHold(int dik) override;

    void IR_OnTextInput(pcstr text) override;

    void IR_OnControllerPress(int dik, const ControllerAxisState& state) override;
    void IR_OnControllerRelease(int dik, const ControllerAxisState& state) override;
    void IR_OnControllerHold(int dik, const ControllerAxisState& state) override;

    bool OnRenderPPUI_query();
    void OnRenderPPUI_main();
    void OnRenderPPUI_PP();

    void OnRender() override;
    void OnFrame(void) override;

    bool UseIndicators() override { return false; }
    void OnDeviceCreate();

    void Screenshot(IRender::ScreenshotMode mode = IRender::SM_NORMAL, LPCSTR name = 0);
    void RegisterPPDraw(CUIWindow* w);
    void UnregisterPPDraw(CUIWindow* w);

    void SetErrorDialog(EErrorDlg ErrDlg);
    EErrorDlg GetErrorDialogType() const { return m_NeedErrDialog; }
    void CheckForErrorDlg();

    pcstr GetDebugType() override { return "CMainMenu"; }
    bool FillDebugTree(const CUIDebugState& debugState) override;

    void SwitchToMultiplayerMenu();

    void OnPatchCheck(bool success);

    void Show_DownloadMPMap(LPCSTR text, LPCSTR url);
    void OnDownloadMPMap_CopyURL(CUIWindow*, void*);
    void OnDownloadMPMap(CUIWindow*, void*);

    void OnSessionTerminate(LPCSTR reason);
    void OnLoadError(LPCSTR module);

    void Show_CTMS_Dialog();
    void Hide_CTMS_Dialog();

    void SetNeedVidRestart();
    void OnDeviceReset() override;
    void OnUIReset() override;
    // plans/addons_api_support/10-location-packs.md: the Lua state restarts while the menu is shown (a location pack
    // switch); the menu is built again by the scripts of the new state. Main thread, no Lua code on the stack.
    // before_rebuild: between the old menu gone and the new one built
    void RestartScripts(const std::function<void()>& before_rebuild = {});
    // Console addon_reload (addon_host.cpp): the shown menu was built with the old registrations of the addon (its
    // buttons) - it is built again by the scripts of the same Lua state. Main thread, no Lua code on the stack
    void RebuildUI()
    {
        if (IsActive())
            ReloadUI();
    }

    LPCSTR GetGSVer();

    bool IsCDKeyIsValid();
    bool ValidateCDKey();

    LPCSTR GetPlayerName();
    LPCSTR GetCDKeyFromRegistry();

    demo_info const* GetDemoInfo(LPCSTR file_name);

    CEventNotifierCallback::CID m_script_reset_event_cid;
    CEventNotifierCallback::CID m_script_started_event_cid;

    // Topmost layer of script windows (main_menu.overlay_add): in the game and in the main menu
    CUIScriptOverlay& Overlay() { return m_overlay; }
    // The frame that takes the screenshot of a save: no UI in it
    bool IsTakingSaveScreenshot() const { return m_Flags.test(flGameSaveScreenshot); }

private:
    CUIScriptOverlay m_overlay;

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION(CDialogHolder, CUIDialogWnd, CUIWindow);
};

extern CMainMenu* MainMenu();
