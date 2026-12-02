#pragma once
#include "pch.h"

#include "D3D12RootSignatureBuilder.h"

struct ShaderCompilationResult;

enum class D3D12PrimitiveTopology : uint32_t
{
	POINT_LIST,
	LINE_LIST,
	LINE_STRIP,
	TRIANGLE_LIST,
	TRIANGLE_STRIP,
	LINE_LIST_ADJ,
	LINE_STRIP_ADJ,
	TRIANGLE_LIST_ADJ,
	TRIANGLE_STRIP_ADJ,
	PATCH_LIST
};

enum class D3D12PipelineType : uint32_t
{
	GRAPHICS_VERTEX, // Traditional vertex + pixel shader pipeline
	GRAPHICS_MESH, // Modern mesh + amplification shader pipeline
	COMPUTE,
	RAYTRACING
};

struct D3D12InputElement
{
	const char *semanticName;
	uint32_t semanticIndex;
	DXGI_FORMAT format;
	uint32_t inputSlot;
	uint32_t alignedByteOffset;
	D3D12_INPUT_CLASSIFICATION inputSlotClass;
	uint32_t instanceDataStepRate;
};

struct D3D12RasterizerStateDesc
{
	D3D12_FILL_MODE fillMode = D3D12_FILL_MODE_SOLID;
	D3D12_CULL_MODE cullMode = D3D12_CULL_MODE_BACK;
	BOOL frontCounterClockwise = TRUE;
	INT depthBias = 0;
	float depthBiasClamp = 0.0f;
	float slopeScaledDepthBias = 0.0f;
	BOOL depthClipEnable = TRUE;
	BOOL multisampleEnable = FALSE;
	BOOL antialiasedLineEnable = FALSE;

	static D3D12RasterizerStateDesc Default()
	{
		return D3D12RasterizerStateDesc{};
	}
};

struct D3D12BlendStateDesc
{
	BOOL alphaToCoverageEnable = FALSE;
	BOOL independentBlendEnable = FALSE;
	D3D12_RENDER_TARGET_BLEND_DESC renderTargetBlend = {
		FALSE, // BlendEnable
		FALSE, // LogicOpEnable
		D3D12_BLEND_ONE, // SrcBlend
		D3D12_BLEND_ZERO, // DestBlend
		D3D12_BLEND_OP_ADD, // BlendOp
		D3D12_BLEND_ONE, // SrcBlendAlpha
		D3D12_BLEND_ZERO, // DestBlendAlpha
		D3D12_BLEND_OP_ADD, // BlendOpAlpha
		D3D12_LOGIC_OP_NOOP, // LogicOp
		D3D12_COLOR_WRITE_ENABLE_ALL // RenderTargetWriteMask
	};
	std::vector<D3D12_RENDER_TARGET_BLEND_DESC> rtBlends;

	static D3D12BlendStateDesc OpaqueDefault()
	{
		D3D12BlendStateDesc desc;

		D3D12_RENDER_TARGET_BLEND_DESC rtBlend = {};
		rtBlend.BlendEnable = FALSE;
		rtBlend.LogicOpEnable = FALSE;
		rtBlend.SrcBlend = D3D12_BLEND_ONE;
		rtBlend.DestBlend = D3D12_BLEND_ZERO;
		rtBlend.BlendOp = D3D12_BLEND_OP_ADD;
		rtBlend.SrcBlendAlpha = D3D12_BLEND_ONE;
		rtBlend.DestBlendAlpha = D3D12_BLEND_ZERO;
		rtBlend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		rtBlend.LogicOp = D3D12_LOGIC_OP_NOOP;
		rtBlend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		desc.renderTargetBlend = rtBlend;
		return desc;
	}

	static D3D12BlendStateDesc AlphaBlend()
	{
		D3D12BlendStateDesc desc;
		D3D12_RENDER_TARGET_BLEND_DESC rtBlend = {};
		rtBlend.BlendEnable = TRUE;
		rtBlend.LogicOpEnable = FALSE;
		rtBlend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
		rtBlend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
		rtBlend.BlendOp = D3D12_BLEND_OP_ADD;
		rtBlend.SrcBlendAlpha = D3D12_BLEND_ONE;
		rtBlend.DestBlendAlpha = D3D12_BLEND_ZERO;
		rtBlend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		rtBlend.LogicOp = D3D12_LOGIC_OP_NOOP;
		rtBlend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		desc.renderTargetBlend = rtBlend;
		return desc;
	}

	// WBOIT: two render targets.
	// RTV[0] (accum R16G16B16A16_FLOAT): additive ONE/ONE for both colour and alpha channels.
	// RTV[1] (reveal R16_FLOAT): product-of-(1-alpha): shader writes (1-alpha) to src.r,
	//   so use ZERO/SRC_COLOR so dst.r = dst.r * src.r = dst.r * (1-alpha).
	static D3D12BlendStateDesc WBOITBlend()
	{
		D3D12BlendStateDesc desc;
		desc.alphaToCoverageEnable = FALSE;
		desc.independentBlendEnable = TRUE;

		// Accum target: additive accumulation of weighted colour+alpha.
		D3D12_RENDER_TARGET_BLEND_DESC accum = {};
		accum.BlendEnable = TRUE;
		accum.LogicOpEnable = FALSE;
		accum.SrcBlend = D3D12_BLEND_ONE;
		accum.DestBlend = D3D12_BLEND_ONE;
		accum.BlendOp = D3D12_BLEND_OP_ADD;
		accum.SrcBlendAlpha = D3D12_BLEND_ONE;
		accum.DestBlendAlpha = D3D12_BLEND_ONE;
		accum.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		accum.LogicOp = D3D12_LOGIC_OP_NOOP;
		accum.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

		// Reveal target: product-of-(1-alpha) accumulated in the red channel.
		// Shader writes src.r = (1-alpha), src.a = 0.
		// dst.r = 0 * src.r + src.r * dst.r = (1-alpha) * dst.r  (SRC_COLOR reads src.r)
		D3D12_RENDER_TARGET_BLEND_DESC reveal = {};
		reveal.BlendEnable = TRUE;
		reveal.LogicOpEnable = FALSE;
		reveal.SrcBlend = D3D12_BLEND_ZERO;
		reveal.DestBlend = D3D12_BLEND_SRC_COLOR;
		reveal.BlendOp = D3D12_BLEND_OP_ADD;
		reveal.SrcBlendAlpha = D3D12_BLEND_ZERO;
		reveal.DestBlendAlpha = D3D12_BLEND_SRC_ALPHA;
		reveal.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		reveal.LogicOp = D3D12_LOGIC_OP_NOOP;
		reveal.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED;

		desc.rtBlends = { accum, reveal };
		return desc;
	}
};

struct D3D12StencilOpDesc
{
	D3D12_STENCIL_OP stencilFailOp = D3D12_STENCIL_OP_KEEP;
	D3D12_STENCIL_OP stencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
	D3D12_STENCIL_OP stencilPassOp = D3D12_STENCIL_OP_KEEP;
	D3D12_COMPARISON_FUNC stencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
};

struct D3D12DepthStencilStateDesc
{
	BOOL depthEnable = TRUE;
	D3D12_DEPTH_WRITE_MASK depthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	D3D12_COMPARISON_FUNC depthFunc = D3D12_COMPARISON_FUNC_LESS;
	BOOL stencilEnable = FALSE;
	uint8_t stencilReadMask = 0xFF;
	uint8_t stencilWriteMask = 0xFF;
	D3D12StencilOpDesc frontFace;
	D3D12StencilOpDesc backFace;

	static D3D12DepthStencilStateDesc Default()
	{
		return D3D12DepthStencilStateDesc{};
	}

	static D3D12DepthStencilStateDesc ReversedZ()
	{
		D3D12DepthStencilStateDesc desc;
		desc.depthFunc = D3D12_COMPARISON_FUNC_GREATER;
		return desc;
	}
};

struct D3D12GraphicsPipelineCreateInfo
{
	D3D12PipelineType pipelineType = D3D12PipelineType::GRAPHICS_VERTEX;

	// Rasterizer state
	D3D12RasterizerStateDesc rasterizerState;

	// Depth stencil state
	D3D12DepthStencilStateDesc depthStencilState;
	// Blend state
	D3D12BlendStateDesc blendState;
	// Input layout (only for vertex shader pipeline)
	std::vector<D3D12InputElement> inputElements;
	// Render target formats
	std::vector<DXGI_FORMAT> rtvFormats;
	DXGI_FORMAT dsvFormat = DXGI_FORMAT_UNKNOWN;
	// Topology
	D3D12PrimitiveTopology primitiveTopology = D3D12PrimitiveTopology::TRIANGLE_LIST;

	// Sample desc
	uint32_t sampleCount = 1;
	uint32_t sampleQuality = 0;
};

class D3D12GraphicsPipeline
{
public:
	D3D12GraphicsPipeline(Microsoft::WRL::ComPtr<ID3D12Device> device) : device_(device) {};
	~D3D12GraphicsPipeline() = default;

	D3D12GraphicsPipeline &BuildRootSignatureFromShader(const ShaderCompilationResult &compileResult);
	void BuildGraphicsPipeline(const D3D12GraphicsPipelineCreateInfo &pipelineInfo,
							   const ShaderCompilationResult &compileResult);

	Microsoft::WRL::ComPtr<ID3D12RootSignature> GetNativeRootSignature() const
	{
		return rootSignature_;
	}
	Microsoft::WRL::ComPtr<ID3D12PipelineState> GetNativePipelineState() const
	{
		return pipelineState_;
	}

	const D3D12ReflectedRootSignature &GetReflectedRootSignature() const
	{
		return reflectedRootSignature_;
	}

private:
	void BuildMeshShaderPipeline(const D3D12GraphicsPipelineCreateInfo &pipelineInfo,
								 const ShaderCompilationResult &compileResult);

	Microsoft::WRL::ComPtr<ID3D12Device> device_;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> pipelineState_;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSignature_;
	D3D12ReflectedRootSignature reflectedRootSignature_;
};

class D3D12ComputePipeline
{
public:
	D3D12ComputePipeline(Microsoft::WRL::ComPtr<ID3D12Device> device) : device_(device) {};
	~D3D12ComputePipeline() = default;

	D3D12ComputePipeline &BuildRootSignatureFromShader(const ShaderCompilationResult &compileResult);
	// allowClusteredGeometry lets the shader's ray queries (before Shader Model 6.9) meet cluster BLASes.
	void BuildComputePipeline(const ShaderCompilationResult &compileResult, bool allowClusteredGeometry = false);

	Microsoft::WRL::ComPtr<ID3D12RootSignature> GetNativeRootSignature() const
	{
		return rootSignature_;
	}
	Microsoft::WRL::ComPtr<ID3D12PipelineState> GetNativePipelineState() const
	{
		return pipelineState_;
	}

	const D3D12ReflectedRootSignature &GetReflectedRootSignature() const
	{
		return reflectedRootSignature_;
	}

private:
	Microsoft::WRL::ComPtr<ID3D12Device> device_;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> pipelineState_;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSignature_;
	D3D12ReflectedRootSignature reflectedRootSignature_;
};

struct D3D12RaytracingHitGroupDesc
{
	std::wstring hitGroupExport;
	std::wstring closestHitExport;
	std::wstring anyHitExport;
	std::wstring intersectionExport;
	D3D12_HIT_GROUP_TYPE type = D3D12_HIT_GROUP_TYPE_TRIANGLES;
};

struct D3D12RaytracingLocalRootSignatureAssociation
{
	Microsoft::WRL::ComPtr<ID3D12RootSignature> localRootSignature;
	std::vector<std::wstring> exports;
};

struct D3D12RaytracingPipelineCreateInfo
{
	std::vector<std::wstring> exports;

	std::vector<D3D12RaytracingHitGroupDesc> hitGroups;

	uint32_t maxPayloadSizeInBytes = 0;
	uint32_t maxAttributeSizeInBytes = 8; // Default: built-in triangle attributes (barycentrics)
	uint32_t maxTraceRecursionDepth = 1;
	bool allowOpacityMicromaps = false;
	bool allowClusteredGeometry = false; // TraceRay may meet cluster BLASes (Raytracing2 preview)

	std::vector<D3D12RaytracingLocalRootSignatureAssociation> localRootSignatures;
};

class D3D12RaytracingPipeline
{
public:
	D3D12RaytracingPipeline(Microsoft::WRL::ComPtr<ID3D12Device> device) : device_(device) {};
	~D3D12RaytracingPipeline() = default;

	D3D12RaytracingPipeline &BuildRootSignatureFromShader(const ShaderCompilationResult &compileResult);

	D3D12RaytracingPipeline &SetGlobalRootSignature(Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSignature);

	void BuildRaytracingPipeline(const D3D12RaytracingPipelineCreateInfo &pipelineInfo,
								 const ShaderCompilationResult &compileResult);

	Microsoft::WRL::ComPtr<ID3D12RootSignature> GetNativeRootSignature() const
	{
		return rootSignature_;
	}
	Microsoft::WRL::ComPtr<ID3D12StateObject> GetNativeStateObject() const
	{
		return stateObject_;
	}
	Microsoft::WRL::ComPtr<ID3D12StateObjectProperties> GetStateObjectProperties() const
	{
		return stateObjectProperties_;
	}

	const D3D12ReflectedRootSignature &GetReflectedRootSignature() const
	{
		return reflectedRootSignature_;
	}

private:
	Microsoft::WRL::ComPtr<ID3D12Device> device_;
	Microsoft::WRL::ComPtr<ID3D12StateObject> stateObject_;
	Microsoft::WRL::ComPtr<ID3D12StateObjectProperties> stateObjectProperties_;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSignature_;
	D3D12ReflectedRootSignature reflectedRootSignature_;
};
