#include "StdAfx.h"
#include "xrUICore/Static/UIStatic.h"
#include "xrUICore/UITheme.h"
#include "UITradeBar.h"
#include "UIHelper.h"

void CUITradeBar::init_from_xml(CUIXml& uiXml, pcstr path)
{
    const XML_NODE stored_root = uiXml.GetLocalRoot();

    CUIXmlInit::InitStatic(uiXml, path, 0, this);
    UITheme::Bind(*this, "actor_menu", "trade", "trade_bar");

    uiXml.SetLocalRoot(uiXml.NavigateToNode(path, 0));

    if (!CallOfPripyatMode)
    {
        m_TradeCaption = UITheme::Named(UIHelper::CreateStatic(uiXml, "trade_caption", this, false), "actor_menu", "trade_caption", "trade");
        if (m_TradeCaption)
            m_TradeCaption->AdjustWidthToText();
    }
    m_TradePrice = UITheme::Named(UIHelper::CreateStatic(uiXml, "trade_price", this), "actor_menu", "trade_price", "trade");
    m_TradeWeightMax = UITheme::Named(UIHelper::CreateStatic(uiXml, "trade_weight_max", this), "actor_menu", "trade_weight_max", "trade");

    if (auto balance = UIHelper::CreateStatic(uiXml, "balance", this, false))
        balance->SetWindowName("balance");
    uiXml.SetLocalRoot(stored_root);
}

void CUITradeBar::UpdateData(u32 price, float weight) const
{
    string64 buf;

    if (m_TradePrice)
    {
        xr_sprintf(buf, "%u %s", price, StringTable().GetCurrency().c_str());
        m_TradePrice->SetText(buf);
        m_TradePrice->AdjustWidthToText();
    }

    if (m_TradeWeightMax)
    {
        pcstr kg_str = StringTable().translate("st_kg").c_str();
        xr_sprintf(buf, "(%.1f %s)", weight, kg_str);
        m_TradeWeightMax->SetText(buf);
    }

    if (m_TradePrice && m_TradeWeightMax && fsimilar(m_TradePrice->GetWndPos().y, m_TradeWeightMax->GetWndPos().y))
    {
        Fvector2 pos = m_TradePrice->GetWndPos();
        pos.x = m_TradeWeightMax->GetWndPos().x - m_TradePrice->GetWndSize().x - 5.0f;
        m_TradePrice->SetWndPos(pos);
        if (m_TradeCaption)
        {
            pos.x = pos.x - m_TradeCaption->GetWndSize().x - 5.0f;
            m_TradeCaption->SetWndPos(pos);
        }
    }
}
