#pragma once
#include "xrSound/Sound.h"

// fwd. decl.
class IGameObject;
template <class T> struct _vector3;
using Fvector = _vector3<float>;

namespace Feel
{
class ENGINE_API Sound
{
public:
    virtual void feel_sound_new(IGameObject* /*who*/, int /*type*/, const CSound_UserDataPtr& /*user_data*/,
        const Fvector& /*position*/, float /*power*/) {}
};
};

#include <tracy/Tracy.hpp>
#include <utility>

namespace Feel::detail
{
// A game can consume its prepared queue in the filter, with a write barrier
// before certain listeners. Both paths must pop before calling the delegate:
// a callback can destroy listeners and compact the remaining queue.
template <class Queue, class Before>
u32 DispatchSounds(Queue& events, const Fvector& camera, Before before)
{
    u32 delivered = 0;
    while (!events.empty())
    {
        const auto entry = std::move(events.back());
        events.pop_back();
        // An emitter may stop during dispatch. Its storage survives until
        // the next sound update. Read feedback only once.
        auto* const feedback = entry.source->feedback;
        if (!feedback)
            continue;
        ZoneScopedN("feel_sound_new");
        before(entry);
        ++delivered;
        entry.dest->feel_sound_new(entry.source->g_object, entry.source->g_type, entry.source->g_userdata,
            feedback->is_2D() ? camera : feedback->get_params()->position, entry.power);
    }
    return delivered;
}
}
