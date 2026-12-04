cmake_minimum_required(VERSION 4.0.0)
project(blah)

# C++ version
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(blah
	src/blah_app.cpp
	src/blah_filesystem.cpp
	src/blah_common.cpp
	src/blah_time.cpp
	src/blah_input.cpp
	src/blah_stream.cpp
	src/blah_graphics.cpp
	src/blah_string.cpp
	src/blah_batch.cpp
	src/blah_spritefont.cpp
	src/blah_subtexture.cpp
	src/blah_aseprite.cpp
	src/blah_audio.cpp
	src/blah_font.cpp
	src/blah_image.cpp
	src/blah_packer.cpp
	src/blah_audio.cpp
	src/internal/blah_renderer_opengl.cpp
	src/internal/blah_renderer_d3d11.cpp
	src/internal/blah_renderer_d3d12.cpp
	src/internal/blah_renderer_vulkan.cpp
	src/internal/blah_platform.cpp
)

target_include_directories(blah
	PUBLIC
	$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
	$<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
	$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
	PRIVATE
	$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)

# Platform Variables
option(BLAH_RENDERER_OPENGL "Make OpenGL Renderer available" ON)
option(BLAH_RENDERER_VULKAN "Make Vulkan Renderer available" OFF)
if (WIN32)
	option(BLAH_RENDERER_D3D11 "Make D3D11 Renderer available" ON)
	option(BLAH_RENDERER_D3D12 "Make D3D12 Renderer available" OFF)
endif()
option(BLAH_NO_FUNCTIONAL "Don't use std::function" OFF)
option(BLAH_NO_SHARED_PTR "Don't use std::shared_ptr for Resources" OFF)
option(BLAH_NO_THREADING "Don't use threading" OFF)

# tracks which libraries we need to link, depends on Options above
set(LIBS "")

# use the OpenGL Renderer Backend
if (BLAH_RENDERER_OPENGL)
	add_compile_definitions(BLAH_RENDERER_OPENGL)
endif()

# use the D3D11 Renderer Backend
if (BLAH_RENDERER_D3D11)
	add_compile_definitions(BLAH_RENDERER_D3D11)
	set(LIBS ${LIBS} d3d11.lib dxguid.lib)
endif()

# use the D3D12 Renderer Backend
if (BLAH_RENDERER_D3D12)
	if (NOT WIN32)
		message(FATAL_ERROR "The D3D12 renderer requires Windows")
	endif()
	add_compile_definitions(BLAH_RENDERER_D3D12)
	set(LIBS ${LIBS} d3d12.lib dxgi.lib)
endif()

if (BLAH_RENDERER_D3D11 OR BLAH_RENDERER_D3D12)
	set(LIBS ${LIBS} D3Dcompiler.lib)
endif()

if (BLAH_RENDERER_VULKAN)
	if (EMSCRIPTEN)
		message(FATAL_ERROR "The Vulkan renderer requires native SDL3")
	endif()

	include(FetchContent)
	FetchContent_Declare(spirv_reflect
		GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Reflect.git
		GIT_TAG c637858562fbce1b6f5dc7ca48d4e8a5bd117b70
	)
	set(SPIRV_REFLECT_EXECUTABLE OFF)
	set(SPIRV_REFLECT_STATIC_LIB ON)
	FetchContent_MakeAvailable(spirv_reflect)
	add_compile_definitions(BLAH_RENDERER_VULKAN)
	set(LIBS ${LIBS} spirv-reflect-static)
endif()

# Emscripten provides SDL3 as a port. Usage requirements must reach the
# executable too, since blah itself is only a static library.
if (EMSCRIPTEN)
	
	if (NOT BLAH_RENDERER_OPENGL OR BLAH_RENDERER_D3D11)
		message(FATAL_ERROR "Emscripten requires the OpenGL renderer and no D3D11 renderer")
	endif()
	target_compile_options(blah PUBLIC "-sUSE_SDL=3")
	target_link_options(blah PUBLIC
		"-sUSE_SDL=3"
		"-sMIN_WEBGL_VERSION=2"
		"-sMAX_WEBGL_VERSION=2"
		"-sGL_ENABLE_GET_PROC_ADDRESS=1"
		"-sALLOW_MEMORY_GROWTH=1"
	)
	target_compile_definitions(blah PUBLIC BLAH_NO_THREADING)

# Pull SDL3 from its Github repo
else()
	if (NOT DEFINED BLAH_SDL3_LIBS)
		include(FetchContent)
		set(FETCHCONTENT_QUIET FALSE)

		FetchContent_Declare(
			SDL3
			GIT_REPOSITORY https://github.com/libsdl-org/SDL
			GIT_TAG release-3.4.18
			GIT_PROGRESS TRUE
		)
		set(SDL_STATIC ON CACHE BOOL "" FORCE)
		FetchContent_MakeAvailable(SDL3)
		set(BLAH_SDL3_LIBS SDL3::SDL3-static)
		set(BLAH_SDL3_INCLUDE ${sdl3_SOURCE_DIRS}/include)
	endif()

	# statically link SDL3 since we're building it ourselves
	set(LIBS ${LIBS} ${BLAH_SDL3_LIBS})
	target_include_directories(blah PRIVATE ${BLAH_SDL3_INCLUDE})
endif()

target_link_libraries(blah PRIVATE ${LIBS})

# toggle options
if (BLAH_NO_FUNCTIONAL)
	add_compile_definitions(BLAH_NO_FUNCTIONAL)
endif()
if (BLAH_NO_SHARED_PTR)
	add_compile_definitions(BLAH_NO_SHARED_PTR)
endif()
if (BLAH_NO_THREADING)
	add_compile_definitions(BLAH_NO_THREADING)
endif()

