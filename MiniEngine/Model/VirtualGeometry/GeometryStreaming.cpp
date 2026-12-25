#include "GeometryPageLayout.h"
#include "GeometryStreaming.h"
#include "GeometryStreamingShared.h"
#include "GpuBuffer.h"
#include "ReadbackBuffer.h"
#include "GraphicsCore.h"
#include "EngineTuning.h"
#include "TemporalEffects.h"
#include "Model.h"
#include "Renderer.h"
#include "ModelInstanceManager.h"
#include "lz4.h"

#include "Math/SimdPlatform.h"
#include "DeviceCaps.h"
#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <thread>
#include <mutex>
#include <cassert>
#include <system_error>
#include <chrono>
#include <unordered_map>

namespace GeometryStreaming
{
    using Clock = std::chrono::steady_clock;
    constexpr uint32_t kMaxRelocatedPagesPerFrame = 16u; // 4 MiB GPU-to-GPU copy/frame
    constexpr uint32_t kCompactionMarginChunks = 2u;     // 64 MiB spare headroom under Ample/Tight

    struct ChunkLifetime
    {
        uint32_t Descriptor = INVALID_CHUNK_INDEX;
        std::vector<uint32_t> FreeSlots;
        std::vector<uint32_t> SlotOwners; // UINT32_MAX = unoccupied, else resident pageIndex
        uint32_t PinnedCount = 0u;
        Clock::time_point EmptySince{};
        uint64_t Fence = 0u;
        GpuAllocatedResource RetiredChunk;
        bool Draining = false;

        uint32_t LiveSlotCount(uint32_t slotsPerChunk) const
        {
            return (FreeSlots.size() < slotsPerChunk) ? static_cast<uint32_t>(slotsPerChunk - FreeSlots.size()) : 0u;
        }
        bool IsCompletelyEmpty(uint32_t slotsPerChunk) const
        {
            return FreeSlots.size() == slotsPerChunk;
        }
    };
    static std::vector<ChunkLifetime> s_ChunkLifetimes;
    static uint64_t s_AllocatedBytes = 0;
    static size_t s_FreeSlotCount = 0;
    static HRESULT s_LastAllocationResult = S_OK; // Deduplicate errors without delaying retries.

	constexpr uint32_t kNumReadbackBuffers = 3;
	uint32_t m_SlotsPerChunk = 0;
	StructuredBuffer m_HierarchyNodesGPU;
    StructuredBuffer m_GroupNodeIndicesGPU;
	std::vector<ByteAddressBuffer> m_GeometryChunksGPU;
	StructuredBuffer m_GroupDataLocationGPU;
	std::vector<Renderer::GroupDataLocation> m_GroupDataLocations;
	uint32_t m_GroupCount = 0;
	static uint32_t s_UploadVersion = 0;

	struct PageResidency {
		uint32_t ChunkIndex = INVALID_CHUNK_INDEX;
		uint32_t SlotIndex = 0; // Slot index within the chunk
		uint32_t ResidentIndex = UINT32_MAX;
		uint64_t LastUsedFrame = 0;
		bool IsPinned = false;
		bool IsLoading = false;
	};
	std::vector<PageResidency> m_PageTableCPU;
	std::vector<uint32_t> m_ResidentPages;

    static BoolVar s_AdaptiveLod("Renderer/Geometry Streaming/Adaptive LOD", true);
    static Graphics::VideoMemoryPressureBias s_PressureBias;
    static float s_VgSoftLodScale = 1.0f;
    static float s_TargetSoftLodScale = 1.0f;
    static uint32_t s_EvictablePagesLastFrame = 0u;
    static uint32_t s_EvictedLastFrame = 0u;
    static uint32_t s_EvictedTotal = 0u;
    static DirectX::XMFLOAT3 s_CameraPos = { 0.0f, 0.0f, 0.0f };
    static bool s_HasCameraPos = false;

    std::deque<uint32_t> m_PagesToLoad;
    std::vector<uint32_t> m_PendingSortScratch;
    // Main bits describe the latest main cull; shadow bits persist until installation.
    std::vector<uint8_t> m_GroupRequests;
    std::vector<uint8_t> m_PagePriorities;
    std::vector<float> m_PageMaxError;
    std::vector<DirectX::XMFLOAT4> m_PageWorldSpheres; // xyz = center, w = radius (<0 = invalid)
    std::vector<uint32_t> m_PageRequestCounts;
    std::vector<float> m_PageSortScores;

    static void MergeWorldSphere(DirectX::XMFLOAT4& dst, const DirectX::XMFLOAT4& src)
    {
        if (src.w < 0.0f)
            return;
        if (dst.w < 0.0f)
        {
            dst = src;
            return;
        }
        const float dx = src.x - dst.x;
        const float dy = src.y - dst.y;
        const float dz = src.z - dst.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dst.w >= dist + src.w)
            return;
        if (src.w >= dist + dst.w)
        {
            dst = src;
            return;
        }
        const float newR = 0.5f * (dst.w + src.w + dist);
        const float t = (dist > 1e-6f) ? ((newR - dst.w) / dist) : 0.0f;
        dst.x += dx * t;
        dst.y += dy * t;
        dst.z += dz * t;
        dst.w = newR;
    }
    struct ActiveGroupRequest {
        uint32_t Group;
        uint32_t Page;
    };
    std::vector<ActiveGroupRequest> m_ActiveRequestGroups;
    std::vector<uint32_t> m_ActivePriorityPages;
    bool m_ActiveGroupsDirty = false;

    static uint32_t RequestWordCount(uint32_t groupCount)
    {
        return std::max(1u, (groupCount + GEOMETRY_REQUEST_GROUPS_PER_WORD - 1u) /
            GEOMETRY_REQUEST_GROUPS_PER_WORD);
    }

	ByteAddressBuffer m_GeometryStreamingRequestMaskGPU;
	ReadbackBuffer m_ReadbackRequestMaskBuffer[kNumReadbackBuffers];
	uint64_t m_FenceValues[kNumReadbackBuffers] = {};
	bool m_HadFreshCull = false;
	bool m_ReadbackAllowsEviction[kNumReadbackBuffers] = {};
    bool m_ReadbackHasMainCull[kNumReadbackBuffers] = {};
    bool m_RequestMaskHasMainCull = false;

	struct LoadedPage {
		uint32_t PageIndex;
		std::vector<uint8_t> Data;
		bool Success;
	};
	constexpr uint32_t kMaxPendingPages = 128;
	constexpr uint32_t kMaxUploadPagesPerFrame = 64;
	ChunkBudgetConfig s_ConfiguredBudget = { Renderer::kChunkSizeInBytes, kMaxUploadPagesPerFrame, kMaxPendingPages };
	ChunkBudgetConfig s_ActiveBudget = { Renderer::kChunkSizeInBytes, kMaxUploadPagesPerFrame, kMaxPendingPages };
	uint32_t m_PendingPageCount = 0;

	static void SyncMemoryAndAddressTable(uint32_t frameIndex,
        Graphics::VideoMemoryPressure pressure = Graphics::VideoMemoryPressure::Ample,
        Clock::time_point now = Clock::now());
    static void UpdatePageResidency(uint32_t currentFrame, bool allowEviction, Graphics::VideoMemoryPressure pressure, Clock::time_point now);
    static void EvictHardCapHeadroom(uint32_t currentFrame, Clock::time_point now);

	std::vector<uint32_t> m_DirtyGroupIndices;
	std::vector<std::vector<uint8_t>> m_RecycledPageBuffers;

	static void UploadAddressRange(GraphicsContext& gfx, const DynAlloc& upload,
		size_t firstGroup, size_t groupCount, size_t uploadOffset)
	{
		const size_t byteCount = groupCount * sizeof(Renderer::GroupDataLocation);
		// Entries are 8 bytes; WriteBuffer's aligned SIMD copy can overread a range.
		std::memcpy(static_cast<uint8_t*>(upload.DataPtr) + uploadOffset,
			m_GroupDataLocations.data() + firstGroup, byteCount);
		gfx.CopyBufferRegion(m_GroupDataLocationGPU, firstGroup * sizeof(Renderer::GroupDataLocation),
			upload.Buffer, upload.Offset + uploadOffset, byteCount);
	}

	static void UploadDirtyAddressTable(GraphicsContext& gfx)
	{
		if (m_DirtyGroupIndices.empty()) return;
		std::sort(m_DirtyGroupIndices.begin(), m_DirtyGroupIndices.end());
		m_DirtyGroupIndices.erase(std::unique(m_DirtyGroupIndices.begin(), m_DirtyGroupIndices.end()),
			m_DirtyGroupIndices.end());
		const auto upload = gfx.ReserveUploadMemory(m_DirtyGroupIndices.size() * sizeof(Renderer::GroupDataLocation));
		for (size_t begin = 0; begin < m_DirtyGroupIndices.size(); )
		{
			size_t end = begin + 1;
			while (end < m_DirtyGroupIndices.size() &&
				m_DirtyGroupIndices[end] == m_DirtyGroupIndices[end - 1] + 1)
				++end;
			UploadAddressRange(gfx, upload, m_DirtyGroupIndices[begin], end - begin,
				begin * sizeof(Renderer::GroupDataLocation));
			begin = end;
		}
		gfx.TransitionResource(m_GroupDataLocationGPU, D3D12_RESOURCE_STATE_GENERIC_READ);
	}

	struct IORequest {
		uint32_t PageIdx;
		uint64_t FileOffset;
		uint32_t CompressedSize;
		uint32_t CompressionType;
	};

    static bool IsChunkActive(uint32_t index)
    {
        return index < m_GeometryChunksGPU.size() && m_GeometryChunksGPU[index].GetResource() != nullptr;
    }

    static void ClearDrainingChunks()
    {
        for (auto& chunk : s_ChunkLifetimes)
            chunk.Draining = false;
    }

    // Best-Fit: prefer the fullest non-draining chunk (fewest free slots), breaking ties by lower chunk index.
    static uint32_t FindAllocationChunk(bool excludeDraining = true, bool excludeEmpty = false)
    {
        uint32_t best = INVALID_CHUNK_INDEX;
        size_t bestFree = SIZE_MAX;
        for (uint32_t index = 0u; index < s_ChunkLifetimes.size(); ++index)
        {
            if (!IsChunkActive(index)) continue;
            const auto& chunk = s_ChunkLifetimes[index];
            if (chunk.FreeSlots.empty()) continue;
            if (excludeDraining && chunk.Draining) continue;
            if (excludeEmpty && chunk.LiveSlotCount(m_SlotsPerChunk) == 0u) continue;
            if (best == INVALID_CHUNK_INDEX || chunk.FreeSlots.size() < bestFree)
            {
                best = index;
                bestFree = chunk.FreeSlots.size();
            }
        }
        return best;
    }

    static uint32_t CountRelocationTargetFreeSlots(uint32_t excludeChunkIndex = INVALID_CHUNK_INDEX)
    {
        uint32_t count = 0u;
        for (uint32_t index = 0u; index < s_ChunkLifetimes.size(); ++index)
        {
            if (index == excludeChunkIndex || !IsChunkActive(index)) continue;
            const auto& chunk = s_ChunkLifetimes[index];
            if (chunk.Draining || chunk.LiveSlotCount(m_SlotsPerChunk) == 0u) continue;
            count += static_cast<uint32_t>(chunk.FreeSlots.size());
        }
        return count;
    }

    static uint32_t UpdateDrainingChunk(Graphics::VideoMemoryPressure pressure)
    {
        uint32_t activeCount = 0u;
        for (uint32_t index = 0u; index < s_ChunkLifetimes.size(); ++index)
            if (IsChunkActive(index))
                ++activeCount;
        if (activeCount <= 1u)
        {
            ClearDrainingChunks();
            return INVALID_CHUNK_INDEX;
        }

        for (uint32_t index = 0u; index < s_ChunkLifetimes.size(); ++index)
        {
            if (!IsChunkActive(index) || !s_ChunkLifetimes[index].Draining) continue;
            auto& chunk = s_ChunkLifetimes[index];
            if (chunk.PinnedCount > 0u || chunk.IsCompletelyEmpty(m_SlotsPerChunk))
            {
                chunk.Draining = false;
                break;
            }
            const uint32_t live = chunk.LiveSlotCount(m_SlotsPerChunk);
            if (live > CountRelocationTargetFreeSlots(index))
            {
                chunk.Draining = false;
                break;
            }
            return index;
        }

        // Select the sparsest non-full active chunk with no pinned root pages (tail-most on tie).
        uint32_t candidate = INVALID_CHUNK_INDEX;
        uint32_t candidateLive = UINT32_MAX;
        for (uint32_t index = 0u; index < s_ChunkLifetimes.size(); ++index)
        {
            if (!IsChunkActive(index)) continue;
            const auto& chunk = s_ChunkLifetimes[index];
            if (chunk.PinnedCount > 0u) continue;
            const uint32_t live = chunk.LiveSlotCount(m_SlotsPerChunk);
            if (live == 0u) continue;
            if (candidate == INVALID_CHUNK_INDEX || live <= candidateLive)
            {
                candidate = index;
                candidateLive = live;
            }
        }
        if (candidate == INVALID_CHUNK_INDEX || candidateLive >= m_SlotsPerChunk)
            return INVALID_CHUNK_INDEX;

        const uint32_t margin = (pressure == Graphics::VideoMemoryPressure::OverBudget)
            ? 0u : (m_SlotsPerChunk * kCompactionMarginChunks);
        const uint64_t pendingDemand = std::min<uint64_t>(
            s_ActiveBudget.MaxPendingPages, static_cast<uint64_t>(m_PendingPageCount) + m_PagesToLoad.size());
        const uint64_t requiredFree = static_cast<uint64_t>(candidateLive) + margin + pendingDemand;
        if (CountRelocationTargetFreeSlots(candidate) < requiredFree)
            return INVALID_CHUNK_INDEX;

        s_ChunkLifetimes[candidate].Draining = true;
        return candidate;
    }

    static void LogChunkStats(const wchar_t* tag)
    {
        Utility::Printf(L"GeometryStreaming: %ls allocated=%llu MB, freeSlots=%zu\n",
            tag, s_AllocatedBytes >> 20, s_FreeSlotCount);
    }

    static bool AllocateChunk()
    {
        uint32_t index = 0;
        while (index < m_GeometryChunksGPU.size() &&
            (m_GeometryChunksGPU[index].GetResource() || s_ChunkLifetimes[index].Fence)) ++index;
        const bool newSlot = index == m_GeometryChunksGPU.size();
        if (newSlot)
        {
            const uint32_t descriptor = Renderer::AllocateGeometryDescriptor();
            if (descriptor == INVALID_CHUNK_INDEX) return false;
            m_GeometryChunksGPU.emplace_back();
            s_ChunkLifetimes.emplace_back();
            s_ChunkLifetimes.back().Descriptor = descriptor;
        }
        auto& chunk = m_GeometryChunksGPU[index];
        const HRESULT result = chunk.TryCreate(L"Geometry Chunk", s_ActiveBudget.ChunkSizeBytes / 4, 4, nullptr, GpuMemoryPool::VgGeometryChunks);
        if (FAILED(result))
        {
            if (result != s_LastAllocationResult)
                Utility::Printf("GeometryStreaming: chunk allocation failed (0x%08X)\n", result);
            s_LastAllocationResult = result;
            if (newSlot)
            {
                Renderer::FreeGeometryDescriptor(s_ChunkLifetimes.back().Descriptor);
                s_ChunkLifetimes.pop_back();
                m_GeometryChunksGPU.pop_back();
            }
            return false;
        }
        s_LastAllocationResult = S_OK;
        auto& lifetime = s_ChunkLifetimes[index];
        lifetime.EmptySince = Clock::now();
        lifetime.PinnedCount = 0u;
        lifetime.Draining = false;
        Graphics::g_Device->CopyDescriptorsSimple(1, Renderer::s_TextureHeap[lifetime.Descriptor],
            chunk.GetSRV(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        s_AllocatedBytes += s_ActiveBudget.ChunkSizeBytes;
        lifetime.FreeSlots.resize(m_SlotsPerChunk);
        for (uint32_t i = 0u; i < m_SlotsPerChunk; ++i)
            lifetime.FreeSlots[i] = m_SlotsPerChunk - 1u - i;
        lifetime.SlotOwners.assign(m_SlotsPerChunk, UINT32_MAX);
        s_FreeSlotCount += m_SlotsPerChunk;
        LogChunkStats(L"allocated chunk");
        return true;
    }

    static bool EnsureFreeSlots(uint32_t requiredSlots, bool allowAllocate = true)
    {
        while (s_FreeSlotCount < requiredSlots)
            if (!allowAllocate || !AllocateChunk()) return false;
        return true;
    }

    // IO reserves capacity by count; never retire slots needed by pending uploads.
    static void ReleaseEmptyChunks(Clock::time_point now, Graphics::VideoMemoryPressure pressure)
    {
        // Spread retired resource destruction across frames (at most one per frame).
        for (auto& lifetime : s_ChunkLifetimes)
        {
            if (lifetime.Fence && Graphics::g_CommandManager.IsFenceComplete(lifetime.Fence))
            {
                lifetime.RetiredChunk.Reset();
                lifetime.Fence = 0u;
                s_AllocatedBytes -= s_ActiveBudget.ChunkSizeBytes;
                LogChunkStats(L"released chunk");
                break;
            }
        }

        const auto retireDelay = (pressure == Graphics::VideoMemoryPressure::OverBudget)
            ? std::chrono::seconds(0)
            : (pressure == Graphics::VideoMemoryPressure::Tight ? std::chrono::seconds(1) : std::chrono::seconds(5));

        // Retire tail-most completely empty chunk first (at most one per frame).
        for (size_t i = m_GeometryChunksGPU.size(); i-- > 0u;)
        {
            if (!IsChunkActive(static_cast<uint32_t>(i))) continue;
            auto& lifetime = s_ChunkLifetimes[i];
            if (!lifetime.IsCompletelyEmpty(m_SlotsPerChunk) ||
                lifetime.PinnedCount > 0u ||
                (retireDelay.count() > 0 && now - lifetime.EmptySince < retireDelay) ||
                s_FreeSlotCount < static_cast<size_t>(m_SlotsPerChunk) + m_PendingPageCount) continue;
            s_FreeSlotCount -= m_SlotsPerChunk;
            lifetime.FreeSlots.clear();
            lifetime.SlotOwners.clear();
            lifetime.Draining = false;
            // All geometry consumers and address updates use the graphics queue.
            lifetime.Fence = Graphics::g_CommandManager.GetGraphicsQueue().IncrementFence();
            m_GeometryChunksGPU[i].DetachForDeferredRelease(lifetime.RetiredChunk);
            m_GeometryChunksGPU[i].Destroy();
            break;
        }
    }

    static IORequest MakePageReadRequest(const Model& model, uint32_t pageIndex)
    {
        IORequest req{};
        req.PageIdx = pageIndex;
        req.CompressionType = model.m_GeometryCompressionType;
        req.FileOffset = model.m_GeometryBlobOffsetInFile;
        if (req.CompressionType == Renderer::kGeometryCompressionLZ4)
        {
            const auto& info = model.m_PageCompressionInfos[pageIndex];
            req.FileOffset += info.CompressedOffset;
            req.CompressedSize = info.CompressedSize;
        }
        else
        {
            req.FileOffset += uint64_t(pageIndex) * Renderer::kPageSizeInBytes;
            req.CompressedSize = Renderer::kPageSizeInBytes;
        }
        return req;
    }
    struct EventHandle
    {
        HANDLE Handle = nullptr;

        ~EventHandle()
        {
            if (Handle != nullptr)
                CloseHandle(Handle);
        }

        EventHandle() = default;
        EventHandle(const EventHandle&) = delete;
        EventHandle& operator=(const EventHandle&) = delete;
        EventHandle(EventHandle&& other) noexcept : Handle(other.Handle) { other.Handle = nullptr; }

        bool EnsureCreated()
        {
            if (Handle == nullptr)
                Handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            return Handle != nullptr;
        }
    };

    struct OverlappedPageFile
    {
        HANDLE Handle = INVALID_HANDLE_VALUE;
        uint64_t FileSize = 0;

        ~OverlappedPageFile() { Close(); }

        OverlappedPageFile() = default;
        OverlappedPageFile(const OverlappedPageFile&) = delete;
        OverlappedPageFile& operator=(const OverlappedPageFile&) = delete;

        bool Open(const std::wstring& path)
        {
            Close();
            HANDLE handle = CreateFileW(
                path.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS | FILE_FLAG_OVERLAPPED,
                nullptr);
            if (handle == INVALID_HANDLE_VALUE)
                return false;

            LARGE_INTEGER sizeLi = {};
            if (!GetFileSizeEx(handle, &sizeLi) || sizeLi.QuadPart < 0)
            {
                CloseHandle(handle);
                return false;
            }
            Handle = handle;
            FileSize = static_cast<uint64_t>(sizeLi.QuadPart);
            return true;
        }

        void Close()
        {
            if (Handle != INVALID_HANDLE_VALUE)
            {
                CloseHandle(Handle);
                Handle = INVALID_HANDLE_VALUE;
            }
            FileSize = 0;
        }

        bool ReadExact(uint64_t offset, void* destination, uint32_t byteCount, HANDLE ioEvent) const
        {
            if (Handle == INVALID_HANDLE_VALUE || ioEvent == nullptr)
                return false;
            if (offset > FileSize || byteCount > FileSize - offset)
                return false;

            uint8_t* cursor = static_cast<uint8_t*>(destination);
            uint64_t currentOffset = offset;
            uint32_t remaining = byteCount;
            while (remaining > 0)
            {
                if (!ResetEvent(ioEvent))
                    return false;

                OVERLAPPED overlapped = {};
                overlapped.Offset = static_cast<DWORD>(currentOffset & 0xFFFFFFFFull);
                overlapped.OffsetHigh = static_cast<DWORD>(currentOffset >> 32u);
                overlapped.hEvent = ioEvent;

                DWORD bytesRead = 0;
                if (!ReadFile(Handle, cursor, remaining, &bytesRead, &overlapped))
                {
                    if (GetLastError() != ERROR_IO_PENDING)
                        return false;
                    if (!GetOverlappedResult(Handle, &overlapped, &bytesRead, TRUE))
                        return false;
                }
                if (bytesRead == 0)
                    return false;

                cursor += bytesRead;
                currentOffset += bytesRead;
                remaining -= bytesRead;
            }
            return true;
        }
    };

    static bool ReadAndDecodePage(const OverlappedPageFile& file, HANDLE ioEvent,
        std::vector<char>& compressedScratch, const IORequest& req, std::vector<uint8_t>& data)
    {
        if (req.CompressedSize == 0)
            return false;
        if (data.size() != Renderer::kPageSizeInBytes)
            data.resize(Renderer::kPageSizeInBytes);
        const bool compressed = req.CompressionType == Renderer::kGeometryCompressionLZ4;
        if (!compressed && req.CompressedSize != data.size())
            return false;
        if (compressed && compressedScratch.size() < req.CompressedSize)
            compressedScratch.resize(req.CompressedSize);
        void* destination = compressed ? static_cast<void*>(compressedScratch.data()) : static_cast<void*>(data.data());
        if (!file.ReadExact(req.FileOffset, destination, req.CompressedSize, ioEvent))
            return false;
        return !compressed || LZ4_decompress_safe(compressedScratch.data(),
            reinterpret_cast<char*>(data.data()), static_cast<int>(req.CompressedSize),
            static_cast<int>(data.size())) == static_cast<int>(data.size());
    }

    // Standalone reader used for synchronous root-page pinning.
    struct PageReader
    {
        OverlappedPageFile File;
        EventHandle IoEvent;
        std::vector<char> CompressedScratch;

        bool Open(const std::wstring& path)
        {
            return IoEvent.EnsureCreated() && File.Open(path);
        }

        bool Read(const IORequest& req, std::vector<uint8_t>& data)
        {
            return ReadAndDecodePage(File, IoEvent.Handle, CompressedScratch, req, data);
        }
    };

    // Lifecycle and submissions belong to the main thread. Workers only exchange values.
    class PageIO
    {
    public:
        ~PageIO() { Stop(); }

        bool Start(const std::wstring& path, uint32_t count)
        {
            assert(m_Workers.empty());
            if (!m_File.Open(path))
            {
                Utility::Printf(L"GeometryStreaming: cannot open %ls\n", path.c_str());
                return false;
            }
            m_Workers.resize(count); // Stable addresses before any thread starts.
            for (auto& worker : m_Workers)
                if (!worker.IoEvent.EnsureCreated())
                {
                    Utility::Printf("GeometryStreaming: cannot create IO event\n");
                    Stop();
                    return false;
                }
            m_Stopping = false;
            try
            {
                for (auto& worker : m_Workers)
                    worker.Thread = std::thread([this, ptr = &worker] { WorkerLoop(*ptr); });
            }
            catch (const std::system_error& error)
            {
                Utility::Printf("GeometryStreaming: cannot start IO workers: %s\n", error.what());
                Stop();
                return false;
            }
            return true;
        }

        void Stop()
        {
            {
                std::lock_guard<std::mutex> lock(m_RequestMutex);
                m_Stopping = true;
                m_Requests.clear();
            }
            m_WorkAvailable.notify_all();
            for (auto& worker : m_Workers)
                if (worker.Thread.joinable()) worker.Thread.join();
            m_Workers.clear();
            m_File.Close();
            m_Completed.clear(); // No producers remain; discard old-model results.
            m_FreeBuffers.clear();
        }

        void Enqueue(IORequest request)
        {
            {
                std::lock_guard<std::mutex> lock(m_RequestMutex);
                assert(!m_Stopping);
                m_Requests.push_back(request);
            }
            m_WorkAvailable.notify_one();
        }

        bool TryPopCompleted(LoadedPage& result)
        {
            std::lock_guard<std::mutex> lock(m_CompletedMutex);
            if (m_Completed.empty()) return false;
            result = std::move(m_Completed.front());
            m_Completed.pop_front();
            return true;
        }

        void RecycleBuffers(std::vector<std::vector<uint8_t>>& buffers)
        {
            if (buffers.empty()) return;
            {
                std::lock_guard<std::mutex> lock(m_CompletedMutex);
                for (auto& buffer : buffers)
                    if (buffer.size() == Renderer::kPageSizeInBytes && m_FreeBuffers.size() < s_ActiveBudget.MaxPendingPages)
                        m_FreeBuffers.push_back(std::move(buffer));
            }
            buffers.clear();
        }

        // The same lock guards worker dequeue: returned requests have not started IO.
        std::deque<IORequest> TakeQueued()
        {
            std::lock_guard<std::mutex> lock(m_RequestMutex);
            std::deque<IORequest> queued;
            queued.swap(m_Requests);
            return queued;
        }

    private:
        struct Worker
        {
            EventHandle IoEvent;
            std::vector<char> CompressedScratch;
            std::thread Thread;
        };

        std::vector<uint8_t> AcquireBuffer()
        {
            {
                std::lock_guard<std::mutex> lock(m_CompletedMutex);
                if (!m_FreeBuffers.empty())
                {
                    auto buffer = std::move(m_FreeBuffers.back());
                    m_FreeBuffers.pop_back();
                    return buffer;
                }
            }
            return std::vector<uint8_t>(Renderer::kPageSizeInBytes);
        }

        void WorkerLoop(Worker& worker)
        {
            for (;;)
            {
                IORequest request;
                {
                    std::unique_lock<std::mutex> lock(m_RequestMutex);
                    m_WorkAvailable.wait(lock, [this] { return m_Stopping || !m_Requests.empty(); });
                    if (m_Stopping) return;
                    request = m_Requests.front();
                    m_Requests.pop_front();
                }
                LoadedPage result{request.PageIdx, AcquireBuffer(), false};
                result.Success = ReadAndDecodePage(m_File, worker.IoEvent.Handle, worker.CompressedScratch, request, result.Data);
                std::vector<uint8_t> discarded;
                if (!result.Success)
                {
                    Utility::Printf("GeometryStreaming: read/decode failed: page %u\n", request.PageIdx);
                    discarded = std::move(result.Data);
                }
                {
                    std::lock_guard<std::mutex> lock(m_CompletedMutex);
                    if (discarded.size() == Renderer::kPageSizeInBytes && m_FreeBuffers.size() < s_ActiveBudget.MaxPendingPages)
                        m_FreeBuffers.push_back(std::move(discarded));
                    m_Completed.push_back(std::move(result));
                }
            }
        }

        OverlappedPageFile m_File;
        std::vector<Worker> m_Workers;
        std::deque<IORequest> m_Requests;
        std::deque<LoadedPage> m_Completed;
        std::vector<std::vector<uint8_t>> m_FreeBuffers;
        std::mutex m_RequestMutex, m_CompletedMutex;
        std::condition_variable m_WorkAvailable;
        bool m_Stopping = true;
    };

    static PageIO s_IO;

    static void ApplyRequestFeedback(const Model& model, const uint32_t* words,
        bool hasMainCull, uint32_t frameIndex)
    {
        if (hasMainCull || m_ActiveGroupsDirty)
        {
            size_t write = 0;
            for (const ActiveGroupRequest entry : m_ActiveRequestGroups)
            {
                if (hasMainCull)
                    m_GroupRequests[entry.Group] &= GEOMETRY_REQUEST_SHADOW;
                if (m_GroupRequests[entry.Group] != 0)
                    m_ActiveRequestGroups[write++] = entry;
            }
            m_ActiveRequestGroups.resize(write);
            m_ActiveGroupsDirty = false;
        }

        const uint32_t wordCount = RequestWordCount(m_GroupCount);
        auto processWord = [&](uint32_t wordIndex, uint32_t word)
        {
            while (word != 0u)
            {
                const unsigned long bit = SimdPlatform::BitScanForward32(word);
                const uint32_t shift = bit & ~1u;
                const uint32_t group = wordIndex * GEOMETRY_REQUEST_GROUPS_PER_WORD + shift / 2u;
                const uint8_t mask = uint8_t((word >> shift) & GEOMETRY_REQUEST_MASK);
                word &= ~(GEOMETRY_REQUEST_MASK << shift);
                if (group >= m_GroupCount) continue; // Padding in the last word.
                const uint32_t page = model.m_GroupMetadatas[group].PageIndex;
                m_PageTableCPU[page].LastUsedFrame = frameIndex;
                const uint8_t prev = m_GroupRequests[group];
                uint8_t next = uint8_t(prev | mask);
                if (m_PageTableCPU[page].ChunkIndex != INVALID_CHUNK_INDEX)
                    next &= GEOMETRY_REQUEST_MAIN;
                m_GroupRequests[group] = next;
                if (prev == 0 && next != 0)
                    m_ActiveRequestGroups.push_back({group, page});
                else if (prev != 0 && next == 0)
                    m_ActiveGroupsDirty = true;
            }
        };

        uint32_t wordIndex = 0u;
        for (; wordIndex + 1u < wordCount; wordIndex += 2u)
        {
            const uint32_t w0 = words[wordIndex];
            const uint32_t w1 = words[wordIndex + 1u];
            if ((static_cast<uint64_t>(w0) | (static_cast<uint64_t>(w1) << 32)) == 0ull)
                continue;
            if (w0 != 0u)
                processWord(wordIndex, w0);
            if (w1 != 0u)
                processWord(wordIndex + 1u, w1);
        }
        if (wordIndex < wordCount && words[wordIndex] != 0u)
            processWord(wordIndex, words[wordIndex]);
    }

    static void RebuildPendingPages()
    {
        for (const auto& request : s_IO.TakeQueued())
        {
            m_PageTableCPU[request.PageIdx].IsLoading = false;
            --m_PendingPageCount;
        }
        for (uint32_t page : m_ActivePriorityPages)
        {
            m_PagePriorities[page] = 0;
            m_PageRequestCounts[page] = 0u;
        }
        m_ActivePriorityPages.clear();

        size_t write = 0;
        for (const ActiveGroupRequest entry : m_ActiveRequestGroups)
        {
            const uint8_t req = m_GroupRequests[entry.Group];
            if (req == 0) continue;
            m_ActiveRequestGroups[write++] = entry;
            const uint8_t prevPriority = m_PagePriorities[entry.Page];
            if (prevPriority == 0)
                m_ActivePriorityPages.push_back(entry.Page);
            if (req > prevPriority)
                m_PagePriorities[entry.Page] = req;
            ++m_PageRequestCounts[entry.Page];
        }
        m_ActiveRequestGroups.resize(write);
        m_ActiveGroupsDirty = false;

        m_PendingSortScratch.clear();
        for (uint32_t page : m_ActivePriorityPages)
        {
            if (!m_PageTableCPU[page].IsLoading &&
                m_PageTableCPU[page].ChunkIndex == INVALID_CHUNK_INDEX)
            {
                if (m_PageMaxError[page] >= FLT_MAX * 0.5f)
                {
                    m_PageSortScores[page] = FLT_MAX;
                }
                else
                {
                    float dist = 1.0f;
                    if (s_HasCameraPos && page < m_PageWorldSpheres.size() && m_PageWorldSpheres[page].w >= 0.0f)
                    {
                        const DirectX::XMFLOAT4& sp = m_PageWorldSpheres[page];
                        const float dx = s_CameraPos.x - sp.x;
                        const float dy = s_CameraPos.y - sp.y;
                        const float dz = s_CameraPos.z - sp.z;
                        dist = std::max(0.5f, std::sqrt(dx * dx + dy * dy + dz * dz) - sp.w);
                    }
                    const float multiBoost = 1.0f + 0.15f * static_cast<float>(std::min(m_PageRequestCounts[page], 8u));
                    m_PageSortScores[page] = (m_PageMaxError[page] / dist) * multiBoost;
                }
                m_PendingSortScratch.push_back(page);
            }
        }
        std::sort(m_PendingSortScratch.begin(), m_PendingSortScratch.end(), [](uint32_t a, uint32_t b) {
            if (m_PagePriorities[a] != m_PagePriorities[b])
                return m_PagePriorities[a] > m_PagePriorities[b];
            if (m_PageSortScores[a] != m_PageSortScores[b])
                return m_PageSortScores[a] > m_PageSortScores[b];
            return a < b;
        });
        m_PagesToLoad.assign(m_PendingSortScratch.begin(), m_PendingSortScratch.end());
    }

    static bool TrySchedulePage(const Model& model, uint32_t pageIndex,
        Graphics::VideoMemoryPressure pressure = Graphics::VideoMemoryPressure::Ample)
    {
        // Reserve capacity by count, including completed pages awaiting upload.
        const bool withinHardCap = (s_ActiveBudget.HardBudgetBytes == 0) ||
            (s_AllocatedBytes + s_ActiveBudget.ChunkSizeBytes <= s_ActiveBudget.HardBudgetBytes);
        const bool allowGrow = (pressure == Graphics::VideoMemoryPressure::Ample) && withinHardCap;
        if (m_PendingPageCount >= s_ActiveBudget.MaxPendingPages || !EnsureFreeSlots(m_PendingPageCount + 1, allowGrow))
            return false;
        s_IO.Enqueue(MakePageReadRequest(model, pageIndex));
        m_PageTableCPU[pageIndex].IsLoading = true;
        ++m_PendingPageCount;
        return true;
    }

    static void InstallPage(GraphicsContext& gfx, const Model& model,
        uint32_t pageIndex, const std::vector<uint8_t>& data, uint32_t frameIndex)
    {
        uint32_t chunkIndex = FindAllocationChunk(/*excludeDraining=*/true);
        if (chunkIndex == INVALID_CHUNK_INDEX)
        {
            ClearDrainingChunks();
            chunkIndex = FindAllocationChunk(/*excludeDraining=*/false);
        }
        assert(chunkIndex != INVALID_CHUNK_INDEX);
        auto& chunk = s_ChunkLifetimes[chunkIndex];
        const uint32_t slotIndex = chunk.FreeSlots.back();
        chunk.FreeSlots.pop_back();
        --s_FreeSlotCount;
        chunk.SlotOwners[slotIndex] = pageIndex;
        const uint32_t offset = slotIndex * Renderer::kPageSizeInBytes;
        gfx.WriteBuffer(m_GeometryChunksGPU[chunkIndex], offset, data.data(), data.size());
        for (uint32_t id : model.GetPageGroups(pageIndex))
        {
            const uint8_t prev = m_GroupRequests[id];
            m_GroupRequests[id] &= GEOMETRY_REQUEST_MAIN;
            if (prev != 0 && m_GroupRequests[id] == 0)
                m_ActiveGroupsDirty = true;
            m_GroupDataLocations[id] = {s_ChunkLifetimes[chunkIndex].Descriptor, offset + model.m_GroupMetadatas[id].OffsetInPage};
            m_DirtyGroupIndices.push_back(id);
        }
        auto& residency = m_PageTableCPU[pageIndex];
        chunk.EmptySince = {};
        residency.LastUsedFrame = frameIndex;
        residency.ChunkIndex = chunkIndex;
        residency.SlotIndex = slotIndex;
        residency.ResidentIndex = static_cast<uint32_t>(m_ResidentPages.size());
        m_ResidentPages.push_back(pageIndex);
    }

    static void RelocateDrainingPages(GraphicsContext& gfx, const Model& model,
        uint32_t drainingChunk, Clock::time_point now)
    {
        if (drainingChunk == INVALID_CHUNK_INDEX)
            return;

        auto& srcLifetime = s_ChunkLifetimes[drainingChunk];
        uint32_t relocated = 0u;
        for (uint32_t srcSlot = 0u;
             srcSlot < srcLifetime.SlotOwners.size() && relocated < kMaxRelocatedPagesPerFrame;
             ++srcSlot)
        {
            const uint32_t pageIndex = srcLifetime.SlotOwners[srcSlot];
            if (pageIndex == UINT32_MAX) continue;
            auto& page = m_PageTableCPU[pageIndex];
            assert(!page.IsPinned && page.ChunkIndex == drainingChunk && page.SlotIndex == srcSlot);

            const uint32_t dstChunk = FindAllocationChunk(/*excludeDraining=*/true, /*excludeEmpty=*/true);
            if (dstChunk == INVALID_CHUNK_INDEX)
                break;

            auto& dstLifetime = s_ChunkLifetimes[dstChunk];
            const uint32_t dstSlot = dstLifetime.FreeSlots.back();
            dstLifetime.FreeSlots.pop_back();
            dstLifetime.SlotOwners[dstSlot] = pageIndex;
            dstLifetime.EmptySince = {};

            const uint32_t srcOffset = srcSlot * Renderer::kPageSizeInBytes;
            const uint32_t dstOffset = dstSlot * Renderer::kPageSizeInBytes;
            gfx.TransitionResource(m_GeometryChunksGPU[drainingChunk], D3D12_RESOURCE_STATE_COPY_SOURCE);
            gfx.CopyBufferRegion(m_GeometryChunksGPU[dstChunk], dstOffset,
                m_GeometryChunksGPU[drainingChunk], srcOffset, Renderer::kPageSizeInBytes);

            for (uint32_t id : model.GetPageGroups(pageIndex))
            {
                m_GroupDataLocations[id] = { dstLifetime.Descriptor, dstOffset + model.m_GroupMetadatas[id].OffsetInPage };
                m_DirtyGroupIndices.push_back(id);
            }

            page.ChunkIndex = dstChunk;
            page.SlotIndex = dstSlot;

            srcLifetime.SlotOwners[srcSlot] = UINT32_MAX;
            srcLifetime.FreeSlots.push_back(srcSlot); // Net s_FreeSlotCount change is 0.
            ++relocated;
        }

        if (srcLifetime.IsCompletelyEmpty(m_SlotsPerChunk))
        {
            srcLifetime.EmptySince = now;
            srcLifetime.Draining = false;
        }
    }

}

void GeometryStreaming::ConfigureChunkBudget(const Graphics::DeviceCaps& caps)
{
    if (caps.IsUMA || caps.Tier == Graphics::FeatureTier::Compatibility)
    {
        const bool veryTight = (caps.LocalBudgetBytes > 0 && caps.LocalBudgetBytes <= 1024ull * 1024ull * 1024ull);
        s_ConfiguredBudget.ChunkSizeBytes = veryTight ? (8u * 1024u * 1024u) : (16u * 1024u * 1024u);
        s_ConfiguredBudget.MaxUploadPagesPerFrame = veryTight ? 16u : 32u;
        s_ConfiguredBudget.MaxPendingPages = veryTight ? 64u : 128u;
        if (veryTight)
        {
            s_ConfiguredBudget.SoftBudgetBytes = 192ull << 20;
            s_ConfiguredBudget.HardBudgetBytes = 256ull << 20;
        }
        else
        {
            s_ConfiguredBudget.SoftBudgetBytes = 384ull << 20;
            s_ConfiguredBudget.HardBudgetBytes = 512ull << 20;
        }
    }
    else
    {
        s_ConfiguredBudget.ChunkSizeBytes = Renderer::kChunkSizeInBytes;
        s_ConfiguredBudget.MaxUploadPagesPerFrame = kMaxUploadPagesPerFrame;
        s_ConfiguredBudget.MaxPendingPages = kMaxPendingPages;
        s_ConfiguredBudget.SoftBudgetBytes = 0;
        s_ConfiguredBudget.HardBudgetBytes = 0;
    }
}

GeometryStreaming::ChunkBudgetConfig GeometryStreaming::GetChunkBudgetConfig()
{
    return s_ConfiguredBudget;
}

uint32_t GeometryStreaming::GetUploadVersion()
{
	return s_UploadVersion;
}

float GeometryStreaming::GetAdaptiveLodScale()
{
    return s_AdaptiveLod ? std::max(std::exp2(s_PressureBias.Bias), s_VgSoftLodScale) : 1.0f;
}

GeometryStreaming::StreamingStats GeometryStreaming::GetStats()
{
    StreamingStats stats{};
    for (uint32_t index = 0u; index < s_ChunkLifetimes.size(); ++index)
    {
        if (IsChunkActive(index))
        {
            ++stats.ActiveChunks;
            stats.CapacitySlots += m_SlotsPerChunk;
            stats.ResidentSlots += s_ChunkLifetimes[index].LiveSlotCount(m_SlotsPerChunk);
        }
        else if (s_ChunkLifetimes[index].Fence != 0u)
        {
            ++stats.FreeingChunks;
        }
    }
    stats.AllocatedBytes = s_AllocatedBytes;
    stats.PendingIoPages = m_PendingPageCount;
    stats.SoftBudgetSlots = static_cast<uint32_t>(s_ActiveBudget.SoftBudgetBytes / Renderer::kPageSizeInBytes);
    stats.HardBudgetSlots = static_cast<uint32_t>(s_ActiveBudget.HardBudgetBytes / Renderer::kPageSizeInBytes);
    stats.QueuedPages = static_cast<uint32_t>(m_PagesToLoad.size());
    stats.EvictablePages = s_EvictablePagesLastFrame;
    stats.EvictedLastFrame = s_EvictedLastFrame;
    stats.EvictedTotal = s_EvictedTotal;
    stats.TargetSoftLodScale = s_TargetSoftLodScale;
    stats.ActualSoftLodScale = s_VgSoftLodScale;
    stats.PressureBiasScale = std::exp2(s_PressureBias.Bias);
    stats.AdaptiveLodScale = GetAdaptiveLodScale();
    return stats;
}

bool GeometryStreaming::Initialize(const Model& model)
{

	const auto& nodes = model.m_Nodes;
	const uint32_t maxGroupSize = static_cast<uint32_t>(model.m_GroupMetadatas.size());
	const uint32_t numPages = static_cast<uint32_t>(model.m_PageMetadatas.size());
	m_GroupCount = maxGroupSize;
	m_HadFreshCull = false;
	std::fill_n(m_ReadbackAllowsEviction, kNumReadbackBuffers, false);

	m_PageTableCPU.assign(numPages, PageResidency{});
	m_ResidentPages.clear();
    m_GroupRequests.assign(m_GroupCount, 0);
    m_ActiveRequestGroups.clear();
    m_ActivePriorityPages.clear();
    m_PendingSortScratch.clear();
    m_ActiveGroupsDirty = false;
    m_RequestMaskHasMainCull = false;
    m_PagePriorities.assign(numPages, 0);
    m_PageMaxError.assign(numPages, 0.0f);
    m_PageWorldSpheres.assign(numPages, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, -1.0f));
    m_PageRequestCounts.assign(numPages, 0u);
    m_PageSortScores.assign(numPages, 0.0f);
    m_PagesToLoad.clear();
    std::fill_n(m_ReadbackHasMainCull, kNumReadbackBuffers, false);

    // Precompute conservative world bounding spheres per page for camera-distance streaming priority.
    if (model.m_SceneGraph && model.m_NumNodes > 0u && !model.m_Meshes.empty() && !nodes.empty())
    {
        std::vector<Math::Matrix4> localWorldMats(model.m_NumNodes, Math::Matrix4(Math::kIdentity));
        std::vector<Math::Matrix4> matStack;
        Math::Matrix4 parent(Math::kIdentity);
        for (uint32_t ni = 0u; ni < model.m_NumNodes; ++ni)
        {
            const GraphNode& gn = model.m_SceneGraph[ni];
            const Math::Matrix4 xform = gn.skeletonRoot ? gn.xform : (parent * gn.xform);
            if (gn.matrixIdx < localWorldMats.size())
                localWorldMats[gn.matrixIdx] = xform;
            if (gn.hasChildren)
            {
                if (gn.hasSibling)
                    matStack.push_back(parent);
                parent = xform;
            }
            else if (!gn.hasSibling)
            {
                if (!matStack.empty())
                {
                    parent = matStack.back();
                    matStack.pop_back();
                }
                else
                {
                    parent = Math::Matrix4(Math::kIdentity);
                }
            }
        }

        std::unordered_map<uint32_t, DirectX::XMFLOAT4> rootWorldSpheres;
        rootWorldSpheres.reserve(model.m_Meshes.size());
        for (const Mesh* mesh : model.m_Meshes)
        {
            if (!mesh)
                continue;
            const Math::Matrix4 wm = (mesh->matrixIdx < localWorldMats.size())
                ? localWorldMats[mesh->matrixIdx]
                : Math::Matrix4(Math::kIdentity);
            const float sX = static_cast<float>(Math::Length(Math::Vector3(wm.GetX())));
            const float sY = static_cast<float>(Math::Length(Math::Vector3(wm.GetY())));
            const float sZ = static_cast<float>(Math::Length(Math::Vector3(wm.GetZ())));
            const float maxScale = std::max({ sX, sY, sZ, 1e-4f });
            for (uint32_t d = 0u; d < mesh->numDraws; ++d)
            {
                const Mesh::Draw& dr = mesh->draw[d];
                const Math::Vector3 localCenter(
                    0.5f * (dr.boundingBoxMin[0] + dr.boundingBoxMax[0]),
                    0.5f * (dr.boundingBoxMin[1] + dr.boundingBoxMax[1]),
                    0.5f * (dr.boundingBoxMin[2] + dr.boundingBoxMax[2]));
                const Math::Vector3 localHalf(
                    0.5f * (dr.boundingBoxMax[0] - dr.boundingBoxMin[0]),
                    0.5f * (dr.boundingBoxMax[1] - dr.boundingBoxMin[1]),
                    0.5f * (dr.boundingBoxMax[2] - dr.boundingBoxMin[2]));
                const Math::Vector3 worldCenter = Math::Vector3(wm * localCenter);
                const float worldRadius = static_cast<float>(Math::Length(localHalf)) * maxScale;
                const DirectX::XMFLOAT4 ws(
                    static_cast<float>(worldCenter.GetX()),
                    static_cast<float>(worldCenter.GetY()),
                    static_cast<float>(worldCenter.GetZ()),
                    worldRadius);
                auto [it, inserted] = rootWorldSpheres.emplace(dr.rootNodeIndex, ws);
                if (!inserted)
                    MergeWorldSphere(it->second, ws);
            }
        }

        std::vector<uint32_t> bvhStack;
        bvhStack.reserve(64);
        const uint32_t nodeLimit = static_cast<uint32_t>(nodes.size());
        for (const auto& [rootNodeIdx, rootSphere] : rootWorldSpheres)
        {
            if (rootNodeIdx >= nodeLimit)
                continue;
            bvhStack.clear();
            bvhStack.push_back(rootNodeIdx);
            while (!bvhStack.empty())
            {
                const uint32_t nIdx = bvhStack.back();
                bvhStack.pop_back();
                if (nIdx >= nodeLimit)
                    continue;
                const Renderer::HierarchyNode& n = nodes[nIdx];
                if (n.Internal.IsGroup == 0u)
                {
                    const uint32_t start = n.Internal.ChildStartIndex;
                    const uint32_t count = n.Internal.ChildCount;
                    for (uint32_t ci = 0u; ci < count; ++ci)
                    {
                        if (start + ci < nodeLimit)
                            bvhStack.push_back(start + ci);
                    }
                }
                else if (n.Leaf.GroupIndex < maxGroupSize)
                {
                    const uint32_t pageIdx = model.m_GroupMetadatas[n.Leaf.GroupIndex].PageIndex;
                    if (pageIdx < numPages)
                        MergeWorldSphere(m_PageWorldSpheres[pageIdx], rootSphere);
                }
            }
        }
    }

    const uint32_t requestWordCount = RequestWordCount(m_GroupCount);
    std::vector<uint32_t> initialRequestMask(requestWordCount, 0u);
	m_GeometryStreamingRequestMaskGPU.Create(L"Geometry Streaming Request Mask", requestWordCount, sizeof(uint32_t), initialRequestMask.data());
	Renderer::SetBindlessResourceDescriptor(UAV_GEOMETRY_STREAMING_REQUEST_MASK_BUFFER, m_GeometryStreamingRequestMaskGPU.GetUAV());

	for (int i = 0; i < kNumReadbackBuffers; ++i)
	{
		m_ReadbackRequestMaskBuffer[i].Create(L"Readback Request Mask Buffer", requestWordCount, sizeof(uint32_t));
		m_FenceValues[i] = 0;
	}

	s_ActiveBudget = s_ConfiguredBudget;
	m_SlotsPerChunk = s_ActiveBudget.ChunkSizeBytes / Renderer::kPageSizeInBytes;
	s_FreeSlotCount = 0;
	m_GeometryChunksGPU.clear();
    s_AllocatedBytes = 0;
    s_LastAllocationResult = S_OK;
    Graphics::VideoMemoryInfo initMemInfo{};
    Graphics::QueryVideoMemoryInfo(initMemInfo);
    s_PressureBias.Reset(initMemInfo);
    s_VgSoftLodScale = 1.0f;
    s_TargetSoftLodScale = 1.0f;
    s_EvictablePagesLastFrame = 0u;
    s_EvictedLastFrame = 0u;
    s_EvictedTotal = 0u;

	uint32_t numNodes = static_cast<uint32_t>(nodes.size());
	m_HierarchyNodesGPU.Create(L"Hierarchy Nodes GPU", numNodes, sizeof(Renderer::HierarchyNode), nodes.data());

	Renderer::SetBindlessResourceDescriptor(
		SRV_HIERARCHY_NODES_BUFFER,
		m_HierarchyNodesGPU.GetSRV()
	);

	uint32_t groupCount = std::max(1u, maxGroupSize);
    // LOD decisions must remain available even while the group's blob is absent.
    std::vector<uint32_t> groupNodeIndices(Math::AlignUp(groupCount, 4u), INVALID_NODE_INDEX);
    for (uint32_t nodeIndex = 0; nodeIndex < numNodes; ++nodeIndex)
    {
        const auto& node = nodes[nodeIndex];
        if (node.Internal.IsGroup && node.Leaf.GroupIndex < maxGroupSize)
        {
            groupNodeIndices[node.Leaf.GroupIndex] = nodeIndex;
            const uint32_t pageIdx = model.m_GroupMetadatas[node.Leaf.GroupIndex].PageIndex;
            if (pageIdx < numPages)
            {
                const float err = node.MaxParrentError;
                if (std::isfinite(err))
                    m_PageMaxError[pageIdx] = std::max(m_PageMaxError[pageIdx], err);
                else if (std::bit_cast<uint32_t>(err) == 0x7f800000u)
                    m_PageMaxError[pageIdx] = FLT_MAX;
            }
        }
    }
    m_GroupNodeIndicesGPU.Create(L"Group Hierarchy Node Indices", groupCount,
        sizeof(uint32_t), groupNodeIndices.data());
    Renderer::SetBindlessResourceDescriptor(SRV_GROUP_NODE_INDICES_BUFFER, m_GroupNodeIndicesGPU.GetSRV());

	// Every model starts nonresident. resize() would preserve addresses from the
	// previous model when switching to a model with the same or fewer groups.
	m_GroupDataLocations.assign(groupCount, { INVALID_CHUNK_INDEX, 0 });
	m_DirtyGroupIndices.clear();
	m_RecycledPageBuffers.clear();
	m_GroupDataLocationGPU.Create(L"Group Data Location GPU", groupCount, sizeof(Renderer::GroupDataLocation));
	GraphicsContext& gfx = GraphicsContext::Begin(L"Initialize Geometry Addresses");
	const auto upload = gfx.ReserveUploadMemory(m_GroupDataLocations.size() * sizeof(Renderer::GroupDataLocation));
	UploadAddressRange(gfx, upload, 0, groupCount, 0);
	gfx.TransitionResource(m_GroupDataLocationGPU, D3D12_RESOURCE_STATE_GENERIC_READ);
	gfx.Finish(true);
	Renderer::SetBindlessResourceDescriptor(
		SRV_GROUP_DATA_LOCATION_BUFFER,
		m_GroupDataLocationGPU.GetSRV()
	);
    const uint32_t workerCount = std::clamp(std::thread::hardware_concurrency(), 4u, 12u);
    Utility::Printf("GeometryStreaming: IO workers=%u\n", workerCount);
    return s_IO.Start(model.m_StreamingFilePath, workerCount);
}

bool GeometryStreaming::PinRootPages(Model* model)
{
    if (!model) return false;
    // LoadModel validates the directory; only check streaming state here.
    if (model->m_PageMetadatas.size() != m_PageTableCPU.size())
    {
        Utility::Printf("Root initialization: invalid page counts\n");
        return false;
    }
    const uint32_t count = model->m_RootPageCount;
    if (!count) return true;
    uint32_t needed = 0;
    for (uint32_t page = 0; page < count; ++page)
        if (!m_PageTableCPU[page].IsPinned) ++needed;
    if (!EnsureFreeSlots(needed))
    {
        Utility::Printf("Root initialization: cannot allocate %u slots\n", needed);
        return false;
    }
    if (!needed) return true;
    assert(m_PendingPageCount == 0);
    PageReader reader;
    if (!reader.Open(model->m_StreamingFilePath)) return false;

    // Bounded upload batches. Never publish the address table until every root is valid.
    constexpr uint32_t batchSize = 16;
    std::vector<uint8_t> bytes(Renderer::kPageSizeInBytes);
    bool success = true;
    for (uint32_t begin = 0; begin < count && success; begin += batchSize)
    {
        GraphicsContext& gfx = GraphicsContext::Begin(L"Pin Root Pages Upload");
        for (uint32_t page = begin; page < std::min(count, begin + batchSize); ++page)
        {
            if (m_PageTableCPU[page].IsPinned) continue;
            const auto req = MakePageReadRequest(*model, page);
            if (!reader.Read(req, bytes))
            {
                Utility::Printf(L"Root initialization: read/decode failed: %ls page %u\n", model->m_StreamingFilePath.c_str(), page);
                success = false;
                break;
            }
            InstallPage(gfx, *model, page, bytes, 0);
            m_PageTableCPU[page].IsPinned = true;
            ++s_ChunkLifetimes[m_PageTableCPU[page].ChunkIndex].PinnedCount;
        }
        for (auto& chunk : m_GeometryChunksGPU)
            if (chunk.GetResource()) gfx.TransitionResource(chunk, D3D12_RESOURCE_STATE_GENERIC_READ);
        gfx.Finish(true); // Also finish and wait on failure before any resource cleanup.
    }
    if (!success) return false; // Initialize tears down the unpublished model after the waits above.
    GraphicsContext& gfx = GraphicsContext::Begin(L"Publish Root Geometry");
    UploadDirtyAddressTable(gfx);
    gfx.Finish(true);
    m_DirtyGroupIndices.clear();
    ++s_UploadVersion;
    Utility::Printf("GeometryStreaming: pinnedRootPages=%u chunkAllocatedBytes=%llu\n", count,
        s_AllocatedBytes);
    LogChunkStats(L"after pinning root pages");
    return true;
}

void GeometryStreaming::Shutdown()
{
    s_IO.Stop();
    m_PendingPageCount = 0;
	m_PagesToLoad.clear();
	m_PendingSortScratch.clear();
    m_GroupRequests.clear();
    m_ActiveRequestGroups.clear();
    m_ActivePriorityPages.clear();
    m_ActiveGroupsDirty = false;
    m_RequestMaskHasMainCull = false;
    m_PagePriorities.clear();
    m_PageMaxError.clear();
    m_PageWorldSpheres.clear();
    m_PageRequestCounts.clear();
    m_PageSortScores.clear();
    s_HasCameraPos = false;
    std::fill_n(m_ReadbackHasMainCull, kNumReadbackBuffers, false);
	m_DirtyGroupIndices.clear();
	m_RecycledPageBuffers.clear();
	m_GroupDataLocations.clear();
	m_PageTableCPU.clear();
	m_ResidentPages.clear();
	s_FreeSlotCount = 0;
	std::fill_n(m_FenceValues, kNumReadbackBuffers, 0ull);
	m_HadFreshCull = false;
	std::fill_n(m_ReadbackAllowsEviction, kNumReadbackBuffers, false);

    for (auto& lifetime : s_ChunkLifetimes)
    {
        if (lifetime.Fence) Graphics::g_CommandManager.WaitForFence(lifetime.Fence);
        lifetime.RetiredChunk.Reset();
        Renderer::FreeGeometryDescriptor(lifetime.Descriptor);
    }
    s_ChunkLifetimes.clear();
    s_AllocatedBytes = 0;
    s_LastAllocationResult = S_OK;
    s_PressureBias.Reset();
    s_VgSoftLodScale = 1.0f;
    s_TargetSoftLodScale = 1.0f;
    s_EvictablePagesLastFrame = 0u;
    s_EvictedLastFrame = 0u;
    s_EvictedTotal = 0u;
	m_HierarchyNodesGPU.Destroy();
    m_GroupNodeIndicesGPU.Destroy();
	for (auto& chunk : m_GeometryChunksGPU)
	{
		chunk.Destroy();
	}
	m_GeometryChunksGPU.clear();

	//m_GroupDataLocationCPU.Destroy();
	m_GroupDataLocationGPU.Destroy();
	m_GeometryStreamingRequestMaskGPU.Destroy();
	for (int i = 0; i < kNumReadbackBuffers; ++i)
	{
		m_ReadbackRequestMaskBuffer[i].Destroy();
	}
}

void GeometryStreaming::SetCameraPosition(const Math::Vector3& cameraPos)
{
    s_CameraPos.x = static_cast<float>(cameraPos.GetX());
    s_CameraPos.y = static_cast<float>(cameraPos.GetY());
    s_CameraPos.z = static_cast<float>(cameraPos.GetZ());
    s_HasCameraPos = true;
}

void GeometryStreaming::NotifyCullFrame()
{
	m_HadFreshCull = true;
}

void GeometryStreaming::Update(uint32_t frameIndex)
{
	if (frameIndex < 1) return; // Avoid reading uninitialized data

	Model* sourceModel = ModelInstanceManager::GetSourceModel();
	if (nullptr == sourceModel) return;

    const Clock::time_point now = Clock::now();
    Graphics::VideoMemoryInfo memInfo{};
    const Graphics::VideoMemoryPressure pressure = Graphics::QueryVideoMemoryPressure(&memInfo);
    s_PressureBias.Update(memInfo, pressure, static_cast<bool>(s_AdaptiveLod), Renderer::IsCullFrozen(),
        6.0f, 0.028f, 0.05f, 0.007f);
    if (s_AdaptiveLod && !Renderer::IsCullFrozen() && s_ActiveBudget.SoftBudgetBytes > 0)
    {
        float targetScale = 1.0f;
        const uint64_t residentBytes = static_cast<uint64_t>(m_ResidentPages.size()) * Renderer::kPageSizeInBytes;
        if (residentBytes > s_ActiveBudget.SoftBudgetBytes)
        {
            const uint64_t span = std::max<uint64_t>(
                s_ActiveBudget.HardBudgetBytes > s_ActiveBudget.SoftBudgetBytes
                    ? (s_ActiveBudget.HardBudgetBytes - s_ActiveBudget.SoftBudgetBytes)
                    : 0ull,
                s_ActiveBudget.ChunkSizeBytes);
            const float ratio = static_cast<float>(residentBytes - s_ActiveBudget.SoftBudgetBytes) / static_cast<float>(span);
            targetScale = std::clamp(1.0f + ratio * 1.75f, 1.0f, 2.75f);
        }
        s_TargetSoftLodScale = targetScale;
        if (s_VgSoftLodScale < targetScale)
            s_VgSoftLodScale += std::min(0.04f, targetScale - s_VgSoftLodScale);
        else
            s_VgSoftLodScale -= std::min(0.015f, s_VgSoftLodScale - targetScale);
    }
    s_EvictedLastFrame = 0u;

	// A frozen/absent main-view cull cannot refresh the pages referenced by
	// its cached visible list. On resume, wait for feedback from a new cull.
    const bool hadMainCull = m_HadFreshCull;
    m_RequestMaskHasMainCull |= hadMainCull;
	const bool canEvict = !Renderer::IsCullFrozen() && hadMainCull;
	m_HadFreshCull = false;
	if (!canEvict)
		std::fill_n(m_ReadbackAllowsEviction, kNumReadbackBuffers, false);
	bool hasEvictionFeedback = false;

	const uint32_t readbackBufferIndex = frameIndex % kNumReadbackBuffers;
    // Ring indices are not chronological when multiple readbacks complete together.
    std::vector<uint32_t> readySlots;
    for (uint32_t slot = 0; slot < kNumReadbackBuffers; ++slot)
        if (m_FenceValues[slot] && Graphics::g_CommandManager.IsFenceComplete(m_FenceValues[slot]))
            readySlots.push_back(slot);
    std::sort(readySlots.begin(), readySlots.end(), [](uint32_t a, uint32_t b) {
        return m_FenceValues[a] < m_FenceValues[b];
    });
	for (uint32_t slot : readySlots)
	{
		m_FenceValues[slot] = 0;
		hasEvictionFeedback |= m_ReadbackAllowsEviction[slot];
		m_ReadbackAllowsEviction[slot] = false;

		uint32_t* requestedGroupsMask = (uint32_t*)m_ReadbackRequestMaskBuffer[slot].Map();
        ApplyRequestFeedback(*sourceModel, requestedGroupsMask, m_ReadbackHasMainCull[slot], frameIndex);

		m_ReadbackRequestMaskBuffer[slot].Unmap();
	}

    if (!readySlots.empty())
    {
        UpdateDrainingChunk(pressure);
        UpdatePageResidency(frameIndex, canEvict && hasEvictionFeedback, pressure, now);
        RebuildPendingPages();
        if (canEvict && hasEvictionFeedback &&
            s_ActiveBudget.HardBudgetBytes > 0 &&
            s_AllocatedBytes >= s_ActiveBudget.HardBudgetBytes &&
            !m_PagesToLoad.empty() &&
            s_FreeSlotCount <= m_PendingPageCount)
        {
            EvictHardCapHeadroom(frameIndex, now);
        }
    }

    SyncMemoryAndAddressTable(frameIndex, pressure, now);
    while (!m_PagesToLoad.empty())
    {
        if (!TrySchedulePage(*sourceModel, m_PagesToLoad.front(), pressure)) break;
        m_PagesToLoad.pop_front();
    }
    ReleaseEmptyChunks(now, pressure); // Give new requests first use of idle capacity.

	if (m_FenceValues[readbackBufferIndex] == 0)
	{
		// Read requests
		GraphicsContext& gfxContext = GraphicsContext::Begin(L"GeometryStreaming Update");

		gfxContext.TransitionResource(m_GeometryStreamingRequestMaskGPU, D3D12_RESOURCE_STATE_COPY_SOURCE);
		//gfxContext.TransitionResource(m_GPURequestBuffer, D3D12_RESOURCE_STATE_COPY_SOURCE);
		gfxContext.CopyBufferRegion(
			m_ReadbackRequestMaskBuffer[readbackBufferIndex], 0,
			m_GeometryStreamingRequestMaskGPU, 0, RequestWordCount(m_GroupCount) * sizeof(uint32_t));

		gfxContext.TransitionResource(m_GeometryStreamingRequestMaskGPU, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		gfxContext.ClearUAV(m_GeometryStreamingRequestMaskGPU,0);

		m_FenceValues[readbackBufferIndex] = gfxContext.Finish();
		m_ReadbackAllowsEviction[readbackBufferIndex] = canEvict;
        m_ReadbackHasMainCull[readbackBufferIndex] = m_RequestMaskHasMainCull;
        m_RequestMaskHasMainCull = false;
	}
}

void GeometryStreaming::SyncMemoryAndAddressTable(uint32_t frameIndex,
    Graphics::VideoMemoryPressure pressure, Clock::time_point now)
{
    Model* sourceModel = ModelInstanceManager::GetSourceModel();
    LoadedPage page;
    bool hasPage = s_IO.TryPopCompleted(page);
    const uint32_t drainingChunk = (sourceModel != nullptr) ? UpdateDrainingChunk(pressure) : INVALID_CHUNK_INDEX;
    if (!hasPage && m_DirtyGroupIndices.empty() && drainingChunk == INVALID_CHUNK_INDEX)
        return;

    // Slot reuse and address publication precede the next draw on the graphics queue.
    GraphicsContext& gfx = GraphicsContext::Begin(L"Streaming Residency Update");
    uint32_t uploadedPages = 0;
    m_RecycledPageBuffers.clear();
    while (hasPage)
    {
        assert(m_PendingPageCount > 0 && m_PageTableCPU[page.PageIndex].IsLoading);
        if (page.Success)
        {
            InstallPage(gfx, *sourceModel, page.PageIndex, page.Data, frameIndex);
            m_RecycledPageBuffers.push_back(std::move(page.Data));
            ++uploadedPages;
        }
        // Failed pages remain nonresident; fresh GPU feedback may request them again.
        m_PageTableCPU[page.PageIndex].IsLoading = false;
        --m_PendingPageCount;
        if (uploadedPages == s_ActiveBudget.MaxUploadPagesPerFrame) break;
        hasPage = s_IO.TryPopCompleted(page);
    }
    s_IO.RecycleBuffers(m_RecycledPageBuffers);
    if (sourceModel != nullptr)
    {
        const uint32_t activeDrainingChunk = (uploadedPages > 0u) ? UpdateDrainingChunk(pressure) : drainingChunk;
        RelocateDrainingPages(gfx, *sourceModel, activeDrainingChunk, now);
    }
    assert(s_FreeSlotCount >= m_PendingPageCount);

	UploadDirtyAddressTable(gfx);

	for (auto& chunk : m_GeometryChunksGPU)
	{
		if (chunk.GetResource()) gfx.TransitionResource(chunk, D3D12_RESOURCE_STATE_GENERIC_READ);
	}
	gfx.Finish();
	m_DirtyGroupIndices.clear();
	if (uploadedPages)
		++s_UploadVersion;
}

namespace GeometryStreaming
{
    static bool CanEvict(const PageResidency& page, uint32_t frame, Graphics::VideoMemoryPressure pressure)
    {
        const uint32_t minSafeAge = TemporalEffects::GetFrameState().sequenceLength + kNumReadbackBuffers;
        const bool inDrainingChunk = (page.ChunkIndex != INVALID_CHUNK_INDEX) &&
            s_ChunkLifetimes[page.ChunkIndex].Draining;
        uint32_t evictAge = std::max(32u, minSafeAge);
        if (pressure == Graphics::VideoMemoryPressure::OverBudget)
            evictAge = minSafeAge;
        else if (pressure == Graphics::VideoMemoryPressure::Tight || inDrainingChunk)
            evictAge = std::max(16u, minSafeAge);
        if (s_ActiveBudget.HardBudgetBytes > 0 && s_AllocatedBytes >= s_ActiveBudget.HardBudgetBytes)
            evictAge = std::min(evictAge, minSafeAge);
        else if (s_ActiveBudget.SoftBudgetBytes > 0 && s_AllocatedBytes >= s_ActiveBudget.SoftBudgetBytes)
            evictAge = std::min(evictAge, std::max(16u, minSafeAge));
        return !page.IsPinned && !page.IsLoading && frame >= page.LastUsedFrame && frame - page.LastUsedFrame > evictAge;
    }

    static void EvictPage(uint32_t pageIndex, Renderer::GroupDataLocation* locations, Clock::time_point now)
    {
        auto& page = m_PageTableCPU[pageIndex];
        for (uint32_t group : ModelInstanceManager::GetSourceModel()->GetPageGroups(pageIndex))
        {
            locations[group] = {INVALID_CHUNK_INDEX, 0};
            m_DirtyGroupIndices.push_back(group);
        }
        auto& chunk = s_ChunkLifetimes[page.ChunkIndex];
        chunk.SlotOwners[page.SlotIndex] = UINT32_MAX;
        chunk.FreeSlots.push_back(page.SlotIndex);
        ++s_FreeSlotCount;
        if (chunk.IsCompletelyEmpty(m_SlotsPerChunk))
        {
            chunk.EmptySince = now;
            chunk.Draining = false;
        }
        const uint32_t resIdx = page.ResidentIndex;
        assert(resIdx < m_ResidentPages.size());
        if (resIdx + 1 < m_ResidentPages.size())
        {
            const uint32_t movedPage = m_ResidentPages.back();
            m_ResidentPages[resIdx] = movedPage;
            m_PageTableCPU[movedPage].ResidentIndex = resIdx;
        }
        m_ResidentPages.pop_back();
        page.ResidentIndex = UINT32_MAX;
        page.ChunkIndex = INVALID_CHUNK_INDEX;
        page.SlotIndex = 0;
        ++s_EvictedLastFrame;
        ++s_EvictedTotal;
    }

    static void UpdatePageResidency(uint32_t currentFrame, bool allowEviction,
        Graphics::VideoMemoryPressure pressure, Clock::time_point now)
    {
        uint32_t evictableCount = 0u;
        for (uint32_t pageIndex : m_ResidentPages)
        {
            if (CanEvict(m_PageTableCPU[pageIndex], currentFrame, pressure))
                ++evictableCount;
        }
        s_EvictablePagesLastFrame = evictableCount;
        if (!allowEviction) return;
        for (size_t i = 0; i < m_ResidentPages.size(); )
        {
            const uint32_t pageIndex = m_ResidentPages[i];
            const auto& page = m_PageTableCPU[pageIndex];
            if (CanEvict(page, currentFrame, pressure))
                EvictPage(pageIndex, m_GroupDataLocations.data(), now);
            else
                ++i;
        }
    }

    static void EvictHardCapHeadroom(uint32_t currentFrame, Clock::time_point now)
    {
        constexpr uint32_t kMinSafetyLag = kNumReadbackBuffers + 1u;
        constexpr uint32_t kHeadroomPages = 16u;
        std::vector<uint32_t> candidates;
        candidates.reserve(m_ResidentPages.size());
        for (uint32_t pageIndex : m_ResidentPages)
        {
            const auto& page = m_PageTableCPU[pageIndex];
            if (page.IsPinned || page.IsLoading)
                continue;
            if (static_cast<uint64_t>(currentFrame) >= page.LastUsedFrame + kMinSafetyLag)
                candidates.push_back(pageIndex);
        }
        if (candidates.empty())
            return;

        // Evict oldest and finest-detail pages first so coarse fallback geometry stays resident.
        std::sort(candidates.begin(), candidates.end(), [](uint32_t a, uint32_t b) {
            const uint64_t frameA = m_PageTableCPU[a].LastUsedFrame;
            const uint64_t frameB = m_PageTableCPU[b].LastUsedFrame;
            if (frameA != frameB)
                return frameA < frameB;
            return m_PageMaxError[a] < m_PageMaxError[b];
        });

        const size_t targetFree = static_cast<size_t>(m_PendingPageCount) + kHeadroomPages;
        uint32_t evicted = 0u;
        for (uint32_t pageIndex : candidates)
        {
            if (evicted >= kHeadroomPages || s_FreeSlotCount >= targetFree)
                break;
            if (m_PageTableCPU[pageIndex].ChunkIndex == INVALID_CHUNK_INDEX)
                continue;
            EvictPage(pageIndex, m_GroupDataLocations.data(), now);
            ++evicted;
        }
    }
}
