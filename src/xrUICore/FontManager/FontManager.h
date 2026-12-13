#pragma once

struct XRUICORE_API CFontManager : public CUIResetNotifier
{
    CFontManager();
    ~CFontManager();

    typedef xr_vector<CGameFont**> FONTS_VEC;
    typedef FONTS_VEC::iterator FONTS_VEC_IT;
    FONTS_VEC m_all_fonts;
    xr_map<shared_str, CGameFont*> m_customFonts;
    CGameFont* GetCustomFont(pcstr section);
    void Render();

    // hud font
    CGameFont* pFontMedium;
    CGameFont* pFontDI;
    CGameFont* pFontMenu; // main menu captions (section hud_font_menu)

    CGameFont* pFontArial14;
    CGameFont* pFontGraffiti19Russian;
    CGameFont* pFontGraffiti22Russian;
    CGameFont* pFontLetterica16Russian;
    CGameFont* pFontLetterica18Russian;
    CGameFont* pFontGraffiti32Russian;
    CGameFont* pFontGraffiti50Russian;
    CGameFont* pFontLetterica25;
    CGameFont* pFontStat;
    CGameFont* pFontArial12; // small captions (section ui_font_arial_12, XML font="arial_12")

    void InitializeFonts();
    void InitializeFont(CGameFont*& F, LPCSTR section, u32 flags = 0);

    void OnUIReset() override;
};
