#pragma once

#include "../../ThirdParty/cgltf/cgltf.h"
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace glTF
{
	struct Accessor
	{
		enum { kByte, kUnsignedByte, kShort, kUnsignedShort, kSignedInt, kUnsignedInt, kFloat };
		enum { kScalar, kVec2, kVec3, kVec4, kMat2, kMat3, kMat4 };

		const uint8_t* dataPtr;
		uint32_t stride;
		uint32_t count;
		uint16_t componentType;
		uint16_t type;
	};

	struct Primitive
	{
		enum eAttribType { kPosition, kNormal, kTangent, kTexcoord0, kTexcoord1, kColor0, kJoints0, kWeights0, kNumAttribs };
	};

	struct Material
	{
		enum eMaterialTexture { kBaseColor, kMetallicRoughness, kOcclusion, kEmissive, kNormal, kSpecular, kSpecularColor, kNumTextures };
	};

	struct AnimChannel {
		enum ePath { kTranslation, kRotation, kScale, kWeights };
	};

	struct AnimSampler {
		enum eInterpolation { kLinear, kStep, kCatmullRomSpline, kCubicSpline };
	};

	class GltfAsset
	{
	public:
		explicit GltfAsset(const std::wstring& filePath, bool loadBuffers = true);
		~GltfAsset();

		GltfAsset(const GltfAsset&) = delete;
		GltfAsset& operator=(const GltfAsset&) = delete;

		bool IsValid() const { return m_Data != nullptr; }

		bool AcquireBufferView(const cgltf_buffer_view* bv) const;
		void ReleaseBufferView(const cgltf_buffer_view* bv) const;

		struct ScopedMeshoptGuard
		{
			explicit ScopedMeshoptGuard(const GltfAsset& asset) : m_Asset(&asset) {}
			~ScopedMeshoptGuard() { ReleaseAll(); }

			ScopedMeshoptGuard(const ScopedMeshoptGuard&) = delete;
			ScopedMeshoptGuard& operator=(const ScopedMeshoptGuard&) = delete;
			ScopedMeshoptGuard(ScopedMeshoptGuard&& other) noexcept
				: m_Asset(other.m_Asset), m_Views(std::move(other.m_Views))
			{
				other.m_Asset = nullptr;
			}
			ScopedMeshoptGuard& operator=(ScopedMeshoptGuard&& other) noexcept
			{
				if (this != &other)
				{
					ReleaseAll();
					m_Asset = other.m_Asset;
					m_Views = std::move(other.m_Views);
					other.m_Asset = nullptr;
				}
				return *this;
			}

			bool AcquireView(const cgltf_buffer_view* bv);
			bool AcquireAccessor(const cgltf_accessor* acc);
			bool AcquireMesh(const cgltf_mesh* mesh);
			bool AcquireNodeInstancing(const cgltf_node* node);
			void ReleaseAll();

		private:
			const GltfAsset* m_Asset = nullptr;
			std::vector<const cgltf_buffer_view*> m_Views;
		};

		cgltf_data* m_Data = nullptr;
		std::wstring m_BasePath;

		// Helper: convert cgltf enums to legacy-compatible enums
		static uint16_t MapComponentType(cgltf_component_type type);
		static uint16_t MapType(cgltf_type type);
		static Accessor MakeAccessor(const cgltf_accessor* src);

	private:
		bool DecodeSingleMeshoptBufferView(const cgltf_buffer_view& bv, std::vector<uint8_t>& outBuf) const;
		void ClearDecodedMeshoptBufferViews();

		mutable std::mutex m_MeshoptMutex;
		mutable std::vector<std::vector<uint8_t>> m_DecodedBufferViews;
		mutable std::vector<uint32_t> m_DecodedRefCounts;
	};
}
