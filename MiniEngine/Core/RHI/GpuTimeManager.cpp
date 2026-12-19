//
// Copyright (c) Microsoft. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//
// Developed by Minigraph
//
// Author:  James Stanard 
//

#include "pch.h"
#include "GpuTimeManager.h"
#include "ReadbackBuffer.h"
#include "GraphicsCore.h"
#include "CommandContext.h"
#include "CommandListManager.h"
#include "Utility.h"
#include <algorithm>
#include <array>
#include <vector>

namespace
{
    constexpr uint32_t kFrameRingSize = 6u;

    struct FrameQuerySlot
    {
        ID3D12QueryHeap* QueryHeap = nullptr;
        ReadbackBuffer ReadBack;
        uint64_t Fence = 0ull;
        uint64_t StampOrder = 0ull;
        uint32_t ResolvedTimers = 0u;
        std::vector<uint8_t> WrittenStart;
        std::vector<uint8_t> WrittenStop;
    };

    std::array<FrameQuerySlot, kFrameRingSize> sm_Frames;
    std::vector<uint64_t> sm_LatestTimestamps;
    std::vector<uint8_t> sm_LatestValid;
    uint32_t sm_WriteSlot = 0u;
    uint64_t sm_NextStampOrder = 0ull;
    uint32_t sm_MaxNumTimers = 0u;
    uint32_t sm_NumTimers = 1u;
    double sm_GpuTickDelta = 0.0;
    bool sm_Initialized = false;
    bool sm_WriteSlotActive = false;
}

void GpuTimeManager::Initialize(uint32_t MaxNumTimers)
{
    Shutdown();

    uint64_t GpuFrequency = 0ull;
    const HRESULT freqHr = Graphics::g_CommandManager.GetCommandQueue()->GetTimestampFrequency(&GpuFrequency);
    if (FAILED(freqHr) || GpuFrequency == 0ull)
    {
        Utility::Printf("[GpuTimeManager] GetTimestampFrequency failed (hr=0x%08X, freq=%llu); GPU timing disabled.\n",
            static_cast<unsigned>(freqHr), static_cast<unsigned long long>(GpuFrequency));
        return;
    }

    sm_GpuTickDelta = 1.0 / static_cast<double>(GpuFrequency);
    sm_MaxNumTimers = MaxNumTimers;
    sm_NumTimers = 1u;
    sm_WriteSlot = 0u;
    sm_NextStampOrder = 0ull;

    D3D12_QUERY_HEAP_DESC QueryHeapDesc{};
    QueryHeapDesc.Count = MaxNumTimers * 2u;
    QueryHeapDesc.NodeMask = 1u;
    QueryHeapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;

    for (uint32_t s = 0u; s < kFrameRingSize; ++s)
    {
        FrameQuerySlot& slot = sm_Frames[s];
        slot.ReadBack.Create(L"GpuTimeStamp Buffer", MaxNumTimers * 2u, sizeof(uint64_t));
        const HRESULT heapHr = Graphics::g_Device->CreateQueryHeap(&QueryHeapDesc, MY_IID_PPV_ARGS(&slot.QueryHeap));
        if (FAILED(heapHr) || slot.QueryHeap == nullptr)
        {
            Utility::Printf("[GpuTimeManager] CreateQueryHeap failed (hr=0x%08X); GPU timing disabled.\n",
                static_cast<unsigned>(heapHr));
            Shutdown();
            return;
        }
        slot.QueryHeap->SetName(L"GpuTimeStamp QueryHeap");
        slot.Fence = 0ull;
        slot.StampOrder = 0ull;
        slot.ResolvedTimers = 0u;
        slot.WrittenStart.assign(MaxNumTimers, 0u);
        slot.WrittenStop.assign(MaxNumTimers, 0u);
    }

    sm_LatestTimestamps.assign(static_cast<size_t>(MaxNumTimers) * 2u, 0ull);
    sm_LatestValid.assign(MaxNumTimers, 0u);

    // Seed Timer 0 start timestamp in initial write slot without stalling CPU.
    CommandContext& Context = CommandContext::Begin(L"GpuTimeManager Init");
    Context.InsertTimeStamp(sm_Frames[sm_WriteSlot].QueryHeap, 0u);
    sm_Frames[sm_WriteSlot].WrittenStart[0] = 1u;
    Context.Finish();

    sm_WriteSlotActive = true;
    sm_Initialized = true;
    Utility::Printf("[GpuTimeManager] Initialized %u-frame non-blocking ring (%u timers, TimestampFrequency=%llu Hz)\n",
        kFrameRingSize, sm_MaxNumTimers, static_cast<unsigned long long>(GpuFrequency));
}

void GpuTimeManager::Shutdown()
{
    for (FrameQuerySlot& slot : sm_Frames)
    {
        slot.ReadBack.Destroy();
        if (slot.QueryHeap != nullptr)
        {
            slot.QueryHeap->Release();
            slot.QueryHeap = nullptr;
        }
        slot.Fence = 0ull;
        slot.StampOrder = 0ull;
        slot.ResolvedTimers = 0u;
        slot.WrittenStart.clear();
        slot.WrittenStop.clear();
    }
    sm_LatestTimestamps.clear();
    sm_LatestValid.clear();
    sm_WriteSlot = 0u;
    sm_NextStampOrder = 0ull;
    sm_MaxNumTimers = 0u;
    sm_NumTimers = 1u;
    sm_GpuTickDelta = 0.0;
    sm_WriteSlotActive = false;
    sm_Initialized = false;
}

uint32_t GpuTimeManager::NewTimer(void)
{
    return sm_NumTimers++;
}

void GpuTimeManager::StartTimer(CommandContext& Context, uint32_t TimerIdx)
{
    if (!sm_Initialized || !sm_WriteSlotActive || TimerIdx >= sm_MaxNumTimers ||
        Context.GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return;

    FrameQuerySlot& slot = sm_Frames[sm_WriteSlot];
    if (slot.QueryHeap == nullptr)
        return;
    Context.InsertTimeStamp(slot.QueryHeap, TimerIdx * 2u);
    slot.WrittenStart[TimerIdx] = 1u;
}

void GpuTimeManager::StopTimer(CommandContext& Context, uint32_t TimerIdx)
{
    if (!sm_Initialized || !sm_WriteSlotActive || TimerIdx >= sm_MaxNumTimers ||
        Context.GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return;

    FrameQuerySlot& slot = sm_Frames[sm_WriteSlot];
    if (slot.QueryHeap == nullptr)
        return;
    Context.InsertTimeStamp(slot.QueryHeap, TimerIdx * 2u + 1u);
    slot.WrittenStop[TimerIdx] = 1u;
}

void GpuTimeManager::BeginReadBack(void)
{
    if (!sm_Initialized)
        return;

    uint32_t bestIdx = UINT32_MAX;
    uint64_t bestOrder = 0ull;
    for (uint32_t s = 0u; s < kFrameRingSize; ++s)
    {
        const FrameQuerySlot& slot = sm_Frames[s];
        if (slot.Fence != 0ull && Graphics::g_CommandManager.IsFenceComplete(slot.Fence))
        {
            if (bestIdx == UINT32_MAX || slot.StampOrder > bestOrder)
            {
                bestIdx = s;
                bestOrder = slot.StampOrder;
            }
        }
    }

    if (bestIdx == UINT32_MAX)
        return;

    FrameQuerySlot& best = sm_Frames[bestIdx];
    const uint32_t timerCount = std::min(best.ResolvedTimers, sm_MaxNumTimers);
    if (timerCount > 0u)
    {
        D3D12_RANGE Range{ 0, static_cast<SIZE_T>(timerCount) * 2u * sizeof(uint64_t) };
        uint64_t* mapped = nullptr;
        const HRESULT hr = best.ReadBack.GetResource()->Map(0u, &Range, reinterpret_cast<void**>(&mapped));
        if (SUCCEEDED(hr) && mapped != nullptr)
        {
            for (uint32_t i = 0u; i < timerCount; ++i)
            {
                if (best.WrittenStart[i] != 0u && best.WrittenStop[i] != 0u)
                {
                    const uint64_t t1 = mapped[i * 2u];
                    const uint64_t t2 = mapped[i * 2u + 1u];
                    sm_LatestTimestamps[i * 2u] = t1;
                    sm_LatestTimestamps[i * 2u + 1u] = t2;
                    sm_LatestValid[i] = (t2 > t1) ? 1u : 0u;
                }
                else
                {
                    sm_LatestValid[i] = 0u;
                }
            }
            best.ReadBack.Unmap();
        }
    }

    // Retire the consumed slot and any older completed slots without stalling.
    for (FrameQuerySlot& slot : sm_Frames)
    {
        if (slot.Fence != 0ull && slot.StampOrder <= bestOrder &&
            Graphics::g_CommandManager.IsFenceComplete(slot.Fence))
        {
            slot.Fence = 0ull;
        }
    }
}

void GpuTimeManager::EndReadBack(void)
{
    if (!sm_Initialized)
        return;

    const bool wasActive = sm_WriteSlotActive;
    uint32_t freeIdx = UINT32_MAX;
    for (uint32_t step = 1u; step <= kFrameRingSize; ++step)
    {
        const uint32_t candIdx = (sm_WriteSlot + step) % kFrameRingSize;
        if (candIdx == sm_WriteSlot && wasActive)
            continue;
        const FrameQuerySlot& cand = sm_Frames[candIdx];
        if (cand.Fence == 0ull || Graphics::g_CommandManager.IsFenceComplete(cand.Fence))
        {
            freeIdx = candIdx;
            break;
        }
    }

    if (!wasActive && freeIdx == UINT32_MAX)
        return;

    CommandContext& Context = CommandContext::Begin(L"GpuTimeManager Resolve");
    FrameQuerySlot* curPtr = nullptr;
    if (wasActive)
    {
        FrameQuerySlot& cur = sm_Frames[sm_WriteSlot];
        const uint32_t timerCount = std::min(sm_NumTimers, sm_MaxNumTimers);
        if (cur.WrittenStart[0] != 0u)
        {
            Context.InsertTimeStamp(cur.QueryHeap, 1u);
            cur.WrittenStop[0] = 1u;
        }
        if (timerCount > 0u)
            Context.ResolveTimeStamps(cur.ReadBack.GetResource(), cur.QueryHeap, timerCount * 2u);

        cur.ResolvedTimers = timerCount;
        cur.StampOrder = ++sm_NextStampOrder;
        curPtr = &cur;
        sm_WriteSlotActive = false;
    }

    if (freeIdx != UINT32_MAX)
    {
        FrameQuerySlot& next = sm_Frames[freeIdx];
        next.Fence = 0ull;
        std::fill(next.WrittenStart.begin(), next.WrittenStart.end(), uint8_t(0u));
        std::fill(next.WrittenStop.begin(), next.WrittenStop.end(), uint8_t(0u));
        Context.InsertTimeStamp(next.QueryHeap, 0u);
        next.WrittenStart[0] = 1u;
        sm_WriteSlot = freeIdx;
        sm_WriteSlotActive = true;
    }

    const uint64_t fence = Context.Finish();
    if (curPtr != nullptr)
        curPtr->Fence = fence;
}

float GpuTimeManager::GetTime(uint32_t TimerIdx)
{
    if (!sm_Initialized || TimerIdx >= sm_MaxNumTimers || TimerIdx >= sm_LatestValid.size())
        return 0.0f;

    if (sm_LatestValid[TimerIdx] == 0u)
        return 0.0f;

    const uint64_t t1 = sm_LatestTimestamps[TimerIdx * 2u];
    const uint64_t t2 = sm_LatestTimestamps[TimerIdx * 2u + 1u];
    if (t2 <= t1)
        return 0.0f;

    return static_cast<float>(sm_GpuTickDelta * static_cast<double>(t2 - t1));
}
