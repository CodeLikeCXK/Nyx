#define CGLTF_IMPLEMENTATION

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "glTFLoader.h"
#include "Utility.h"

#include "meshoptimizer.h"

namespace
{
	// Use memory-mapped file I/O to avoid heap allocation
	cgltf_result CgltfReadFile(const struct cgltf_memory_options* memory_options, const struct cgltf_file_options* file_options, const char* path, cgltf_size* size, void** data)
	{
		memory_options;file_options;

		std::wstring wpath = Utility::UTF8ToWideString(path);

		HANDLE file = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (file == INVALID_HANDLE_VALUE) return cgltf_result_file_not_found;

		LARGE_INTEGER fileSize;
		if (!GetFileSizeEx(file, &fileSize))
		{
			CloseHandle(file);
			return cgltf_result_io_error;
		}
		if (static_cast<uint64_t>(fileSize.QuadPart) < *size)
		{
			CloseHandle(file);
			return cgltf_result_data_too_short;
		}

		HANDLE mapping = CreateFileMapping(file, NULL, PAGE_READONLY, 0, 0, NULL);
		CloseHandle(file);

		if (mapping == NULL) return cgltf_result_io_error;

		void* ptr = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
		CloseHandle(mapping);

		if (ptr == NULL) return cgltf_result_io_error;

		*size = (cgltf_size)fileSize.QuadPart;
		*data = ptr;

		return cgltf_result_success;
	}

	void CgltfReleaseFile(const struct cgltf_memory_options* memory_options, const struct cgltf_file_options* file_options, void* data, cgltf_size size)
	{
		memory_options;file_options;data;size;
		if (data) UnmapViewOfFile(data);
	}
}

namespace glTF
{
	GltfAsset::GltfAsset(const std::wstring& filePath, bool loadBuffers)
	{
		m_BasePath = Utility::GetBasePath(filePath);
		std::string path = Utility::WideStringToUTF8(filePath);

		cgltf_options options = {};
		options.file.read = CgltfReadFile;
		options.file.release = CgltfReleaseFile;

		cgltf_result result = cgltf_parse_file(&options, path.c_str(), &m_Data);
		if (result != cgltf_result_success) return;

		if (loadBuffers)
		{
			result = cgltf_load_buffers(&options, m_Data, path.c_str());
			if (result != cgltf_result_success)
			{
				Utility::Printf(L"Error: Could not load glTF buffers for %ls (cgltf result %d).\n", filePath.c_str(), result);
				cgltf_free(m_Data);
				m_Data = nullptr;
				return;
			}
		}

		// Allocate metadata slots only; EXT_meshopt_compression views decode on-demand via AcquireBufferView.
		m_DecodedBufferViews.resize(m_Data->buffer_views_count);
		m_DecodedRefCounts.assign(m_Data->buffer_views_count, 0u);
	}

	GltfAsset::~GltfAsset()
	{
		if (m_Data)
		{
			ClearDecodedMeshoptBufferViews();
			cgltf_free(m_Data);
		}
	}

	bool GltfAsset::DecodeSingleMeshoptBufferView(const cgltf_buffer_view& bufferView, std::vector<uint8_t>& decodedBuffer) const
	{
		const cgltf_meshopt_compression& compression = bufferView.meshopt_compression;
		if (compression.buffer == nullptr || compression.buffer->data == nullptr)
		{
			Utility::Printf("Error: EXT_meshopt_compression buffer is not loaded.\n");
			return false;
		}

		if (compression.offset > compression.buffer->size ||
			compression.size > compression.buffer->size - compression.offset)
		{
			Utility::Printf("Error: EXT_meshopt_compression source range is out of bounds.\n");
			return false;
		}

		if (compression.count == 0 || compression.stride == 0)
		{
			Utility::Printf("Error: EXT_meshopt_compression has invalid count or stride.\n");
			return false;
		}

		if (bufferView.size % compression.stride != 0 || bufferView.size / compression.stride != compression.count)
		{
			Utility::Printf("Error: EXT_meshopt_compression decoded size does not match bufferView size.\n");
			return false;
		}

		decodedBuffer.resize(bufferView.size);

		const unsigned char* source = static_cast<const unsigned char*>(compression.buffer->data) + compression.offset;
		const size_t sourceSize = static_cast<size_t>(compression.size);
		int decodeResult = -1;

		switch (compression.mode)
		{
		case cgltf_meshopt_compression_mode_attributes:
			decodeResult = meshopt_decodeVertexBuffer(
				decodedBuffer.data(),
				static_cast<size_t>(compression.count),
				static_cast<size_t>(compression.stride),
				source,
				sourceSize);
			break;
		case cgltf_meshopt_compression_mode_triangles:
			decodeResult = meshopt_decodeIndexBuffer(
				decodedBuffer.data(),
				static_cast<size_t>(compression.count),
				static_cast<size_t>(compression.stride),
				source,
				sourceSize);
			break;
		case cgltf_meshopt_compression_mode_indices:
			decodeResult = meshopt_decodeIndexSequence(
				decodedBuffer.data(),
				static_cast<size_t>(compression.count),
				static_cast<size_t>(compression.stride),
				source,
				sourceSize);
			break;
		default:
			Utility::Printf("Error: unsupported EXT_meshopt_compression mode.\n");
			return false;
		}

		if (decodeResult != 0)
		{
			Utility::Printf("Error: EXT_meshopt_compression decode failed.\n");
			return false;
		}

		switch (compression.filter)
		{
		case cgltf_meshopt_compression_filter_none:
			break;
		case cgltf_meshopt_compression_filter_octahedral:
			meshopt_decodeFilterOct(
				decodedBuffer.data(),
				static_cast<size_t>(compression.count),
				static_cast<size_t>(compression.stride));
			break;
		case cgltf_meshopt_compression_filter_quaternion:
			meshopt_decodeFilterQuat(
				decodedBuffer.data(),
				static_cast<size_t>(compression.count),
				static_cast<size_t>(compression.stride));
			break;
		case cgltf_meshopt_compression_filter_exponential:
			meshopt_decodeFilterExp(
				decodedBuffer.data(),
				static_cast<size_t>(compression.count),
				static_cast<size_t>(compression.stride));
			break;
		default:
			Utility::Printf("Error: unsupported EXT_meshopt_compression filter.\n");
			return false;
		}

		return true;
	}

	bool GltfAsset::AcquireBufferView(const cgltf_buffer_view* bv) const
	{
		if (bv == nullptr || !bv->has_meshopt_compression || m_Data == nullptr)
			return true;

		const size_t idx = static_cast<size_t>(bv - m_Data->buffer_views);
		if (idx >= m_DecodedBufferViews.size())
			return false;

		{
			std::lock_guard<std::mutex> lock(m_MeshoptMutex);
			if (m_DecodedRefCounts[idx] > 0u)
			{
				++m_DecodedRefCounts[idx];
				return true;
			}
		}

		// Decode outside mutex so parallel workers do not serialize on large scenes.
		std::vector<uint8_t> decoded;
		if (!DecodeSingleMeshoptBufferView(*bv, decoded))
			return false;

		{
			std::lock_guard<std::mutex> lock(m_MeshoptMutex);
			if (m_DecodedRefCounts[idx] == 0u)
			{
				m_DecodedBufferViews[idx] = std::move(decoded);
				const_cast<cgltf_buffer_view*>(bv)->data = m_DecodedBufferViews[idx].data();
			}
			++m_DecodedRefCounts[idx];
		}
		return true;
	}

	void GltfAsset::ReleaseBufferView(const cgltf_buffer_view* bv) const
	{
		if (bv == nullptr || !bv->has_meshopt_compression || m_Data == nullptr)
			return;

		const size_t idx = static_cast<size_t>(bv - m_Data->buffer_views);
		if (idx >= m_DecodedBufferViews.size())
			return;

		std::lock_guard<std::mutex> lock(m_MeshoptMutex);
		if (m_DecodedRefCounts[idx] == 0u)
			return;

		--m_DecodedRefCounts[idx];
		if (m_DecodedRefCounts[idx] == 0u)
		{
			const_cast<cgltf_buffer_view*>(bv)->data = nullptr;
			std::vector<uint8_t>().swap(m_DecodedBufferViews[idx]);
		}
	}

	bool GltfAsset::ScopedMeshoptGuard::AcquireView(const cgltf_buffer_view* bv)
	{
		if (m_Asset == nullptr || bv == nullptr || !bv->has_meshopt_compression)
			return true;

		for (const cgltf_buffer_view* existing : m_Views)
		{
			if (existing == bv)
				return true;
		}

		if (!m_Asset->AcquireBufferView(bv))
			return false;

		m_Views.push_back(bv);
		return true;
	}

	bool GltfAsset::ScopedMeshoptGuard::AcquireAccessor(const cgltf_accessor* acc)
	{
		if (acc == nullptr)
			return true;
		if (!AcquireView(acc->buffer_view))
			return false;
		if (acc->is_sparse)
		{
			if (!AcquireView(acc->sparse.indices_buffer_view))
				return false;
			if (!AcquireView(acc->sparse.values_buffer_view))
				return false;
		}
		return true;
	}

	bool GltfAsset::ScopedMeshoptGuard::AcquireMesh(const cgltf_mesh* mesh)
	{
		if (mesh == nullptr)
			return true;
		for (cgltf_size p = 0; p < mesh->primitives_count; ++p)
		{
			const cgltf_primitive& prim = mesh->primitives[p];
			if (!AcquireAccessor(prim.indices))
				return false;
			for (cgltf_size a = 0; a < prim.attributes_count; ++a)
			{
				if (!AcquireAccessor(prim.attributes[a].data))
					return false;
			}
		}
		return true;
	}

	bool GltfAsset::ScopedMeshoptGuard::AcquireNodeInstancing(const cgltf_node* node)
	{
		if (node == nullptr || !node->has_mesh_gpu_instancing)
			return true;
		for (cgltf_size i = 0; i < node->mesh_gpu_instancing.attributes_count; ++i)
		{
			if (!AcquireAccessor(node->mesh_gpu_instancing.attributes[i].data))
				return false;
		}
		return true;
	}

	void GltfAsset::ScopedMeshoptGuard::ReleaseAll()
	{
		if (m_Asset != nullptr)
		{
			for (const cgltf_buffer_view* bv : m_Views)
				m_Asset->ReleaseBufferView(bv);
		}
		m_Views.clear();
	}

	void GltfAsset::ClearDecodedMeshoptBufferViews()
	{
		std::lock_guard<std::mutex> lock(m_MeshoptMutex);
		if (m_Data != nullptr)
		{
			for (cgltf_size bufferViewIndex = 0; bufferViewIndex < m_Data->buffer_views_count; ++bufferViewIndex)
			{
				cgltf_buffer_view& bufferView = m_Data->buffer_views[bufferViewIndex];
				if (bufferView.has_meshopt_compression)
					bufferView.data = nullptr;
			}
		}

		m_DecodedBufferViews.clear();
		m_DecodedRefCounts.clear();
	}

	uint16_t GltfAsset::MapComponentType(cgltf_component_type type)
	{
		switch (type)
		{
		case cgltf_component_type_r_8:   return Accessor::kByte;
		case cgltf_component_type_r_8u:  return Accessor::kUnsignedByte;
		case cgltf_component_type_r_16:  return Accessor::kShort;
		case cgltf_component_type_r_16u: return Accessor::kUnsignedShort;
		case cgltf_component_type_r_32u: return Accessor::kUnsignedInt;
		case cgltf_component_type_r_32f: return Accessor::kFloat;
		default: return Accessor::kFloat;
		}
	}

	uint16_t GltfAsset::MapType(cgltf_type type)
	{
		switch (type)
		{
		case cgltf_type_scalar: return Accessor::kScalar;
		case cgltf_type_vec2:   return Accessor::kVec2;
		case cgltf_type_vec3:   return Accessor::kVec3;
		case cgltf_type_vec4:   return Accessor::kVec4;
		case cgltf_type_mat2:   return Accessor::kMat2;
		case cgltf_type_mat3:   return Accessor::kMat3;
		case cgltf_type_mat4:   return Accessor::kMat4;
		default: return Accessor::kScalar;
		}
	}

	Accessor GltfAsset::MakeAccessor(const cgltf_accessor* src)
	{
		Accessor dst = {};
		if (!src || !src->buffer_view) return dst;
		const uint8_t* bufferViewData = cgltf_buffer_view_data(src->buffer_view);
		if (bufferViewData == nullptr) return dst;
		dst.dataPtr = bufferViewData + src->offset;
		dst.stride = (uint32_t)src->stride;
		dst.count = (uint32_t)src->count;
		dst.componentType = MapComponentType(src->component_type);
		dst.type = MapType(src->type);
		return dst;
	}
}
