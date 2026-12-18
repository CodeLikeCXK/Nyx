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

namespace
{
    ID3D12QueryHeap* sm_QueryHeap = nullptr;
    ReadbackBuffer sm_ReadBackBuffer;
    uint64_t* sm_TimeStampBuffer = nullptr;
    uint64_t sm_Fence = 0;
    uint32_t sm_MaxNumTimers = 0;
    uint32_t sm_NumTimers = 1;
    uint64_t sm_ValidTimeStart = 0;
    uint64_t sm_ValidTimeEnd = 0;
    double sm_GpuTickDelta = 0.0;
}

void GpuTimeManager::Initialize(uint32_t MaxNumTimers)
{
    uint64_t GpuFrequency;
    Graphics::g_CommandManager.GetCommandQueue()->GetTimestampFrequency(&GpuFrequency);
    sm_GpuTickDelta = 1.0 / static_cast<double>(GpuFrequency);

    sm_ReadBackBuffer.Create(L"GpuTimeStamp Buffer", MaxNumTimers * 2, sizeof(uint64_t));

    D3D12_QUERY_HEAP_DESC QueryHeapDesc;
    QueryHeapDesc.Count = MaxNumTimers * 2;
    QueryHeapDesc.NodeMask = 1;
    QueryHeapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    ASSERT_SUCCEEDED(Graphics::g_Device->CreateQueryHeap(&QueryHeapDesc, MY_IID_PPV_ARGS(&sm_QueryHeap)));
    sm_QueryHeap->SetName(L"GpuTimeStamp QueryHeap");

    sm_MaxNumTimers = (uint32_t)MaxNumTimers;

    // CPU-only scopes and inactive passes may never write their query slots.
    CommandContext& Context = CommandContext::Begin();
    for (uint32_t i = 0; i < MaxNumTimers * 2; ++i)
        Context.InsertTimeStamp(sm_QueryHeap, i);
    // Keep unused slots outside the valid frame interval and initialize readback data.
    Context.InsertTimeStamp(sm_QueryHeap, 0);
    Context.ResolveTimeStamps(sm_ReadBackBuffer.GetResource(), sm_QueryHeap, MaxNumTimers * 2);
    sm_Fence = Context.Finish();
}

void GpuTimeManager::Shutdown()
{
    sm_ReadBackBuffer.Destroy();

    if (sm_QueryHeap != nullptr)
    {
        sm_QueryHeap->Release();
        sm_QueryHeap = nullptr;
    }
}

uint32_t GpuTimeManager::NewTimer(void)
{
    return sm_NumTimers++;
}

void GpuTimeManager::StartTimer(CommandContext& Context, uint32_t TimerIdx)
{
    if (sm_QueryHeap == nullptr)
        return;
    Context.InsertTimeStamp(sm_QueryHeap, TimerIdx * 2);
}

void GpuTimeManager::StopTimer(CommandContext& Context, uint32_t TimerIdx)
{
    if (sm_QueryHeap == nullptr)
        return;
    Context.InsertTimeStamp(sm_QueryHeap, TimerIdx * 2 + 1);
}

void GpuTimeManager::BeginReadBack(void)
{
    if (sm_QueryHeap == nullptr)
        return;
    Graphics::g_CommandManager.WaitForFence(sm_Fence);

    D3D12_RANGE Range;
    Range.Begin = 0;
    Range.End = static_cast<SIZE_T>(std::min(sm_NumTimers, sm_MaxNumTimers)) * 2 * sizeof(uint64_t);
    const HRESULT hr = sm_ReadBackBuffer.GetResource()->Map(0, &Range, reinterpret_cast<void**>(&sm_TimeStampBuffer));
    ASSERT_SUCCEEDED(hr);
    if (FAILED(hr) || sm_TimeStampBuffer == nullptr)
    {
        const HRESULT removed = (Graphics::g_Device != nullptr) ? Graphics::g_Device->GetDeviceRemovedReason() : S_OK;
        Utility::Printf("[GpuTimeManager] BeginReadBack Map failed (hr=0x%08X, deviceRemoved=0x%08X, numTimers=%u)\n",
            static_cast<unsigned>(hr), static_cast<unsigned>(removed), sm_NumTimers);
        sm_TimeStampBuffer = nullptr;
        sm_ValidTimeStart = 0ull;
        sm_ValidTimeEnd = 0ull;
        return;
    }

    sm_ValidTimeStart = sm_TimeStampBuffer[0];
    sm_ValidTimeEnd = sm_TimeStampBuffer[1];

    // The initial readback has no completed frame interval.
    if (sm_ValidTimeEnd < sm_ValidTimeStart)
    {
        sm_ValidTimeStart = 0ull;
        sm_ValidTimeEnd = 0ull;
    }
}

void GpuTimeManager::EndReadBack(void)
{
    if (sm_QueryHeap == nullptr)
        return;
    if (sm_TimeStampBuffer != nullptr)
    {
        sm_ReadBackBuffer.Unmap();
        sm_TimeStampBuffer = nullptr;
    }

    const uint32_t timerCount = std::min(sm_NumTimers, sm_MaxNumTimers);
    CommandContext& Context = CommandContext::Begin();
    Context.InsertTimeStamp(sm_QueryHeap, 1);
    Context.ResolveTimeStamps(sm_ReadBackBuffer.GetResource(), sm_QueryHeap, timerCount * 2);
    Context.InsertTimeStamp(sm_QueryHeap, 0);
    sm_Fence = Context.Finish();
}

float GpuTimeManager::GetTime(uint32_t TimerIdx)
{
    if (sm_TimeStampBuffer == nullptr || TimerIdx >= sm_NumTimers || TimerIdx >= sm_MaxNumTimers)
        return 0.0f;

    uint64_t TimeStamp1 = sm_TimeStampBuffer[TimerIdx * 2];
    uint64_t TimeStamp2 = sm_TimeStampBuffer[TimerIdx * 2 + 1];

    if (TimeStamp1 < sm_ValidTimeStart || TimeStamp2 > sm_ValidTimeEnd || TimeStamp2 <= TimeStamp1 )
        return 0.0f;

    return static_cast<float>(sm_GpuTickDelta * (TimeStamp2 - TimeStamp1));
}
