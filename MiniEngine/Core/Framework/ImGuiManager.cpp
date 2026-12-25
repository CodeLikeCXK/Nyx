#include "pch.h"
#include "ImGuiManager.h"
#include "CommandContext.h"
#include "CommandListManager.h"
#include "GraphicsCore.h"

#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

namespace
{
    struct DescriptorHeapAllocator
    {
        ID3D12DescriptorHeap* heap = nullptr;
        D3D12_CPU_DESCRIPTOR_HANDLE cpuStart = {};
        D3D12_GPU_DESCRIPTOR_HANDLE gpuStart = {};
        UINT descriptorSize = 0;
        std::vector<int> freeList;

        void Create(ID3D12Device* device, ID3D12DescriptorHeap* newHeap)
        {
            heap = newHeap;
            D3D12_DESCRIPTOR_HEAP_DESC desc = heap->GetDesc();
            cpuStart = heap->GetCPUDescriptorHandleForHeapStart();
            gpuStart = heap->GetGPUDescriptorHandleForHeapStart();
            descriptorSize = device->GetDescriptorHandleIncrementSize(desc.Type);
            freeList.reserve((int)desc.NumDescriptors);
            for (int i = (int)desc.NumDescriptors - 1; i >= 0; --i)
                freeList.push_back(i);
        }

        void Destroy()
        {
            heap = nullptr;
            freeList.clear();
            cpuStart.ptr = 0;
            gpuStart.ptr = 0;
            descriptorSize = 0;
        }

        void Alloc(D3D12_CPU_DESCRIPTOR_HANDLE* outCpu, D3D12_GPU_DESCRIPTOR_HANDLE* outGpu)
        {
            ASSERT(!freeList.empty());
            int index = freeList.back();
            freeList.pop_back();
            outCpu->ptr = cpuStart.ptr + (UINT64)index * descriptorSize;
            outGpu->ptr = gpuStart.ptr + (UINT64)index * descriptorSize;
        }

        void Free(D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle, D3D12_GPU_DESCRIPTOR_HANDLE)
        {
            int index = (int)((cpuHandle.ptr - cpuStart.ptr) / descriptorSize);
            freeList.push_back(index);
        }
    };

    struct DeferredReleaseEntry
    {
        ID3D12Resource* Resource = nullptr;
        uint64_t FenceValue = 0ull;
    };

    static bool s_Initialized = false;
    static Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> s_SrvHeap;
    static DescriptorHeapAllocator s_SrvHeapAlloc;
    static const UINT kSrvHeapSize = 512;
    static const UINT kFramesInFlight = 6;
    static uint64_t s_SlotFence[kFramesInFlight] = {};
    static uint32_t s_NextSlotIndex = 0u;
    static uint32_t s_LastRenderedSlot = 0u;
    static bool s_HasPendingSlotFence = false;
    static std::vector<DeferredReleaseEntry> s_DeferredReleases;

    void FlushDeferredReleases(bool forceAll)
    {
        CommandQueue& queue = Graphics::g_CommandManager.GetGraphicsQueue();
        for (size_t i = 0; i < s_DeferredReleases.size(); )
        {
            DeferredReleaseEntry& entry = s_DeferredReleases[i];
            const bool ready = forceAll ||
                (entry.FenceValue != 0ull && queue.IsFenceComplete(entry.FenceValue));
            if (ready)
            {
                if (entry.Resource != nullptr)
                    entry.Resource->Release();
                s_DeferredReleases[i] = s_DeferredReleases.back();
                s_DeferredReleases.pop_back();
            }
            else
            {
                ++i;
            }
        }
    }
    static HWND s_Hwnd = nullptr;
    static ImGuiStyle s_BaseStyle;
    static float s_DpiScale = 0.0f;
    static bool s_CaptureMouseFromWndProc = false;
    static bool s_CaptureKeyboardFromWndProc = false;
    static bool s_UiModeActive = false;
    static bool s_AltHeld = false;

    void UpdateDpiScale()
    {
        const float dpiScale = ImGui_ImplWin32_GetDpiScaleForHwnd(s_Hwnd);
        if (dpiScale == s_DpiScale)
            return;

        // Always scale the original style so monitor changes cannot accumulate rounding errors.
        ImGuiStyle& style = ImGui::GetStyle();
        style = s_BaseStyle;
        style.ScaleAllSizes(dpiScale);
        style.FontScaleDpi = dpiScale;
        s_DpiScale = dpiScale;
    }
}

namespace ImGuiManager
{
    void Initialize(HWND hwnd)
    {
        if (s_Initialized)
            return;

        s_Hwnd = hwnd;
        ImGui_ImplWin32_EnableDpiAwareness();

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();

        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;

        ImGui::StyleColorsDark();
        ImGui::GetStyle().FontSizeBase = 16.0f;
        s_BaseStyle = ImGui::GetStyle();
        s_DpiScale = 0.0f;
        UpdateDpiScale();
        io.Fonts->AddFontDefaultVector();

        ImGui_ImplWin32_Init(hwnd);

        D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDesc.NumDescriptors = kSrvHeapSize;
        heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        ASSERT_SUCCEEDED(Graphics::g_Device->CreateDescriptorHeap(&heapDesc, MY_IID_PPV_ARGS(&s_SrvHeap)));

        s_SrvHeapAlloc.Create(Graphics::g_Device, s_SrvHeap.Get());

        ImGui_ImplDX12_InitInfo initInfo = {};
        initInfo.Device = Graphics::g_Device;
        initInfo.CommandQueue = Graphics::g_CommandManager.GetCommandQueue();
        initInfo.NumFramesInFlight = kFramesInFlight;
        initInfo.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        initInfo.DSVFormat = DXGI_FORMAT_UNKNOWN;
        initInfo.SrvDescriptorHeap = s_SrvHeap.Get();
        initInfo.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* outCpu, D3D12_GPU_DESCRIPTOR_HANDLE* outGpu)
        {
            s_SrvHeapAlloc.Alloc(outCpu, outGpu);
        };
        initInfo.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle, D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle)
        {
            s_SrvHeapAlloc.Free(cpuHandle, gpuHandle);
        };
        initInfo.DeferredReleaseFn = [](ID3D12Resource* resource, void*)
        {
            if (resource != nullptr)
                s_DeferredReleases.push_back({ resource, 0ull });
        };
        initInfo.DeferredReleaseUserData = nullptr;
        ImGui_ImplDX12_Init(&initInfo);

        for (uint32_t i = 0u; i < kFramesInFlight; ++i)
            s_SlotFence[i] = 0ull;
        s_NextSlotIndex = 0u;
        s_LastRenderedSlot = 0u;
        s_HasPendingSlotFence = false;
        s_DeferredReleases.clear();
        s_Initialized = true;
    }

    void Shutdown()
    {
        if (!s_Initialized)
            return;

        ImGui_ImplDX12_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();

        FlushDeferredReleases(true);
        for (uint32_t i = 0u; i < kFramesInFlight; ++i)
            s_SlotFence[i] = 0ull;
        s_NextSlotIndex = 0u;
        s_LastRenderedSlot = 0u;
        s_HasPendingSlotFence = false;

        s_SrvHeapAlloc.Destroy();
        s_SrvHeap.Reset();
        s_Hwnd = nullptr;
        s_DpiScale = 0.0f;
        s_UiModeActive = false;
        s_AltHeld = false;
        s_CaptureMouseFromWndProc = false;
        s_CaptureKeyboardFromWndProc = false;
        s_Initialized = false;
    }

    void NewFrame()
    {
        if (!s_Initialized)
            return;

        // Apply DPI changes before either backend or ImGui starts the new frame.
        UpdateDpiScale();
        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();

        ImGuiIO& io = ImGui::GetIO();
        s_AltHeld = io.KeyAlt || ((::GetKeyState(VK_MENU) & 0x8000) != 0);
        // Native OS cursor renders crisply once DirectInput mouse is unacquired in UI mode.
        io.MouseDrawCursor = false;

        if (s_UiModeActive && s_Hwnd != nullptr && io.MousePos.x < -1e10f)
        {
            POINT pos;
            if (::GetCursorPos(&pos) && ::ScreenToClient(s_Hwnd, &pos))
                io.AddMousePosEvent((float)pos.x, (float)pos.y);
        }

        ImGui::NewFrame();

        s_CaptureMouseFromWndProc = false;
        s_CaptureKeyboardFromWndProc = false;
    }

    void Render(GraphicsContext& context)
    {
        if (!s_Initialized)
            return;

        FlushDeferredReleases(false);
        ImGui::Render();

        ImDrawData* drawData = ImGui::GetDrawData();
        if (drawData == nullptr || drawData->DisplaySize.x <= 0.0f || drawData->DisplaySize.y <= 0.0f)
            return;

        // Wait for the GPU fence of the exact ring slot that ImGui_ImplDX12 will overwrite next.
        const uint32_t slot = s_NextSlotIndex % kFramesInFlight;
        CommandQueue& queue = Graphics::g_CommandManager.GetGraphicsQueue();
        if (s_SlotFence[slot] != 0ull && !queue.IsFenceComplete(s_SlotFence[slot]))
            queue.WaitForFence(s_SlotFence[slot]);

        ID3D12DescriptorHeap* heaps[] = { s_SrvHeap.Get() };
        context.GetCommandList()->SetDescriptorHeaps(1, heaps);
        ImGui_ImplDX12_RenderDrawData(drawData, context.GetCommandList());

        s_LastRenderedSlot = slot;
        s_HasPendingSlotFence = true;
        s_NextSlotIndex = (s_NextSlotIndex + 1u) % kFramesInFlight;
    }

    void NotifyRenderSubmitted(uint64_t fenceValue)
    {
        if (!s_Initialized)
            return;

        if (s_HasPendingSlotFence)
        {
            s_SlotFence[s_LastRenderedSlot] = fenceValue;
            s_HasPendingSlotFence = false;
        }
        for (DeferredReleaseEntry& entry : s_DeferredReleases)
        {
            if (entry.FenceValue == 0ull)
                entry.FenceValue = fenceValue;
        }
    }

    ID3D12DescriptorHeap* GetSrvDescriptorHeap()
    {
        return s_SrvHeap.Get();
    }

    bool IsInitialized()
    {
        return s_Initialized;
    }

    void NotifyInputCaptured(bool mouse, bool keyboard, bool mouseButtons)
    {
        if (!s_Initialized)
            return;

        (void)mouseButtons;
        s_CaptureMouseFromWndProc |= mouse;
        s_CaptureKeyboardFromWndProc |= keyboard;
    }

    void SetUiModeActive(bool active)
    {
        if (active == s_UiModeActive)
            return;

        s_UiModeActive = active;
        if (!active && s_Initialized)
            ClearMouseState();
    }

    bool IsUiModeActive()
    {
        return s_UiModeActive;
    }

    void ClearMouseState()
    {
        if (!s_Initialized)
            return;

        ImGuiIO& io = ImGui::GetIO();
        for (int i = 0; i < 5; ++i)
            io.AddMouseButtonEvent(i, false);
        if (s_Hwnd != nullptr && ::GetCapture() == s_Hwnd)
            ::ReleaseCapture();
        s_CaptureMouseFromWndProc = false;
        s_CaptureKeyboardFromWndProc = false;
    }

    bool WantsCaptureMouse()
    {
        if (!s_Initialized)
            return false;

        ImGuiIO& io = ImGui::GetIO();
        return s_UiModeActive || s_AltHeld || s_CaptureMouseFromWndProc || io.WantCaptureMouse;
    }

    bool WantsCaptureKeyboard()
    {
        if (!s_Initialized)
            return false;

        ImGuiIO& io = ImGui::GetIO();
        return s_UiModeActive || s_AltHeld || s_CaptureKeyboardFromWndProc || io.WantCaptureKeyboard;
    }

    bool WantsTextInput()
    {
        if (!s_Initialized)
            return false;

        return ImGui::GetIO().WantTextInput;
    }

    bool WantsCaptureInput()
    {
        return WantsCaptureMouse() || WantsCaptureKeyboard();
    }

    bool IsAltHeld()
    {
        if (!s_Initialized)
            return false;

        return s_AltHeld;
    }
}
