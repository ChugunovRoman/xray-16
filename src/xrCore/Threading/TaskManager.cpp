/*
    Copyright (c) 2014-2021 OpenXRay

    Licensed under the Apache License, Version 2.0 (the "License");
    you may not use this file except in compliance with the License.
    You may obtain a copy of the License at

        http://www.apache.org/licenses/LICENSE-2.0

    Unless required by applicable law or agreed to in writing, software
    distributed under the License is distributed on an "AS IS" BASIS,
    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
    See the License for the specific language governing permissions and
    limitations under the License.
*/
#include "stdafx.h"

#include "Task.hpp"
#include "TaskManager.hpp"

#include "ScopeLock.hpp"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrCore/Profiling/SysDiag.hpp"
#include "xrCore/Platform/HwProfile.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include <SDL_events.h>

#include "Math/fast_lc16.hpp"

#include <random>

#if defined(XR_ARCHITECTURE_X86) || defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_E2K)
#include <immintrin.h>
#elif defined(XR_ARCHITECTURE_ARM) || defined(XR_ARCHITECTURE_ARM64)
#include "sse2neon/sse2neon.h"
#elif defined(XR_ARCHITECTURE_RISCV)
#include "sse2rvv/sse2rvv.h"
#elif defined(XR_ARCHITECTURE_PPC64)
#include <xmmintrin.h>
#else
#error Add your platform here
#endif

namespace
{
// plans/optimization_mt/50g-stage3-threads-power.md, R11: the bounded spin of the Short spin class (a small pool, SMT
// on <= 4 cores, on battery or in battery saver; HwPolicy.cpp, HwProfile.cpp). A wait loop that found nothing to do:
//   misses [0, kShortSpinPauses) - one CPU pause each: ~5-20 us together with the checks (a Wait() miss also tries
//     a few steals), the usual time to the end of a running piece;
//   then kShortSpinYields yields - the time slice goes to a ready thread of this CPU (maybe the one being awaited);
//   then blocking until any task finishes or is pushed (TaskManagerNotifyShortWaiters), at most kShortSpinBlockMax.
// The Long class (pool >= 7 on AC: the tester's machine) never gets here - its loops are as before.
constexpr u32 kShortSpinPauses = 128;
constexpr u32 kShortSpinYields = 8;
// Only a guard against a wake-up missed by an unusual waiter (a flag set outside a task): a regular finish or push
// wakes the blocked threads at once. ~1-2 ms with timeBeginPeriod(1).
constexpr auto kShortSpinBlockMax = std::chrono::milliseconds(1);

// Defined before TaskScheduler: built before it and destroyed after it (the pool threads finish in ~TaskManager).
std::mutex s_short_wait_mutex;
std::condition_variable s_short_wait_cv;
u64 s_short_wait_generation = 0; // under s_short_wait_mutex: bumped by every notification
std::atomic<u32> s_short_waiters{ 0 }; // threads blocked or about to block

#if XR_PERF_METRICS
// Only the renderer's single local-pose slot can publish a marked task. Its
// next submission happens after the previous invocation (even a cancellation).
// Read the receiver's timestamps then, never wait on the measurement path.
bool profilePoseQueue{};
struct PoolWait
{
    bool pool{};
    u64 begin{}, end{};
};
thread_local PoolWait poolWait;

struct PoseDispatch
{
    std::atomic<Task*> target{};
    u64 before{}, signal{}, signalled{}, after{};
    alignas(64) std::atomic_bool received{};
    u64 start{};
    PoolWait wait{};
    xray::perf::ThreadKind kind{};
};
PoseDispatch dispatch;

struct PoseQueueStats
{
    u32 count{}, cancelled{}, helpers{}, early{}, woke{}, wokeCancelled{}, slowSignal{}, slowStart{};
    u64 queue{}, signal{}, tail{}, maxSignal{}, maxStart{}, start{}, lateStart{}, wake{}, resume{}, clock{};

    u32 ranPool{}, ranMain{}, ranGame{}, ranEarly{}, ranBeforeSet{};
    u64 liveWake{}, liveResume{}, liveSet{}, liveMax{}, livePoolStart{}, liveMainStart{};

    void collect(bool dropped)
    {
        if (!dispatch.received.exchange(false, std::memory_order_acquire))
            return;
        const auto& d = dispatch;
        const u64 set = d.signalled - d.signal;
        const u64 delay = d.start - d.before;
        queue += d.signal - d.before;
        signal += set;
        tail += d.after - d.signalled;
        maxSignal = std::max(maxSignal, set);
        maxStart = std::max(maxStart, delay);
        slowSignal += xray::perf::TicksToMilliseconds(set) >= 0.005;
        slowStart += xray::perf::TicksToMilliseconds(delay) >= 0.010;
        cancelled += dropped;
        (dropped ? lateStart : start) += delay;
        if (!dropped)
        {
            liveSet += set;
            liveMax = std::max(liveMax, delay);
            ranEarly += d.start < d.signalled;
            ranBeforeSet += d.start < d.signal;
            if (d.wait.pool)
            {
                ++ranPool;
                livePoolStart += delay;
            }
            else if (d.kind == xray::perf::ThreadKind::Main)
            {
                ++ranMain;
                liveMainStart += delay;
            }
            else if (d.kind == xray::perf::ThreadKind::Game)
                ++ranGame;
        }
        helpers += !d.wait.pool;
        early += d.start < d.signalled;
        // The pool shares an auto-reset event. A matching wait interval is
        // evidence of overlap, not proof of which thread's Set woke this worker.
        if (d.wait.pool && d.wait.begin <= d.signal && d.signal <= d.wait.end && d.wait.end <= d.start)
        {
            if (!dropped)
            {
                liveWake += d.wait.end - d.signal;
                liveResume += d.start - d.wait.end;
            }
            ++woke;
            wokeCancelled += dropped;
            wake += d.wait.end - d.signal;
            resume += d.start - d.wait.end;
        }
        const u64 t = xray::perf::Ticks();
        clock += xray::perf::Ticks() - t;
        if (++count == 512)
        {
            const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
            Msg("* [oh_queue] tasks=%u push_us=%.3f set_us=%.3f tail_us=%.3f set_max_us=%.3f set_ge5=%u clock_us=%.3f",
                count, us(queue), us(signal), us(tail), us(maxSignal), slowSignal, us(clock));
            Msg("* [oh_wake] cancelled=%u helpers=%u early=%u woke=%u woke_cancelled=%u start_us=%.3f "
                "cancel_us=%.3f max_us=%.3f ge10=%u wake_us=%.3f resume_us=%.3f",
                cancelled, helpers, early, woke, wokeCancelled, us(start), us(lateStart),
                us(maxStart), slowStart, us(wake), us(resume));
            Msg("* [oh_started] pool=%u main=%u game=%u early=%u before_set=%u wake_us=%.3f resume_us=%.3f "
                "set_us=%.3f max_us=%.3f pool_us=%.3f main_us=%.3f",
                ranPool, ranMain, ranGame, ranEarly, ranBeforeSet, us(liveWake), us(liveResume),
                us(liveSet), us(liveMax), us(livePoolStart), us(liveMainStart));
            *this = {};
        }
    }
};
PoseQueueStats poseQueue;
#endif

void TaskManagerCpuPause() noexcept
{
#if defined(XR_ARCHITECTURE_X86) || defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_ARM) || \
    defined(XR_ARCHITECTURE_ARM64)
    _mm_pause(); // x86 PAUSE; sse2neon: the ARM yield/isb hint
#else
    std::this_thread::yield(); // no pause hint wired for this architecture
#endif
}

// After a task finished (ExecuteTask) or was pushed (PushTask): wake the threads blocked in ShortSpinStepImpl. In the
// Long class only a relaxed load and a branch: nobody blocks there (a waiter that started Short right before a switch
// to Long wakes by its kShortSpinBlockMax).
void TaskManagerNotifyShortWaiters() noexcept
{
    if (!TaskManager::ShortSpin())
        return;
    // Pairs with the fence in ShortSpinStepImpl: either this thread sees the waiter's count, or the waiter sees the
    // finish this thread made before (the done() check after its announcement)
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (!s_short_waiters.load(std::memory_order_relaxed))
        return;
    {
        std::lock_guard lock{ s_short_wait_mutex };
        ++s_short_wait_generation;
    }
    s_short_wait_cv.notify_all();
}
} // namespace

static constexpr size_t OTHER_THREADS_COUNT = 1; // Primary and Secondary thread
// GW: worker slots for custom threads registered after SpawnThreads() - the game/render overlap "Game" thread
// (EngineThreading.cpp) and CPHWorld's "Physics" thread (PHWorld.cpp). Reserved up
// front so such a late RegisterThisThreadAsWorker() never reallocates `workers` while the pool threads read it
// without the lock (TryToSteal). The pool size is not affected.
static constexpr size_t CUSTOM_THREADS_RESERVE = 4;

// GW (plans/optimization_mt 50, R8): the pool threads SpawnThreads starts - Policy::pool_workers of the hardware
// profile. Stage A computes it right before the TaskManager is created (xrCore::Initialize), from the CPUs available
// to the process (affinity, CPU sets) with the -hw_* keys applied: >= 12 logical - logical - 1 (at most 23), fewer -
// by the physical cores (HwPolicy.cpp). Fallback when stage A did not run: hardware_concurrency() - 1 as before;
// hardware_concurrency() may be 0 ("not computable"), and 0 - OTHER_THREADS_COUNT wrapped around u32 (4 billion
// threads). At least one pool worker: fire-and-forget tasks nobody waits for still need a thread to run them.
static size_t PoolThreadsCount(bool* from_policy = nullptr)
{
    const xray::hw::Policy& policy = xray::hw::GetPolicy();
    const bool use_policy = (xray::hw::GetProfile().stages & xray::hw::STAGE_A) && policy.pool_workers > 0;
    if (from_policy)
        *from_policy = use_policy;
    if (use_policy)
        return policy.pool_workers;
    const size_t hw = std::thread::hardware_concurrency();
    return std::max<size_t>(hw, OTHER_THREADS_COUNT + 1) - OTHER_THREADS_COUNT;
}

class TaskStorageSize
{
    template <int E, typename Dummy = void> // XXX: remove Dummy workaround when gcc will finally match the standard
    struct PowerOfTwo
    {
        static constexpr size_t value = 2 * PowerOfTwo<E - 1>::value;
    };

    template <typename Dummy>
    struct PowerOfTwo<0, Dummy>
    {
        static constexpr size_t value = 1;
    };

public:
    template <size_t Power>
    static constexpr size_t Get()
    {
        return PowerOfTwo<Power>::value;
    }
};

static constexpr size_t TASK_STORAGE_SIZE = TaskStorageSize::Get<12>(); // 4096 tasks
static constexpr size_t TASK_STORAGE_MASK = TASK_STORAGE_SIZE - 1;
static_assert(TASK_STORAGE_SIZE > 2); // distinct free, published and claimed sequence numbers

// Registered workers own their pages for the scheduler's lifetime. Only the owner
// allocates. A worker slot can change owners, but tasks stolen from it stay alive.
class TaskAllocator
{
    struct Page
    {
        Task slots[TASK_STORAGE_SIZE];
    };

    std::vector<std::unique_ptr<Page>> m_pages;
    size_t m_next{};

public:
    Task* allocate() noexcept
    {
        const size_t capacity = m_pages.size() * TASK_STORAGE_SIZE;
        for (size_t checked = 0; checked < capacity; ++checked)
        {
            if (m_next == capacity)
                m_next = 0;
            const size_t index = m_next++;
            Task& task = m_pages[index / TASK_STORAGE_SIZE]->slots[index & TASK_STORAGE_MASK];
            if (task.IsFinished())
            {
                // Reserve before releasing the detached allocator's lock. The
                // task itself is published only by PushTask, after initialization.
                task.m_data.jobs.store(1, std::memory_order_relaxed);
                return &task;
            }
        }

        // All slots are live. Waiting here can deadlock a producer that is
        // still building a tree of tasks before submitting its root.
        m_pages.emplace_back(std::make_unique<Page>());
        m_next = capacity + 1;
        Task* task = &m_pages.back()->slots[0];
        task->m_data.jobs.store(1, std::memory_order_relaxed);
        return task;
    }
};

// A producer need not register or stay alive until a worker executes its task.
// Keep its pages outside TLS, including tasks submitted before Core.Initialize.
static TaskAllocator s_detached_allocator;
static std::mutex s_detached_allocator_lock;
xr_unique_ptr<TaskManager> TaskScheduler;

// 29-game-thread-next.md, A4: `task` is the awaited task or one of its children (a piece of an xr_parallel_for) - the
// work a Wait() for `awaited` may always run. The caller owns an unexecuted task, keeping its ancestors live.
static bool IsPieceOf(const Task* task, const Task* awaited) noexcept
{
    for (int depth = 0; task && depth < 16; ++depth, task = task->GetParent())
    {
        if (task == awaited)
            return true;
    }
    return false;
}

// Bounded MPMC ring with a conditional head claim and a cold overflow queue.
class TaskQueue
{
    struct alignas(8) Cell
    {
        std::atomic<size_t> seq{};
        Task*               task{};
    };

    alignas(64) std::atomic<size_t> m_head_pos{ 0 };
    alignas(64) std::atomic<size_t> m_tail_pos{ 0 };
    Cell                            m_storage[TASK_STORAGE_SIZE];

public:
    TaskQueue() noexcept
    {
        for (size_t i = 0; i < TASK_STORAGE_SIZE; ++i)
            m_storage[i].seq.store(i, std::memory_order_relaxed);
    }

private:
    bool try_push(Task* task) noexcept
    {
        size_t pos = m_tail_pos.load(std::memory_order_relaxed);
        for (;;)
        {
            Cell& cell = m_storage[pos & TASK_STORAGE_MASK];
            const size_t seq = cell.seq.load(std::memory_order_acquire);
            const intptr_t diff = static_cast<intptr_t>(seq - pos);
            if (diff == 0)
            {
                if (m_tail_pos.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                {
                    cell.task = task;
                    // Release publishes *task construction and cell.task to any popper/stealer on ARM64
                    cell.seq.store(pos + 1, std::memory_order_release);
                    return true;
                }
            }
            else if (diff < 0)
            {
                return false;
            }
            else
            {
                pos = m_tail_pos.load(std::memory_order_relaxed);
            }
        }
    }

    // A producer can submit while every slot is busy, including from inside
    // another task. Neither blocking nor running arbitrary work inline is safe.
    std::mutex m_overflow_lock;
    std::deque<Task*> m_overflow;
    std::atomic<bool> m_has_overflow{false};

    Task* pop_overflow(const Task* awaited) noexcept
    {
        if (!m_has_overflow.load(std::memory_order_acquire))
            return nullptr;
        std::lock_guard lock{m_overflow_lock};
        if (m_overflow.empty() || (awaited && !IsPieceOf(m_overflow.front(), awaited)))
            return nullptr;
        Task* task = m_overflow.front();
        m_overflow.pop_front();
        if (m_overflow.empty())
            m_has_overflow.store(false, std::memory_order_release);
        return task;
    }

    Task* take(const Task* awaited) noexcept
    {
        for (;;)
        {
            const size_t pos = m_head_pos.load(std::memory_order_relaxed);
            Cell& cell = m_storage[pos & TASK_STORAGE_MASK];
            size_t seq = cell.seq.load(std::memory_order_relaxed);
            const intptr_t diff = static_cast<intptr_t>(seq - (pos + 1));
            if (diff < 0)
                return pop_overflow(awaited);
            if (diff > 0)
            {
                if (seq == pos + 2)
                    TaskManagerCpuPause();
                continue;
            }

            // pos + 1 = published, pos + 2 = claimed. Only the owner may
            // inspect the task and its parents or advance this head. Neither
            // sequence is a free generation of this cell (capacity > 2).
            if (!cell.seq.compare_exchange_weak(seq, pos + 2, std::memory_order_acquire))
                continue;
            Task* const task = cell.task;
            if (awaited && !IsPieceOf(task, awaited))
            {
                cell.seq.store(pos + 1, std::memory_order_release);
                return nullptr;
            }
            cell.task = nullptr;
            m_head_pos.store(pos + 1, std::memory_order_relaxed);
            cell.seq.store(pos + TASK_STORAGE_SIZE, std::memory_order_release);
            return task;
        }
    }

public:
    void push(Task* task) noexcept
    {
        // Drain the overflow before admitting more regular submissions.
        if (!m_has_overflow.load(std::memory_order_acquire) && try_push(task))
            return;
        std::lock_guard lock{m_overflow_lock};
        if (m_overflow.empty() && try_push(task))
            return;
        m_overflow.push_back(task);
        m_has_overflow.store(true, std::memory_order_release);
    }

    Task* pop() noexcept { return take(nullptr); }
    Task* steal() noexcept { return take(nullptr); }
    Task* steal_piece_of(const Task* awaited) noexcept { return take(awaited); }

    bool empty() const noexcept
    {
        return m_tail_pos.load(std::memory_order_relaxed) == m_head_pos.load(std::memory_order_relaxed) &&
            !m_has_overflow.load(std::memory_order_acquire);
    }
};

struct TaskWorkerStats
{
    // Only the owning worker increments its counters. GetStats can sample
    // them from another thread without a locked RMW in the task hot path.
    static void Increment(std::atomic_size_t& counter) noexcept
    {
        counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    std::atomic_size_t allocatedTasks{};
    std::atomic_size_t pushedTasks{};
    std::atomic_size_t finishedTasks{};
    size_t execOwn{};
    size_t execWorker0{};
    size_t execSteal{};
    size_t execMiss{};
    size_t stealAttempts{};
    size_t stealSuccess{};
    size_t sleepCount{};
    u64    sleepTime{};
    size_t waitSpin{};
    size_t wakeEvents{};
};

class TaskWorker : public TaskQueue, public TaskWorkerStats
{
public:
    TaskAllocator    allocator;
    fast_lc16        random{ this };
    size_t           id    { size_t(-1) };
};

static TaskQueue& StartupQueue()
{
    static TaskQueue queue;
    return queue;
}

static thread_local TaskWorker  s_tl_detached_worker;
static thread_local TaskWorker* s_tl_worker = &s_tl_detached_worker;

#if defined(XR_ARCHITECTURE_X64)
namespace
{
// Keep an ID, never a TLS address across a custom worker unregister. A stale hint
// is harmless: stealing an ordinary queued task is always legal for pool workers.
thread_local bool isPoolWorker{};
bool preferGameQueue{};
std::atomic_size_t gameQueueHint{size_t(-1)};
}
#endif

TaskManager::TaskManager()
{
    ZoneScoped;
    // main (registered below) + the pool + the custom threads
#if defined(XR_ARCHITECTURE_X64)
    preferGameQueue = Core.Params && (strstr(Core.Params, "-enemy_hint") ||
        (!strstr(Core.Params, "-no_enemy_hint") && (strstr(Core.Params, "-enemy_batch") ||
            strstr(Core.Params, "-enemy_verify") ||
            (!strstr(Core.Params, "-no_pseq_defaults") && !strstr(Core.Params, "-no_enemy_batch")))));
    gameQueueHint.store(size_t(-1), std::memory_order_relaxed);
#endif
#if XR_PERF_METRICS
    profilePoseQueue = Core.Params && strstr(Core.Params, "-oh_queue_profile");
#endif
    m_max_workers = OTHER_THREADS_COUNT + PoolThreadsCount() + CUSTOM_THREADS_RESERVE;
    m_worker_slots = std::make_unique<TaskWorker[]>(m_max_workers);
    m_slot_occupied = std::make_unique<std::atomic<bool>[]>(m_max_workers);
    for (size_t i = 0; i < m_max_workers; ++i)
    {
        m_worker_slots[i].id = i;
        m_slot_occupied[i].store(false, std::memory_order_relaxed);
    }
    RegisterThisThreadAsWorker();
    // A producer that queued work before Core.Initialize may already have exited.
    while (Task* pre = StartupQueue().pop())
        s_tl_worker->push(pre);
}

void TaskManager::SpawnThreads()
{
    ZoneScoped;

    bool from_policy = false;
    const u32 threads = static_cast<u32>(PoolThreadsCount(&from_policy));
    workerThreads.reserve(threads);
    Msg("* [hw] task pool: %u workers (%s, hardware_concurrency %u)", threads,
        from_policy ? "hw policy" : "no hw policy: hardware_concurrency - 1", std::thread::hardware_concurrency());

    for (u32 i = 0; i < threads; ++i)
    {
        workerThreads.emplace_back(Threading::RunThread("Task Worker", &TaskManager::TaskWorkerStart, this));
    }
}

TaskManager::~TaskManager()
{
    ZoneScoped;
    shouldPause.store(false, std::memory_order_release);
    shouldStop.store(true, std::memory_order_release);

    // Event::Set() wakes up only one thread
    // Try to wake all of them (exiting workers also relay via newWorkArrived.Set())
    const auto count = workerThreads.size();
    for (size_t i = 0; i < count; ++i)
        newWorkArrived.Set();

    // Finish all pending tasks
    while (Task* t = s_tl_worker->pop())
    {
        ExecuteTask(*t);
    }

    UnregisterThisThreadAsWorker();
    while (m_registered_count.load(std::memory_order_acquire) > 0)
    {
        newWorkArrived.Set();
        Sleep(1);
    }
    for (auto& thread : workerThreads)
    {
        if (thread.joinable())
            thread.join();
    }
}

void TaskManager::RegisterThisThreadAsWorker()
{
    ZoneScoped;
    std::lock_guard guard{ workersLock };

    if (s_tl_worker != &s_tl_detached_worker)
        return;

    for (size_t i = 0; i < m_max_workers; ++i)
    {
        if (!m_slot_occupied[i].load(std::memory_order_relaxed))
        {
            m_worker_slots[i].id = i;
            s_tl_worker = &m_worker_slots[i];
            m_slot_occupied[i].store(true, std::memory_order_release);
            m_registered_count.fetch_add(1, std::memory_order_acq_rel);
            return;
        }
    }
    R_ASSERT2(false, "You must change CUSTOM_THREADS_RESERVE if you want to register more custom threads.");
}

void TaskManager::UnregisterThisThreadAsWorker()
{
    ZoneScoped;
    while (Task* t = s_tl_worker->pop())
        ExecuteTask(*t);

    std::lock_guard guard{ workersLock };
    if (s_tl_worker != &s_tl_detached_worker)
    {
        const size_t id = s_tl_worker->id;
        if (id < m_max_workers)
            m_slot_occupied[id].store(false, std::memory_order_release);
        m_registered_count.fetch_sub(1, std::memory_order_acq_rel);
        s_tl_worker = &s_tl_detached_worker;
    }
}

void TaskManager::SetThreadStatus(bool active) noexcept
{
    if (active)
        activeWorkersCount.fetch_add(1, std::memory_order_acq_rel);
    else
        activeWorkersCount.fetch_sub(1, std::memory_order_acq_rel);
}

void TaskManager::TaskWorkerStart()
{
#if XR_PERF_METRICS
    poolWait.pool = true;
#endif
#if defined(XR_ARCHITECTURE_X64)
    isPoolWorker = true;
#endif
    RegisterThisThreadAsWorker();
    SetThreadStatus(true);

    while (!shouldStop.load(std::memory_order_acquire))
    {
        if (!shouldPause.load(std::memory_order_acquire))
        {
            // 50z5-extra-diagnostics.md: the busy share of the pool in the [sys] lines (two Ticks() per task); stolen =
            // not from the own queue
            const u64 exec_t0 = ::xray::perf::Ticks();
            const size_t own0 = s_tl_worker->execOwn;
            if (ExecuteOneTask())
            {
                ::xray::perf::TaskPoolExecNote(::xray::perf::Ticks() - exec_t0, s_tl_worker->execOwn == own0);
                continue;
            }
        }

        if (shouldStop.load(std::memory_order_acquire))
            break;

        SetThreadStatus(false);
        {
            do
            {
                ++s_tl_worker->sleepCount;
                PERF_INC(task_sleep_count);
                const u64 sleep_start = ::xray::perf::Ticks();
                newWorkArrived.Wait();
                if (shouldStop.load(std::memory_order_acquire))
                    break;
                const u64 wake = ::xray::perf::Ticks();
                const u64 sleep_dt = wake - sleep_start;
#if XR_PERF_METRICS
                if (profilePoseQueue)
                    poolWait = { true, sleep_start, wake };
#endif
                s_tl_worker->sleepTime += sleep_dt;
                PERF_ADD(task_sleep_time, sleep_dt);
            } while (shouldPause.load(std::memory_order_acquire));
        }
        SetThreadStatus(true);
    }

    SetThreadStatus(false);
    // Wake the next sleeping worker on the auto-reset event during shutdown.
    newWorkArrived.Set();

    // Prepare to exit (UnregisterThisThreadAsWorker drains remaining tasks in s_tl_worker)
    UnregisterThisThreadAsWorker();
}

Task* TaskManager::TryToSteal() const
{
#if defined(XR_ARCHITECTURE_X64)
    if (preferGameQueue && isPoolWorker && gameQueueHint.load(std::memory_order_relaxed) != size_t(-1))
    {
        const auto id = gameQueueHint.exchange(size_t(-1), std::memory_order_acquire);
        if (id < m_max_workers && m_slot_occupied[id].load(std::memory_order_acquire))
        {
            TaskWorker* other = &m_worker_slots[id];
            if (other != s_tl_worker)
            {
                ++s_tl_worker->stealAttempts;
                PERF_INC(task_steal_attempt);
                if (auto* task = other->steal())
                {
                    ++s_tl_worker->stealSuccess;
                    PERF_INC(task_steal_success);
                    if (!other->empty())
                    {
                        gameQueueHint.store(id, std::memory_order_release);
                        newWorkArrived.Set();
                    }
                    return task;
                }
            }
        }
    }
#endif
    if (m_registered_count.load(std::memory_order_acquire) <= 1)
        return nullptr;

    std::uniform_int_distribution<u16> dist{ 0, static_cast<u16>(m_max_workers - 1) };

    int steal_attempts = 5;
    while (steal_attempts > 0)
    {
        const auto idx = dist(s_tl_worker->random);
        if (!m_slot_occupied[idx].load(std::memory_order_acquire))
        {
            --steal_attempts;
            continue;
        }
        TaskWorker* other = &m_worker_slots[idx];
        if (other == s_tl_worker)
            continue;

        ++s_tl_worker->stealAttempts;
        PERF_INC(task_steal_attempt);

        if (auto* task = other->steal())
        {
            ++s_tl_worker->stealSuccess;
            PERF_INC(task_steal_success);

            if (!other->empty())
                newWorkArrived.Set();
            return task;
        }
        --steal_attempts;
    }
    return nullptr;
}

Task* TaskManager::AllocateTask() noexcept
{
    TaskWorkerStats::Increment(s_tl_worker->allocatedTasks);
    if (s_tl_worker != &s_tl_detached_worker)
        return s_tl_worker->allocator.allocate();

    std::lock_guard lock{s_detached_allocator_lock};
    return s_detached_allocator.allocate();
}

void TaskManager::PushTask(Task& task) noexcept
{
#if XR_PERF_METRICS
    const auto caller = profilePoseQueue ? xray::perf::TlBoneCaller() : xray::perf::bone::None;
    const bool timed = caller == xray::perf::bone::LocalSubmit || caller == xray::perf::bone::LocalSubmitAfterCancel;
    if (timed)
    {
        poseQueue.collect(caller == xray::perf::bone::LocalSubmitAfterCancel);
        dispatch.target.store(&task, std::memory_order_release);
        dispatch.before = xray::perf::Ticks();
    }
#endif
    if (s_tl_worker != &s_tl_detached_worker)
        s_tl_worker->push(&task);
    else if (TaskScheduler && TaskScheduler->m_worker_slots)
        TaskScheduler->m_worker_slots[0].push(&task);
    else
        StartupQueue().push(&task);
#if defined(XR_ARCHITECTURE_X64)
    if (preferGameQueue && xray::perf::CurrentThreadKind() == xray::perf::ThreadKind::Game)
        gameQueueHint.store(s_tl_worker->id, std::memory_order_release);
#endif
#if XR_PERF_METRICS
    if (timed)
        dispatch.signal = xray::perf::Ticks();
#endif
    newWorkArrived.Set();
#if XR_PERF_METRICS
    if (timed)
        dispatch.signalled = xray::perf::Ticks();
#endif
    ++s_tl_worker->wakeEvents;
    PERF_INC(task_wake_event);
    TaskWorkerStats::Increment(s_tl_worker->pushedTasks);
    TaskManagerNotifyShortWaiters(); // R11: a blocked waiter may run it
#if XR_PERF_METRICS
    if (timed)
        dispatch.after = xray::perf::Ticks();
#endif
}

void TaskManager::ExecuteTask(Task& task)
{
#if XR_PERF_METRICS
    if (profilePoseQueue)
    {
        if (dispatch.target.load(std::memory_order_acquire) == &task)
        {
            dispatch.start = xray::perf::Ticks();
            dispatch.wait = poolWait;
            dispatch.kind = xray::perf::CurrentThreadKind();
            dispatch.target.store(nullptr, std::memory_order_relaxed);
            dispatch.received.store(true, std::memory_order_release);
        }
        // Only the first task executed after Wait can be attributed to that wake.
        poolWait.end = 0;
    }
#endif
    task();
    TaskWorkerStats::Increment(s_tl_worker->finishedTasks);
    TaskManagerNotifyShortWaiters(); // R11: it may be the awaited one (or its last piece)
}

bool TaskManager::ShortSpin() noexcept
{
    return xray::hw::GetEffectiveSpinClass() == xray::hw::SpinClass::Short;
}

void TaskManager::ShortSpinStepImpl(u32 misses, SpinDoneFn* done, const void* context) noexcept
{
    if (misses < kShortSpinPauses)
    {
        TaskManagerCpuPause();
        return;
    }
    if (misses < kShortSpinPauses + kShortSpinYields)
    {
        std::this_thread::yield(); // SwitchToThread on Windows
        return;
    }

    const bool timed = xray::perf::g_perf_metrics_active;
    const u64 block_t0 = timed ? xray::perf::Ticks() : 0;
    {
        std::unique_lock lock{ s_short_wait_mutex };
        s_short_waiters.fetch_add(1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst); // pairs with TaskManagerNotifyShortWaiters
        if (!done(context))
        {
            const u64 generation = s_short_wait_generation;
            s_short_wait_cv.wait_for(lock, kShortSpinBlockMax,
                [generation] { return s_short_wait_generation != generation; });
        }
        s_short_waiters.fetch_sub(1, std::memory_order_relaxed);
    }
    PERF_INC(task_wait_block);
    if (timed)
        xray::perf::AddTimeSlow(xray::perf::Metric::task_wait_block_time, xray::perf::Ticks() - block_t0);
}

void TaskManager::RunTask(Task& task)
{
    ExecuteTask(task);
}

namespace
{
// Nesting guard for TaskManager::Wait: a Wait() can steal and run a task that itself calls Wait()
// on the same thread. Only the outermost call's duration means "this thread was blocked here" -
// an inner one is already counted as exec time inside the outer call's loop.
thread_local u32 s_tl_wait_depth = 0;
}

namespace
{
// 28-plan.md final fix (S5): the thread is inside the worker half of IGameObject::UpdateCL (-ucl_workers 1, the
// xrEngine UclWorkerHalfGuard). A Wait / WaitOwnQueue from that half is forbidden - the 28-plan.md WaitOwnQueue
// invariant: on main the own queue would run the other tiles of the phase reentrantly (inside the current object's
// UpdateCL), on a worker it would steal foreign work. Debug/verify fail loudly (R_ASSERT); any build logs it once;
// the Release call itself still proceeds (behaviour of a legitimate call is unchanged).
thread_local u32 s_tl_ucl_worker_half = 0;
void ucl_worker_wait_guard(pcstr what)
{
    if (!s_tl_ucl_worker_half)
        return;
    R_ASSERT2(!s_tl_ucl_worker_half, "TaskManager::Wait from the worker half of UpdateCL (-ucl_workers 1)");
    static std::atomic<bool> reported{false};
    if (!reported.exchange(true, std::memory_order_relaxed))
        Msg("! [ucl_verify] nested %s from the worker half of UpdateCL: the own queue would run the other tiles of the "
            "phase reentrantly on main, a worker would steal foreign work (the call still proceeds)",
            what);
}
} // namespace
void TaskManager::EnterUclWorkerHalf() noexcept { ++s_tl_ucl_worker_half; }
void TaskManager::LeaveUclWorkerHalf() noexcept { --s_tl_ucl_worker_half; }

void TaskManager::Wait(const Task& task, bool updateSystemEvents /*= false*/) const
{
    ZoneScoped;
    ucl_worker_wait_guard("Wait");

    ++s_tl_wait_depth;
    // 29-game-thread-next.md, A4: the dedicated Game thread of a game/render overlap frame (phase 0 and the body; not the
    // sequential GameThread task) has its own loop: task/wait_game/*, only its own work (WaitGameThread)
    const std::thread::id overlap_game = xray::perf::g_game_overlap_tid.load(std::memory_order_relaxed);
    if (overlap_game != std::thread::id{} && overlap_game == std::this_thread::get_id())
    {
        WaitGameThread(task);
        --s_tl_wait_depth;
        return;
    }
    // Per METRICS_PLAN §8.2: time only the outermost Wait() and only on main (worker id 0, the
    // thread that constructed TaskManager) - everything else either double-counts a nested wait
    // or measures a worker thread that has no single "the frame is blocked here" meaning.
    const bool time_it = s_tl_wait_depth == 1 && s_tl_worker->id == 0 && xray::perf::g_perf_metrics_active;
    const u64 wait_t0 = time_it ? xray::perf::Ticks() : 0;
    u64 exec_ticks = 0;
    // R11 (50g): Long - spin on ExecuteOneTask() as before; Short - pause / yield / block after the misses
    const bool short_spin = ShortSpin();
    u32 misses = 0;

    while (!task.IsFinished())
    {
        const u64 iter_t0 = time_it ? xray::perf::Ticks() : 0;
        if (ExecuteOneTask())
        {
            misses = 0;
            if (time_it)
                exec_ticks += xray::perf::Ticks() - iter_t0;
        }
        else
        {
            ++s_tl_worker->waitSpin;
            PERF_INC(task_wait_spin);
            if (short_spin)
                ShortSpinStep(misses++, [&task] { return task.IsFinished(); });
        }
        if (s_tl_worker->id == 0 && (xrDebug::ProcessingFailure() || updateSystemEvents))
            SDL_PumpEvents(); // Necessary to prevent dead locks
    }

    if (time_it)
    {
        xray::perf::AddTimeSlow(xray::perf::Metric::task_wait_total, xray::perf::Ticks() - wait_t0);
        xray::perf::AddTimeSlow(xray::perf::Metric::task_wait_exec, exec_ticks);
        xray::perf::Add(xray::perf::WaitSiteCountMetric(xray::perf::TlWaitSite()));
        // 28-updatecl-main.md: what main ran inside the IK foot ray batch's wait (its rays, phase B of other models)
        if (xray::perf::TlWaitSite() == xray::perf::wait_site::Ik)
            xray::perf::AddTimeSlow(xray::perf::Metric::task_wait_ik_exec, exec_ticks);
    }
    --s_tl_wait_depth;
}

// 29-game-thread-next.md, A4 (always on since 2026-10-18, its switch mt_game_wait_own_only removed, see plan 41). Timed
// by where the task came from: task/wait_game/total (outermost Wait), exec_own (its own queue, or a piece of the
// awaited task taken elsewhere), exec_foreign (other threads' work, the fallback steals).
// Its own queue, then a piece of the awaited task at the head of any other queue; nothing else. Waiting for a
// task that runs elsewhere the thread spins, waking a sleeping worker now and then (a worker sleeps after a few
// missed random steals, possibly past the awaited task; the Short spin class blocks instead, plan 50g R11); after kOwnOnlyFallback without own work it steals once as
// before (task/wait_game/fallback): the awaited task may sit in the queue of a thread that will not serve it soon
// (main in the join, a worker blocked on a lock this thread holds) - the old Wait() would have run it here.
void TaskManager::WaitGameThread(const Task& task) const
{
    using clock = std::chrono::steady_clock;
    constexpr auto kOwnOnlyFallback = std::chrono::milliseconds(1);
    constexpr auto kWakePeriod = std::chrono::microseconds(100);

    const bool time_it = s_tl_wait_depth == 1 && xray::perf::g_perf_metrics_active;
    const u64 wait_t0 = time_it ? xray::perf::Ticks() : 0;
    u64 own_ticks = 0;
    u64 foreign_ticks = 0;
    bool idle = false; // no own work since idle_since
    clock::time_point idle_since{};
    clock::time_point last_wake{};
    // R11 (50g): Short - no wake-up of a worker every kWakePeriod (one at the start of the idle stretch stays), the
    // empty checks pause / yield / block instead (a push or a finish ends the block). The 1 ms fallback steal stays.
    const bool short_spin = ShortSpin();
    u32 misses = 0;

    while (!task.IsFinished())
    {
        const u64 iter_t0 = time_it ? xray::perf::Ticks() : 0;
        bool foreign = false;
        Task* t = s_tl_worker->pop();
        if (t)
        {
            ++s_tl_worker->execOwn;
            PERF_INC(task_exec_own);
        }
        else
        {
            for (size_t i = 0; i < m_max_workers; ++i)
            {
                if (!m_slot_occupied[i].load(std::memory_order_acquire))
                    continue;
                TaskWorker* other = &m_worker_slots[i];
                if (other == s_tl_worker)
                    continue;
                t = other->steal_piece_of(&task);
                if (t)
                    break;
            }
            if (t)
            {
                ++s_tl_worker->execSteal;
                PERF_INC(task_exec_steal);
            }
            else
            {
                const clock::time_point now = clock::now();
                if (!idle)
                {
                    idle = true;
                    idle_since = now;
                    last_wake = now;
                    newWorkArrived.Set();
                }
                else if (now - idle_since >= kOwnOnlyFallback)
                {
                    if (s_tl_worker != &m_worker_slots[0] && m_slot_occupied[0].load(std::memory_order_acquire))
                        t = m_worker_slots[0].steal();
                    if (!t)
                        t = TryToSteal();
                    if (t)
                    {
                        ++s_tl_worker->execSteal;
                        PERF_INC(task_exec_steal);
                        PERF_INC(task_wait_game_fallback);
                        foreign = !IsPieceOf(t, &task);
                    }
                    idle_since = now; // the next fallback steal after another kOwnOnlyFallback
                }
                else if (!short_spin && now - last_wake >= kWakePeriod)
                {
                    last_wake = now;
                    newWorkArrived.Set();
                }
                if (!t)
                {
                    ++s_tl_worker->execMiss;
                    PERF_INC(task_exec_miss);
                }
            }
        }

        if (t)
        {
            ExecuteTask(*t);
            misses = 0;
            if (!foreign)
                idle = false;
            if (time_it)
                (foreign ? foreign_ticks : own_ticks) += xray::perf::Ticks() - iter_t0;
        }
        else
        {
            ++s_tl_worker->waitSpin;
            PERF_INC(task_wait_spin);
            if (short_spin)
                ShortSpinStep(misses++, [&task] { return task.IsFinished(); });
        }
    }

    if (time_it)
    {
        xray::perf::AddTimeSlow(xray::perf::Metric::task_wait_game_total, xray::perf::Ticks() - wait_t0);
        xray::perf::AddTimeSlow(xray::perf::Metric::task_wait_game_exec_own, own_ticks);
        xray::perf::AddTimeSlow(xray::perf::Metric::task_wait_game_exec_foreign, foreign_ticks);
    }
}

// 28-plan.md S1 (-ucl_workers): the join of the UpdateCL dispatcher phase. The own-only loop of WaitGameThread: the
// calling thread's own queue, then pieces of the awaited task (IsPieceOf) taken from the other queues - the tiles are
// children of the root task pushed on this thread, so every piece of it is this phase's own work. There is no fallback
// steal of another task: nothing foreign (the render's PreRender, a job of another thread) runs here, in the middle of
// the UpdateCL phase (S5 fixes, after the review). The tiles that are still in the own queue when this loop runs are
// executed here, on main, inside the same join - the phase is therefore partly main's work too (see objects/update/
// ucl_phase). No game-thread wait metrics: the caller (CObjectList) times the whole submit + join itself.
void TaskManager::WaitOwnQueue(const Task& task) const
{
    ucl_worker_wait_guard("WaitOwnQueue");
    const bool short_spin = ShortSpin();
    bool idle = false;
    u32 misses = 0;

    while (!task.IsFinished())
    {
        Task* t = s_tl_worker->pop();
        if (!t)
        {
            for (size_t i = 0; i < m_max_workers; ++i)
            {
                if (!m_slot_occupied[i].load(std::memory_order_acquire))
                    continue;
                TaskWorker* other = &m_worker_slots[i];
                if (other == s_tl_worker)
                    continue;
                t = other->steal_piece_of(&task);
                if (t)
                    break;
            }
        }
        if (t)
        {
            ExecuteTask(*t);
            misses = 0;
            idle = false;
            continue;
        }
        // Nothing free: the pieces of the task are executing on the workers (or just being handed over), and the
        // workers take the own queue too. Wake a sleeping worker once at the start of an idle stretch, then wait
        if (!idle)
        {
            idle = true;
            newWorkArrived.Set();
        }
        if (short_spin)
            ShortSpinStep(misses++, [&task] { return task.IsFinished(); });
        else
            std::this_thread::yield(); // the long spin class: no own work to run, let a worker have the core
    }
}

bool TaskManager::ExecuteOneTask() const
{
    Task* task = s_tl_worker->pop();
    if (task)
    {
        ++s_tl_worker->execOwn;
        PERF_INC(task_exec_own);
    }
    else
    {
        if (s_tl_worker != &m_worker_slots[0] && m_slot_occupied[0].load(std::memory_order_acquire))
            task = m_worker_slots[0].steal();
        if (task)
        {
            ++s_tl_worker->execWorker0;
            PERF_INC(task_exec_worker0);
        }
        else
        {
            task = TryToSteal();
            if (task)
            {
                ++s_tl_worker->execSteal;
                PERF_INC(task_exec_steal);
            }
            else
            {
                ++s_tl_worker->execMiss;
                PERF_INC(task_exec_miss);
            }
        }
    }

    if (task)
    {
        ExecuteTask(*task);
        return true;
    }
    return false;
}

size_t TaskManager::GetWorkersCount() const noexcept
{
    return m_registered_count.load(std::memory_order_relaxed);
}

size_t TaskManager::GetPoolWorkersCount() const noexcept
{
    // Filled once by SpawnThreads on the main thread before any task is pushed, never changed afterwards
    return workerThreads.size();
}

size_t TaskManager::GetMaxWorkersCount() const noexcept
{
    return m_max_workers;
}

void TaskManager::WakeAllWorkers() noexcept
{
    // Event::Set() releases a single waiting thread: signal once per worker so all of
    // them wake up and start stealing from the producer's queue.
    std::lock_guard guard{ workersLock };
    for (size_t i = 0; i < m_max_workers; ++i)
    {
        if (m_slot_occupied[i].load(std::memory_order_relaxed))
            newWorkArrived.Set();
    }
}

size_t TaskManager::GetCurrentWorkerID() noexcept
{
    return s_tl_worker->id;
}

void TaskManager::GetStats(size_t& allocated, size_t& pushed, size_t& finished)
{
    std::lock_guard guard{ workersLock };
    for (size_t i = 0; i < m_max_workers; ++i)
    {
        allocated += m_worker_slots[i].allocatedTasks.load(std::memory_order_relaxed);
        pushed += m_worker_slots[i].pushedTasks.load(std::memory_order_relaxed);
        finished += m_worker_slots[i].finishedTasks.load(std::memory_order_relaxed);
    }
}
