## blah
A small 2D C++ Game Framework, using few dependencies and simple code to maintain easy building and portability.

**☆ This will likely see breaking changes! Use at your own risk! ☆**

#### a sample application

```cpp
#include <blah.h>
using namespace Blah;

Batch batch;

int main()
{
    Config config;
    config.name = "blah app";
    config.on_render = []()
    {
        auto target = App::backbuffer();
        target->clear(Color::black);

        auto center = Vec2f(target->width(), target->height()) / 2;
        auto rotation = Time::seconds * Calc::TAU;
        auto transform = Mat3x2f::create_transform(center, Vec2f::zero, Vec2f::one, rotation);

        batch.push_matrix(transform);
        batch.rect(Rectf(-32, -32, 64, 64), Color::red);
        batch.pop_matrix();

        batch.render(target);
        batch.clear();
    };

    return App::run(&config);
}

```

#### building
 - Requires C++17 and CMake 4.0+
 - Enable at least one renderer in CMake. To select a specific backend, use the matching `Config` assignment before calling `App::run`.

| Renderer | CMake option | Application configuration |
| --- | --- | --- |
| [OpenGL](src/internal/blah_renderer_opengl.cpp) | `-DBLAH_RENDERER_OPENGL=ON` | `config.renderer_type = RendererType::OpenGL;` |
| [D3D11](src/internal/blah_renderer_d3d11.cpp) | `-DBLAH_RENDERER_D3D11=ON` | `config.renderer_type = RendererType::D3D11;` |
| [D3D12](src/internal/blah_renderer_d3d12.cpp) | `-DBLAH_RENDERER_D3D12=ON` | `config.renderer_type = RendererType::D3D12;` |
| [Vulkan](src/internal/blah_renderer_vulkan.cpp) | `-DBLAH_RENDERER_VULKAN=ON` | `config.renderer_type = RendererType::Vulkan;` |

`RendererType::None` lets Blah choose the backend. On Windows it prefers D3D11, then D3D12, when enabled. Otherwise it selects OpenGL, or Vulkan when OpenGL is disabled and Vulkan is enabled. D3D12 is opt-in and requires Windows 10 or later.

Additional renderers can be added by implementing the [renderer interface](src/internal/blah_renderer.h).

#### notes
 - There's no Shader abstraction, so you need to swap between GLSL/HLSL depending on the Renderer.
 - Only floatN/mat3x2/mat4x4 uniforms are supported.
 - No threaded rendering, so it will explode if you try that.


#### Vulkan shaders

The Vulkan backend uses SDL3's Vulkan GPU driver. The default batch shader is
embedded. For custom shaders, compile the vertex and fragment stages to SPIR-V
with a `main` entry point and put the words in `ShaderData::spirv_vertex` and
`ShaderData::spirv_fragment`.

Use descriptor sets 0 and 1 for vertex samplers and uniform blocks, and sets 2
and 3 for the corresponding fragment resources. Use consecutive binding numbers
starting at 0 in each set, and keep resource and uniform names for reflection.
A combined `sampler2D image` maps to the material texture `image` and sampler
`image_sampler`. Uniform blocks support Blah's float, vector, and matrix types,
including fixed-length arrays. CPU texture upload and readback support color
formats. Depth/stencil textures support attachments and clears.

#### Emscripten

Use an activated current Emscripten SDK with the SDL3 port (`-sUSE_SDL=3`).
Configure your application with `emcmake cmake`, then build with `cmake --build`.
Linking `blah` propagates the SDL3 compile/link flags, WebGL 2 requirement, GL
function lookup support, and memory growth setting. The web build defines
`BLAH_NO_THREADING` and requires `BLAH_RENDERER_OPENGL=ON` and the Direct3D and Vulkan backends disabled.

The application owns the HTML shell and asset preloading; set its executable
suffix to `.html`, provide a canvas through `Module.canvas`, and use
`--preload-file` for assets. Serve all generated files over HTTP. The parent
DEFEND.EXE project includes a working configuration and a page with canvas and
log output; see its README for commands.

The browser schedules frames through `requestAnimationFrame`. Fixed timestep
updates accumulate elapsed time without sleeping on the browser thread, and
`App::exit()` cancels the loop and runs the shutdown callback. Browser filesystem
writes are temporary unless the application configures persistence.
