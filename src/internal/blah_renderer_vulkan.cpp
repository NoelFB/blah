#ifdef BLAH_RENDERER_VULKAN

#include "blah_platform.h"
#include "blah_renderer.h"

#include <SDL3/SDL.h>
#include <spirv_reflect.h>
#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace Blah {
	namespace {
		bool gpu_ok(bool ok, const char *operation) {
			if (!ok)
				Log::error("Vulkan %s failed: %s", operation, SDL_GetError());
			return ok;
		}

		// Application-owned graphics references can outlive App::run.
		// Release their SDL handles before destroying the GPU device.
		struct Device {
			SDL_GPUDevice *handle = nullptr;
			std::unordered_map<void *, void (*)(SDL_GPUDevice *, void *)> resources;

			template <class T, void(SDLCALL *Release)(SDL_GPUDevice *, T *)> T *track(T *object) {
				if (object) {
					resources.emplace(object, [](SDL_GPUDevice *gpu, void *ptr) {
						Release(gpu, static_cast<T *>(ptr));
					});
				}
				return object;
			}

			template <class T> void release(T *&object) {
				if (handle && object) {
					auto found = resources.find(object);
					if (found != resources.end()) {
						found->second(handle, object);
						resources.erase(found);
					}
				}
				object = nullptr;
			}

			void shutdown() {
				for (const auto &resource : resources)
					resource.second(handle, resource.first);
				resources.clear();
				SDL_DestroyGPUDevice(handle);
				handle = nullptr;
			}
		};

		SDL_GPUTextureFormat pixel_format(TextureFormat format) {
			switch (format) {
				case TextureFormat::R: return SDL_GPU_TEXTUREFORMAT_R8_UNORM;
				case TextureFormat::RG: return SDL_GPU_TEXTUREFORMAT_R8G8_UNORM;
				case TextureFormat::RGBA: return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				case TextureFormat::DepthStencil: return SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT;
				default: return SDL_GPU_TEXTUREFORMAT_INVALID;
			}
		}

		struct VertexElement {
			SDL_GPUVertexElementFormat format;
			Uint32 size;
		};

		VertexElement vertex_element(const VertexAttribute &attr) {
			switch (attr.type) {
				case VertexType::Float: return {SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 4};
				case VertexType::Float2: return {SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 8};
				case VertexType::Float3: return {SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 12};
				case VertexType::Float4: return {SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 16};
				case VertexType::Byte4:
					return {attr.normalized ? SDL_GPU_VERTEXELEMENTFORMAT_BYTE4_NORM
											: SDL_GPU_VERTEXELEMENTFORMAT_BYTE4,
							4};
				case VertexType::UByte4:
					return {attr.normalized ? SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM
											: SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4,
							4};
				case VertexType::Short2:
					return {attr.normalized ? SDL_GPU_VERTEXELEMENTFORMAT_SHORT2_NORM
											: SDL_GPU_VERTEXELEMENTFORMAT_SHORT2,
							4};
				case VertexType::UShort2:
					return {attr.normalized ? SDL_GPU_VERTEXELEMENTFORMAT_USHORT2_NORM
											: SDL_GPU_VERTEXELEMENTFORMAT_USHORT2,
							4};
				case VertexType::Short4:
					return {attr.normalized ? SDL_GPU_VERTEXELEMENTFORMAT_SHORT4_NORM
											: SDL_GPU_VERTEXELEMENTFORMAT_SHORT4,
							8};
				case VertexType::UShort4:
					return {attr.normalized ? SDL_GPU_VERTEXELEMENTFORMAT_USHORT4_NORM
											: SDL_GPU_VERTEXELEMENTFORMAT_USHORT4,
							8};
				default: return {SDL_GPU_VERTEXELEMENTFORMAT_INVALID, 0};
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

		SDL_GPUBlendFactor blend_factor(BlendFactor factor) {
			switch (factor) {
				case BlendFactor::Zero: return SDL_GPU_BLENDFACTOR_ZERO;
				case BlendFactor::One: return SDL_GPU_BLENDFACTOR_ONE;
				case BlendFactor::SrcColor: return SDL_GPU_BLENDFACTOR_SRC_COLOR;
				case BlendFactor::OneMinusSrcColor: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
				case BlendFactor::DstColor: return SDL_GPU_BLENDFACTOR_DST_COLOR;
				case BlendFactor::OneMinusDstColor: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR;
				case BlendFactor::SrcAlpha: return SDL_GPU_BLENDFACTOR_SRC_ALPHA;
				case BlendFactor::OneMinusSrcAlpha: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
				case BlendFactor::DstAlpha: return SDL_GPU_BLENDFACTOR_DST_ALPHA;
				case BlendFactor::OneMinusDstAlpha: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
				case BlendFactor::ConstantColor:
				case BlendFactor::ConstantAlpha: return SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
				case BlendFactor::OneMinusConstantColor:
				case BlendFactor::OneMinusConstantAlpha:
					return SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR;
				case BlendFactor::SrcAlphaSaturate: return SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE;
				default: return SDL_GPU_BLENDFACTOR_INVALID;
			}
		}

		SDL_GPUBlendOp blend_op(BlendOp op) {
			switch (op) {
				case BlendOp::Add: return SDL_GPU_BLENDOP_ADD;
				case BlendOp::Subtract: return SDL_GPU_BLENDOP_SUBTRACT;
				case BlendOp::ReverseSubtract: return SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
				case BlendOp::Min: return SDL_GPU_BLENDOP_MIN;
				case BlendOp::Max: return SDL_GPU_BLENDOP_MAX;
			}
			return SDL_GPU_BLENDOP_ADD;
		}

		SDL_GPUCompareOp compare_op(Compare depth) {
			switch (depth) {
				case Compare::Never: return SDL_GPU_COMPAREOP_NEVER;
				case Compare::Less: return SDL_GPU_COMPAREOP_LESS;
				case Compare::Equal: return SDL_GPU_COMPAREOP_EQUAL;
				case Compare::LessOrEqual: return SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
				case Compare::Greater: return SDL_GPU_COMPAREOP_GREATER;
				case Compare::NotEqual: return SDL_GPU_COMPAREOP_NOT_EQUAL;
				case Compare::GreaterOrEqual: return SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
				default: return SDL_GPU_COMPAREOP_ALWAYS;
			}
		}

		SDL_FColor gpu_color(Color rgba) {
			return {rgba.r / 255.0f, rgba.g / 255.0f, rgba.b / 255.0f, rgba.a / 255.0f};
		}

		struct RenderAttachments {
			std::array<SDL_GPUColorTargetInfo, 4> colors = {};
			std::array<SDL_GPUTextureFormat, 4> formats = {};
			Uint32 count = 0;
			SDL_GPUDepthStencilTargetInfo depth = {};
			SDL_GPUTextureFormat depth_format = SDL_GPU_TEXTUREFORMAT_INVALID;
			bool valid = true;
		};

		struct Pipeline {
			VertexFormat vertices;
			VertexFormat instances;
			BlendMode blend;
			Compare depth;
			Cull cull;
			std::array<SDL_GPUTextureFormat, 4> formats;
			SDL_GPUTextureFormat depth_format;
			SDL_GPUGraphicsPipeline *handle;
		};

		struct UniformMember {
			int uniform;
			Uint32 offset;
			Uint32 count;
			Uint32 array_stride;
			Uint32 major_count;
			Uint32 minor_count;
			Uint32 matrix_stride;
			bool row_major;
		};

		struct UniformBlock {
			Uint32 binding;
			std::vector<Uint8> data;
			std::vector<UniformMember> members;
		};

		struct ShaderStage {
			SDL_GPUShader *handle = nullptr;
			std::vector<int> sampler_slots;
			std::vector<UniformBlock> blocks;
		};

		class VulkanShader : public Shader {
		  public:
			Ref<Device> gpu;
			ShaderStage vertex;
			ShaderStage fragment;
			Vector<UniformInfo> uniform_list;
			std::vector<Pipeline> pipelines;

			explicit VulkanShader(const Ref<Device> &gpu) : gpu(gpu) {}

			~VulkanShader() override {
				for (auto &pipeline : pipelines)
					gpu->release(pipeline.handle);
				gpu->release(vertex.handle);
				gpu->release(fragment.handle);
			}

			Vector<UniformInfo> &uniforms() override { return uniform_list; }
			const Vector<UniformInfo> &uniforms() const override { return uniform_list; }
		};
	} // namespace

	class Renderer_Vulkan;

	namespace {
		class VulkanTexture : public Texture {
		  public:
			Ref<Device> gpu;
			Renderer_Vulkan &renderer;
			SDL_GPUTexture *handle = nullptr;
			SDL_GPUTextureFormat gpu_format;
			int texture_width;
			int texture_height;
			TextureFormat texture_format;
			bool framebuffer;

			VulkanTexture(const Ref<Device> &gpu, Renderer_Vulkan &renderer, int width, int height,
						  TextureFormat format, SDL_GPUTextureFormat gpu_format, bool framebuffer)
				: gpu(gpu), renderer(renderer), gpu_format(gpu_format), texture_width(width),
				  texture_height(height), texture_format(format), framebuffer(framebuffer) {}

			~VulkanTexture() override { gpu->release(handle); }
			int width() const override { return texture_width; }
			int height() const override { return texture_height; }
			TextureFormat format() const override { return texture_format; }
			bool is_framebuffer() const override { return framebuffer; }
			void set_data(const u8 *data) override;
			void get_data(u8 *data) override;
		};

		class VulkanTarget : public Target {
		  public:
			Ref<Device> gpu;
			Renderer_Vulkan &renderer;
			Attachments attachments;

			VulkanTarget(const Ref<Device> &gpu, Renderer_Vulkan &renderer)
				: gpu(gpu), renderer(renderer) {}

			Attachments &textures() override { return attachments; }
			const Attachments &textures() const override { return attachments; }
			void clear(Color color, float depth, u8 stencil, ClearMask mask) override;
		};

		struct MeshBuffer {
			SDL_GPUBuffer *handle = nullptr;
			Uint32 capacity = 0;
			i64 count = 0;
		};

		class VulkanMesh : public Mesh {
		  public:
			Ref<Device> gpu;
			Renderer_Vulkan &renderer;
			MeshBuffer indices;
			MeshBuffer vertices;
			MeshBuffer instances;
			IndexFormat index_format = IndexFormat::UInt16;
			VertexFormat vertex_format;
			VertexFormat instance_format;

			VulkanMesh(const Ref<Device> &gpu, Renderer_Vulkan &renderer)
				: gpu(gpu), renderer(renderer) {}
			~VulkanMesh() override {
				gpu->release(indices.handle);
				gpu->release(vertices.handle);
				gpu->release(instances.handle);
			}

			void index_data(IndexFormat format, const void *data, i64 count) override;
			void vertex_data(const VertexFormat &format, const void *data, i64 count) override;
			void instance_data(const VertexFormat &format, const void *data, i64 count) override;
			i64 index_count() const override { return indices.count; }
			i64 vertex_count() const override { return vertices.count; }
			i64 instance_count() const override { return instances.count; }
		};
	} // namespace

	class Renderer_Vulkan : public Renderer {
	  public:
		bool init() override;
		void shutdown() override;
		void update() override {}
		void before_render() override;
		void after_render() override;
		void set_app_flags(u32 flags) override;
		bool get_draw_size(int *w, int *h) override;
		void render(const DrawCall &pass) override;
		void clear_backbuffer(Color color, float depth, u8 stencil, ClearMask mask) override;
		TextureRef create_texture(int width, int height, TextureFormat format) override;
		TargetRef create_target(int width, int height, const TextureFormat *formats,
								int count) override;
		ShaderRef create_shader(const ShaderData *data) override;
		MeshRef create_mesh() override { return MeshRef(new VulkanMesh(gpu, *this)); }

		void clear_target(const Attachments *attachments, Color color, float depth, u8 stencil,
						  ClearMask mask);
		void transfer_texture(VulkanTexture &texture, const u8 *source, u8 *destination);
		bool upload_mesh(MeshBuffer &buffer, SDL_GPUBufferUsageFlags usage, int stride,
						 const void *data, i64 count);

	  private:
		Ref<Device> gpu = Ref<Device>(new Device());
		SDL_Window *window = nullptr;
		bool claimed = false;
		bool in_frame = false;
		SDL_GPUCommandBuffer *commands = nullptr;
		TextureRef backbuffer_color;
		TextureRef backbuffer_depth;
		TextureRef white_texture;
		Point drawable_size;
		SDL_GPUTextureFormat depth_format = SDL_GPU_TEXTUREFORMAT_INVALID;
		SDL_GPUPresentMode present_mode = SDL_GPU_PRESENTMODE_VSYNC;
		std::vector<std::pair<TextureSampler, SDL_GPUSampler *>> samplers;

		bool begin();
		bool submit(bool wait);
		void finish_operation();
		bool resize(Point size);
		TextureRef make_texture(int width, int height, TextureFormat format, bool framebuffer);
		RenderAttachments attachments_for(const Attachments *attachments);
		SDL_GPUSampler *get_sampler(const TextureSampler &sampler);
		SDL_GPUGraphicsPipeline *pipeline(VulkanShader &shader, const VulkanMesh &mesh,
										  const DrawCall &pass,
										  const RenderAttachments &attachments, bool instanced);
		bool material_bindings(const Material &material, const RenderAttachments &targets,
							   std::array<SDL_GPUTextureSamplerBinding, 16> &bindings,
							   const ShaderStage &stage);
	};

	namespace {
		/* Built-in batch shaders compiled with glslang -V.

		   batch.vert
		   #version 450
		   layout(location = 0) in vec2 position;
		   layout(location = 1) in vec2 texcoord;
		   layout(location = 2) in vec4 color;
		   layout(location = 3) in vec4 mask;
		   layout(location = 0) out vec2 uv;
		   layout(location = 1) out vec4 tint;
		   layout(location = 2) out vec4 weights;
		   layout(std140, set = 1, binding = 0) uniform Batch { mat4 u_matrix; };
		   void main() {
			   gl_Position = u_matrix * vec4(position, 0, 1);
			   gl_Position.z = clamp(gl_Position.z, 0, gl_Position.w);
			   uv = texcoord;
			   tint = color;
			   weights = mask;
		   }

		   batch.frag
		   #version 450
		   layout(location = 0) in vec2 uv;
		   layout(location = 1) in vec4 tint;
		   layout(location = 2) in vec4 weights;
		   layout(location = 0) out vec4 color;
		   layout(set = 2, binding = 0) uniform sampler2D u_texture;
		   void main() {
			   vec4 pixel = texture(u_texture, uv);
			   color = (weights.x * pixel + weights.y * pixel.a + weights.z) * tint;
		   }
		*/
		constexpr u32 batch_vert[] = {
			0x07230203, 0x00010000, 0x0008000b, 0x00000037, 0x00000000, 0x00020011, 0x00000001,
			0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
			0x00000000, 0x00000001, 0x000d000f, 0x00000000, 0x00000004, 0x6e69616d, 0x00000000,
			0x0000000d, 0x00000019, 0x0000002d, 0x0000002e, 0x00000030, 0x00000032, 0x00000034,
			0x00000035, 0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004, 0x6e69616d,
			0x00000000, 0x00060005, 0x0000000b, 0x505f6c67, 0x65567265, 0x78657472, 0x00000000,
			0x00060006, 0x0000000b, 0x00000000, 0x505f6c67, 0x7469736f, 0x006e6f69, 0x00070006,
			0x0000000b, 0x00000001, 0x505f6c67, 0x746e696f, 0x657a6953, 0x00000000, 0x00070006,
			0x0000000b, 0x00000002, 0x435f6c67, 0x4470696c, 0x61747369, 0x0065636e, 0x00070006,
			0x0000000b, 0x00000003, 0x435f6c67, 0x446c6c75, 0x61747369, 0x0065636e, 0x00030005,
			0x0000000d, 0x00000000, 0x00040005, 0x00000011, 0x63746142, 0x00000068, 0x00060006,
			0x00000011, 0x00000000, 0x616d5f75, 0x78697274, 0x00000000, 0x00030005, 0x00000013,
			0x00000000, 0x00050005, 0x00000019, 0x69736f70, 0x6e6f6974, 0x00000000, 0x00030005,
			0x0000002d, 0x00007675, 0x00050005, 0x0000002e, 0x63786574, 0x64726f6f, 0x00000000,
			0x00040005, 0x00000030, 0x746e6974, 0x00000000, 0x00040005, 0x00000032, 0x6f6c6f63,
			0x00000072, 0x00040005, 0x00000034, 0x67696577, 0x00737468, 0x00040005, 0x00000035,
			0x6b73616d, 0x00000000, 0x00030047, 0x0000000b, 0x00000002, 0x00050048, 0x0000000b,
			0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000000b, 0x00000001, 0x0000000b,
			0x00000001, 0x00050048, 0x0000000b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048,
			0x0000000b, 0x00000003, 0x0000000b, 0x00000004, 0x00030047, 0x00000011, 0x00000002,
			0x00040048, 0x00000011, 0x00000000, 0x00000005, 0x00050048, 0x00000011, 0x00000000,
			0x00000007, 0x00000010, 0x00050048, 0x00000011, 0x00000000, 0x00000023, 0x00000000,
			0x00040047, 0x00000013, 0x00000021, 0x00000000, 0x00040047, 0x00000013, 0x00000022,
			0x00000001, 0x00040047, 0x00000019, 0x0000001e, 0x00000000, 0x00040047, 0x0000002d,
			0x0000001e, 0x00000000, 0x00040047, 0x0000002e, 0x0000001e, 0x00000001, 0x00040047,
			0x00000030, 0x0000001e, 0x00000001, 0x00040047, 0x00000032, 0x0000001e, 0x00000002,
			0x00040047, 0x00000034, 0x0000001e, 0x00000002, 0x00040047, 0x00000035, 0x0000001e,
			0x00000003, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016,
			0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040015,
			0x00000008, 0x00000020, 0x00000000, 0x0004002b, 0x00000008, 0x00000009, 0x00000001,
			0x0004001c, 0x0000000a, 0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007,
			0x00000006, 0x0000000a, 0x0000000a, 0x00040020, 0x0000000c, 0x00000003, 0x0000000b,
			0x0004003b, 0x0000000c, 0x0000000d, 0x00000003, 0x00040015, 0x0000000e, 0x00000020,
			0x00000001, 0x0004002b, 0x0000000e, 0x0000000f, 0x00000000, 0x00040018, 0x00000010,
			0x00000007, 0x00000004, 0x0003001e, 0x00000011, 0x00000010, 0x00040020, 0x00000012,
			0x00000002, 0x00000011, 0x0004003b, 0x00000012, 0x00000013, 0x00000002, 0x00040020,
			0x00000014, 0x00000002, 0x00000010, 0x00040017, 0x00000017, 0x00000006, 0x00000002,
			0x00040020, 0x00000018, 0x00000001, 0x00000017, 0x0004003b, 0x00000018, 0x00000019,
			0x00000001, 0x0004002b, 0x00000006, 0x0000001b, 0x00000000, 0x0004002b, 0x00000006,
			0x0000001c, 0x3f800000, 0x00040020, 0x00000021, 0x00000003, 0x00000007, 0x0004002b,
			0x00000008, 0x00000023, 0x00000002, 0x00040020, 0x00000024, 0x00000003, 0x00000006,
			0x0004002b, 0x00000008, 0x00000027, 0x00000003, 0x00040020, 0x0000002c, 0x00000003,
			0x00000017, 0x0004003b, 0x0000002c, 0x0000002d, 0x00000003, 0x0004003b, 0x00000018,
			0x0000002e, 0x00000001, 0x0004003b, 0x00000021, 0x00000030, 0x00000003, 0x00040020,
			0x00000031, 0x00000001, 0x00000007, 0x0004003b, 0x00000031, 0x00000032, 0x00000001,
			0x0004003b, 0x00000021, 0x00000034, 0x00000003, 0x0004003b, 0x00000031, 0x00000035,
			0x00000001, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
			0x00000005, 0x00050041, 0x00000014, 0x00000015, 0x00000013, 0x0000000f, 0x0004003d,
			0x00000010, 0x00000016, 0x00000015, 0x0004003d, 0x00000017, 0x0000001a, 0x00000019,
			0x00050051, 0x00000006, 0x0000001d, 0x0000001a, 0x00000000, 0x00050051, 0x00000006,
			0x0000001e, 0x0000001a, 0x00000001, 0x00070050, 0x00000007, 0x0000001f, 0x0000001d,
			0x0000001e, 0x0000001b, 0x0000001c, 0x00050091, 0x00000007, 0x00000020, 0x00000016,
			0x0000001f, 0x00050041, 0x00000021, 0x00000022, 0x0000000d, 0x0000000f, 0x0003003e,
			0x00000022, 0x00000020, 0x00060041, 0x00000024, 0x00000025, 0x0000000d, 0x0000000f,
			0x00000023, 0x0004003d, 0x00000006, 0x00000026, 0x00000025, 0x00060041, 0x00000024,
			0x00000028, 0x0000000d, 0x0000000f, 0x00000027, 0x0004003d, 0x00000006, 0x00000029,
			0x00000028, 0x0008000c, 0x00000006, 0x0000002a, 0x00000001, 0x0000002b, 0x00000026,
			0x0000001b, 0x00000029, 0x00060041, 0x00000024, 0x0000002b, 0x0000000d, 0x0000000f,
			0x00000023, 0x0003003e, 0x0000002b, 0x0000002a, 0x0004003d, 0x00000017, 0x0000002f,
			0x0000002e, 0x0003003e, 0x0000002d, 0x0000002f, 0x0004003d, 0x00000007, 0x00000033,
			0x00000032, 0x0003003e, 0x00000030, 0x00000033, 0x0004003d, 0x00000007, 0x00000036,
			0x00000035, 0x0003003e, 0x00000034, 0x00000036, 0x000100fd, 0x00010038,
		};
		constexpr u32 batch_frag[] = {
			0x07230203, 0x00010000, 0x0008000b, 0x00000031, 0x00000000, 0x00020011, 0x00000001,
			0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
			0x00000000, 0x00000001, 0x0009000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000,
			0x00000011, 0x00000015, 0x00000017, 0x0000002e, 0x00030010, 0x00000004, 0x00000007,
			0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000,
			0x00040005, 0x00000009, 0x65786970, 0x0000006c, 0x00050005, 0x0000000d, 0x65745f75,
			0x72757478, 0x00000065, 0x00030005, 0x00000011, 0x00007675, 0x00040005, 0x00000015,
			0x6f6c6f63, 0x00000072, 0x00040005, 0x00000017, 0x67696577, 0x00737468, 0x00040005,
			0x0000002e, 0x746e6974, 0x00000000, 0x00040047, 0x0000000d, 0x00000021, 0x00000000,
			0x00040047, 0x0000000d, 0x00000022, 0x00000002, 0x00040047, 0x00000011, 0x0000001e,
			0x00000000, 0x00040047, 0x00000015, 0x0000001e, 0x00000000, 0x00040047, 0x00000017,
			0x0000001e, 0x00000002, 0x00040047, 0x0000002e, 0x0000001e, 0x00000001, 0x00020013,
			0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020,
			0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000007,
			0x00000007, 0x00090019, 0x0000000a, 0x00000006, 0x00000001, 0x00000000, 0x00000000,
			0x00000000, 0x00000001, 0x00000000, 0x0003001b, 0x0000000b, 0x0000000a, 0x00040020,
			0x0000000c, 0x00000000, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000000,
			0x00040017, 0x0000000f, 0x00000006, 0x00000002, 0x00040020, 0x00000010, 0x00000001,
			0x0000000f, 0x0004003b, 0x00000010, 0x00000011, 0x00000001, 0x00040020, 0x00000014,
			0x00000003, 0x00000007, 0x0004003b, 0x00000014, 0x00000015, 0x00000003, 0x00040020,
			0x00000016, 0x00000001, 0x00000007, 0x0004003b, 0x00000016, 0x00000017, 0x00000001,
			0x00040015, 0x00000018, 0x00000020, 0x00000000, 0x0004002b, 0x00000018, 0x00000019,
			0x00000000, 0x00040020, 0x0000001a, 0x00000001, 0x00000006, 0x0004002b, 0x00000018,
			0x0000001f, 0x00000001, 0x0004002b, 0x00000018, 0x00000022, 0x00000003, 0x00040020,
			0x00000023, 0x00000007, 0x00000006, 0x0004002b, 0x00000018, 0x00000029, 0x00000002,
			0x0004003b, 0x00000016, 0x0000002e, 0x00000001, 0x00050036, 0x00000002, 0x00000004,
			0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003b, 0x00000008, 0x00000009,
			0x00000007, 0x0004003d, 0x0000000b, 0x0000000e, 0x0000000d, 0x0004003d, 0x0000000f,
			0x00000012, 0x00000011, 0x00050057, 0x00000007, 0x00000013, 0x0000000e, 0x00000012,
			0x0003003e, 0x00000009, 0x00000013, 0x00050041, 0x0000001a, 0x0000001b, 0x00000017,
			0x00000019, 0x0004003d, 0x00000006, 0x0000001c, 0x0000001b, 0x0004003d, 0x00000007,
			0x0000001d, 0x00000009, 0x0005008e, 0x00000007, 0x0000001e, 0x0000001d, 0x0000001c,
			0x00050041, 0x0000001a, 0x00000020, 0x00000017, 0x0000001f, 0x0004003d, 0x00000006,
			0x00000021, 0x00000020, 0x00050041, 0x00000023, 0x00000024, 0x00000009, 0x00000022,
			0x0004003d, 0x00000006, 0x00000025, 0x00000024, 0x00050085, 0x00000006, 0x00000026,
			0x00000021, 0x00000025, 0x00070050, 0x00000007, 0x00000027, 0x00000026, 0x00000026,
			0x00000026, 0x00000026, 0x00050081, 0x00000007, 0x00000028, 0x0000001e, 0x00000027,
			0x00050041, 0x0000001a, 0x0000002a, 0x00000017, 0x00000029, 0x0004003d, 0x00000006,
			0x0000002b, 0x0000002a, 0x00070050, 0x00000007, 0x0000002c, 0x0000002b, 0x0000002b,
			0x0000002b, 0x0000002b, 0x00050081, 0x00000007, 0x0000002d, 0x00000028, 0x0000002c,
			0x0004003d, 0x00000007, 0x0000002f, 0x0000002e, 0x00050085, 0x00000007, 0x00000030,
			0x0000002d, 0x0000002f, 0x0003003e, 0x00000015, 0x00000030, 0x000100fd, 0x00010038,
		};
	} // namespace

	bool Renderer_Vulkan::init() {
#if defined(DEBUG) || defined(_DEBUG)
		constexpr bool debug = true;
#else
		constexpr bool debug = false;
#endif
		gpu->handle = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, debug, "vulkan");
		if (!gpu_ok(gpu->handle != nullptr, "create SDL GPU device"))
			return false;

		window = static_cast<SDL_Window *>(Platform::sdl_window());
		claimed = SDL_ClaimWindowForGPUDevice(gpu->handle, window);
		if (!gpu_ok(claimed, "claim window"))
			return false;

		for (auto format :
			 {SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT, SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT}) {
			if (SDL_GPUTextureSupportsFormat(gpu->handle, format, SDL_GPU_TEXTURETYPE_2D,
											 SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
				depth_format = format;
				break;
			}
		}

		Point size;
		Platform::get_draw_size(&size.x, &size.y);
		if (size.x <= 0 || size.y <= 0)
			size = Point(1, 1);
		if (!resize(size))
			return false;

		white_texture = make_texture(1, 1, TextureFormat::RGBA, false);
		if (!white_texture)
			return false;
		const u8 white[] = {255, 255, 255, 255};
		white_texture->set_data(white);

		info.type = RendererType::Vulkan;
		info.instancing = true;
		// Vulkan guarantees at least this size. SDL can accept larger textures on capable devices.
		info.max_texture_size = 4096;
		info.origin_bottom_left = false;

		ShaderData data;
		std::memcpy(data.spirv_vertex.expand(SDL_arraysize(batch_vert)), batch_vert,
					sizeof(batch_vert));
		std::memcpy(data.spirv_fragment.expand(SDL_arraysize(batch_frag)), batch_frag,
					sizeof(batch_frag));
		default_batcher_shader = Shader::create(data);
		const auto properties = SDL_GetGPUDeviceProperties(gpu->handle);
		Log::info("Vulkan %s",
				  SDL_GetStringProperty(properties, SDL_PROP_GPU_DEVICE_NAME_STRING, ""));
		return static_cast<bool>(default_batcher_shader);
	}

	void Renderer_Vulkan::shutdown() {
		if (!gpu->handle)
			return;
		if (commands)
			submit(false);
		SDL_WaitForGPUIdle(gpu->handle);
		default_batcher_shader.reset();
		white_texture.reset();
		backbuffer_color.reset();
		backbuffer_depth.reset();
		if (claimed)
			SDL_ReleaseWindowFromGPUDevice(gpu->handle, window);
		gpu->shutdown();
	}

	bool Renderer_Vulkan::get_draw_size(int *w, int *h) {
		*w = drawable_size.x;
		*h = drawable_size.y;
		return true;
	}

	bool Renderer_Vulkan::resize(Point size) {
		auto color = make_texture(size.x, size.y, TextureFormat::RGBA, true);
		auto depth = make_texture(size.x, size.y, TextureFormat::DepthStencil, true);
		if (!color || !depth)
			return false;
		backbuffer_color = std::move(color);
		backbuffer_depth = std::move(depth);
		drawable_size = size;
		return true;
	}

	void Renderer_Vulkan::set_app_flags(u32 flags) {
		auto mode = SDL_GPU_PRESENTMODE_VSYNC;
		if (!(flags & Flags::VSync)) {
			if (SDL_WindowSupportsGPUPresentMode(gpu->handle, window,
												 SDL_GPU_PRESENTMODE_IMMEDIATE))
				mode = SDL_GPU_PRESENTMODE_IMMEDIATE;
			else if (SDL_WindowSupportsGPUPresentMode(gpu->handle, window,
													  SDL_GPU_PRESENTMODE_MAILBOX))
				mode = SDL_GPU_PRESENTMODE_MAILBOX;
		}
		if (mode != present_mode &&
			gpu_ok(SDL_SetGPUSwapchainParameters(gpu->handle, window,
												 SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode),
				   "set present mode"))
			present_mode = mode;
	}

	void Renderer_Vulkan::before_render() {
		Point size;
		Platform::get_draw_size(&size.x, &size.y);
		if (size.x > 0 && size.y > 0 && size != drawable_size)
			resize(size);
		in_frame = true;
	}

	void Renderer_Vulkan::after_render() {
		in_frame = false;
		if (!begin())
			return;

		// Keep rendering and readbacks independent of swapchain acquisition.
		SDL_GPUTexture *swapchain = nullptr;
		Uint32 width = 0, height = 0;
		if (gpu_ok(SDL_WaitAndAcquireGPUSwapchainTexture(commands, window, &swapchain, &width,
														 &height),
				   "acquire swapchain texture") &&
			swapchain) {
			auto *color = static_cast<VulkanTexture *>(backbuffer_color.get());
			SDL_GPUBlitInfo blit = {};
			blit.source.texture = color->handle;
			blit.source.w = drawable_size.x;
			blit.source.h = drawable_size.y;
			blit.destination.texture = swapchain;
			blit.destination.w = width;
			blit.destination.h = height;
			blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
			blit.filter = SDL_GPU_FILTER_NEAREST;
			SDL_BlitGPUTexture(commands, &blit);
		}
		submit(false);
	}

	bool Renderer_Vulkan::begin() {
		if (!commands)
			commands = SDL_AcquireGPUCommandBuffer(gpu->handle);
		return gpu_ok(commands != nullptr, "acquire command buffer");
	}

	bool Renderer_Vulkan::submit(bool wait) {
		auto *buffer = commands;
		commands = nullptr;
		if (!wait)
			return gpu_ok(SDL_SubmitGPUCommandBuffer(buffer), "submit commands");

		auto *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(buffer);
		if (!gpu_ok(fence != nullptr, "submit readback"))
			return false;

		const bool ok =
			gpu_ok(SDL_WaitForGPUFences(gpu->handle, true, &fence, 1), "wait for readback");
		SDL_ReleaseGPUFence(gpu->handle, fence);
		return ok;
	}

	void Renderer_Vulkan::finish_operation() {
		if (!in_frame && commands)
			submit(false);
	}

	TextureRef Renderer_Vulkan::make_texture(int width, int height, TextureFormat format,
											 bool framebuffer) {
		const bool depth = format == TextureFormat::DepthStencil;
		const auto native_format = depth ? depth_format : pixel_format(format);
		if (width <= 0 || height <= 0 || native_format == SDL_GPU_TEXTUREFORMAT_INVALID)
			return {};

		SDL_GPUTextureCreateInfo desc = {};
		desc.type = SDL_GPU_TEXTURETYPE_2D;
		desc.format = native_format;
		desc.usage =
			depth ? SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET : SDL_GPU_TEXTUREUSAGE_SAMPLER;
		if (!depth && framebuffer)
			desc.usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
		desc.width = width;
		desc.height = height;
		desc.layer_count_or_depth = desc.num_levels = 1;
		desc.sample_count = SDL_GPU_SAMPLECOUNT_1;
		if (!SDL_GPUTextureSupportsFormat(gpu->handle, native_format, desc.type, desc.usage))
			return {};

		TextureRef result(
			new VulkanTexture(gpu, *this, width, height, format, native_format, framebuffer));
		auto *texture = static_cast<VulkanTexture *>(result.get());
		texture->handle = gpu->track<SDL_GPUTexture, SDL_ReleaseGPUTexture>(
			SDL_CreateGPUTexture(gpu->handle, &desc));
		if (!gpu_ok(texture->handle != nullptr, "create texture"))
			return {};
		return result;
	}

	TextureRef Renderer_Vulkan::create_texture(int width, int height, TextureFormat format) {
		return make_texture(width, height, format, false);
	}

	TargetRef Renderer_Vulkan::create_target(int width, int height, const TextureFormat *formats,
											 int count) {
		if (count < 1 || count > Attachments::capacity)
			return {};

		TargetRef result(new VulkanTarget(gpu, *this));
		int color_count = 0;
		int depth_count = 0;
		for (int i = 0; i < count; ++i) {
			if (formats[i] == TextureFormat::DepthStencil)
				++depth_count;
			else
				++color_count;
			if (color_count > 4 || depth_count > 1)
				return {};
			auto texture = make_texture(width, height, formats[i], true);
			if (!texture)
				return {};
			result->textures().push_back(texture);
		}
		return result;
	}

	RenderAttachments Renderer_Vulkan::attachments_for(const Attachments *attachments) {
		RenderAttachments result;
		Attachments backbuffer;
		if (!attachments) {
			backbuffer.push_back(backbuffer_color);
			backbuffer.push_back(backbuffer_depth);
			attachments = &backbuffer;
		}

		for (const auto &ref : *attachments) {
			auto *texture = static_cast<VulkanTexture *>(ref.get());
			if (!texture || !texture->is_framebuffer()) {
				result.valid = false;
				return result;
			}
			if (texture->format() == TextureFormat::DepthStencil) {
				if (result.depth.texture) {
					result.valid = false;
					return result;
				}
				result.depth.texture = texture->handle;
				result.depth.load_op = result.depth.stencil_load_op = SDL_GPU_LOADOP_LOAD;
				result.depth.store_op = result.depth.stencil_store_op = SDL_GPU_STOREOP_STORE;
				result.depth_format = texture->gpu_format;
			} else {
				if (result.count == result.colors.size()) {
					result.valid = false;
					return result;
				}
				const auto index = result.count++;
				result.colors[index].texture = texture->handle;
				result.colors[index].load_op = SDL_GPU_LOADOP_LOAD;
				result.colors[index].store_op = SDL_GPU_STOREOP_STORE;
				result.formats[index] = texture->gpu_format;
			}
		}
		result.valid = result.count > 0 || result.depth.texture;
		return result;
	}

	void Renderer_Vulkan::clear_target(const Attachments *attachments, Color color, float depth,
									   u8 stencil, ClearMask mask) {
		auto targets = attachments_for(attachments);
		if (!targets.valid)
			return;

		const auto bits = static_cast<int>(mask);
		const auto clear_color = bits & static_cast<int>(ClearMask::Color);
		const auto clear_depth = bits & static_cast<int>(ClearMask::Depth);
		const auto clear_stencil = bits & static_cast<int>(ClearMask::Stencil);
		if ((!targets.count || !clear_color) &&
			(!targets.depth.texture || (!clear_depth && !clear_stencil)))
			return;
		if (!begin())
			return;

		if (clear_color) {
			for (Uint32 i = 0; i < targets.count; ++i) {
				targets.colors[i].load_op = SDL_GPU_LOADOP_CLEAR;
				targets.colors[i].clear_color = gpu_color(color);
				targets.colors[i].cycle = true;
			}
		}
		if (clear_depth) {
			targets.depth.load_op = SDL_GPU_LOADOP_CLEAR;
			targets.depth.clear_depth = depth;
		}
		if (clear_stencil) {
			targets.depth.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
			targets.depth.clear_stencil = stencil;
		}
		targets.depth.cycle = clear_depth && clear_stencil;
		auto *pass = SDL_BeginGPURenderPass(commands, targets.colors.data(), targets.count,
											targets.depth.texture ? &targets.depth : nullptr);
		if (gpu_ok(pass != nullptr, "begin clear pass"))
			SDL_EndGPURenderPass(pass);
		finish_operation();
	}

	void Renderer_Vulkan::clear_backbuffer(Color color, float depth, u8 stencil, ClearMask mask) {
		clear_target(nullptr, color, depth, stencil, mask);
	}

	void VulkanTarget::clear(Color color, float depth, u8 stencil, ClearMask mask) {
		if (gpu->handle)
			renderer.clear_target(&attachments, color, depth, stencil, mask);
	}

	void VulkanTexture::set_data(const u8 *data) {
		if (gpu->handle && data)
			renderer.transfer_texture(*this, data, nullptr);
	}

	void VulkanTexture::get_data(u8 *data) {
		if (gpu->handle && data)
			renderer.transfer_texture(*this, nullptr, data);
	}

	void Renderer_Vulkan::transfer_texture(VulkanTexture &texture, const u8 *source,
										   u8 *destination) {
		if (texture.format() == TextureFormat::DepthStencil) {
			Log::warn("Vulkan CPU transfers require a color texture");
			return;
		}

		const auto width = static_cast<Uint32>(texture.width());
		const auto height = static_cast<Uint32>(texture.height());
		const Uint32 texel_size = SDL_GPUTextureFormatTexelBlockSize(texture.gpu_format);
		const auto total = static_cast<Uint64>(width) * height * texel_size;
		if (total == 0 || total > UINT_MAX)
			return;

		SDL_GPUTransferBufferCreateInfo desc = {};
		desc.usage =
			source ? SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD : SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
		desc.size = static_cast<Uint32>(total);
		auto *staging = SDL_CreateGPUTransferBuffer(gpu->handle, &desc);
		if (!gpu_ok(staging != nullptr, "create texture transfer buffer"))
			return;
		if (source) {
			auto *mapped = SDL_MapGPUTransferBuffer(gpu->handle, staging, false);
			if (!gpu_ok(mapped != nullptr, "map texture upload")) {
				SDL_ReleaseGPUTransferBuffer(gpu->handle, staging);
				return;
			}
			std::memcpy(mapped, source, desc.size);
			SDL_UnmapGPUTransferBuffer(gpu->handle, staging);
		}

		if (begin()) {
			SDL_GPUTextureTransferInfo buffer = {};
			buffer.transfer_buffer = staging;
			SDL_GPUTextureRegion image = {};
			image.texture = texture.handle;
			image.w = width;
			image.h = height;
			image.d = 1;
			auto *copy = SDL_BeginGPUCopyPass(commands);
			if (source)
				SDL_UploadToGPUTexture(copy, &buffer, &image, true);
			else
				SDL_DownloadFromGPUTexture(copy, &image, &buffer);
			SDL_EndGPUCopyPass(copy);

			if (source) {
				finish_operation();
			} else if (submit(true)) {
				const auto *mapped = SDL_MapGPUTransferBuffer(gpu->handle, staging, false);
				if (gpu_ok(mapped != nullptr, "map texture readback")) {
					std::memcpy(destination, mapped, desc.size);
					SDL_UnmapGPUTransferBuffer(gpu->handle, staging);
				}
			}
		}
		SDL_ReleaseGPUTransferBuffer(gpu->handle, staging);
	}

	bool Renderer_Vulkan::upload_mesh(MeshBuffer &buffer, SDL_GPUBufferUsageFlags usage, int stride,
									  const void *data, i64 count) {
		if (count <= 0) {
			buffer.count = 0;
			return true;
		}
		if (!data || stride <= 0 || count > UINT_MAX / static_cast<Uint32>(stride))
			return false;

		const auto size = static_cast<Uint32>(count) * static_cast<Uint32>(stride);
		SDL_GPUTransferBufferCreateInfo staging_desc = {};
		staging_desc.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		staging_desc.size = size;
		auto *staging = SDL_CreateGPUTransferBuffer(gpu->handle, &staging_desc);
		if (!gpu_ok(staging != nullptr, "create mesh transfer buffer"))
			return false;
		auto *mapped = SDL_MapGPUTransferBuffer(gpu->handle, staging, false);
		if (!gpu_ok(mapped != nullptr, "map mesh transfer buffer")) {
			SDL_ReleaseGPUTransferBuffer(gpu->handle, staging);
			return false;
		}
		std::memcpy(mapped, data, size);
		SDL_UnmapGPUTransferBuffer(gpu->handle, staging);

		if (!begin()) {
			SDL_ReleaseGPUTransferBuffer(gpu->handle, staging);
			return false;
		}
		if (buffer.capacity < size) {
			SDL_GPUBufferCreateInfo desc = {};
			desc.usage = usage;
			desc.size = size;
			auto *replacement = gpu->track<SDL_GPUBuffer, SDL_ReleaseGPUBuffer>(
				SDL_CreateGPUBuffer(gpu->handle, &desc));
			if (!gpu_ok(replacement != nullptr, "create mesh buffer")) {
				SDL_ReleaseGPUTransferBuffer(gpu->handle, staging);
				finish_operation();
				return false;
			}
			gpu->release(buffer.handle);
			buffer.handle = replacement;
			buffer.capacity = size;
		}

		SDL_GPUTransferBufferLocation source = {staging, 0};
		SDL_GPUBufferRegion destination = {buffer.handle, 0, size};
		auto *copy = SDL_BeginGPUCopyPass(commands);
		SDL_UploadToGPUBuffer(copy, &source, &destination, true);
		SDL_EndGPUCopyPass(copy);
		buffer.count = count;
		finish_operation();
		SDL_ReleaseGPUTransferBuffer(gpu->handle, staging);
		return true;
	}

	void VulkanMesh::index_data(IndexFormat format, const void *data, i64 count) {
		if (gpu->handle && renderer.upload_mesh(indices, SDL_GPU_BUFFERUSAGE_INDEX,
												format == IndexFormat::UInt16 ? 2 : 4, data, count))
			index_format = format;
	}

	void VulkanMesh::vertex_data(const VertexFormat &format, const void *data, i64 count) {
		if (gpu->handle &&
			renderer.upload_mesh(vertices, SDL_GPU_BUFFERUSAGE_VERTEX, format.stride, data, count))
			vertex_format = format;
	}

	void VulkanMesh::instance_data(const VertexFormat &format, const void *data, i64 count) {
		if (gpu->handle &&
			renderer.upload_mesh(instances, SDL_GPU_BUFFERUSAGE_VERTEX, format.stride, data, count))
			instance_format = format;
	}

	namespace {
		struct ShaderReflection {
			SpvReflectShaderModule module = {};
			~ShaderReflection() { spvReflectDestroyShaderModule(&module); }
		};

		int register_uniform(VulkanShader &shader, const char *name, UniformType type,
							 ShaderType stage, int length, int slot = 0, int buffer = 0) {
			if (!name || !*name)
				return -1;
			for (int i = 0; i < shader.uniform_list.size(); ++i) {
				auto &uniform = shader.uniform_list[i];
				if (uniform.name == name) {
					if (uniform.type != type || uniform.array_length != length ||
						uniform.register_index != slot)
						return -1;
					uniform.shader = static_cast<ShaderType>(static_cast<int>(uniform.shader) |
															 static_cast<int>(stage));
					return i;
				}
			}
			UniformInfo uniform = {};
			uniform.name = name;
			uniform.type = type;
			uniform.shader = stage;
			uniform.array_length = length;
			uniform.register_index = slot;
			uniform.buffer_index = buffer;
			shader.uniform_list.push_back(uniform);
			return shader.uniform_list.size() - 1;
		}

		UniformType reflected_type(const SpvReflectBlockVariable &member) {
			const auto flags = member.type_description->type_flags;
			if (!(flags & SPV_REFLECT_TYPE_FLAG_FLOAT) || member.numeric.scalar.width != 32 ||
				member.member_count)
				return UniformType::None;
			if (flags & SPV_REFLECT_TYPE_FLAG_MATRIX) {
				const auto &size = member.numeric.matrix;
				if (size.column_count == 3 && size.row_count == 2)
					return UniformType::Mat3x2;
				if (size.column_count == 4 && size.row_count == 4)
					return UniformType::Mat4x4;
				return UniformType::None;
			}
			if (flags & SPV_REFLECT_TYPE_FLAG_VECTOR) {
				switch (member.numeric.vector.component_count) {
					case 2: return UniformType::Float2;
					case 3: return UniformType::Float3;
					case 4: return UniformType::Float4;
					default: return UniformType::None;
				}
			}
			return UniformType::Float;
		}

		bool reflect_block(VulkanShader &shader, ShaderStage &stage,
						   const SpvReflectDescriptorBinding &descriptor, ShaderType kind) {
			const auto &block = descriptor.block;
			if (!block.padded_size || block.padded_size > 16384)
				return false;

			UniformBlock result = {};
			result.binding = descriptor.binding;
			result.data.resize(block.padded_size);
			for (Uint32 i = 0; i < block.member_count; ++i) {
				const auto &member = block.members[i];
				const auto type = reflected_type(member);
				const auto count = member.array.dims_count ? member.array.dims[0] : 1;
				if (type == UniformType::None || !count || member.array.dims_count > 1)
					return false;
				const int uniform =
					register_uniform(shader, member.name, type, kind, count, 0, descriptor.binding);
				if (uniform < 0)
					return false;

				const auto &numeric = member.numeric;
				const bool row_major =
					(member.decoration_flags & SPV_REFLECT_DECORATION_ROW_MAJOR) != 0;
				const Uint32 major =
					numeric.matrix.column_count
						? (row_major ? numeric.matrix.row_count : numeric.matrix.column_count)
						: 1;
				const Uint32 minor =
					numeric.matrix.column_count
						? (row_major ? numeric.matrix.column_count : numeric.matrix.row_count)
						: std::max(1u, numeric.vector.component_count);

				const auto end = static_cast<Uint64>(member.offset) +
								 static_cast<Uint64>(count - 1) * member.array.stride +
								 static_cast<Uint64>(major - 1) * numeric.matrix.stride +
								 minor * sizeof(float);
				if (end > result.data.size())
					return false;
				result.members.push_back({uniform, member.offset, count, member.array.stride, major,
										  minor, numeric.matrix.stride, row_major});
			}
			stage.blocks.push_back(std::move(result));
			return true;
		}

		bool reflect_sampler(VulkanShader &shader, ShaderStage &stage,
							 const SpvReflectDescriptorBinding &descriptor, ShaderType kind) {
			if (!descriptor.name || !*descriptor.name || descriptor.image.dim != SpvDim2D ||
				descriptor.image.arrayed || descriptor.image.ms || descriptor.image.depth)
				return false;

			int slot = 0;
			for (const auto &uniform : shader.uniform_list) {
				if (uniform.type == UniformType::Texture2D) {
					if (uniform.name == descriptor.name) {
						slot = uniform.register_index;
						break;
					}
					slot = std::max(slot, uniform.register_index + 1);
				}
			}

			const auto name = String::fmt("%s_sampler", descriptor.name);
			if (register_uniform(shader, descriptor.name, UniformType::Texture2D, kind, 1, slot) <
					0 ||
				register_uniform(shader, name.cstr(), UniformType::Sampler2D, kind, 1, slot) < 0)
				return false;

			stage.sampler_slots.push_back(slot);
			return true;
		}

		bool make_stage(VulkanShader &shader, ShaderStage &stage, const Vector<u32> &words,
						ShaderType kind) {
			const bool vertex = kind == ShaderType::Vertex;
			ShaderReflection reflection;
			const auto bytes = static_cast<std::size_t>(words.size()) * sizeof(u32);
			if (!bytes || spvReflectCreateShaderModule(bytes, words.data(), &reflection.module) !=
							  SPV_REFLECT_RESULT_SUCCESS) {
				Log::error("Vulkan shader contains invalid SPIR-V");
				return false;
			}
			const auto *entry = spvReflectGetEntryPoint(&reflection.module, "main");
			if (!entry ||
				entry->shader_stage != (vertex ? SPV_REFLECT_SHADER_STAGE_VERTEX_BIT
											   : SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT) ||
				entry->used_push_constant_count) {
				Log::error("Vulkan shader needs a main entry point for its stage and must use "
						   "uniform buffers");
				return false;
			}

			Uint32 count = 0;
			if (spvReflectEnumerateEntryPointDescriptorBindings(
					&reflection.module, "main", &count, nullptr) != SPV_REFLECT_RESULT_SUCCESS)
				return false;
			std::vector<SpvReflectDescriptorBinding *> descriptors(count);
			if (count && spvReflectEnumerateEntryPointDescriptorBindings(
							 &reflection.module, "main", &count, descriptors.data()) !=
							 SPV_REFLECT_RESULT_SUCCESS)
				return false;
			std::sort(descriptors.begin(), descriptors.end(), [](const auto *a, const auto *b) {
				return a->set == b->set ? a->binding < b->binding : a->set < b->set;
			});

			const Uint32 sampler_set = vertex ? 0 : 2;
			const Uint32 uniform_set = sampler_set + 1;
			for (const auto *descriptor : descriptors) {
				bool supported = false;
				if (descriptor->count == 1) {
					if (descriptor->descriptor_type ==
							SPV_REFLECT_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER &&
						descriptor->set == sampler_set &&
						descriptor->binding == stage.sampler_slots.size() &&
						stage.sampler_slots.size() < 16)
						supported = reflect_sampler(shader, stage, *descriptor, kind);
					else if (descriptor->descriptor_type ==
								 SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
							 descriptor->set == uniform_set &&
							 descriptor->binding == stage.blocks.size() && stage.blocks.size() < 4)
						supported = reflect_block(shader, stage, *descriptor, kind);
				}
				if (!supported) {
					Log::error(
						"Vulkan unsupported shader descriptor or uniform at set %u binding %u",
						descriptor->set, descriptor->binding);
					return false;
				}
			}

			SDL_GPUShaderCreateInfo info = {};
			info.code = reinterpret_cast<const Uint8 *>(words.data());
			info.code_size = bytes;
			info.entrypoint = "main";
			info.format = SDL_GPU_SHADERFORMAT_SPIRV;
			info.stage = vertex ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT;
			info.num_samplers = static_cast<Uint32>(stage.sampler_slots.size());
			info.num_uniform_buffers = static_cast<Uint32>(stage.blocks.size());
			stage.handle = shader.gpu->track<SDL_GPUShader, SDL_ReleaseGPUShader>(
				SDL_CreateGPUShader(shader.gpu->handle, &info));
			return gpu_ok(stage.handle != nullptr, "create shader");
		}

		void push_uniforms(SDL_GPUCommandBuffer *commands, VulkanShader &shader,
						   const Material &material, ShaderStage &stage, bool vertex) {
			for (auto &block : stage.blocks) {
				for (const auto &member : block.members) {
					i64 length = 0;
					const auto *value = material.get_value(
						shader.uniform_list[member.uniform].name.cstr(), &length);
					const auto elements = member.major_count * member.minor_count;
					if (!value || length < static_cast<i64>(member.count) * elements)
						continue;

					for (Uint32 i = 0; i < member.count; ++i) {
						auto *target = block.data.data() + member.offset + i * member.array_stride;
						for (Uint32 major = 0; major < member.major_count; ++major) {
							auto *row = target + major * member.matrix_stride;
							for (Uint32 minor = 0; minor < member.minor_count; ++minor) {
								const Uint32 index = member.row_major
														 ? minor * member.major_count + major
														 : major * member.minor_count + minor;
								std::memcpy(row + minor * sizeof(float), value + index,
											sizeof(float));
							}
						}
						value += elements;
					}
				}

				const auto size = static_cast<Uint32>(block.data.size());
				if (vertex)
					SDL_PushGPUVertexUniformData(commands, block.binding, block.data.data(), size);
				else
					SDL_PushGPUFragmentUniformData(commands, block.binding, block.data.data(),
												   size);
			}
		}
	} // namespace

	ShaderRef Renderer_Vulkan::create_shader(const ShaderData *data) {
		ShaderRef result(new VulkanShader(gpu));
		auto &shader = *static_cast<VulkanShader *>(result.get());
		if (!make_stage(shader, shader.vertex, data->spirv_vertex, ShaderType::Vertex) ||
			!make_stage(shader, shader.fragment, data->spirv_fragment, ShaderType::Fragment))
			return {};
		return result;
	}

	SDL_GPUSampler *Renderer_Vulkan::get_sampler(const TextureSampler &state) {
		for (const auto &cached : samplers)
			if (cached.first == state)
				return cached.second;

		SDL_GPUSamplerCreateInfo desc = {};
		desc.min_filter = desc.mag_filter =
			state.filter == TextureFilter::Linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
		desc.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
		desc.address_mode_u = state.wrap_x == TextureWrap::Clamp
								  ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE
								  : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
		desc.address_mode_v = state.wrap_y == TextureWrap::Clamp
								  ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE
								  : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
		desc.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
		desc.compare_op = SDL_GPU_COMPAREOP_ALWAYS;
		auto *sampler = gpu->track<SDL_GPUSampler, SDL_ReleaseGPUSampler>(
			SDL_CreateGPUSampler(gpu->handle, &desc));
		if (gpu_ok(sampler != nullptr, "create sampler"))
			samplers.emplace_back(state, sampler);
		return sampler;
	}

	bool Renderer_Vulkan::material_bindings(const Material &material,
											const RenderAttachments &targets,
											std::array<SDL_GPUTextureSamplerBinding, 16> &bindings,
											const ShaderStage &stage) {
		const auto *fallback = static_cast<VulkanTexture *>(white_texture.get());
		for (std::size_t i = 0; i < stage.sampler_slots.size(); ++i) {
			const auto slot = stage.sampler_slots[i];
			const auto ref = material.get_texture(slot);
			const auto *texture = static_cast<VulkanTexture *>(ref.get());
			if (!texture || texture->format() == TextureFormat::DepthStencil)
				texture = fallback;
			for (Uint32 target = 0; target < targets.count; ++target)
				if (targets.colors[target].texture == texture->handle)
					texture = fallback;

			auto *sampler = get_sampler(material.get_sampler(slot));
			if (!sampler)
				return false;
			bindings[i] = {texture->handle, sampler};
		}
		return true;
	}

	SDL_GPUGraphicsPipeline *Renderer_Vulkan::pipeline(VulkanShader &shader, const VulkanMesh &mesh,
													   const DrawCall &pass,
													   const RenderAttachments &targets,
													   bool instanced) {
		const auto instances = instanced ? mesh.instance_format : VertexFormat();
		auto blend = pass.blend;
		blend.rgba = 0;
		for (const auto &cached : shader.pipelines)
			if (cached.blend == blend && cached.cull == pass.cull && cached.depth == pass.depth &&
				cached.formats == targets.formats && cached.depth_format == targets.depth_format &&
				same_format(cached.vertices, mesh.vertex_format) &&
				same_format(cached.instances, instances))
				return cached.handle;

		std::array<SDL_GPUVertexAttribute, 32> attributes;
		Uint32 attribute_count = 0;
		SDL_GPUVertexBufferDescription buffers[2] = {};
		const VertexFormat *formats[] = {&mesh.vertex_format, &instances};
		const Uint32 buffer_count = instanced ? 2 : 1;
		for (Uint32 slot = 0; slot < buffer_count; ++slot) {
			const auto &format = *formats[slot];
			buffers[slot] = {
				slot, static_cast<Uint32>(format.stride),
				slot ? SDL_GPU_VERTEXINPUTRATE_INSTANCE : SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
			Uint32 offset = 0;
			for (const auto &attribute : format.attributes) {
				const auto element = vertex_element(attribute);
				if (attribute.index < 0 || !element.size ||
					offset + element.size > buffers[slot].pitch) {
					Log::error("Vulkan invalid vertex attribute layout");
					return nullptr;
				}
				attributes[attribute_count++] = {static_cast<Uint32>(attribute.index), slot,
												 element.format, offset};
				offset += element.size;
			}
		}

		SDL_GPUColorTargetBlendState blend_state = {};
		blend_state.src_color_blendfactor = blend_factor(blend.color_src);
		blend_state.dst_color_blendfactor = blend_factor(blend.color_dst);
		blend_state.color_blend_op = blend_op(blend.color_op);
		blend_state.src_alpha_blendfactor = blend_factor(blend.alpha_src);
		blend_state.dst_alpha_blendfactor = blend_factor(blend.alpha_dst);
		blend_state.alpha_blend_op = blend_op(blend.alpha_op);
		blend_state.color_write_mask = static_cast<SDL_GPUColorComponentFlags>(blend.mask);
		blend_state.enable_color_write_mask = true;
		blend_state.enable_blend = true;
		if (targets.count &&
			(!blend_state.src_color_blendfactor || !blend_state.dst_color_blendfactor ||
			 !blend_state.src_alpha_blendfactor || !blend_state.dst_alpha_blendfactor)) {
			Log::error("Vulkan SDL GPU does not support dual-source blend factors");
			return nullptr;
		}

		SDL_GPUColorTargetDescription color_desc[4] = {};
		for (Uint32 i = 0; i < targets.count; ++i)
			color_desc[i] = {targets.formats[i], blend_state};

		SDL_GPUGraphicsPipelineCreateInfo desc = {};
		desc.vertex_shader = shader.vertex.handle;
		desc.fragment_shader = shader.fragment.handle;
		desc.vertex_input_state = {buffers, buffer_count, attributes.data(), attribute_count};
		desc.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
		desc.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
		desc.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
		desc.rasterizer_state.enable_depth_clip = true;
		desc.rasterizer_state.cull_mode = pass.cull == Cull::Front	? SDL_GPU_CULLMODE_FRONT
										  : pass.cull == Cull::Back ? SDL_GPU_CULLMODE_BACK
																	: SDL_GPU_CULLMODE_NONE;
		desc.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
		desc.depth_stencil_state.enable_depth_test =
			targets.depth.texture && pass.depth != Compare::None;
		desc.depth_stencil_state.enable_depth_write = desc.depth_stencil_state.enable_depth_test;
		desc.depth_stencil_state.compare_op = compare_op(pass.depth);
		desc.target_info.color_target_descriptions = color_desc;
		desc.target_info.num_color_targets = targets.count;
		desc.target_info.has_depth_stencil_target = targets.depth.texture != nullptr;
		desc.target_info.depth_stencil_format = targets.depth_format;

		auto *result = gpu->track<SDL_GPUGraphicsPipeline, SDL_ReleaseGPUGraphicsPipeline>(
			SDL_CreateGPUGraphicsPipeline(gpu->handle, &desc));
		if (gpu_ok(result != nullptr, "create graphics pipeline"))
			shader.pipelines.push_back({mesh.vertex_format, instances, blend, pass.depth, pass.cull,
										targets.formats, targets.depth_format, result});
		return result;
	}

	void Renderer_Vulkan::render(const DrawCall &pass) {
		auto &mesh = *static_cast<VulkanMesh *>(pass.mesh.get());
		if (!mesh.indices.handle || !mesh.vertices.handle || !mesh.vertices.count ||
			pass.index_start < 0 || pass.index_start >= mesh.indices.count ||
			pass.index_count <= 0 || pass.viewport.w <= 0 || pass.viewport.h <= 0 ||
			(pass.has_scissor && (pass.scissor.w <= 0 || pass.scissor.h <= 0)))
			return;

		const auto shader_ref = pass.material->shader();
		auto &shader = *static_cast<VulkanShader *>(shader_ref.get());
		const bool instanced =
			mesh.instances.handle && mesh.instances.count > 0 && pass.instance_count > 0;
		const auto *attachments =
			!pass.target || pass.target == App::backbuffer() ? nullptr : &pass.target->textures();
		const auto targets = attachments_for(attachments);
		if (!targets.valid)
			return;

		auto *state = pipeline(shader, mesh, pass, targets, instanced);
		std::array<SDL_GPUTextureSamplerBinding, 16> vertex_bindings, fragment_bindings;
		const auto &material = *pass.material.get();
		if (!state || !material_bindings(material, targets, vertex_bindings, shader.vertex) ||
			!material_bindings(material, targets, fragment_bindings, shader.fragment) || !begin())
			return;

		push_uniforms(commands, shader, material, shader.vertex, true);
		push_uniforms(commands, shader, material, shader.fragment, false);
		auto *render_pass =
			SDL_BeginGPURenderPass(commands, targets.colors.data(), targets.count,
								   targets.depth.texture ? &targets.depth : nullptr);
		if (!gpu_ok(render_pass != nullptr, "begin render pass")) {
			finish_operation();
			return;
		}

		SDL_BindGPUGraphicsPipeline(render_pass, state);
		const SDL_GPUViewport viewport = {
			pass.viewport.x, pass.viewport.y, pass.viewport.w, pass.viewport.h, 0, 1};
		SDL_SetGPUViewport(render_pass, &viewport);
		if (pass.has_scissor) {
			const SDL_Rect rect = {
				static_cast<int>(pass.scissor.x), static_cast<int>(pass.scissor.y),
				static_cast<int>(pass.scissor.w), static_cast<int>(pass.scissor.h)};
			SDL_SetGPUScissor(render_pass, &rect);
		}
		SDL_SetGPUBlendConstants(render_pass, gpu_color(Color::from_rgba(pass.blend.rgba)));

		const SDL_GPUBufferBinding vertex_buffers[] = {{mesh.vertices.handle, 0},
													   {mesh.instances.handle, 0}};
		SDL_BindGPUVertexBuffers(render_pass, 0, vertex_buffers, instanced ? 2 : 1);
		const SDL_GPUBufferBinding indices = {mesh.indices.handle, 0};
		SDL_BindGPUIndexBuffer(render_pass, &indices,
							   mesh.index_format == IndexFormat::UInt16
								   ? SDL_GPU_INDEXELEMENTSIZE_16BIT
								   : SDL_GPU_INDEXELEMENTSIZE_32BIT);
		if (!shader.vertex.sampler_slots.empty())
			SDL_BindGPUVertexSamplers(render_pass, 0, vertex_bindings.data(),
									  static_cast<Uint32>(shader.vertex.sampler_slots.size()));
		if (!shader.fragment.sampler_slots.empty())
			SDL_BindGPUFragmentSamplers(render_pass, 0, fragment_bindings.data(),
										static_cast<Uint32>(shader.fragment.sampler_slots.size()));

		const auto count = std::min(pass.index_count, mesh.indices.count - pass.index_start);
		const auto instance_count =
			instanced ? std::min(pass.instance_count, mesh.instances.count) : 1;
		SDL_DrawGPUIndexedPrimitives(render_pass, static_cast<Uint32>(count),
									 static_cast<Uint32>(instance_count),
									 static_cast<Uint32>(pass.index_start), 0, 0);
		SDL_EndGPURenderPass(render_pass);
		finish_operation();
	}
} // namespace Blah

#else

#include "blah_renderer.h"

#endif

Blah::Renderer *Blah::Renderer::try_make_vulkan() {
#ifdef BLAH_RENDERER_VULKAN
	return new Renderer_Vulkan();
#else
	return nullptr;
#endif
}
