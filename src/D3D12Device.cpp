#include "D3D12Device.h"
#include "D3D12Aftermath.h"
#include "D3D12Buffer.h"
#include "D3D12Exception.h"
#include "D3D12Resource.h"
#include "D3D12Texture.h"

#include "mimalloc-new-delete.h"

#include <fmtlog.h>
#include <stdexcept>

#include <string>

extern "C"
{
	__declspec(dllexport) extern const UINT D3D12SDKVersion = D3D12_AGILITY_SDK_VERSION;
	__declspec(dllexport) extern const char *D3D12SDKPath = ".\\D3D12\\";
}

static void *AllocationCallback(size_t size, size_t alignment, void *pPrivateData)
{
	return mi_malloc_aligned(size, alignment);
}

static void FreeCallback(void *ptr, void *pPrivateData)
{
	mi_free(ptr);
}

// The device ReportDeviceRemoval asks, set once it is made.
static Microsoft::WRL::ComPtr<ID3D12Device> g_reportedDevice;

static std::string ToUtf8(const wchar_t *text)
{
	if (text == nullptr)
		return "(unnamed)";
	int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
	std::string utf8(size > 0 ? size - 1 : 0, 0);
	WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8.data(), size, nullptr, nullptr);
	return utf8;
}

static const char *BreadcrumbOpName(D3D12_AUTO_BREADCRUMB_OP op)
{
	switch (op)
	{
		case D3D12_AUTO_BREADCRUMB_OP_SETMARKER: return "SetMarker";
		case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT: return "BeginEvent";
		case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT: return "EndEvent";
		case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED: return "DrawInstanced";
		case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED: return "DrawIndexedInstanced";
		case D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT: return "ExecuteIndirect";
		case D3D12_AUTO_BREADCRUMB_OP_DISPATCH: return "Dispatch";
		case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION: return "CopyBufferRegion";
		case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION: return "CopyTextureRegion";
		case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE: return "CopyResource";
		case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW: return "ClearRenderTargetView";
		case D3D12_AUTO_BREADCRUMB_OP_CLEARUNORDEREDACCESSVIEW: return "ClearUnorderedAccessView";
		case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER: return "ResourceBarrier";
		case D3D12_AUTO_BREADCRUMB_OP_PRESENT: return "Present";
		case D3D12_AUTO_BREADCRUMB_OP_BEGINSUBMISSION: return "BeginSubmission";
		case D3D12_AUTO_BREADCRUMB_OP_ENDSUBMISSION: return "EndSubmission";
		case D3D12_AUTO_BREADCRUMB_OP_BUILDRAYTRACINGACCELERATIONSTRUCTURE: return "BuildRaytracingAccelerationStructure";
		case D3D12_AUTO_BREADCRUMB_OP_EMITRAYTRACINGACCELERATIONSTRUCTUREPOSTBUILDINFO: return "EmitRaytracingAccelerationStructurePostbuildInfo";
		case D3D12_AUTO_BREADCRUMB_OP_COPYRAYTRACINGACCELERATIONSTRUCTURE: return "CopyRaytracingAccelerationStructure";
		case D3D12_AUTO_BREADCRUMB_OP_DISPATCHRAYS: return "DispatchRays";
		case D3D12_AUTO_BREADCRUMB_OP_EXECUTEMETACOMMAND: return "ExecuteMetaCommand";
		case D3D12_AUTO_BREADCRUMB_OP_SETPIPELINESTATE1: return "SetPipelineState1";
		case D3D12_AUTO_BREADCRUMB_OP_EXECUTEEXTENSIONCOMMAND: return "ExecuteExtensionCommand";
		case D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH: return "DispatchMesh";
		case D3D12_AUTO_BREADCRUMB_OP_BARRIER: return "Barrier";
		case D3D12_AUTO_BREADCRUMB_OP_BEGIN_COMMAND_LIST: return "BeginCommandList";
		default: return "(other)";
	}
}

void ReportDeviceRemoval()
{
	static bool reported = false;
	if (reported || g_reportedDevice == nullptr)
		return;
	const HRESULT reason = g_reportedDevice->GetDeviceRemovedReason();
	if (SUCCEEDED(reason))
		return;
	reported = true;
	loge("D3D12: the device was removed, reason 0x{:08X}", static_cast<uint32_t>(reason));

	Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedData1> dred;
	if (FAILED(g_reportedDevice.As(&dred)))
	{
		loge("DRED: no data on this device");
		Aftermath::WaitForGpuCrashDump();
		fmtlog::poll(true);
		return;
	}

	// The command lists the GPU did not finish, each with the operations around where it stopped and the
	// marker (BeginEvent) text recorded with them.
	D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 breadcrumbs = {};
	if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput1(&breadcrumbs)))
	{
		for (const D3D12_AUTO_BREADCRUMB_NODE1 *node = breadcrumbs.pHeadAutoBreadcrumbNode; node != nullptr; node = node->pNext)
		{
			const UINT done = node->pLastBreadcrumbValue != nullptr ? *node->pLastBreadcrumbValue : 0;
			if (node->pCommandHistory == nullptr || done >= node->BreadcrumbCount)
				continue;
			loge("DRED: command list '{}' on queue '{}' stopped after {} of {} operations",
				 ToUtf8(node->pCommandListDebugNameW),
				 ToUtf8(node->pCommandQueueDebugNameW),
				 done,
				 node->BreadcrumbCount);
			const UINT first = done > 12 ? done - 12 : 0;
			const UINT last = std::min(node->BreadcrumbCount, done + 4);
			for (UINT i = first; i < last; ++i)
			{
				std::string context;
				for (UINT c = 0; c < node->BreadcrumbContextsCount; ++c)
				{
					if (node->pBreadcrumbContexts[c].BreadcrumbIndex == i)
						context = " '" + ToUtf8(node->pBreadcrumbContexts[c].pContextString) + "'";
				}
				loge("DRED: {} {:5} {}{}", i == done ? "->" : "  ", i, BreadcrumbOpName(node->pCommandHistory[i]), context);
			}
		}
	}

	D3D12_DRED_PAGE_FAULT_OUTPUT1 pageFault = {};
	if (SUCCEEDED(dred->GetPageFaultAllocationOutput1(&pageFault)) && pageFault.PageFaultVA != 0)
	{
		loge("DRED: page fault at GPU address 0x{:X}", pageFault.PageFaultVA);
		for (const D3D12_DRED_ALLOCATION_NODE1 *node = pageFault.pHeadExistingAllocationNode; node != nullptr; node = node->pNext)
			loge("DRED:   allocation there: '{}' (type {})", ToUtf8(node->ObjectNameW), static_cast<int>(node->AllocationType));
		for (const D3D12_DRED_ALLOCATION_NODE1 *node = pageFault.pHeadRecentFreedAllocationNode; node != nullptr; node = node->pNext)
			loge("DRED:   recently freed there: '{}' (type {})", ToUtf8(node->ObjectNameW), static_cast<int>(node->AllocationType));
	}
	// The driver writes the Aftermath dump after the removal is noticed; give it time before the app exits.
	Aftermath::WaitForGpuCrashDump();
	fmtlog::poll(true);
}

static void PrintAdapterInfo(DXGI_ADAPTER_DESC1 &desc)
{
	int size = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nullptr, 0, nullptr, nullptr);
	std::string adapterName(size - 1, 0);
	WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, &adapterName[0], size, nullptr, nullptr);

	logi("Selected GPU Adapter: {}", adapterName);
	logi("  Dedicated Video Memory: {} MB", desc.DedicatedVideoMemory / (1024 * 1024));
	logi("  Dedicated System Memory: {} MB", desc.DedicatedSystemMemory / (1024 * 1024));
	logi("  Shared System Memory: {} MB", desc.SharedSystemMemory / (1024 * 1024));
}

static void GetWarpAdapter(Microsoft::WRL::ComPtr<IDXGIFactory6> &factory,
							Microsoft::WRL::ComPtr<IDXGIAdapter1> &adapter)
{
	Microsoft::WRL::ComPtr<IDXGIFactory4> factory4;
	HRESULT hr = factory.As(&factory4);
	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to query IDXGIFactory4 interface for WARP adapter.", hr);
	}

	hr = factory4->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to enumerate WARP (software) adapter.", hr);
	}

	DXGI_ADAPTER_DESC1 desc;
	adapter->GetDesc1(&desc);
	PrintAdapterInfo(desc);
}

static void GetAdapter(Microsoft::WRL::ComPtr<IDXGIFactory6> &factory, Microsoft::WRL::ComPtr<IDXGIAdapter1> &adapter)
{
	HRESULT hr;
	for (UINT adapterIndex = 0;; ++adapterIndex)
	{
		hr = factory->EnumAdapters1(adapterIndex, &adapter);
		if (hr == DXGI_ERROR_NOT_FOUND)
		{
			throw D3D12Exception("No suitable GPU adapter found.", hr);
		}

		DXGI_ADAPTER_DESC1 desc;
		adapter->GetDesc1(&desc);

		if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
		{
			// Skip software adapters
			continue;
		}

		PrintAdapterInfo(desc);

		// Always prefer dedicated GPU's
		if (desc.DedicatedVideoMemory < 512 * 1024 * 1024)
		{
			// Skip adapters with less than 512 MB of dedicated video memory
			continue;
		}

		// Check if the adapter supports Direct3D 12
		hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_2, __uuidof(ID3D12Device), nullptr);

		if (SUCCEEDED(hr))
		{
			break; // Found a suitable adapter
		}
	}
}

D3D12Device::D3D12Device(bool useSoftwareAdapter)
{
	HRESULT hr;

	UINT dxgiFactoryFlags = 0;
	// Watches only the devices made after it.
	Aftermath::EnableGpuCrashDumps();
	// In every build, without the debug layer too, so that a device removal can say where the GPU stopped
	// (ReportDeviceRemoval). Must come before the device is made.
	{
		Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedDataSettings1> dredSettings;
		if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dredSettings))))
		{
			dredSettings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
			dredSettings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
			dredSettings->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
			logi("DRED: Auto-breadcrumbs, page fault tracking, and breadcrumb context enabled.");
		}
		else
		{
			logw("DRED: ID3D12DeviceRemovedExtendedDataSettings1 unavailable; hang diagnostics will be "
				 "limited.");
		}
	}
#ifdef _DEBUG
	{
		Microsoft::WRL::ComPtr<ID3D12Debug> debugController;
		if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController))))
		{
			debugController->EnableDebugLayer();

			// Enable GPU-based validation in debug builds.
			Microsoft::WRL::ComPtr<ID3D12Debug1> debugController1;
			// if (SUCCEEDED(debugController.As(&debugController1)))
			// 	debugController1->SetEnableGPUBasedValidation(TRUE);

			// Enable additional debug layers.
			dxgiFactoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
		}
		else
		{
			logw("WARNING: D3D12 Debug Layer is not available.");
		}
	}
#endif

	// The partitioned TLAS is a preview feature of the preview Agility SDK, switched on before any device is made (the
	// adapter search below makes some). Without Windows Developer Mode, or with D3D12_NO_RAYTRACING_PREVIEW set, it
	// stays off and the scene uses ordinary TLASes.
	EnableRaytracingPreview();

	// Create DXGI Factory
	hr = CreateDXGIFactory1(IID_PPV_ARGS(&dxgiFactory_));
	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to create DXGI Factory.", hr);
	}

	if (useSoftwareAdapter)
	{
		logi("Forcing WARP software adapter.");
		GetWarpAdapter(dxgiFactory_, adapter_);
	}
	else
	{
		GetAdapter(dxgiFactory_, adapter_);
	}

	// Create D3D12 Device
	hr = D3D12CreateDevice(adapter_.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device_));

	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to create D3D12 Device.", hr);
	}
	device_.As(&g_reportedDevice);
	Aftermath::InitializeDevice(device_.Get());

	D3D12_FEATURE_DATA_D3D12_OPTIONS16 options16 = {};
	bool GPUUploadHeapSupported = false;
	if (SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &options16, sizeof(options16))))
	{
		GPUUploadHeapSupported = options16.GPUUploadHeapSupported;
		logi("D3D12_FEATURE_D3D12_OPTIONS16 supported. GPUUploadHeapSupported = {}",
			 GPUUploadHeapSupported ? "TRUE" : "FALSE");
	}

	QueryShaderExecutionReordering();
	QueryPartitionedTLAS();

	Microsoft::WRL::ComPtr<IDXGIAdapter3> spAdapter;
	hr = adapter_.As(&spAdapter);
	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to query IDXGIAdapter3 interface.", hr);
	}

	DXGI_QUERY_VIDEO_MEMORY_INFO VMInfo;
	hr = spAdapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &VMInfo);
	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to query video memory info.", hr);
	}

	logi("  Budget: {} MB", VMInfo.Budget / (1024 * 1024));
	logi("  Current Usage: {} MB", VMInfo.CurrentUsage / (1024 * 1024));
	logi("  Available For Reservation: {} MB", VMInfo.AvailableForReservation / (1024 * 1024));
	logi("  Current Reservation: {} MB", VMInfo.CurrentReservation / (1024 * 1024));

	constexpr D3D12MA::ALLOCATOR_FLAGS allocatorFlags = D3D12MA_RECOMMENDED_ALLOCATOR_FLAGS;

	static D3D12MA::ALLOCATION_CALLBACKS allocatorCallbacks = {};
	allocatorCallbacks.pAllocate = AllocationCallback;
	allocatorCallbacks.pFree = FreeCallback;
	allocatorCallbacks.pPrivateData = nullptr;

	D3D12MA::ALLOCATOR_DESC desc = {};
	desc.Flags = allocatorFlags;
	desc.pDevice = device_.Get();
	desc.pAdapter = adapter_.Get();
	desc.pAllocationCallbacks = &allocatorCallbacks;

	hr = D3D12MA::CreateAllocator(&desc, &allocator_);

	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to create D3D12 Memory Allocator.", hr);
	}

	fmtlog::poll();
}

void D3D12Device::QueryShaderExecutionReordering()
{
	// SER is a required part of Shader Model 6.9 on raytracing devices and of raytracing tier 1.2.
	D3D12_FEATURE_DATA_SHADER_MODEL shaderModel = { D3D_SHADER_MODEL_6_9 };
	const bool sm69 = SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL,
															 &shaderModel,
															 sizeof(shaderModel))) &&
					  shaderModel.HighestShaderModel >= D3D_SHADER_MODEL_6_9;

	D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
	const bool tier12 = SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5,
															   &options5,
															   sizeof(options5))) &&
						options5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_2;

	serSupported_ = sm69 && tier12;
	// Opacity micromaps are also part of tier 1.2.
	ommSupported_ = sm69 && tier12;

	D3D12_FEATURE_DATA_D3D12_OPTIONS22 options22 = {};
	serActuallyReorders_ = serSupported_ &&
						   SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS22,
																  &options22,
																  sizeof(options22))) &&
						   options22.ShaderExecutionReorderingActuallyReorders;

	logi("Shader model 6.9: {}, raytracing tier: {}.{}, shader execution reordering: {}, opacity micromaps: {}",
		 sm69 ? "yes" : "no",
		 static_cast<int>(options5.RaytracingTier) / 10,
		 static_cast<int>(options5.RaytracingTier) % 10,
		 serSupported_ ? (serActuallyReorders_ ? "yes" : "yes (no-op on this driver)") : "no",
		 ommSupported_ ? "yes" : "no");
}

void D3D12Device::EnableRaytracingPreview()
{
	char *disabled = nullptr;
	size_t length = 0;
	if (_dupenv_s(&disabled, &length, "D3D12_NO_RAYTRACING_PREVIEW") == 0 && disabled != nullptr)
	{
		free(disabled);
		logi("D3D12RaytracingPreview: not enabled (D3D12_NO_RAYTRACING_PREVIEW is set)");
		return;
	}

	UUID features[] = { D3D12RaytracingPreview, D3D12ExperimentalShaderModels };
	HRESULT hr = D3D12EnableExperimentalFeatures(static_cast<UINT>(std::size(features)), features, nullptr, nullptr);
	experimentalShaderModelsEnabled_ = SUCCEEDED(hr);
	if (!experimentalShaderModelsEnabled_)
	{
		logw("D3D12ExperimentalShaderModels: could not be enabled with D3D12RaytracingPreview (0x{:08X}); "
			 "clustered geometry is off",
			 static_cast<uint32_t>(hr));
		hr = D3D12EnableExperimentalFeatures(1, features, nullptr, nullptr);
	}
	raytracingPreviewEnabled_ = SUCCEEDED(hr);
	if (raytracingPreviewEnabled_)
	{
		logi("D3D12RaytracingPreview: enabled{}",
			 experimentalShaderModelsEnabled_ ? ", with D3D12ExperimentalShaderModels" : "");
	}
	else
	{
		logw("D3D12RaytracingPreview: could not be enabled (0x{:08X}); Windows Developer Mode and the preview Agility "
			 "SDK runtime are needed. Partitioned TLASes are off.",
			 static_cast<uint32_t>(hr));
	}
}

void D3D12Device::QueryPartitionedTLAS()
{
	ptlasSupported_ = false;
	if (!raytracingPreviewEnabled_)
	{
		return;
	}
	Microsoft::WRL::ComPtr<ID3D12Device16> device16;
	D3D12_FEATURE_DATA_D3D12_OPTIONS_RAYTRACING2 raytracing2 = {};
	HRESULT hr = device_.As(&device16);
	if (SUCCEEDED(hr))
	{
		hr = device16->CheckFeatureSupport1(D3D12_FEATURE_D3D12_OPTIONS_RAYTRACING2,
											&raytracing2,
											sizeof(raytracing2),
											D3D12_PREVIEW_SDK_VERSION);
	}
	if (FAILED(hr) || !raytracing2.ClustersAndPTLASSupported)
	{
		logi("Partitioned TLAS: not supported by this device or driver (0x{:08X})", static_cast<uint32_t>(hr));
		return;
	}
	hr = device_.As(&raytracingDevice2_);
	if (FAILED(hr))
	{
		logw("Partitioned TLAS: the device reports it, but has no ID3D12DeviceRaytracing2 (0x{:08X})",
			 static_cast<uint32_t>(hr));
		return;
	}
	ptlasSupported_ = true;
	logi("Partitioned TLAS: supported");

	// Tracing clustered geometry: the state object flag that allows it is refused below Shader Model 6.10.
	D3D12_FEATURE_DATA_SHADER_MODEL shaderModel = { D3D_SHADER_MODEL_6_10 };
	clusteredGeometrySupported_ =
			SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel))) &&
			shaderModel.HighestShaderModel >= D3D_SHADER_MODEL_6_10;
	logi("Clustered geometry: {}",
		 clusteredGeometrySupported_ ? "supported"
									 : (experimentalShaderModelsEnabled_ ? "not supported (no Shader Model 6.10)"
																		 : "off (needs D3D12ExperimentalShaderModels for "
																		   "Shader Model 6.10)"));
}

void D3D12Device::GetRTASOperationPrebuildInfo(const D3D12_RTAS_OPERATION_INPUTS &inputs,
											   D3D12_RTAS_OPERATION_PREBUILD_INFO &outInfo)
{
	if (raytracingDevice2_ == nullptr)
	{
		throw D3D12Exception("GetRTASOperationPrebuildInfo: the device has no ID3D12DeviceRaytracing2.", E_NOINTERFACE);
	}
	raytracingDevice2_->GetRTASOperationPrebuildInfo(&inputs, &outInfo);
}

bool D3D12Device::QueryLocalVideoMemory(uint64_t &budget, uint64_t &usage) const
{
	Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
	DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
	if (FAILED(adapter_.As(&adapter3)) ||
		FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
	{
		return false;
	}
	budget = info.Budget;
	usage = info.CurrentUsage;
	return true;
}

void D3D12Device::GetCopyableFootprints1(const D3D12_RESOURCE_DESC1 &desc,
										 UINT firstSubresource,
										 UINT numSubresources,
										 UINT64 baseOffset,
										 D3D12_PLACED_SUBRESOURCE_FOOTPRINT *layouts,
										 UINT *numRows,
										 UINT64 *rowSizesInBytes,
										 UINT64 *totalBytes)
{
	Microsoft::WRL::ComPtr<ID3D12Device8> device8;
	HRESULT hr = device_.As(&device8);
	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to query ID3D12Device8 interface.", hr);
	}

	device8->GetCopyableFootprints1(&desc,
									firstSubresource,
									numSubresources,
									baseOffset,
									layouts,
									numRows,
									rowSizesInBytes,
									totalBytes);
}

std::unique_ptr<D3D12CommandQueue> D3D12Device::CreateCommandQueue(D3D12QueueType type)
{
	return std::make_unique<D3D12CommandQueue>(device_, type);
}

std::unique_ptr<D3D12Swapchain> D3D12Device::CreateSwapchain(
		D3D12CommandQueue *commandQueue, void *hwnd, uint32_t width, uint32_t height, uint32_t imageCount, bool useHDR)
{
	return std::make_unique<D3D12Swapchain>(dxgiFactory_,
											device_,
											commandQueue->GetNativeCommandQueue(),
											hwnd,
											width,
											height,
											imageCount,
											useHDR);
}

std::unique_ptr<D3D12CommandList> D3D12Device::CreateCommandList(D3D12CommandListType type)
{
	return std::make_unique<D3D12CommandList>(device_, type);
}

std::unique_ptr<D3D12CommandAllocator> D3D12Device::CreateCommandAllocator(D3D12CommandListType type)
{
	return std::make_unique<D3D12CommandAllocator>(device_, type);
}

std::unique_ptr<D3D12Fence> D3D12Device::CreateFence(uint64_t initialValue)
{
	return std::make_unique<D3D12Fence>(device_, initialValue);
}

std::unique_ptr<D3D12GraphicsPipeline> D3D12Device::CreateGraphicsPipeline()
{
	return std::make_unique<D3D12GraphicsPipeline>(device_);
}

std::unique_ptr<D3D12ComputePipeline> D3D12Device::CreateComputePipeline()
{
	return std::make_unique<D3D12ComputePipeline>(device_);
}

std::unique_ptr<D3D12RaytracingPipeline> D3D12Device::CreateRaytracingPipeline()
{
	return std::make_unique<D3D12RaytracingPipeline>(device_);
}

std::unique_ptr<D3D12DescriptorHeap> D3D12Device::CreateDescriptorHeap(uint32_t numDescriptors,
																	   D3D12_DESCRIPTOR_HEAP_FLAGS flags)
{
	return std::make_unique<D3D12DescriptorHeap>(device_, numDescriptors, flags);
}

void D3D12Device::GetRaytracingAccelerationStructurePrebuildInfo(
		const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS &inputs,
		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO &outInfo)
{
	Microsoft::WRL::ComPtr<ID3D12Device5> device5;
	HRESULT hr = device_.As(&device5);
	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to query ID3D12Device5 interface for ray tracing.", hr);
	}
	device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &outInfo);
}

namespace
{
	uint32_t AlignUp(uint32_t value, uint32_t alignment)
	{
		return (value + alignment - 1) & ~(alignment - 1);
	}

	Microsoft::WRL::ComPtr<ID3D12CommandSignature> CreateIndirectCommandSignature(
			ID3D12Device *device,
			ID3D12RootSignature *rootSignature,
			uint32_t rootConstantsSizeInBytes,
			D3D12_INDIRECT_ARGUMENT_TYPE argumentType)
	{
		std::vector<D3D12_INDIRECT_ARGUMENT_DESC> arguments;

		if (rootConstantsSizeInBytes > 0)
		{
			D3D12_INDIRECT_ARGUMENT_DESC constantsArg = {};
			constantsArg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
			constantsArg.Constant.RootParameterIndex = 0;
			constantsArg.Constant.DestOffsetIn32BitValues = 0;
			constantsArg.Constant.Num32BitValuesToSet = (rootConstantsSizeInBytes + 3) / 4;
			arguments.push_back(constantsArg);
		}

		D3D12_INDIRECT_ARGUMENT_DESC dispatchArg = {};
		dispatchArg.Type = argumentType;
		arguments.push_back(dispatchArg);

		uint32_t stride = 0;
		switch (argumentType)
		{
			case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH:
				stride = sizeof(D3D12_DISPATCH_ARGUMENTS);
				break;
			case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:
				stride = sizeof(D3D12_DRAW_ARGUMENTS);
				break;
			case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH:
				stride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
				break;
			default:
				throw D3D12Exception("Unsupported indirect argument type", E_INVALIDARG);
		}
		stride += rootConstantsSizeInBytes > 0 ? AlignUp(rootConstantsSizeInBytes, 4) : 0;

		D3D12_COMMAND_SIGNATURE_DESC desc = {};
		desc.ByteStride = stride;
		desc.NumArgumentDescs = static_cast<UINT>(arguments.size());
		desc.pArgumentDescs = arguments.data();

		// A root signature is only required when the signature carries a root-argument entry
		// (root constants/descriptors); a plain Dispatch/Draw/DispatchMesh argument doesn't need one.
		ID3D12RootSignature *signatureForCreate = rootConstantsSizeInBytes > 0 ? rootSignature : nullptr;

		Microsoft::WRL::ComPtr<ID3D12CommandSignature> commandSignature;
		HRESULT hr = device->CreateCommandSignature(&desc, signatureForCreate, IID_PPV_ARGS(&commandSignature));
		if (FAILED(hr))
		{
			throw D3D12Exception("Failed to create command signature", hr);
		}
		return commandSignature;
	}
} // namespace

Microsoft::WRL::ComPtr<ID3D12CommandSignature> D3D12Device::CreateDispatchIndirectCommandSignature(
		ID3D12RootSignature *rootSignature, uint32_t rootConstantsSizeInBytes)
{
	return CreateIndirectCommandSignature(
			device_.Get(), rootSignature, rootConstantsSizeInBytes, D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH);
}

Microsoft::WRL::ComPtr<ID3D12CommandSignature> D3D12Device::CreateDrawIndirectCommandSignature(
		ID3D12RootSignature *rootSignature, uint32_t rootConstantsSizeInBytes)
{
	return CreateIndirectCommandSignature(
			device_.Get(), rootSignature, rootConstantsSizeInBytes, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW);
}

Microsoft::WRL::ComPtr<ID3D12CommandSignature> D3D12Device::CreateDispatchMeshIndirectCommandSignature(
		ID3D12RootSignature *rootSignature, uint32_t rootConstantsSizeInBytes)
{
	return CreateIndirectCommandSignature(
			device_.Get(), rootSignature, rootConstantsSizeInBytes, D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH);
}

std::unique_ptr<D3D12Resource> D3D12Device::CreateAccelerationStructureBuffer(uint64_t size, bool isScratch)
{
	D3D12_RESOURCE_DESC1 desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Alignment = 0;
	desc.Width = size;
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.Format = DXGI_FORMAT_UNKNOWN;
	desc.SampleDesc = { 1, 0 };
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	// The Agility SDK runtime rejects RAYTRACING_ACCELERATION_STRUCTURE without ALLOW_UNORDERED_ACCESS.
	desc.Flags = isScratch ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
						   : D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE |
									 D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

	D3D12MA::ALLOCATION_DESC allocDesc = {};
	allocDesc.HeapType = D3D12_HEAP_TYPE_DEFAULT;

	Microsoft::WRL::ComPtr<D3D12MA::Allocation> allocation = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> resource;

	if (allocator_ == nullptr)
	{
		throw std::runtime_error("D3D12 Memory Allocator is not initialized.");
	}

	HRESULT hr = allocator_->CreateResource3(&allocDesc,
											 &desc,
											 D3D12_BARRIER_LAYOUT_UNDEFINED,
											 nullptr,
											 0,
											 nullptr,
											 &allocation,
											 IID_PPV_ARGS(&resource));

	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to create D3D12 acceleration structure buffer.", hr);
	}

	return std::make_unique<D3D12Buffer>(allocation);
}

std::unique_ptr<D3D12Buffer> D3D12Device::CreateBuffer(const D3D12_RESOURCE_DESC1 &desc,
													   D3D12_HEAP_TYPE heapType,
													   D3D12_BARRIER_LAYOUT initialLayout)
{
	D3D12MA::ALLOCATION_DESC allocDesc = {};
	allocDesc.HeapType = heapType;

	Microsoft::WRL::ComPtr<D3D12MA::Allocation> allocation = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> resource;

	if (device_ == nullptr)
	{
		throw std::runtime_error("D3D12Device is not initialized.");
	}

	if (allocator_ == nullptr)
	{
		throw std::runtime_error("D3D12 Memory Allocator is not initialized.");
	}

	HRESULT hr = allocator_->CreateResource3(&allocDesc,
											 &desc,
											 initialLayout,
											 nullptr,
											 0,
											 nullptr,
											 &allocation,
											 IID_PPV_ARGS(&resource));

	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to create D3D12 buffer.", hr);
	}

	return std::make_unique<D3D12Buffer>(allocation);
}

std::unique_ptr<D3D12Texture> D3D12Device::CreateTexture(const D3D12_RESOURCE_DESC1 &desc,
														 D3D12_HEAP_TYPE heapType,
														 D3D12_BARRIER_LAYOUT initialLayout,
														 const D3D12_CLEAR_VALUE *customClearValue)
{
	D3D12MA::ALLOCATION_DESC allocDesc = {};
	allocDesc.HeapType = heapType;

	Microsoft::WRL::ComPtr<D3D12MA::Allocation> allocation = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> resource;
	bool isDepth = desc.Format == DXGI_FORMAT_D32_FLOAT || DXGI_FORMAT_R32_TYPELESS == desc.Format ||
				   desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT || DXGI_FORMAT_R24G8_TYPELESS == desc.Format;
	bool isRenderTarget = (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0;

	D3D12_CLEAR_VALUE clearValue = {};
	const D3D12_CLEAR_VALUE *optimizedClearValue = nullptr;
	if (isDepth)
	{
		if (desc.Format == DXGI_FORMAT_R32_TYPELESS)
		{
			clearValue.Format = DXGI_FORMAT_D32_FLOAT;
		}
		else if (desc.Format == DXGI_FORMAT_R24G8_TYPELESS)
		{
			clearValue.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
		}
		else
		{
			clearValue.Format = desc.Format;
		}

		clearValue.DepthStencil.Depth = 0.0f;
		clearValue.DepthStencil.Stencil = 0;
		optimizedClearValue = &clearValue;
	}
	else if (isRenderTarget)
	{
		clearValue.Format = desc.Format;
		clearValue.Color[0] = 0.0f;
		clearValue.Color[1] = 0.0f;
		clearValue.Color[2] = 0.0f;
		clearValue.Color[3] = 1.0f;
		optimizedClearValue = &clearValue;
	}
	if (customClearValue && optimizedClearValue)
	{
		optimizedClearValue = customClearValue;
	}

	HRESULT hr = allocator_->CreateResource3(&allocDesc,
											 &desc,
											 initialLayout,
											 optimizedClearValue,
											 0,
											 nullptr,
											 &allocation,
											 IID_PPV_ARGS(&resource));

	if (FAILED(hr))
	{
		throw D3D12Exception("Failed to create D3D12 texture.", hr);
	}

	return std::make_unique<D3D12Texture>(allocation);
}

// static_assert(IsDevice<D3D12Device>, "D3D12Device does not satisfy IsDevice concept.");
