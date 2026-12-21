#pragma once

class CAI_Stalker;
class CEntityAlive;
class CHitMemoryManager;
class CSoundMemoryManager;
class IGameObject;
class Task;

namespace SoundPerception
{
struct Access;
struct Plan;

// Only the owner of the live lists calls these hooks. A list is tracked lazily
// on its first capture. Single edits never have to search for the record again.
void Reset();
void Forget(const void* visible, const void* sounds, const void* hits);
template <class T>
void Changed(const xr_vector<T>& list, const T& record);
template <class T>
void Removed(const xr_vector<T>& list, size_t index, size_t count);

template <class T>
void Replace(xr_vector<T>& list, T& slot, const T& value)
{
    slot = value;
    Changed(list, slot);
}

template <class T>
void Append(xr_vector<T>& list, const T& value)
{
    list.push_back(value);
    Changed(list, list.back());
}

template <class T>
void Erase(xr_vector<T>& list, typename xr_vector<T>::iterator it)
{
    const size_t index = it - list.begin();
    list.erase(it);
    Removed(list, index, 1);
}

// Stable erase-remove. Update the projected rows as the live records move,
// without a second pass over either the old or the compacted list.
template <class T, class Predicate>
void EraseIf(xr_vector<T>& list, Predicate remove)
{
    auto out = std::find_if(list.begin(), list.end(), remove);
    if (out == list.end())
        return;
    for (auto it = out + 1; it != list.end(); ++it)
    {
        if (remove(*it))
            continue;
        *out = std::move(*it);
        Changed(list, *out);
        ++out;
    }
    const size_t count = list.end() - out;
    list.erase(out, list.end());
    Removed(list, list.size(), count);
}

// Main owns the snapshot and drains tasks before storage reuse. Only scalar
// data crosses into the workers. The original delivery loop remains the owner.
bool Enabled();
void Start(bool directFirst);
void Prepare(Task& parent, const xr_vector<u32>& kept);
void Invalidate(const CSoundMemoryManager& memory);
void RosterChanged(const void* sounds);
void HearingChanged(const CSoundMemoryManager& memory);
void SelectionChanged(const CSoundMemoryManager& memory);
void Flush();
void BeforeDelivery(const void* dest, bool visitor);
void EndDelivery();
void Drain();
bool BeginDelivery(u32 count);
void MapDelivery(u32 position, u32 original);

const Plan* Find(CSoundMemoryManager& memory, IGameObject* source, int type, float power);
bool CallbackPower(const Plan* plan, float noise, float& power);
bool Threshold(const Plan* plan, CSoundMemoryManager& memory, float& power);
bool ShareDanger(CAI_Stalker& listener, CAI_Stalker& source);
bool StoreSound(const Plan* plan, CSoundMemoryManager& memory, const IGameObject* source,
    int type, const Fvector& position, float power);
bool StoreHit(const Plan* plan, CHitMemoryManager& memory, const CEntityAlive* source);
}
