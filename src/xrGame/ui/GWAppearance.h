#pragma once

#include "../addon_slots.h"

// Read the live provider on each UI rebuild. Other providers own the standard XML paths.
namespace gw::appearance
{
inline bool IsMyers47(pcstr id)
{
    const auto* slot = gw::slots::FindSlot(id);
    return slot && slot->active_provider().id == "myers47";
}
inline bool Inventory() { return IsMyers47("ui.inventory"); }
inline bool Talk() { return IsMyers47("ui.talk"); }
inline bool Upgrade() { return IsMyers47("ui.upgrade"); }
inline bool ClassicPda(pcstr id = "ui.pda")
{
    const auto* slot = gw::slots::FindSlot(id);
    return slot && slot->active_provider().id == "core";
}
}
