#pragma once
#include "pch.h"
class GraphicsContext;
struct ID3D12DescriptorHeap;

namespace ImGuiManager
{
    void Initialize(HWND hwnd);
    void Shutdown();
    void NewFrame();
    void Render(GraphicsContext& context);
    void NotifyRenderSubmitted(uint64_t fenceValue);
    ID3D12DescriptorHeap* GetSrvDescriptorHeap();
    bool IsInitialized();
    void NotifyInputCaptured(bool mouse, bool keyboard, bool mouseButtons);
    void SetUiModeActive(bool active);
    bool IsUiModeActive();
    void ClearMouseState();
    bool WantsCaptureMouse();
    bool WantsCaptureKeyboard();
    bool WantsTextInput();
    bool WantsCaptureInput();
    bool IsAltHeld();
}
