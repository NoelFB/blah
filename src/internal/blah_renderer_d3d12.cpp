#ifdef BLAH_RENDERER_D3D12

#include "blah_platform.h"
#include "blah_renderer.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <d3d12.h>
#include <d3d12shader.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <utility>
#include <vector>

namespace Blah {
	namespace {
		using Microsoft::WRL::ComPtr;

		bool succeeded(HRESULT hr, const char *operation) {
			if (FAILED(hr))
				Log::error("D3D12 %s failed (0x%08lX)", operation, static_cast<unsigned long>(hr));
			return SUCCEEDED(hr);
		}

		DXGI_FORMAT texture_format(TextureFormat format) {
			switch (format) {
				case TextureFormat::R: return DXGI_FORMAT_R8_UNORM;
				case TextureFormat::RG: return DXGI_FORMAT_R8G8_UNORM;
				case TextureFormat::RGBA: return DXGI_FORMAT_R8G8B8A8_UNORM;
				case TextureFormat::DepthStencil: return DXGI_FORMAT_D24_UNORM_S8_UINT;
				default: return DXGI_FORMAT_UNKNOWN;
			}
		}

		DXGI_FORMAT vertex_format(VertexType type, bool normalized) {
			switch (type) {
				case VertexType::Float: return DXGI_FORMAT_R32_FLOAT;
				case VertexType::Float2: return DXGI_FORMAT_R32G32_FLOAT;
				case VertexType::Float3: return DXGI_FORMAT_R32G32B32_FLOAT;
				case VertexType::Float4: return DXGI_FORMAT_R32G32B32A32_FLOAT;
				case VertexType::Byte4:
					return normalized ? DXGI_FORMAT_R8G8B8A8_SNORM : DXGI_FORMAT_R8G8B8A8_SINT;
				case VertexType::UByte4:
					return normalized ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UINT;
				case VertexType::Short2:
					return normalized ? DXGI_FORMAT_R16G16_SNORM : DXGI_FORMAT_R16G16_SINT;
				case VertexType::UShort2:
					return normalized ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16G16_UINT;
				case VertexType::Short4:
					return normalized ? DXGI_FORMAT_R16G16B16A16_SNORM
									  : DXGI_FORMAT_R16G16B16A16_SINT;
				case VertexType::UShort4:
					return normalized ? DXGI_FORMAT_R16G16B16A16_UNORM
									  : DXGI_FORMAT_R16G16B16A16_UINT;
				default: return DXGI_FORMAT_UNKNOWN;
			}
		}

		bool same_format(const VertexFormat &a, const VertexFormat &b) {
			if (a.stride != b.stride || a.attributes.size() != b.attributes.size())
				return false;
			for (int i = 0; i < a.attributes.size(); ++i) {
				const auto &lhs = a.attributes[i];
				const auto &rhs = b.attributes[i];
				if (lhs.index != rhs.index || lhs.type != rhs.type ||
					lhs.normalized != rhs.normalized)
					return false;
			}
			return true;
		}

		D3D12_BLEND blend_factor(BlendFactor factor, bool alpha) {
			switch (factor) {
				case BlendFactor::Zero: return D3D12_BLEND_ZERO;
				case BlendFactor::One: return D3D12_BLEND_ONE;
				case BlendFactor::SrcColor:
					return alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
				case BlendFactor::OneMinusSrcColor:
					return alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
				case BlendFactor::DstColor:
					return alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
				case BlendFactor::OneMinusDstColor:
					return alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
				case BlendFactor::SrcAlpha: return D3D12_BLEND_SRC_ALPHA;
				case BlendFactor::OneMinusSrcAlpha: return D3D12_BLEND_INV_SRC_ALPHA;
				case BlendFactor::DstAlpha: return D3D12_BLEND_DEST_ALPHA;
				case BlendFactor::OneMinusDstAlpha: return D3D12_BLEND_INV_DEST_ALPHA;
				case BlendFactor::ConstantColor:
				case BlendFactor::ConstantAlpha: return D3D12_BLEND_BLEND_FACTOR;
				case BlendFactor::OneMinusConstantColor:
				case BlendFactor::OneMinusConstantAlpha: return D3D12_BLEND_INV_BLEND_FACTOR;
				case BlendFactor::SrcAlphaSaturate: return D3D12_BLEND_SRC_ALPHA_SAT;
				case BlendFactor::Src1Color:
					return alpha ? D3D12_BLEND_SRC1_ALPHA : D3D12_BLEND_SRC1_COLOR;
				case BlendFactor::OneMinusSrc1Color:
					return alpha ? D3D12_BLEND_INV_SRC1_ALPHA : D3D12_BLEND_INV_SRC1_COLOR;
				case BlendFactor::Src1Alpha: return D3D12_BLEND_SRC1_ALPHA;
				case BlendFactor::OneMinusSrc1Alpha: return D3D12_BLEND_INV_SRC1_ALPHA;
			}
			return D3D12_BLEND_ONE;
		}

		D3D12_BLEND_OP blend_op(BlendOp op) {
			switch (op) {
				case BlendOp::Add: return D3D12_BLEND_OP_ADD;
				case BlendOp::Subtract: return D3D12_BLEND_OP_SUBTRACT;
				case BlendOp::ReverseSubtract: return D3D12_BLEND_OP_REV_SUBTRACT;
				case BlendOp::Min: return D3D12_BLEND_OP_MIN;
				case BlendOp::Max: return D3D12_BLEND_OP_MAX;
			}
			return D3D12_BLEND_OP_ADD;
		}

		D3D12_COMPARISON_FUNC comparison(Compare op) {
			switch (op) {
				case Compare::None:
				case Compare::Always: return D3D12_COMPARISON_FUNC_ALWAYS;
				case Compare::Never: return D3D12_COMPARISON_FUNC_NEVER;
				case Compare::Less: return D3D12_COMPARISON_FUNC_LESS;
				case Compare::Equal: return D3D12_COMPARISON_FUNC_EQUAL;
				case Compare::LessOrEqual: return D3D12_COMPARISON_FUNC_LESS_EQUAL;
				case Compare::Greater: return D3D12_COMPARISON_FUNC_GREATER;
				case Compare::NotEqual: return D3D12_COMPARISON_FUNC_NOT_EQUAL;
				case Compare::GreaterOrEqual: return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
			}
			return D3D12_COMPARISON_FUNC_ALWAYS;
		}

		const char *batch_shader = R"(
			cbuffer Constants : register(b0) { row_major float4x4 u_matrix; };
			Texture2D u_texture : register(t0);
			SamplerState u_texture_sampler : register(s0);

			struct Vertex {
				float2 position : POS;
				float2 texcoord : TEX;
				float4 color : COL;
				float4 mask : MASK;
			};
			struct Varying {
				float4 position : SV_Position;
				float2 texcoord : TEX;
				float4 color : COL;
				float4 mask : MASK;
			};
			Varying vs_main(Vertex input) {
				Varying output;
				output.position = mul(float4(input.position, 0, 1), u_matrix);
				output.texcoord = input.texcoord;
				output.color = input.color;
				output.mask = input.mask;
				return output;
			}
			float4 ps_main(Varying input) : SV_Target {
				float4 color = u_texture.Sample(u_texture_sampler, input.texcoord);
				return (input.mask.x * color + input.mask.y * color.a + input.mask.z)
					* input.color;
			}
		)";

		struct Resource {
			ComPtr<ID3D12Resource> object;
			D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
		};

		struct TextureView {
			ComPtr<ID3D12DescriptorHeap> heap;
			D3D12_CPU_DESCRIPTOR_HANDLE handle() const {
				return heap->GetCPUDescriptorHandleForHeapStart();
			}
		};

		struct RenderAttachments {
			std::array<DXGI_FORMAT, 4> formats = {};
			std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 4> colors = {};
			UINT color_count = 0;
			DXGI_FORMAT depth_format = DXGI_FORMAT_UNKNOWN;
			D3D12_CPU_DESCRIPTOR_HANDLE depth = {};
		};

		struct Pipeline {
			VertexFormat vertices;
			VertexFormat instances;
			BlendMode blend;
			Compare depth;
			Cull cull;
			std::array<DXGI_FORMAT, 4> formats;
			DXGI_FORMAT depth_format;
			ComPtr<ID3D12PipelineState> state;
		};

		struct ShaderVariable {
			int uniform_index;
			UINT offset;
			UINT rows;
			UINT columns;
			UINT elements;
			bool column_major;
		};

		struct ShaderBinding {
			D3D12_DESCRIPTOR_RANGE_TYPE type;
			D3D12_SHADER_VISIBILITY visibility;
			UINT first_register;
			UINT count;
			UINT space;
			UINT constant_size = 0;
			std::vector<ShaderVariable> variables;
		};

		class D3D12_Shader : public Shader {
		  public:
			ComPtr<ID3DBlob> vertex;
			ComPtr<ID3DBlob> fragment;
			ComPtr<ID3D12RootSignature> root;
			StackVector<String, 16> semantics;
			StackVector<UINT, 16> semantic_indices;
			Vector<UniformInfo> uniform_list;
			std::vector<ShaderBinding> bindings;
			std::vector<Pipeline> pipelines;
			UINT resource_count = 0;
			UINT sampler_count = 0;

			Vector<UniformInfo> &uniforms() override { return uniform_list; }
			const Vector<UniformInfo> &uniforms() const override { return uniform_list; }
		};
	} // namespace

	class Renderer_D3D12;

	namespace {
		class D3D12_Texture : public Texture {
		  public:
			Renderer_D3D12 &renderer;
			const int texture_width;
			const int texture_height;
			const TextureFormat type;
			const bool framebuffer;
			Resource resource;
			TextureView view;

			D3D12_Texture(Renderer_D3D12 &renderer, int width, int height, TextureFormat type,
						  bool framebuffer)
				: renderer(renderer), texture_width(width), texture_height(height), type(type),
				  framebuffer(framebuffer) {}

			int width() const override { return texture_width; }
			int height() const override { return texture_height; }
			TextureFormat format() const override { return type; }
			bool is_framebuffer() const override { return framebuffer; }
			void set_data(const u8 *data) override;
			void get_data(u8 *data) override;
		};

		class D3D12_Target : public Target {
		  public:
			Renderer_D3D12 &renderer;
			Attachments attachments;

			explicit D3D12_Target(Renderer_D3D12 &renderer) : renderer(renderer) {}

			Attachments &textures() override { return attachments; }
			const Attachments &textures() const override { return attachments; }
			void clear(Color color, float depth, u8 stencil, ClearMask mask) override;
		};

		class D3D12_Mesh : public Mesh {
		  public:
			Renderer_D3D12 &renderer;
			ComPtr<ID3D12Resource> indices;
			ComPtr<ID3D12Resource> vertices;
			ComPtr<ID3D12Resource> instances;
			D3D12_INDEX_BUFFER_VIEW index_view = {};
			D3D12_VERTEX_BUFFER_VIEW vertex_view = {};
			D3D12_VERTEX_BUFFER_VIEW instance_view = {};
			VertexFormat vertex_format;
			VertexFormat instance_format;
			i64 num_indices = 0;
			i64 num_vertices = 0;
			i64 num_instances = 0;

			explicit D3D12_Mesh(Renderer_D3D12 &renderer) : renderer(renderer) {}

			void index_data(IndexFormat format, const void *data, i64 count) override;
			void vertex_data(const VertexFormat &format, const void *data, i64 count) override;
			void instance_data(const VertexFormat &format, const void *data, i64 count) override;
			i64 index_count() const override { return num_indices; }
			i64 vertex_count() const override { return num_vertices; }
			i64 instance_count() const override { return num_instances; }

		  private:
			void upload_vertices(const VertexFormat &format, const void *data, i64 count,
								 ComPtr<ID3D12Resource> &buffer, D3D12_VERTEX_BUFFER_VIEW &view,
								 VertexFormat &stored_format, i64 &stored_count);
		};

		struct DescriptorPage {
			ComPtr<ID3D12DescriptorHeap> resources;
			ComPtr<ID3D12DescriptorHeap> samplers;
			UINT resource_capacity = 0;
			UINT sampler_capacity = 0;
			UINT resources_used = 0;
			UINT samplers_used = 0;
		};
	} // namespace

	class Renderer_D3D12 : public Renderer {
	  public:
		bool init() override;
		void shutdown() override;
		void update() override {}
		void before_render() override;
		void after_render() override;
		bool get_draw_size(int *w, int *h) override;
		void render(const DrawCall &pass) override;
		void clear_backbuffer(Color color, float depth, u8 stencil, ClearMask mask) override;
		TextureRef create_texture(int width, int height, TextureFormat format) override;
		TargetRef create_target(int width, int height, const TextureFormat *formats,
								int count) override;
		ShaderRef create_shader(const ShaderData *data) override;
		MeshRef create_mesh() override { return MeshRef(new D3D12_Mesh(*this)); }

		void clear_target(const Attachments &attachments, Color color, float depth, u8 stencil,
						  ClearMask mask);
		void transfer_texture(D3D12_Texture &texture, const u8 *source, u8 *destination);
		ComPtr<ID3D12Resource> upload_buffer(const void *data, UINT size);

	  private:
		static constexpr UINT buffer_count = 2;
		static constexpr DXGI_FORMAT backbuffer_format = DXGI_FORMAT_B8G8R8A8_UNORM;
		ComPtr<ID3D12Device> device;
		ComPtr<ID3D12CommandQueue> queue;
		ComPtr<IDXGISwapChain3> swap_chain;
		ComPtr<ID3D12CommandAllocator> allocator;
		ComPtr<ID3D12GraphicsCommandList> commands;
		ComPtr<ID3D12Fence> fence;
		HANDLE fence_event = nullptr;
		UINT64 fence_value = 0;
		std::array<Resource, buffer_count> backbuffers;
		std::array<TextureView, buffer_count> backbuffer_views;
		TextureRef backbuffer_depth;
		Point drawable_size;
		Point window_size;
		bool recording = false;
		bool rendering_frame = false;
		bool failed = false;
		std::vector<ComPtr<IUnknown>> command_resources;
		std::vector<DescriptorPage> descriptor_pages;

		bool create_swap_chain(HWND window);
		bool create_backbuffers();
		bool begin_commands();
		bool submit(bool present = false);
		void transition(Resource &resource, D3D12_RESOURCE_STATES state);
		void keep_alive(IUnknown *resource);
		void finish_operation();
		ComPtr<ID3D12DescriptorHeap> create_heap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count,
												 bool visible = false);
		ComPtr<ID3D12Resource> create_buffer(UINT64 size, D3D12_HEAP_TYPE heap);
		TextureRef make_texture(int width, int height, TextureFormat format, bool framebuffer);
		RenderAttachments bind_attachments(const Attachments *attachments);
		void add_attachment(RenderAttachments &bound, D3D12_Texture &texture);
		void clear(const RenderAttachments &bound, Color color, float depth, u8 stencil,
				   ClearMask mask);
		DescriptorPage *descriptor_page(UINT resources, UINT samplers);
		bool bind_material(D3D12_Shader &shader, const Material &material,
						   const Attachments *targets);
		ID3D12PipelineState *pipeline(D3D12_Shader &shader, const D3D12_Mesh &mesh,
									  const DrawCall &pass, const RenderAttachments &targets,
									  bool instanced);
	};

	bool Renderer_D3D12::init() {
		const auto window = static_cast<HWND>(Platform::win32_get_hwnd());
		if (!window) {
			Log::error("SDL did not provide a Win32 window handle for D3D12");
			return false;
		}

		// Opt in to the debug layer when it is installed.
#if defined(_DEBUG) || defined(DEBUG)
		ComPtr<ID3D12Debug> debug;
		if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
			debug->EnableDebugLayer();
#endif

		if (!create_swap_chain(window))
			return false;

		if (!succeeded(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
													  IID_PPV_ARGS(&allocator)),
					   "create command allocator") ||
			!succeeded(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(),
												 nullptr, IID_PPV_ARGS(&commands)),
					   "create command list") ||
			!succeeded(commands->Close(), "close command list") ||
			!succeeded(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)),
					   "create fence"))
			return false;

		fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!fence_event) {
			Log::error("D3D12 could not create fence event");
			return false;
		}
		if (!create_backbuffers())
			return false;
		Platform::get_draw_size(&window_size.x, &window_size.y);

		info.type = RendererType::D3D12;
		info.instancing = true;
		info.max_texture_size = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
		info.origin_bottom_left = false;

		default_batcher_shader = Shader::create(
			{batch_shader, batch_shader, {{"POS", 0}, {"TEX", 0}, {"COL", 0}, {"MASK", 0}}});
		return static_cast<bool>(default_batcher_shader);
	}

	bool Renderer_D3D12::create_swap_chain(HWND window) {
		ComPtr<IDXGIFactory4> factory;
		if (!succeeded(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "create DXGI factory"))
			return false;

		if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
			Log::warn("D3D12 hardware device unavailable. Trying WARP.");
			ComPtr<IDXGIAdapter> warp;
			if (!succeeded(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "find WARP adapter") ||
				!succeeded(
					D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)),
					"create WARP device"))
				return false;
		}

		D3D12_COMMAND_QUEUE_DESC queue_desc = {};
		queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
		if (!succeeded(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)),
					   "create command queue"))
			return false;

		DXGI_SWAP_CHAIN_DESC1 desc = {};
		desc.Format = backbuffer_format;
		desc.SampleDesc.Count = 1;
		desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		desc.BufferCount = buffer_count;
		desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

		ComPtr<IDXGISwapChain1> chain;
		if (!succeeded(factory->CreateSwapChainForHwnd(queue.Get(), window, &desc, nullptr, nullptr,
													   &chain),
					   "create swap chain") ||
			!succeeded(chain.As(&swap_chain), "get swap chain interface"))
			return false;

		factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);

		ComPtr<IDXGIAdapter> adapter;
		DXGI_ADAPTER_DESC adapter_desc;
		if (SUCCEEDED(
				factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))) &&
			SUCCEEDED(adapter->GetDesc(&adapter_desc)))
			Log::info("D3D12 %ls", adapter_desc.Description);

		return true;
	}

	bool Renderer_D3D12::create_backbuffers() {
		for (UINT i = 0; i < buffer_count; ++i) {
			auto &buffer = backbuffers[i];
			if (!succeeded(swap_chain->GetBuffer(i, IID_PPV_ARGS(&buffer.object)),
						   "get backbuffer"))
				return false;

			buffer.state = D3D12_RESOURCE_STATE_PRESENT;
			auto &view = backbuffer_views[i];
			if (!view.heap)
				view.heap = create_heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1);
			if (!view.heap)
				return false;

			device->CreateRenderTargetView(buffer.object.Get(), nullptr, view.handle());
		}

		const auto desc = backbuffers[0].object->GetDesc();
		drawable_size = Point(static_cast<int>(desc.Width), static_cast<int>(desc.Height));
		backbuffer_depth =
			make_texture(drawable_size.x, drawable_size.y, TextureFormat::DepthStencil, true);
		return static_cast<bool>(backbuffer_depth);
	}

	void Renderer_D3D12::shutdown() {
		if (recording)
			submit();
		default_batcher_shader.reset();
		backbuffer_depth.reset();
		if (fence_event) {
			CloseHandle(fence_event);
			fence_event = nullptr;
		}
	}

	bool Renderer_D3D12::get_draw_size(int *w, int *h) {
		*w = drawable_size.x;
		*h = drawable_size.y;
		return true;
	}

	void Renderer_D3D12::before_render() {
		if (failed)
			return;

		Point size;
		Platform::get_draw_size(&size.x, &size.y);
		if (size.x > 0 && size.y > 0 && size != window_size) {
			for (auto &buffer : backbuffers)
				buffer.object.Reset();

			if (succeeded(
					swap_chain->ResizeBuffers(buffer_count, size.x, size.y, backbuffer_format, 0),
					"resize swap chain"))
				window_size = size;

			if (!create_backbuffers()) {
				failed = true;
				return;
			}
		}

		rendering_frame = begin_commands();
	}

	void Renderer_D3D12::after_render() {
		if (!rendering_frame || !recording)
			return;

		auto &buffer = backbuffers[swap_chain->GetCurrentBackBufferIndex()];
		transition(buffer, D3D12_RESOURCE_STATE_PRESENT);
		submit(true);
		rendering_frame = false;
	}

	bool Renderer_D3D12::begin_commands() {
		if (failed)
			return false;
		if (recording)
			return true;

		if (!succeeded(allocator->Reset(), "reset command allocator") ||
			!succeeded(commands->Reset(allocator.Get(), nullptr), "reset command list")) {
			failed = true;
			return false;
		}
		recording = true;
		return true;
	}

	bool Renderer_D3D12::submit(bool present) {
		if (!recording)
			return false;

		recording = false;
		if (!succeeded(commands->Close(), "close command list")) {
			failed = true;
			return false;
		}

		ID3D12CommandList *lists[] = {commands.Get()};
		queue->ExecuteCommandLists(1, lists);
		const HRESULT present_result =
			present ? swap_chain->Present(App::get_flag(Flags::VSync) ? 1 : 0, 0) : S_OK;
		if (!succeeded(queue->Signal(fence.Get(), ++fence_value), "signal fence") ||
			!succeeded(fence->SetEventOnCompletion(fence_value, fence_event), "set fence event") ||
			WaitForSingleObject(fence_event, INFINITE) != WAIT_OBJECT_0) {
			failed = true;
			Log::error("D3D12 could not synchronize the command queue");
			return false;
		}

		command_resources.clear();
		// Keep one descriptor page for the next submission.
		if (!descriptor_pages.empty()) {
			descriptor_pages.resize(1);
			descriptor_pages[0].resources_used = 0;
			descriptor_pages[0].samplers_used = 0;
		}
		failed = !succeeded(present_result, "present");
		return !failed;
	}

	void Renderer_D3D12::finish_operation() {
		if (!rendering_frame && recording) {
			transition(backbuffers[swap_chain->GetCurrentBackBufferIndex()],
					   D3D12_RESOURCE_STATE_PRESENT);
			submit();
		}
	}

	void Renderer_D3D12::keep_alive(IUnknown *resource) {
		command_resources.emplace_back(resource);
	}

	void Renderer_D3D12::transition(Resource &resource, D3D12_RESOURCE_STATES state) {
		if (resource.state == state)
			return;

		D3D12_RESOURCE_BARRIER barrier = {};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition.pResource = resource.object.Get();
		barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		barrier.Transition.StateBefore = resource.state;
		barrier.Transition.StateAfter = state;
		commands->ResourceBarrier(1, &barrier);
		resource.state = state;
	}

	ComPtr<ID3D12DescriptorHeap> Renderer_D3D12::create_heap(D3D12_DESCRIPTOR_HEAP_TYPE type,
															 UINT count, bool visible) {
		ComPtr<ID3D12DescriptorHeap> result;
		D3D12_DESCRIPTOR_HEAP_DESC desc = {};
		desc.Type = type;
		desc.NumDescriptors = count;
		desc.Flags =
			visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
		succeeded(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&result)),
				  "create descriptor heap");
		return result;
	}

	ComPtr<ID3D12Resource> Renderer_D3D12::create_buffer(UINT64 size, D3D12_HEAP_TYPE heap) {
		D3D12_HEAP_PROPERTIES properties = {};
		properties.Type = heap;
		properties.CreationNodeMask = properties.VisibleNodeMask = 1;

		D3D12_RESOURCE_DESC desc = {};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = size;
		desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		const auto state = heap == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST
															: D3D12_RESOURCE_STATE_GENERIC_READ;
		ComPtr<ID3D12Resource> result;
		succeeded(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state,
												  nullptr, IID_PPV_ARGS(&result)),
				  "create buffer");
		return result;
	}

	ComPtr<ID3D12Resource> Renderer_D3D12::upload_buffer(const void *data, UINT size) {
		auto buffer = create_buffer(size, D3D12_HEAP_TYPE_UPLOAD);
		const D3D12_RANGE no_reads = {0, 0};
		void *mapped = nullptr;
		if (!buffer || !succeeded(buffer->Map(0, &no_reads, &mapped), "map upload buffer"))
			return {};

		std::memcpy(mapped, data, size);
		buffer->Unmap(0, nullptr);
		return buffer;
	}

	TextureRef Renderer_D3D12::make_texture(int width, int height, TextureFormat format,
											bool framebuffer) {
		const auto dxgi_format = texture_format(format);
		if (width <= 0 || height <= 0 || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
			height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || dxgi_format == DXGI_FORMAT_UNKNOWN)
			return {};

		TextureRef result(new D3D12_Texture(*this, width, height, format, framebuffer));
		auto &texture = *static_cast<D3D12_Texture *>(result.get());
		const bool depth = format == TextureFormat::DepthStencil;

		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_DEFAULT;
		heap.CreationNodeMask = heap.VisibleNodeMask = 1;

		D3D12_RESOURCE_DESC desc = {};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = width;
		desc.Height = height;
		desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
		desc.Format = dxgi_format;
		if (depth)
			desc.Flags =
				D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
		else if (framebuffer)
			desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

		if (!succeeded(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
													   texture.resource.state, nullptr,
													   IID_PPV_ARGS(&texture.resource.object)),
					   "create texture"))
			return {};

		if (framebuffer) {
			texture.view.heap = create_heap(
				depth ? D3D12_DESCRIPTOR_HEAP_TYPE_DSV : D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1);
			if (!texture.view.heap)
				return {};
			if (depth)
				device->CreateDepthStencilView(texture.resource.object.Get(), nullptr,
											   texture.view.handle());
			else
				device->CreateRenderTargetView(texture.resource.object.Get(), nullptr,
											   texture.view.handle());
		}
		return result;
	}

	TextureRef Renderer_D3D12::create_texture(int width, int height, TextureFormat format) {
		return make_texture(width, height, format, false);
	}

	TargetRef Renderer_D3D12::create_target(int width, int height, const TextureFormat *formats,
											int count) {
		if (count <= 0 || count > Attachments::capacity)
			return {};

		int colors = 0;
		int depth = 0;
		TargetRef result(new D3D12_Target(*this));
		auto &textures = result->textures();
		for (int i = 0; i < count; ++i) {
			if (formats[i] == TextureFormat::DepthStencil)
				++depth;
			else
				++colors;
			if (colors > 4 || depth > 1)
				return {};

			auto texture = make_texture(width, height, formats[i], true);
			if (!texture)
				return {};
			textures.push_back(texture);
		}
		return result;
	}

	void Renderer_D3D12::add_attachment(RenderAttachments &bound, D3D12_Texture &texture) {
		keep_alive(texture.resource.object.Get());
		if (texture.format() == TextureFormat::DepthStencil) {
			transition(texture.resource, D3D12_RESOURCE_STATE_DEPTH_WRITE);
			bound.depth = texture.view.handle();
			bound.depth_format = texture_format(texture.format());
		} else {
			transition(texture.resource, D3D12_RESOURCE_STATE_RENDER_TARGET);
			const UINT index = bound.color_count++;
			bound.colors[index] = texture.view.handle();
			bound.formats[index] = texture_format(texture.format());
		}
	}

	RenderAttachments Renderer_D3D12::bind_attachments(const Attachments *attachments) {
		RenderAttachments result;
		if (attachments) {
			for (const auto &attachment : *attachments)
				add_attachment(result, *static_cast<D3D12_Texture *>(attachment.get()));
		} else {
			const auto index = swap_chain->GetCurrentBackBufferIndex();
			transition(backbuffers[index], D3D12_RESOURCE_STATE_RENDER_TARGET);
			result.colors[0] = backbuffer_views[index].handle();
			result.formats[0] = backbuffer_format;
			result.color_count = 1;
			add_attachment(result, *static_cast<D3D12_Texture *>(backbuffer_depth.get()));
		}
		return result;
	}

	void Renderer_D3D12::clear(const RenderAttachments &bound, Color color, float depth, u8 stencil,
							   ClearMask mask) {
		if (static_cast<int>(mask) & static_cast<int>(ClearMask::Color)) {
			const float values[] = {color.r / 255.0f, color.g / 255.0f, color.b / 255.0f,
									color.a / 255.0f};
			for (UINT i = 0; i < bound.color_count; ++i)
				commands->ClearRenderTargetView(bound.colors[i], values, 0, nullptr);
		}

		D3D12_CLEAR_FLAGS flags = {};
		if (static_cast<int>(mask) & static_cast<int>(ClearMask::Depth))
			flags |= D3D12_CLEAR_FLAG_DEPTH;
		if (static_cast<int>(mask) & static_cast<int>(ClearMask::Stencil))
			flags |= D3D12_CLEAR_FLAG_STENCIL;
		if (bound.depth.ptr && flags)
			commands->ClearDepthStencilView(bound.depth, flags, depth, stencil, 0, nullptr);
	}

	void Renderer_D3D12::clear_backbuffer(Color color, float depth, u8 stencil, ClearMask mask) {
		if (begin_commands()) {
			clear(bind_attachments(nullptr), color, depth, stencil, mask);
			finish_operation();
		}
	}

	void Renderer_D3D12::clear_target(const Attachments &attachments, Color color, float depth,
									  u8 stencil, ClearMask mask) {
		if (begin_commands()) {
			clear(bind_attachments(&attachments), color, depth, stencil, mask);
			finish_operation();
		}
	}

	void D3D12_Target::clear(Color color, float depth, u8 stencil, ClearMask mask) {
		renderer.clear_target(attachments, color, depth, stencil, mask);
	}

	namespace {
		// D24S8 is packed in Blah and split into two subresources by D3D12.
		void copy_texture_rows(u8 *linear, u8 *mapped,
							   const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &layout, UINT64 row_size,
							   int width, int height, UINT plane, bool depth_stencil, bool upload) {
			for (int y = 0; y < height; ++y) {
				auto *gpu_row = mapped + layout.Offset +
								static_cast<std::size_t>(y) * layout.Footprint.RowPitch;
				if (!depth_stencil) {
					auto *cpu_row = linear + y * row_size;
					if (upload)
						std::memcpy(gpu_row, cpu_row, row_size);
					else
						std::memcpy(cpu_row, gpu_row, row_size);
					continue;
				}

				const auto plane_stride = row_size / width;
				auto *cpu_row = linear + static_cast<std::size_t>(y) * width * 4;
				const UINT component_offset = plane == 0 ? 0 : 3;
				const UINT component_size = plane == 0 ? 3 : 1;
				const UINT gpu_offset = plane == 1 && plane_stride == 4 ? 3 : 0;
				if (upload)
					std::memset(gpu_row, 0, row_size);

				for (int x = 0; x < width; ++x) {
					auto *cpu = cpu_row + x * 4 + component_offset;
					auto *gpu = gpu_row + x * plane_stride + gpu_offset;
					if (upload)
						std::memcpy(gpu, cpu, component_size);
					else
						std::memcpy(cpu, gpu, component_size);
				}
			}
		}
	} // namespace

	void Renderer_D3D12::transfer_texture(D3D12_Texture &texture, const u8 *source,
										  u8 *destination) {
		const bool upload = source != nullptr;
		const bool depth_stencil = texture.format() == TextureFormat::DepthStencil;
		const UINT plane_count = depth_stencil ? 2 : 1;
		const auto desc = texture.resource.object->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT layouts[2] = {};
		UINT64 row_sizes[2] = {};
		UINT64 size = 0;
		device->GetCopyableFootprints(&desc, 0, plane_count, 0, layouts, nullptr, row_sizes, &size);

		auto staging =
			create_buffer(size, upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_READBACK);
		if (!staging)
			return;

		const D3D12_RANGE no_reads = {0, 0};
		if (upload) {
			void *mapped = nullptr;
			if (!succeeded(staging->Map(0, &no_reads, &mapped), "map texture upload"))
				return;
			for (UINT i = 0; i < plane_count; ++i)
				copy_texture_rows(const_cast<u8 *>(source), static_cast<u8 *>(mapped), layouts[i],
								  row_sizes[i], texture.width(), texture.height(), i, depth_stencil,
								  true);
			staging->Unmap(0, nullptr);
		}

		if (!begin_commands())
			return;

		keep_alive(texture.resource.object.Get());
		keep_alive(staging.Get());
		transition(texture.resource,
				   upload ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE);
		for (UINT i = 0; i < plane_count; ++i) {
			D3D12_TEXTURE_COPY_LOCATION image = {};
			image.pResource = texture.resource.object.Get();
			image.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			image.SubresourceIndex = i;
			D3D12_TEXTURE_COPY_LOCATION buffer = {};
			buffer.pResource = staging.Get();
			buffer.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
			buffer.PlacedFootprint = layouts[i];
			commands->CopyTextureRegion(upload ? &image : &buffer, 0, 0, 0,
										upload ? &buffer : &image, nullptr);
		}

		if (upload) {
			finish_operation();
			return;
		}

		if (!submit())
			return;

		const D3D12_RANGE read_range = {0, static_cast<SIZE_T>(size)};
		void *mapped = nullptr;
		if (succeeded(staging->Map(0, &read_range, &mapped), "map texture readback")) {
			for (UINT i = 0; i < plane_count; ++i)
				copy_texture_rows(destination, static_cast<u8 *>(mapped), layouts[i], row_sizes[i],
								  texture.width(), texture.height(), i, depth_stencil, false);
			staging->Unmap(0, &no_reads);
		}
		if (rendering_frame)
			rendering_frame = begin_commands();
	}

	void D3D12_Texture::set_data(const u8 *data) {
		if (data)
			renderer.transfer_texture(*this, data, nullptr);
	}

	void D3D12_Texture::get_data(u8 *data) {
		if (data)
			renderer.transfer_texture(*this, nullptr, data);
	}

	void D3D12_Mesh::index_data(IndexFormat format, const void *data, i64 count) {
		const UINT stride = format == IndexFormat::UInt16 ? 2 : 4;
		if (count <= 0) {
			indices.Reset();
			index_view = {};
			num_indices = 0;
			return;
		}
		if (!data || count > UINT_MAX / stride)
			return;

		const UINT size = static_cast<UINT>(count) * stride;
		auto buffer = renderer.upload_buffer(data, size);
		if (!buffer)
			return;

		index_view.BufferLocation = buffer->GetGPUVirtualAddress();
		index_view.SizeInBytes = size;
		index_view.Format =
			format == IndexFormat::UInt16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
		indices = std::move(buffer);
		num_indices = count;
	}

	void D3D12_Mesh::upload_vertices(const VertexFormat &format, const void *data, i64 count,
									 ComPtr<ID3D12Resource> &buffer, D3D12_VERTEX_BUFFER_VIEW &view,
									 VertexFormat &stored_format, i64 &stored_count) {
		if (count <= 0) {
			buffer.Reset();
			view = {};
			stored_format = {};
			stored_count = 0;
			return;
		}
		if (!data || format.stride <= 0 || count > UINT_MAX / static_cast<UINT>(format.stride))
			return;

		const UINT size = static_cast<UINT>(count) * static_cast<UINT>(format.stride);
		auto upload = renderer.upload_buffer(data, size);
		if (!upload)
			return;

		view = {upload->GetGPUVirtualAddress(), size, static_cast<UINT>(format.stride)};
		buffer = std::move(upload);
		stored_format = format;
		stored_count = count;
	}

	void D3D12_Mesh::vertex_data(const VertexFormat &format, const void *data, i64 count) {
		upload_vertices(format, data, count, vertices, vertex_view, vertex_format, num_vertices);
	}

	void D3D12_Mesh::instance_data(const VertexFormat &format, const void *data, i64 count) {
		upload_vertices(format, data, count, instances, instance_view, instance_format,
						num_instances);
	}

	namespace {
		bool compile_stage(const String &source, const char *entry, const char *profile,
						   ComPtr<ID3DBlob> &blob) {
			ComPtr<ID3DBlob> errors;
			const auto hr =
				D3DCompile(source.cstr(), source.length(), nullptr, nullptr, nullptr, entry,
						   profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &errors);
			if (FAILED(hr) && errors)
				Log::error("%s", static_cast<const char *>(errors->GetBufferPointer()));
			return succeeded(hr, "compile shader");
		}

		UniformType uniform_type(const D3D12_SHADER_TYPE_DESC &type) {
			if (type.Type != D3D_SVT_FLOAT)
				return UniformType::None;

			if (type.Class == D3D_SVC_SCALAR || type.Class == D3D_SVC_VECTOR) {
				switch (type.Columns) {
					case 1: return UniformType::Float;
					case 2: return UniformType::Float2;
					case 3: return UniformType::Float3;
					case 4: return UniformType::Float4;
				}
			}
			if (type.Class == D3D_SVC_MATRIX_ROWS || type.Class == D3D_SVC_MATRIX_COLUMNS) {
				if ((type.Rows == 3 && type.Columns == 2) || (type.Rows == 2 && type.Columns == 3))
					return UniformType::Mat3x2;
				if (type.Rows == 4 && type.Columns == 4)
					return UniformType::Mat4x4;
			}
			return UniformType::None;
		}

		int add_uniform(D3D12_Shader &shader, const char *name, UniformType type, ShaderType stage,
						UINT first_register, UINT count) {
			for (int i = 0; i < shader.uniform_list.size(); ++i) {
				auto &uniform = shader.uniform_list[i];
				if (uniform.name == name) {
					if (uniform.type != type ||
						uniform.register_index != static_cast<int>(first_register) ||
						uniform.array_length != static_cast<int>(count)) {
						Log::error("D3D12 shader uniform '%s' has conflicting declarations", name);
						return -1;
					}
					uniform.shader = static_cast<ShaderType>(static_cast<int>(uniform.shader) |
															 static_cast<int>(stage));
					return i;
				}
			}

			UniformInfo uniform = {};
			uniform.name = name;
			uniform.type = type;
			uniform.shader = stage;
			uniform.register_index = first_register;
			uniform.array_length = count;
			shader.uniform_list.push_back(uniform);
			return shader.uniform_list.size() - 1;
		}

		bool reflect_constants(D3D12_Shader &shader, ShaderBinding &binding,
							   ID3D12ShaderReflectionConstantBuffer *buffer, ShaderType stage) {
			D3D12_SHADER_BUFFER_DESC desc;
			if (!succeeded(buffer->GetDesc(&desc), "reflect constant buffer"))
				return false;

			binding.constant_size = desc.Size;
			for (UINT i = 0; i < desc.Variables; ++i) {
				auto *variable = buffer->GetVariableByIndex(i);
				D3D12_SHADER_VARIABLE_DESC var;
				D3D12_SHADER_TYPE_DESC type;
				if (!succeeded(variable->GetDesc(&var), "reflect uniform") ||
					!succeeded(variable->GetType()->GetDesc(&type), "reflect uniform type"))
					return false;
				if (!(var.uFlags & D3D_SVF_USED))
					continue;

				const auto kind = uniform_type(type);
				if (kind == UniformType::None) {
					Log::error("D3D12 shader uniform '%s' has an unsupported type", var.Name);
					return false;
				}

				const int index =
					add_uniform(shader, var.Name, kind, stage, 0, std::max(1u, type.Elements));
				if (index < 0)
					return false;

				binding.variables.push_back({index, var.StartOffset, type.Rows, type.Columns,
											 type.Elements, type.Class == D3D_SVC_MATRIX_COLUMNS});
			}
			return true;
		}

		bool reflect_stage(D3D12_Shader &shader, ID3DBlob *blob, ShaderType stage) {
			ComPtr<ID3D12ShaderReflection> reflection;
			D3D12_SHADER_DESC desc;
			if (!succeeded(D3DReflect(blob->GetBufferPointer(), blob->GetBufferSize(),
									  IID_PPV_ARGS(&reflection)),
						   "reflect shader") ||
				!succeeded(reflection->GetDesc(&desc), "get shader description"))
				return false;

			for (UINT i = 0; i < desc.BoundResources; ++i) {
				D3D12_SHADER_INPUT_BIND_DESC input;
				if (!succeeded(reflection->GetResourceBindingDesc(i, &input),
							   "reflect shader resource"))
					return false;

				if (!input.BindCount || input.BindCount == UINT_MAX ||
					input.BindCount > D3D12_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT ||
					input.BindPoint > INT_MAX - input.BindCount) {
					Log::error("D3D12 shader resource '%s' needs a bounded register range",
							   input.Name);
					return false;
				}

				ShaderBinding binding = {};
				binding.visibility = stage == ShaderType::Vertex ? D3D12_SHADER_VISIBILITY_VERTEX
																 : D3D12_SHADER_VISIBILITY_PIXEL;
				binding.first_register = input.BindPoint;
				binding.count = input.BindCount;
				binding.space = input.Space;
				if (input.Type == D3D_SIT_CBUFFER && input.BindCount == 1) {
					binding.type = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
					if (!reflect_constants(shader, binding,
										   reflection->GetConstantBufferByName(input.Name), stage))
						return false;
				} else if (input.Type == D3D_SIT_TEXTURE &&
						   input.Dimension == D3D_SRV_DIMENSION_TEXTURE2D) {
					binding.type = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
					if (add_uniform(shader, input.Name, UniformType::Texture2D, stage,
									input.BindPoint, input.BindCount) < 0)
						return false;
				} else if (input.Type == D3D_SIT_SAMPLER) {
					binding.type = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
					if (add_uniform(shader, input.Name, UniformType::Sampler2D, stage,
									input.BindPoint, input.BindCount) < 0)
						return false;
				} else {
					Log::error("D3D12 shader resource '%s' has an unsupported type", input.Name);
					return false;
				}

				if (binding.type == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER)
					shader.sampler_count += binding.count;
				else
					shader.resource_count += binding.count;
				shader.bindings.push_back(std::move(binding));
			}
			return true;
		}

		UINT table_group(const ShaderBinding &binding) {
			const UINT stage = binding.visibility == D3D12_SHADER_VISIBILITY_VERTEX ? 0 : 2;
			return stage + (binding.type == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER ? 1 : 0);
		}

		UINT aligned_constant_size(UINT size) {
			constexpr UINT alignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
			return (size + alignment - 1) & ~(alignment - 1);
		}

		void write_constants(u8 *data, const ShaderBinding &binding, const D3D12_Shader &shader,
							 const Material &material) {
			for (const auto &variable : binding.variables) {
				const auto &uniform = shader.uniform_list[variable.uniform_index];
				const auto *value = material.get_value(uniform.name.cstr());
				if (!value)
					continue;

				const UINT components = variable.rows * variable.columns;
				auto *start = data + variable.offset;
				const UINT major = variable.column_major ? variable.columns : variable.rows;
				const UINT minor = variable.column_major ? variable.rows : variable.columns;
				const bool matrix = variable.rows > 1;
				const UINT stride = matrix ? major * 16 : 16;
				for (UINT element = 0; element < std::max(1u, variable.elements); ++element) {
					auto *output = start + element * stride;
					if (!matrix || !variable.column_major) {
						for (UINT row = 0; row < major; ++row)
							std::memcpy(output + row * 16, value + row * minor,
										minor * sizeof(float));
					} else {
						for (UINT column = 0; column < major; ++column)
							for (UINT row = 0; row < minor; ++row)
								std::memcpy(output + column * 16 + row * sizeof(float),
											value + row * major + column, sizeof(float));
					}
					value += components;
				}
			}
		}

		D3D12_SAMPLER_DESC sampler_desc(const TextureSampler &sampler) {
			D3D12_SAMPLER_DESC desc = {};
			desc.Filter = sampler.filter == TextureFilter::Linear ? D3D12_FILTER_MIN_MAG_MIP_LINEAR
																  : D3D12_FILTER_MIN_MAG_MIP_POINT;
			desc.AddressU = sampler.wrap_x == TextureWrap::Clamp ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP
																 : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
			desc.AddressV = sampler.wrap_y == TextureWrap::Clamp ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP
																 : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
			desc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
			desc.MaxAnisotropy = 1;
			desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
			desc.MaxLOD = D3D12_FLOAT32_MAX;
			return desc;
		}
	} // namespace

	ShaderRef Renderer_D3D12::create_shader(const ShaderData *data) {
		ShaderRef result(new D3D12_Shader());
		auto &shader = *static_cast<D3D12_Shader *>(result.get());
		if (!compile_stage(data->vertex, "vs_main", "vs_5_1", shader.vertex) ||
			!compile_stage(data->fragment, "ps_main", "ps_5_1", shader.fragment) ||
			!reflect_stage(shader, shader.vertex.Get(), ShaderType::Vertex) ||
			!reflect_stage(shader, shader.fragment.Get(), ShaderType::Fragment))
			return {};

		for (const auto &attribute : data->hlsl_attributes) {
			if (!attribute.semantic_name || attribute.semantic_index < 0)
				return {};
			shader.semantics.push_back(attribute.semantic_name);
			shader.semantic_indices.push_back(static_cast<UINT>(attribute.semantic_index));
		}

		std::array<std::vector<D3D12_DESCRIPTOR_RANGE>, 4> tables;
		for (const auto &binding : shader.bindings) {
			tables[table_group(binding)].push_back({binding.type, binding.count,
													binding.first_register, binding.space,
													D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND});
		}

		D3D12_ROOT_PARAMETER parameters[4] = {};
		UINT count = 0;
		for (UINT i = 0; i < tables.size(); ++i) {
			if (tables[i].empty())
				continue;

			auto &parameter = parameters[count++];
			parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			parameter.DescriptorTable = {static_cast<UINT>(tables[i].size()), tables[i].data()};
			parameter.ShaderVisibility =
				i < 2 ? D3D12_SHADER_VISIBILITY_VERTEX : D3D12_SHADER_VISIBILITY_PIXEL;
		}

		D3D12_ROOT_SIGNATURE_DESC desc = {};
		desc.NumParameters = count;
		desc.pParameters = parameters;
		desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
		ComPtr<ID3DBlob> serialized;
		ComPtr<ID3DBlob> errors;
		const auto hr =
			D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors);
		if (FAILED(hr) && errors)
			Log::error("%s", static_cast<const char *>(errors->GetBufferPointer()));
		if (!succeeded(hr, "serialize root signature") ||
			!succeeded(device->CreateRootSignature(0, serialized->GetBufferPointer(),
												   serialized->GetBufferSize(),
												   IID_PPV_ARGS(&shader.root)),
					   "create root signature"))
			return {};
		return result;
	}

	DescriptorPage *Renderer_D3D12::descriptor_page(UINT resources, UINT samplers) {
		if (!descriptor_pages.empty()) {
			auto &page = descriptor_pages.back();
			if (resources <= page.resource_capacity - page.resources_used &&
				samplers <= page.sampler_capacity - page.samplers_used)
				return &page;
		}

		DescriptorPage page;
		page.resource_capacity = std::max(resources, 1024u);
		page.sampler_capacity = std::max(samplers, 128u);
		page.resources =
			create_heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, page.resource_capacity, true);
		page.samplers =
			create_heap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, page.sampler_capacity, true);
		if (!page.resources || !page.samplers)
			return nullptr;
		descriptor_pages.push_back(std::move(page));
		return &descriptor_pages.back();
	}

	bool Renderer_D3D12::bind_material(D3D12_Shader &shader, const Material &material,
									   const Attachments *targets) {
		if (shader.bindings.empty())
			return true;

		auto *page = descriptor_page(shader.resource_count, shader.sampler_count);
		if (!page)
			return false;

		// Pack all the draw's constants into one buffer with a 256-byte-aligned CBV per block.
		UINT constant_size = 0;
		for (const auto &binding : shader.bindings)
			constant_size += aligned_constant_size(binding.constant_size);

		ComPtr<ID3D12Resource> constants;
		if (constant_size) {
			std::vector<u8> data(constant_size);
			UINT offset = 0;
			for (const auto &binding : shader.bindings) {
				if (binding.type == D3D12_DESCRIPTOR_RANGE_TYPE_CBV) {
					write_constants(data.data() + offset, binding, shader, material);
					offset += aligned_constant_size(binding.constant_size);
				}
			}
			constants = upload_buffer(data.data(), constant_size);
			if (!constants)
				return false;
			keep_alive(constants.Get());
		}

		ID3D12DescriptorHeap *heaps[] = {page->resources.Get(), page->samplers.Get()};
		commands->SetDescriptorHeaps(2, heaps);
		const UINT resource_stride =
			device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		const UINT sampler_stride =
			device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
		const auto resource_cpu = page->resources->GetCPUDescriptorHandleForHeapStart();
		const auto resource_gpu = page->resources->GetGPUDescriptorHandleForHeapStart();
		const auto sampler_cpu = page->samplers->GetCPUDescriptorHandleForHeapStart();
		const auto sampler_gpu = page->samplers->GetGPUDescriptorHandleForHeapStart();
		UINT root_index = 0;
		UINT constant_offset = 0;
		for (UINT group = 0; group < 4; ++group) {
			bool bound_table = false;
			for (const auto &binding : shader.bindings) {
				if (table_group(binding) != group)
					continue;

				const bool sampler = binding.type == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
				if (!bound_table) {
					const auto offset = sampler ? page->samplers_used * sampler_stride
												: page->resources_used * resource_stride;
					const auto heap_start = sampler ? sampler_gpu.ptr : resource_gpu.ptr;
					commands->SetGraphicsRootDescriptorTable(root_index++, {heap_start + offset});
					bound_table = true;
				}

				if (sampler) {
					for (UINT i = 0; i < binding.count; ++i) {
						const auto desc =
							sampler_desc(material.get_sampler(binding.first_register + i));
						device->CreateSampler(
							&desc, {sampler_cpu.ptr + page->samplers_used++ * sampler_stride});
					}
				} else if (binding.type == D3D12_DESCRIPTOR_RANGE_TYPE_CBV) {
					const UINT size = aligned_constant_size(binding.constant_size);
					const D3D12_CONSTANT_BUFFER_VIEW_DESC desc = {
						constants->GetGPUVirtualAddress() + constant_offset, size};
					device->CreateConstantBufferView(
						&desc, {resource_cpu.ptr + page->resources_used++ * resource_stride});
					constant_offset += size;
				} else {
					for (UINT i = 0; i < binding.count; ++i) {
						auto ref = material.get_texture(binding.first_register + i);
						auto *texture = static_cast<D3D12_Texture *>(ref.get());
						// Sampling a render attachment in its own draw is unsupported.
						if (targets)
							for (const auto &attachment : *targets)
								if (attachment == ref)
									texture = nullptr;

						ID3D12Resource *resource = nullptr;
						D3D12_SHADER_RESOURCE_VIEW_DESC desc = {};
						desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
						desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
						desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
						desc.Texture2D.MipLevels = 1;
						if (texture && texture->format() != TextureFormat::DepthStencil) {
							resource = texture->resource.object.Get();
							desc.Format = texture_format(texture->format());
							transition(texture->resource,
									   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
										   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
							keep_alive(resource);
						}
						device->CreateShaderResourceView(
							resource, &desc,
							{resource_cpu.ptr + page->resources_used++ * resource_stride});
					}
				}
			}
		}
		return true;
	}

	ID3D12PipelineState *Renderer_D3D12::pipeline(D3D12_Shader &shader, const D3D12_Mesh &mesh,
												  const DrawCall &pass,
												  const RenderAttachments &targets,
												  bool instanced) {
		const VertexFormat instances = instanced ? mesh.instance_format : VertexFormat();
		auto blend = pass.blend;
		blend.rgba = 0; // The blend constant is set on the command list.
		for (const auto &cached : shader.pipelines) {
			if (cached.blend == blend && cached.cull == pass.cull && cached.depth == pass.depth &&
				cached.formats == targets.formats && cached.depth_format == targets.depth_format &&
				same_format(cached.vertices, mesh.vertex_format) &&
				same_format(cached.instances, instances))
				return cached.state.Get();
		}

		std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
		const VertexFormat *formats[] = {&mesh.vertex_format, &instances};
		for (UINT slot = 0; slot < 2; ++slot) {
			for (const auto &attribute : formats[slot]->attributes) {
				if (attribute.index < 0 || attribute.index >= shader.semantics.size()) {
					Log::error("D3D12 vertex attribute %d has no HLSL semantic", attribute.index);
					return nullptr;
				}

				D3D12_INPUT_ELEMENT_DESC element = {};
				element.SemanticName = shader.semantics[attribute.index].cstr();
				element.SemanticIndex = shader.semantic_indices[attribute.index];
				element.Format = vertex_format(attribute.type, attribute.normalized);
				element.InputSlot = slot;
				element.AlignedByteOffset = D3D12_APPEND_ALIGNED_ELEMENT;
				element.InputSlotClass = slot == 0 ? D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA
												   : D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
				element.InstanceDataStepRate = slot;
				elements.push_back(element);
			}
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
		desc.pRootSignature = shader.root.Get();
		desc.VS = {shader.vertex->GetBufferPointer(), shader.vertex->GetBufferSize()};
		desc.PS = {shader.fragment->GetBufferPointer(), shader.fragment->GetBufferSize()};
		desc.InputLayout = {elements.data(), static_cast<UINT>(elements.size())};
		desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		desc.SampleMask = UINT_MAX;
		desc.SampleDesc.Count = 1;

		auto &rt_blend = desc.BlendState.RenderTarget[0];
		rt_blend.BlendEnable =
			blend.color_src != BlendFactor::One || blend.color_dst != BlendFactor::Zero ||
			blend.alpha_src != BlendFactor::One || blend.alpha_dst != BlendFactor::Zero ||
			blend.color_op != BlendOp::Add || blend.alpha_op != BlendOp::Add;
		rt_blend.SrcBlend = blend_factor(blend.color_src, false);
		rt_blend.DestBlend = blend_factor(blend.color_dst, false);
		rt_blend.BlendOp = blend_op(blend.color_op);
		rt_blend.SrcBlendAlpha = blend_factor(blend.alpha_src, true);
		rt_blend.DestBlendAlpha = blend_factor(blend.alpha_dst, true);
		rt_blend.BlendOpAlpha = blend_op(blend.alpha_op);
		rt_blend.LogicOp = D3D12_LOGIC_OP_NOOP;
		rt_blend.RenderTargetWriteMask = static_cast<UINT8>(blend.mask);

		desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		if (pass.cull == Cull::Front)
			desc.RasterizerState.CullMode = D3D12_CULL_MODE_FRONT;
		else if (pass.cull == Cull::Back)
			desc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
		desc.RasterizerState.FrontCounterClockwise = true;
		// Blah's batch projection puts z=0 slightly outside the D3D depth range.
		desc.RasterizerState.DepthClipEnable = false;

		desc.DepthStencilState.DepthEnable = pass.depth != Compare::None && targets.depth.ptr != 0;
		desc.DepthStencilState.DepthWriteMask = desc.DepthStencilState.DepthEnable
													? D3D12_DEPTH_WRITE_MASK_ALL
													: D3D12_DEPTH_WRITE_MASK_ZERO;
		desc.DepthStencilState.DepthFunc = comparison(pass.depth);
		desc.DepthStencilState.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
											D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
		desc.DepthStencilState.BackFace = desc.DepthStencilState.FrontFace;

		desc.NumRenderTargets = targets.color_count;
		std::copy_n(targets.formats.begin(), targets.color_count, desc.RTVFormats);
		desc.DSVFormat = targets.depth_format;

		Pipeline entry = {mesh.vertex_format,	instances, blend,
						  pass.depth,			pass.cull, targets.formats,
						  targets.depth_format, {}};
		if (!succeeded(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&entry.state)),
					   "create graphics pipeline"))
			return nullptr;

		shader.pipelines.push_back(std::move(entry));
		return shader.pipelines.back().state.Get();
	}

	void Renderer_D3D12::render(const DrawCall &pass) {
		auto &mesh = *static_cast<D3D12_Mesh *>(pass.mesh.get());
		if (!mesh.indices || !mesh.vertices || pass.index_start < 0 || pass.index_count <= 0 ||
			pass.index_start >= mesh.num_indices || pass.viewport.w <= 0 || pass.viewport.h <= 0)
			return;

		const auto shader_ref = pass.material->shader();
		auto &shader = *static_cast<D3D12_Shader *>(shader_ref.get());
		const bool instanced = mesh.instances && pass.instance_count > 0;
		const auto *attachments =
			!pass.target || pass.target == App::backbuffer() ? nullptr : &pass.target->textures();
		if (!begin_commands())
			return;

		const auto targets = bind_attachments(attachments);
		auto *state = pipeline(shader, mesh, pass, targets, instanced);
		if (!state) {
			finish_operation();
			return;
		}
		commands->SetGraphicsRootSignature(shader.root.Get());
		if (!bind_material(shader, *pass.material.get(), attachments)) {
			finish_operation();
			return;
		}

		keep_alive(state);
		keep_alive(shader.root.Get());
		keep_alive(mesh.indices.Get());
		keep_alive(mesh.vertices.Get());

		commands->SetPipelineState(state);
		commands->OMSetRenderTargets(targets.color_count, targets.colors.data(), FALSE,
									 targets.depth.ptr ? &targets.depth : nullptr);

		const auto color = Color::from_rgba(pass.blend.rgba);
		const float blend[] = {color.r / 255.0f, color.g / 255.0f, color.b / 255.0f,
							   color.a / 255.0f};
		commands->OMSetBlendFactor(blend);

		const D3D12_VIEWPORT viewport = {
			pass.viewport.x, pass.viewport.y, pass.viewport.w, pass.viewport.h, 0, 1};
		commands->RSSetViewports(1, &viewport);
		const auto target_size =
			attachments ? Point(pass.target->width(), pass.target->height()) : drawable_size;
		const auto rect = pass.has_scissor ? pass.scissor
										   : Rectf(0, 0, static_cast<float>(target_size.x),
												   static_cast<float>(target_size.y));
		const D3D12_RECT scissor = {static_cast<LONG>(rect.x), static_cast<LONG>(rect.y),
									static_cast<LONG>(rect.x + rect.w),
									static_cast<LONG>(rect.y + rect.h)};
		commands->RSSetScissorRects(1, &scissor);

		commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		commands->IASetIndexBuffer(&mesh.index_view);
		commands->IASetVertexBuffers(0, 1, &mesh.vertex_view);
		UINT instance_count = 1;
		if (instanced) {
			keep_alive(mesh.instances.Get());
			commands->IASetVertexBuffers(1, 1, &mesh.instance_view);
			instance_count = static_cast<UINT>(std::min(pass.instance_count, mesh.num_instances));
		}

		const auto index_count = std::min(pass.index_count, mesh.num_indices - pass.index_start);
		commands->DrawIndexedInstanced(static_cast<UINT>(index_count), instance_count,
									   static_cast<UINT>(pass.index_start), 0, 0);
		finish_operation();
	}
} // namespace Blah

#else

#include "blah_renderer.h"

#endif

Blah::Renderer *Blah::Renderer::try_make_d3d12() {
#ifdef BLAH_RENDERER_D3D12
	return new Renderer_D3D12();
#else
	return nullptr;
#endif
}
