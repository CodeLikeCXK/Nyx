#pragma once

#ifdef __cplusplus
#include <cstdint>
#endif

#define INVALID_ID 0xFFFFFFFFu

#define NODE_BYTE_STRIDE 8
#define MESHLET_BYTE_STRIDE 8

#define DAG_CULL_GROUP_SIZE 64
#define MAX_BVH_NODE_CHILDREN_BITS_NUM 3
#define MAX_BVH_NODE_CHILDREN_NUM (1 << MAX_BVH_NODE_CHILDREN_BITS_NUM)
#define MAX_BVH_NODES_PER_GROUP (DAG_CULL_GROUP_SIZE >> MAX_BVH_NODE_CHILDREN_BITS_NUM)

#define MAX_NODES 2 * 1024 * 1024

#ifdef __cplusplus
static_assert(MAX_NODES % MAX_BVH_NODES_PER_GROUP == 0, "MAX_NODES must be aligned to MAX_BVH_NODES_PER_GROUP");
#endif

#define MAX_CANDIDATE_MESHLETS 16 * 1024 * 1024
#define MAX_CANDIDATE_MESHLETS_BATCH (MAX_CANDIDATE_MESHLETS / DAG_CULL_GROUP_SIZE )

#define MAX_VISIBLE_MESHLETS 4 * 1024 * 1024

#define VIS_TRI_BUCKETS_PER_QUEUE 3u
#define VIS_TOTAL_BUCKETS 6u

#ifdef __cplusplus
inline uint32_t GetVisBucketOffset(uint32_t bucket, uint32_t maxVisibleMeshlets)
{
	const uint32_t q = maxVisibleMeshlets >> 3u;
	static constexpr uint32_t kOffsets[VIS_TOTAL_BUCKETS] = { 0u, 1u, 3u, 4u, 5u, 7u };
	return (bucket < VIS_TOTAL_BUCKETS) ? (kOffsets[bucket] * q) : 0u;
}
inline uint32_t GetVisBucketCap(uint32_t bucket, uint32_t maxVisibleMeshlets)
{
	const uint32_t q = maxVisibleMeshlets >> 3u;
	return (bucket == 1u || bucket == 4u) ? (2u * q) : q;
}
inline uint32_t GetVisBucketMaxVerts(uint32_t bucket)
{
	const uint32_t triBin = bucket % VIS_TRI_BUCKETS_PER_QUEUE;
	return (triBin == 0u) ? 96u : ((triBin == 1u) ? 192u : 252u);
}
#else
uint GetVisBucketOffset(uint bucket, uint maxVisibleMeshlets)
{
	const uint q = maxVisibleMeshlets >> 3u;
	if (bucket == 0u) return 0u;
	if (bucket == 1u) return q;
	if (bucket == 2u) return 3u * q;
	if (bucket == 3u) return 4u * q;
	if (bucket == 4u) return 5u * q;
	return 7u * q;
}
uint GetVisBucketCap(uint bucket, uint maxVisibleMeshlets)
{
	const uint q = maxVisibleMeshlets >> 3u;
	return (bucket == 1u || bucket == 4u) ? (2u * q) : q;
}
uint GetVisBucketMaxVerts(uint bucket)
{
	const uint triBin = bucket % VIS_TRI_BUCKETS_PER_QUEUE;
	return (triBin == 0u) ? 96u : ((triBin == 1u) ? 192u : 252u);
}
#endif

struct DrawItem
{
#ifdef __cplusplus
	uint32_t InstanceIndex;
	uint32_t NodeIndex;
#else
	uint InstanceIndex;
	uint NodeIndex;
#endif
};

struct VisibleMeshletPayload
{
#ifdef __cplusplus
	uint32_t InstanceIndex;
	uint32_t GroupIndex : 24;
	uint32_t MeshletIndex : 7;
	uint32_t Padding : 1;
#else
	uint InstanceIndex;
	uint PackedData;

	uint GetGroupIndex()
	{
		return PackedData & 0xFFFFFF; // 24 bits
	}

	uint GetMeshletIndex()
	{
		return (PackedData >> 24) & 0x7F; // 7 bits
	}

	uint PackData(uint groupIndex, uint meshletIndex)
	{
		return (meshletIndex << 24) | (groupIndex & 0xFFFFFF);
	}
#endif
};

struct QueuePassState
{
#ifdef __cplusplus
	uint32_t	MeshletBatchReadOffset;
	uint32_t	CandidateMeshletWriteOffset;
	uint32_t	TotalMeshlets;
	uint32_t	NodeReadOffset;
	uint32_t	NodeWriteOffset;
	uint32_t	NodeCount;
	uint32_t	VisibleMeshletCount;
#else
	uint		MeshletBatchReadOffset;
	uint		CandidateMeshletWriteOffset;
	uint		TotalMeshlets;
	uint		NodeReadOffset;
	uint		NodeWriteOffset;
	uint		NodeCount;
	uint		VisibleMeshletCount;
#endif
};

struct QueueState
{
	QueuePassState PassState[2];
#ifdef __cplusplus
	uint32_t DebugCategoryCounts[4]; // 0=OpaqueSingleSided, 1=AlphaTest, 2=OpaqueTwoSided, 3=Mirrored
	uint32_t DebugTriHistogram[4];   // 0=[1..16], 1=[17..32], 2=[33..64], 3=[65..84]
	uint32_t OverflowCounts[4];      // 0=OpaqueVis, 1=SpecialVis, 2=CandidateGroups, 3=Nodes
	uint32_t BucketCounts[12];       // [passIdx * 6 + bucket], 0..2=Opq(<=32,<=64,<=84), 3..5=Spec
#else
	uint DebugCategoryCounts[4];
	uint DebugTriHistogram[4];
	uint OverflowCounts[4];
	uint BucketCounts[12];
#endif
};

struct GeometryStreamingRequest
{
#ifdef __cplusplus
	union {
		uint32_t PackedData;
		struct {
			uint32_t GroupIndex : 24;
			uint32_t Priority : 8;
		} Fields;
	};
#else
	uint PackedData;
	uint GetGroupIndex()
	{
		return PackedData & 0xFFFFFF; // 24 bits
	}
	uint GetPriority()
	{
		return (PackedData >> 24) & 0xFF; // 8 bits
	}

	uint PackData(uint groupIndex, uint priority)
	{
		return (priority << 24) | (groupIndex & 0xFFFFFF);
	}	
#endif
};

struct GeometryStreamingState
{
#ifdef __cplusplus
	uint32_t NumRequests;
#else
	uint NumRequests;
#endif
};


