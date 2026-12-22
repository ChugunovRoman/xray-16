#pragma once

#include <atomic>
#include <memory>

class CAI_Stalker;
class CWeapon;
class CObjectHandlerPlanner;
enum class PlannerTransition : u8;

namespace world_commands
{
// One ordered command packet per registered object. Several children can refer to
// the same root. Exactly one worker reserves its slot for this epoch. The PreUpdateCL join publishes all packets to the owner.
// A new epoch discards skipped objects without walking the entire ID space.
template <class Packet>
class WorldCommandBuffer
{
    struct Slot
    {
        std::atomic<u64> epoch{0}, published{0};
        const void* owner{};
        Packet packet{};
    };
    std::unique_ptr<Slot[]> slots;
    u64 epoch{};

public:
    void begin()
    {
        if (!slots || !++epoch)
        {
            slots = std::make_unique<Slot[]>(65536);
            epoch = 1;
        }
    }

    // Reservation arbitrates writers. A separate release publishes the packet
    // to the single consumer, which can run before the end-of-frame fence.
    bool reserve(u16 id)
    {
        auto& tag = slots[id].epoch;
        if (tag.load(std::memory_order_relaxed) == epoch ||
            tag.exchange(epoch, std::memory_order_relaxed) == epoch)
            return false;
        // A producer can abandon the reservation before publish(). Never
        // expose an unconsumed packet from an earlier frame in that case.
        slots[id].owner = nullptr;
        return true;
    }

    void publish(u16 id, const void* owner, const Packet& packet)
    {
        slots[id].packet = packet;
        slots[id].owner = owner;
        slots[id].published.store(epoch, std::memory_order_release);
    }

    bool take(u16 id, const void* owner, Packet& packet)
    {
        auto& slot = slots[id];
        if (slot.published.load(std::memory_order_acquire) != epoch || slot.owner != owner)
            return false;
        // Consume before any callback can re-enter the update.
        slot.owner = nullptr;
        packet = slot.packet;
        return true;
    }
};

// A worker processes one immutable world row. Movement is stored in the
// frame arena so conflict resolution can finish before the owner takes it.
enum class WeaponUpdate : u8 { Full, Hidden, Idle };
enum class MagazineOp : u8 { None, Decay, Fire, Misfire, Empty };
struct FireTransition
{
    float before{}, dt{}, after{};
    bool empty{}, expired{}, notifyEmpty{};
};
struct MagazineTransition
{
    u32 current{}, next{};
    float before{}, dt{}, after{};
    MagazineOp op{};
};

struct StalkerUpdateJob
{
    static bool takeFire(CWeapon& weapon, float dt, FireTransition& command);
    static bool takeMagazine(CWeapon& weapon, MagazineTransition& command);
    static void beginSolve();
    static void dispatch();
    static void solveHandler(u16 id, const CObjectHandlerPlanner& planner);
    static PlannerTransition selectHandler(u16 id, CObjectHandlerPlanner& planner);
    static void snapshotWeapon(const CAI_Stalker& npc, CWeapon& weapon);
    static bool takeWeapon(CWeapon& weapon, WeaponUpdate& update);
    static bool enabled();
    static void publish(u16 id, u32 row, bool moving);
    static bool acceptMovement(u16 id, u32 row);
};

class AnimationFrame
{
    bool owns{};

public:
    AnimationFrame();
    ~AnimationFrame();
    AnimationFrame(const AnimationFrame&) = delete;
    AnimationFrame& operator=(const AnimationFrame&) = delete;
    static void prepare(const CAI_Stalker& npc);
    static bool apply(CAI_Stalker& npc, u32 now, bool& select);
};
} // namespace world_commands
