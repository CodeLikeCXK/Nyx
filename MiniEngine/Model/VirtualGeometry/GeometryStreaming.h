#pragma once
#include "GpuBuffer.h"
#include "Renderer.h"
#include "Model.h"
#include "MeshletStructs.h"

namespace Graphics
{
	struct DeviceCaps;
}

namespace GeometryStreaming
{
	struct ChunkBudgetConfig
	{
		uint32_t ChunkSizeBytes = 32u * 1024u * 1024u;
		uint32_t MaxUploadPagesPerFrame = 64u;
		uint32_t MaxPendingPages = 128u;
		uint64_t SoftBudgetBytes = 0;
		uint64_t HardBudgetBytes = 0;
	};

	void ConfigureChunkBudget(const Graphics::DeviceCaps& caps);
	ChunkBudgetConfig GetChunkBudgetConfig();

	extern StructuredBuffer m_HierarchyNodesGPU;
    extern StructuredBuffer m_GroupNodeIndicesGPU;
	// Stable CPU chunk slots; released/retiring entries have no resource.
	extern std::vector<ByteAddressBuffer> m_GeometryChunksGPU;
	extern StructuredBuffer m_GroupDataLocationGPU;
	extern std::vector<Renderer::GroupDataLocation> m_GroupDataLocations;
	extern ByteAddressBuffer m_GeometryStreamingRequestMaskGPU;

	bool Initialize(const Model& model);
	bool PinRootPages(Model* model);
	void Shutdown();

	void Update(uint32_t frameIndex);
	void SetCameraPosition(const Math::Vector3& cameraPos);
	// Called when the main view records a fresh visibility cull.
	void NotifyCullFrame();
	struct StreamingStats
	{
		uint32_t ResidentSlots = 0;
		uint32_t CapacitySlots = 0;
		uint32_t ActiveChunks = 0;
		uint64_t AllocatedBytes = 0;
		uint32_t FreeingChunks = 0;
		uint32_t PendingIoPages = 0;
		uint32_t SoftBudgetSlots = 0;
		uint32_t HardBudgetSlots = 0;
		uint32_t QueuedPages = 0;
		uint32_t EvictablePages = 0;
		uint32_t EvictedLastFrame = 0;
		uint32_t EvictedTotal = 0;
		float TargetSoftLodScale = 1.0f;
		float ActualSoftLodScale = 1.0f;
		float PressureBiasScale = 1.0f;
		float AdaptiveLodScale = 1.0f;
	};

	uint32_t GetUploadVersion();
	float GetAdaptiveLodScale();
	StreamingStats GetStats();
}
