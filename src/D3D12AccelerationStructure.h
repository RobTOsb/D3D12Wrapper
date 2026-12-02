#pragma once

#include "pch.h"

class D3D12Device;
class D3D12CommandList;
class D3D12Resource;
class D3D12Buffer;

struct D3D12BLASGeometryDesc
{
	D3D12_GPU_VIRTUAL_ADDRESS vertexBufferVA = 0;
	uint32_t vertexCount = 0;
	uint32_t vertexStride = 0; // typically sizeof(InterleavedVertex) - only the leading float3 position is read
	D3D12_GPU_VIRTUAL_ADDRESS indexBufferVA = 0;
	uint32_t indexCount = 0;
	DXGI_FORMAT indexFormat = DXGI_FORMAT_R32_UINT;
	bool isOpaque = true;
	bool noDuplicateAnyHit = false;
	D3D12_GPU_VIRTUAL_ADDRESS opacityMicromapArrayVA = 0;
	D3D12_GPU_VIRTUAL_ADDRESS opacityMicromapIndexBufferVA = 0;
};

// A BLAS over one or more geometries (GeometryIndex() in HLSL is the position in the span). Rebuild-only
// (no refit/update) - appropriate for a static scene. Built with compaction allowed, so it can shrink to
// its compacted size after the build.
class D3D12BottomLevelAS
{
public:
	D3D12BottomLevelAS(D3D12Device *device, std::span<const D3D12BLASGeometryDesc> geometries);
	~D3D12BottomLevelAS();

	// geometryDescs_ point into the object itself when they have opacity micromaps.
	D3D12BottomLevelAS(const D3D12BottomLevelAS &) = delete;
	D3D12BottomLevelAS &operator=(const D3D12BottomLevelAS &) = delete;

	// Emits the actual BuildRaytracingAccelerationStructure call. Caller must have already
	// transitioned/barriered the source vertex/index buffers to a readable state. Allocates scratch
	// memory of its own on the first call and keeps it.
	void Build(D3D12CommandList *cmdList);
	// The same with GetScratchSize() bytes of scratch memory the caller owns (256-byte aligned), and
	// the compacted size written as a UINT64 to compactedSizeAddress (8-byte aligned, in a buffer in
	// UAV access) unless it is 0.
	void Build(D3D12CommandList *cmdList, D3D12_GPU_VIRTUAL_ADDRESS scratch, D3D12_GPU_VIRTUAL_ADDRESS compactedSizeAddress);

	// Copies the built BLAS into a new buffer of compactedSize bytes, which it uses from then on.
	// The old one stays alive until ReleaseUncompacted, to be called once the GPU is done copying.
	void Compact(D3D12CommandList *cmdList, uint64_t compactedSize);
	void ReleaseUncompacted();

	uint64_t GetScratchSize() const
	{
		return scratchSize_;
	}

	uint64_t GetResultSize() const
	{
		return resultSize_;
	}

	D3D12_GPU_VIRTUAL_ADDRESS GetGPUVirtualAddress() const;
	// The buffer the BLAS lives in, which Compact replaces.
	D3D12Resource *GetResource() const
	{
		return resultBuffer_.get();
	}

private:
	D3D12Device *device_ = nullptr;
	std::unique_ptr<D3D12Resource> resultBuffer_;
	std::unique_ptr<D3D12Resource> uncompactedBuffer_;
	std::unique_ptr<D3D12Resource> scratchBuffer_;
	uint64_t scratchSize_ = 0;
	uint64_t resultSize_ = 0;
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS Inputs() const;

	std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometryDescs_;
	// Per geometry, read only by the OMM_TRIANGLES ones. Sized once, so the descs' pointers stay valid.
	std::vector<D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC> ommTriangles_;
	std::vector<D3D12_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC> ommLinkages_;
};

class D3D12OpacityMicromapArray
{
public:
	// micromaps: one per OMM, its ByteOffset into data.
	D3D12OpacityMicromapArray(D3D12Device *device,
							  std::span<const uint8_t> data,
							  std::span<const D3D12_RAYTRACING_OPACITY_MICROMAP_DESC> micromaps);
	~D3D12OpacityMicromapArray();

	D3D12OpacityMicromapArray(const D3D12OpacityMicromapArray &) = delete;
	D3D12OpacityMicromapArray &operator=(const D3D12OpacityMicromapArray &) = delete;

	// See D3D12BottomLevelAS::Build.
	void Build(D3D12CommandList *cmdList, D3D12_GPU_VIRTUAL_ADDRESS scratch, D3D12_GPU_VIRTUAL_ADDRESS compactedSizeAddress);
	void Compact(D3D12CommandList *cmdList, uint64_t compactedSize);
	// The uncompacted array and the build inputs, once the GPU is done with them.
	void ReleaseBuildResources();

	uint64_t GetScratchSize() const
	{
		return scratchSize_;
	}

	uint64_t GetResultSize() const
	{
		return resultSize_;
	}

	D3D12_GPU_VIRTUAL_ADDRESS GetGPUVirtualAddress() const;

private:
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS Inputs() const;

	D3D12Device *device_ = nullptr;
	std::unique_ptr<D3D12Resource> resultBuffer_;
	std::unique_ptr<D3D12Resource> uncompactedBuffer_;
	std::unique_ptr<D3D12Buffer> dataBuffer_; // upload heap, the OC1 states
	std::unique_ptr<D3D12Buffer> descBuffer_; // upload heap, D3D12_RAYTRACING_OPACITY_MICROMAP_DESC per OMM
	std::vector<D3D12_RAYTRACING_OPACITY_MICROMAP_HISTOGRAM_ENTRY> histogram_;
	D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_DESC arrayDesc_ = {};
	uint64_t scratchSize_ = 0;
	uint64_t resultSize_ = 0;
};

struct D3D12TLASInstanceDesc
{
	D3D12_GPU_VIRTUAL_ADDRESS blasAddress = 0;
	float transform[3][4] = {}; // row-major 3x4, matches D3D12_RAYTRACING_INSTANCE_DESC::Transform
	uint32_t instanceID = 0; // becomes InstanceID() in HLSL
	uint32_t instanceMask = 0xFF;
	uint32_t hitGroupIndex = 0; // becomes InstanceContributionToHitGroupIndex
	D3D12_RAYTRACING_INSTANCE_FLAGS flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
};

// One TLAS for the whole scene. Rebuild-only (no refit/update).
class D3D12TopLevelAS
{
public:
	D3D12TopLevelAS(D3D12Device *device, std::span<const D3D12TLASInstanceDesc> instances);
	~D3D12TopLevelAS();

	void Build(D3D12CommandList *cmdList); // builds from the instances last given
	// Builds into buffers owned elsewhere, such as render graph transients, sized by the two getters below.
	void Build(D3D12CommandList *cmdList, D3D12_GPU_VIRTUAL_ADDRESS destination, D3D12_GPU_VIRTUAL_ADDRESS scratch);
	uint64_t GetResultSize() const
	{
		return resultSize_;
	}
	uint64_t GetScratchSize() const
	{
		return scratchSize_;
	}

	// Replaces the instances, as many as at creation, for the next Build. They go to the instance
	// buffer of frame frameIndex, one of frameCount, so a build of a frame still on the GPU keeps
	// reading its own.
	void SetInstances(std::span<const D3D12TLASInstanceDesc> instances, uint32_t frameIndex, uint32_t frameCount);

	D3D12_GPU_VIRTUAL_ADDRESS GetGPUVirtualAddress() const;
	D3D12Resource *GetResource() const
	{
		CreateBuffers();
		return resultBuffer_.get();
	}

private:
	std::unique_ptr<D3D12Buffer> CreateInstanceBuffer(std::span<const D3D12TLASInstanceDesc> instances) const;
	// The TLAS's own result and scratch, made on first use so one built only into other buffers has none.
	void CreateBuffers() const;

	D3D12Device *device_ = nullptr;
	uint64_t resultSize_ = 0;
	uint64_t scratchSize_ = 0;
	mutable std::unique_ptr<D3D12Resource> resultBuffer_;
	mutable std::unique_ptr<D3D12Resource> scratchBuffer_;
	std::unique_ptr<D3D12Resource> instanceBuffer_; // upload-heap D3D12_RAYTRACING_INSTANCE_DESC array
	std::vector<std::unique_ptr<D3D12Buffer>> frameInstanceBuffers_; // per frame in flight, made by SetInstances
	D3D12Resource *buildInstances_ = nullptr; // the instance buffer Build reads
	uint32_t instanceCount_ = 0;
};

// A partitioned TLAS (the Raytracing2 preview, D3D12Device::SupportsPartitionedTLAS). Its instances keep fixed
// slots, InstanceIndex() in shaders, each in one partition or in the global partition. A build writes only the
// instances it is given, and the implementation rebuilds only the partitions they are in, so partitions of still
// instances keep their BVHs. The capacities are fixed for its lifetime.
class D3D12PartitionedTLAS
{
public:
	// Up to kOperationsPerFrame builds of one PTLAS per frame in flight, each with an operation block of its own.
	static constexpr uint32_t kOperationsPerFrame = 4;

	D3D12PartitionedTLAS(D3D12Device *device,
						 const D3D12_RTAS_PARTITIONED_TLAS_INPUTS_DESC &inputs,
						 uint32_t framesInFlight);

	// The driver's sizes for a PTLAS with these inputs. Throws if it gives no result size, or if the device is
	// removed by the query (which a driver may do for inputs it refuses, as the call cannot fail).
	static D3D12_RTAS_OPERATION_PREBUILD_INFO Prebuild(D3D12Device *device,
													   const D3D12_RTAS_PARTITIONED_TLAS_INPUTS_DESC &inputs);
	~D3D12PartitionedTLAS();

	D3D12PartitionedTLAS(const D3D12PartitionedTLAS &) = delete;
	D3D12PartitionedTLAS &operator=(const D3D12PartitionedTLAS &) = delete;

	// Applies argCount WRITE_INSTANCE records (D3D12_RTAS_PARTITIONED_TLAS_OPERATION_WRITE_INSTANCE_ARGS, tightly
	// packed, 8-byte aligned) at args: to an empty PTLAS when initial, else to the PTLAS as last built, in place.
	// frame counts frames (not frame in flight indices), whose GPU work is done framesInFlight frames later. The args
	// need shader resource access at the build sync (an upload heap buffer has it), the scratch
	// GetScratchSize() bytes, 256-byte aligned, that no other build is using. Follow with a barrier on the PTLAS
	// before tracing it.
	void WriteInstances(D3D12CommandList *cmdList,
						uint64_t frame,
						D3D12_GPU_VIRTUAL_ADDRESS args,
						uint32_t argCount,
						D3D12_GPU_VIRTUAL_ADDRESS scratch,
						bool initial);

	// Applies the operations a shader wrote (D3D12_RTAS_PARTITIONED_TLAS_OPERATION, at most one of each type) to the
	// PTLAS as last built, in place: opCount is the address of their UINT count, ops of the first. Both need shader
	// resource access at the build sync, as do the arguments the operations point at; the scratch as WriteInstances.
	void ApplyOperations(D3D12CommandList *cmdList,
						 D3D12_GPU_VIRTUAL_ADDRESS opCount,
						 D3D12_GPU_VIRTUAL_ADDRESS ops,
						 D3D12_GPU_VIRTUAL_ADDRESS scratch);

	uint64_t GetResultSize() const
	{
		return resultSize_;
	}

	uint64_t GetScratchSize() const
	{
		return scratchSize_;
	}

	D3D12_GPU_VIRTUAL_ADDRESS GetGPUVirtualAddress() const;
	D3D12Resource *GetResource() const
	{
		return resultBuffer_.get();
	}

private:
	// One build's operation count (a UINT, padded to 8 bytes) and its one WRITE_INSTANCE operation.
	struct OperationBlock
	{
		UINT operationCount;
		UINT pad;
		D3D12_RTAS_PARTITIONED_TLAS_OPERATION operation;
	};

	D3D12Device *device_ = nullptr;
	D3D12_RTAS_PARTITIONED_TLAS_INPUTS_DESC inputs_ = {};
	uint64_t resultSize_ = 0;
	uint64_t scratchSize_ = 0;
	std::unique_ptr<D3D12Resource> resultBuffer_;
	std::unique_ptr<D3D12Buffer> operationBlocks_; // upload heap, kOperationsPerFrame per frame in flight, mapped
	uint32_t framesInFlight_ = 0;
	uint64_t lastFrame_ = UINT64_MAX;
	uint32_t operationsThisFrame_ = 0;
};
