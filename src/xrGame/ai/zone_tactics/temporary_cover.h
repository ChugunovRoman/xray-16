#pragma once

class CSE_Abstract;

namespace zone_tactics
{
// ALife owns the objects. Only compare the identity, never dereference
// a remembered pointer after returning to the simulator.
struct TemporaryCover
{
    const CSE_Abstract* identity = nullptr;
    u32 seat = 0, owner = 0, id = 0;
    u32 exitStart = 0;
    bool waiting = false, releasing = false;
};

void forget_temporary_cover(const CSE_Abstract* object);
void reset_temporary_covers();
bool pin_position(u32 seat, u32 owner, u32 token);
bool unpin_position(u32 seat, u32 token);
} // namespace zone_tactics
