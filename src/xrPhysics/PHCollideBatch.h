#pragma once

#include "PHCollideProfile.h"
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
#define PH_BATCH_CHECK 1
#include "PHObject.h"
#include <ode/contact.h>

// One dedicated world collision pass. No job can change simulation state.
// The owner consumes only published rows and falls back without waiting.
class PHCollideBatch
{
    static inline thread_local bool running = false;
    static inline thread_local bool useBoxes = false;
    static inline thread_local bool useContacts = false;
    bool started = false;

public:
    PHCollideBatch(bool frameStep, PH_OBJECT_STORAGE& objects, u64 serial);
    ~PHCollideBatch();
    PHCollideBatch(const PHCollideBatch&) = delete;
    PHCollideBatch& operator=(const PHCollideBatch&) = delete;

    static bool boxes() { return useBoxes; }
    static bool contacts() { return useContacts; }
    static void refreshBounds(CPHObject* body);
    static u32 captureQuery(CPHObject* body);
    static bool tryBox(CPHObject* object, qResultVec& result);
    static int tryContacts(dGeomID a, dGeomID b, dContact* out, int limit);

    struct PairScope
    {
        PairScope(CPHObject* a, CPHObject* b);
        ~PairScope();
        PairScope(const PairScope&) = delete;
        PairScope& operator=(const PairScope&) = delete;

        PairScope* previous;
        CPHObject* first;
        CPHObject* second;
    };
};
#else
#define PH_BATCH_CHECK 0
#endif
