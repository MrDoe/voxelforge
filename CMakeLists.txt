cmake_minimum_required(VERSION 3.24)
project(voxelforge LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

add_compile_options(-Wall -Wextra -Wno-missing-field-initializers)
# Native-arch tuning for the hot CPU paths (surfel bake, SVO synthesis,
# chunk sort). Same-machine gates, so -march=native is safe.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    add_compile_options(-march=native)
endif()

find_package(Vulkan REQUIRED)

include(FetchContent)

# ---- spdlog ------------------------------------------------------------------
FetchContent_Declare(spdlog GIT_REPOSITORY https://github.com/gabime/spdlog.git
                     GIT_TAG v1.14.1 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(spdlog)

# ---- GLFW -----------------------------------------------------------------
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glfw GIT_REPOSITORY https://github.com/glfw/glfw.git
                     GIT_TAG 3.4 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(glfw)

# A packaged build looks for assets/ and shaders/ in the working folder instead
# of this source tree (the launcher changes into the package folder).
option(VF_RELOCATABLE "Relative asset and shader paths, for binary releases" OFF)
set(VF_ASSET_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets")
set(VF_SHADER_PATH "${CMAKE_CURRENT_BINARY_DIR}/shaders")
if(VF_RELOCATABLE)
    set(VF_ASSET_PATH "assets")
    set(VF_SHADER_PATH "shaders")
    add_compile_options("-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/=")
endif()

# ---- header-only fetches (populate only, no build) -------------------------
FetchContent_Declare(glm GIT_REPOSITORY https://github.com/g-truc/glm.git
                     GIT_TAG 1.0.1 GIT_SHALLOW TRUE)
FetchContent_GetProperties(glm)
if(NOT glm_POPULATED)
    FetchContent_Populate(glm)
    add_library(vf_glm INTERFACE)
    target_include_directories(vf_glm INTERFACE ${glm_SOURCE_DIR})
endif()

# ---- meshoptimizer (micro mesh welding, simplification and LOD) -----------
FetchContent_Declare(meshoptimizer GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
                     GIT_TAG v1.3 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(meshoptimizer)

FetchContent_Declare(miniaudio GIT_REPOSITORY https://github.com/mackron/miniaudio.git
                     GIT_TAG 0.11.21 GIT_SHALLOW TRUE)
FetchContent_GetProperties(miniaudio)
if(NOT miniaudio_POPULATED)
    FetchContent_Populate(miniaudio)
    add_library(vf_miniaudio INTERFACE)
    target_include_directories(vf_miniaudio SYSTEM INTERFACE ${miniaudio_SOURCE_DIR})
    target_link_libraries(vf_miniaudio INTERFACE ${CMAKE_DL_LIBS})
endif()

FetchContent_Declare(vma GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
                     GIT_TAG v3.1.0 GIT_SHALLOW TRUE)
FetchContent_GetProperties(vma)
if(NOT vma_POPULATED)
    FetchContent_Populate(vma)
    add_library(vf_vma INTERFACE)
    target_include_directories(vf_vma INTERFACE ${vma_SOURCE_DIR}/include)
endif()

FetchContent_Declare(doctest GIT_REPOSITORY https://github.com/doctest/doctest.git
                     GIT_TAG v2.4.12 GIT_SHALLOW TRUE)
FetchContent_GetProperties(doctest)
if(NOT doctest_POPULATED)
    FetchContent_Populate(doctest)
    add_library(vf_doctest INTERFACE)
    target_include_directories(vf_doctest INTERFACE ${doctest_SOURCE_DIR})
endif()

# ---- Dear ImGui -------------------------------------------------------------
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git
                     GIT_TAG v1.91.8 GIT_SHALLOW TRUE
                     PATCH_COMMAND sed -i -e "s/(uint32_t)(clip_max.x - clip_min.x)/(uint32_t)(clip_max.x - clip_min.x + 0.999f)/" -e "s/(uint32_t)(clip_max.y - clip_min.y)/(uint32_t)(clip_max.y - clip_min.y + 0.999f)/" "<SOURCE_DIR>/backends/imgui_impl_vulkan.cpp")
FetchContent_GetProperties(imgui)
if(NOT imgui_POPULATED)
    FetchContent_Populate(imgui)
    add_library(imgui_core STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
    target_include_directories(imgui_core PUBLIC ${imgui_SOURCE_DIR}
                                                 ${imgui_SOURCE_DIR}/backends)
    target_link_libraries(imgui_core PUBLIC glfw Vulkan::Vulkan)
    target_compile_options(imgui_core PRIVATE -Wno-attributes)
endif()

# ---- engine libraries -------------------------------------------------------
add_library(vf_platform STATIC src/platform/window.cpp)
target_include_directories(vf_platform PUBLIC src)
target_link_libraries(vf_platform PUBLIC glfw Vulkan::Vulkan vf_glm spdlog::spdlog)

add_library(vf_core STATIC src/core/camera.cpp
                          src/voxel/layered_world.cpp src/voxel/voxel_field.cpp
                          src/voxel/chunk_store.cpp
                          src/voxel/collision.cpp
                          src/voxel/irradiance_volume.cpp
                          src/voxel/lamp_shadow.cpp
                          src/voxel/live_editor.cpp
                          src/voxel/surfelize.cpp
                          src/voxel/micro_field.cpp src/voxel/micro_svo.cpp
                          src/voxel/micro_behaviour.cpp src/voxel/micro_rig.cpp
                          src/voxel/micro_clip.cpp
                          src/voxel/micro_mesh.cpp
                          src/voxel/mesh_lod.cpp
                          src/voxel/fur_cards.cpp
                          src/voxel/grass_cards.cpp
                          src/voxel/heightmap.cpp src/voxel/worldfile.cpp
                          src/voxel/scenery.cpp
                          src/voxel/picking.cpp src/voxel/editable_world.cpp
                          src/ai/ollama_client.cpp
                          src/ai/opencode_client.cpp)
target_include_directories(vf_core PUBLIC src PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/external)
target_compile_definitions(vf_core PUBLIC
    VOXELFORGE_ASSET_DIR="${VF_ASSET_PATH}")
target_link_libraries(vf_core PUBLIC vf_glm spdlog::spdlog vf_platform)
target_link_libraries(vf_core PRIVATE meshoptimizer)

# ---- game logic (pure: no Vulkan, no window; unit-tested directly) -------------
add_library(vf_game STATIC src/game/json.cpp
                          src/game/game_data.cpp
                          src/game/player.cpp
                          src/game/game_state.cpp src/game/dig.cpp src/game/settings.cpp
                          src/audio/synth.cpp src/audio/clip.cpp
                          src/audio/mixer.cpp src/audio/spatial.cpp
                          src/audio/miniaudio_impl.cpp)
target_include_directories(vf_game PUBLIC src)
target_link_libraries(vf_game PUBLIC vf_core vf_miniaudio)

# 3D audio for headphones: the binauraliser of the Spatial Audio Framework (the
# engine of the SPARTA plug-in; its core is ISC, the GPL modules stay off). It
# needs OpenBLAS + LAPACKE; without them the game pans in stereo.
option(VF_SPATIAL_AUDIO "Binaural game audio with the Spatial Audio Framework" ON)
if(VF_SPATIAL_AUDIO)
    find_library(VF_OPENBLAS openblas)
    find_library(VF_LAPACKE lapacke)
    if(VF_OPENBLAS AND VF_LAPACKE)
        set(SAF_PERFORMANCE_LIB "SAF_USE_OPEN_BLAS_AND_LAPACKE")
        set(SAF_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(SAF_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
        set(SAF_BUILD_EXAMPLES ON CACHE BOOL "" FORCE)
        FetchContent_Declare(saf
            GIT_REPOSITORY https://github.com/leomccormack/Spatial_Audio_Framework.git
            GIT_TAG b6fe188288ecd59fef9e46bf6bfe3ed57f0ee9af) # v1.3.4
        FetchContent_GetProperties(saf)
        if(NOT saf_POPULATED)
            FetchContent_Populate(saf)
            # only what is linked below gets built
            add_subdirectory(${saf_SOURCE_DIR} ${saf_BINARY_DIR} EXCLUDE_FROM_ALL)
        endif()
        target_sources(vf_game PRIVATE src/audio/spatial_saf.cpp)
        target_compile_definitions(vf_game PUBLIC VF_HAS_SAF)
        target_link_libraries(vf_game PRIVATE saf_example_binauraliser saf)
    else()
        message(STATUS "OpenBLAS / LAPACKE not found: game audio pans in stereo")
    endif()
endif()

# ---- heightmap + world assets ---------------------------------------------------
# Name of the shipped default scenery. Keep in sync with
# scenery::kDefaultScenery (src/voxel/scenery.hpp) — it is the compile-time
# fallback; the runtime pointer file and --scenery win over it.
set(VF_DEFAULT_SCENERY LakesideHamlet)
add_executable(heightmap_gen tools/heightmap_gen.cpp)
target_include_directories(heightmap_gen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(heightmap_gen PRIVATE vf_core)

# ---- authoring tools ------------------------------------------------------------
add_executable(vf_slice tools/scene_slice.cpp)
target_include_directories(vf_slice PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vf_slice PRIVATE vf_core)

# Procedural tree generator (space colonization + pipe model). Explicit tool:
# never wired into the default build; run it to regenerate assets/<name>.vxw.
add_executable(vf_trees tools/tree_gen.cpp)
target_include_directories(vf_trees PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vf_trees PRIVATE vf_core)

# STL/OBJ -> voxel converter. Explicit tool: never wired into the default
# build; run it to write assets/<name>.vxw from a mesh file.
add_executable(vf_mesh2vox tools/mesh_to_voxel.cpp)
target_include_directories(vf_mesh2vox PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vf_mesh2vox PRIVATE vf_core)

# High-detail micro-voxel object -> a SEPARATE SVO world (own fine lattice).
# Explicit tool: never wired into the default build or the world bake target.
add_executable(vf_microvox tools/micro_voxel.cpp)
target_include_directories(vf_microvox PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vf_microvox PRIVATE vf_core)

# Offline proof for the MESH-driven micro deformation (skin -> pose -> voxelize
# -> delta). Explicit tool: never wired into the default build or the tests; run
# it to measure the rest round-trip and the per-pose delta budget.
add_executable(vf_micro_mesh_check tools/micro_mesh_check.cpp)
target_include_directories(vf_micro_mesh_check PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vf_micro_mesh_check PRIVATE vf_core)

# Micro field -> MESH exporter: derives a closed STL from the layer's own
# dense SDF (table-free marching cubes), in the object's Y-up lattice frame.
# This turns a traced micro object into a raster-owned mesh actor WITHOUT
# touching its authored .vxw - the non-destructive migration route. Explicit
# tool.
add_executable(vf_micro_mesh_export tools/micro_mesh_export.cpp)
target_include_directories(vf_micro_mesh_export PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vf_micro_mesh_export PRIVATE vf_core)

# Regenerate a micro mesh's `.skin` from the rig's ONE ownership rule (the
# capsule test). Explicit tool: the `.skin` is a derived cache, so this is how
# a rig edit (segment or radius) reaches the body without a scratch script.
add_executable(vf_micro_skin tools/micro_skin.cpp)
target_include_directories(vf_micro_skin PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vf_micro_skin PRIVATE vf_core)

# ---- MCP server -----------------------------------------------------------------
add_executable(vf_mcp src/ai/mcp_server.cpp)
target_include_directories(vf_mcp PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vf_mcp PRIVATE vf_core)

# The baker (re)emits the DEFAULT scenery's terrain shell; the baked outputs
# live inside that scenery folder, which is tracked authored content.
set(VF_SCENERY_DIR ${CMAKE_CURRENT_SOURCE_DIR}/scenery/${VF_DEFAULT_SCENERY})
set(VF_HEIGHTMAP_PNG ${VF_SCENERY_DIR}/heightmap.png)
set(VF_WORLD_LAYERS ${VF_SCENERY_DIR}/world.json
    ${VF_SCENERY_DIR}/landscape.vxw)
add_custom_command(OUTPUT ${VF_HEIGHTMAP_PNG} ${VF_WORLD_LAYERS}
    COMMAND heightmap_gen ${VF_HEIGHTMAP_PNG} ${VF_SCENERY_DIR}/world.vxw
    DEPENDS heightmap_gen
    COMMENT "heightmap_gen -> ${VF_DEFAULT_SCENERY}/heightmap.png + landscape.vxw + world.json"
    VERBATIM)
add_custom_target(vf_heightmap DEPENDS ${VF_HEIGHTMAP_PNG} ${VF_WORLD_LAYERS})

add_library(vf_rhi STATIC src/rhi/context.cpp src/rhi/resources.cpp src/rhi/swapchain.cpp)
target_link_libraries(vf_rhi PUBLIC vf_platform vf_vma spdlog::spdlog)

add_library(vf_render STATIC src/render/svo_pass.cpp src/render/taa_pass.cpp src/render/post_pass.cpp src/render/splat_pass.cpp
    src/render/micro_svo_pass.cpp
    src/render/fur_pass.cpp
    src/render/ssr_pass.cpp src/render/ssao_pass.cpp src/render/volumetric_fog_pass.cpp
    src/render/motion_blur_pass.cpp src/render/dof_pass.cpp src/render/exposure_pass.cpp src/render/oit_composite_pass.cpp src/render/environment_pass.cpp
    src/render/texture_atlas.cpp)
target_include_directories(vf_render PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/external)
target_compile_definitions(vf_render PUBLIC
    VOXELFORGE_SHADER_DIR="${VF_SHADER_PATH}"
    VOXELFORGE_ASSET_DIR="${VF_ASSET_PATH}")
target_link_libraries(vf_render PUBLIC vf_rhi)
add_dependencies(vf_render vf_shaders)

# ---- shaders ------------------------------------------------------------------
find_program(GLSLANG_VALIDATOR NAMES glslangValidator glslang REQUIRED)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/shaders)

set(VF_SHADER_SRCS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/svo_raymarch.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/post.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/exposure.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/oit_composite.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/taa_resolve.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/micro_overlay.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/micro_mesh.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/micro_mesh.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/fur.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/fur.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/fur_composite.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/grass.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/grass.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_cull.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_hiz.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_tile_bin.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_tile_scan.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_tile_base.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_tile_render.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ssr.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ssao.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ssao_apply.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/volumetric_fog.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/motion_blur.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/depth_of_field.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/env_map.comp)
set(VF_SHADER_SPVS "")
foreach(src_file ${VF_SHADER_SRCS})
    get_filename_component(name "${src_file}" NAME)
    set(out_file ${CMAKE_CURRENT_BINARY_DIR}/shaders/${name}.spv)
    add_custom_command(OUTPUT ${out_file}
        COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3 -I${CMAKE_CURRENT_SOURCE_DIR}/shaders -o ${out_file} ${src_file}
        DEPENDS ${src_file} ${CMAKE_CURRENT_SOURCE_DIR}/shaders/common_base.glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/common_svo.glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/common_splat.glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/common_surfel.glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/common_irradiance.glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/common_fur.glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/micro_shade.glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/micro_rig.glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/micro_weights.glsl
        COMMENT "glslangValidator ${name}")
    list(APPEND VF_SHADER_SPVS ${out_file})
endforeach()
add_custom_target(vf_shaders ALL DEPENDS ${VF_SHADER_SPVS})

# ---- app ------------------------------------------------------------------------
add_executable(voxelforge
    # game mode: app/game/ over the pure rules in the vf_game library
    src/app/main.cpp
    src/app/chat_ui.cpp
    # One translation unit per subsystem; see src/app/app.hpp for the map.
    src/app/cli/args.cpp
    src/app/rhi/surface.cpp
    src/app/rhi/present_probe.cpp
    src/app/world/world_layers.cpp
    src/app/world/world_textures.cpp
    src/app/world/collision.cpp
    src/app/world/store_overlay.cpp
    src/app/world/surfel_stream.cpp
    src/app/world/micro_objects.cpp
    src/app/world/lamps.cpp
    src/app/world/ui_settings.cpp
    src/app/textures/texture_bindings.cpp
    src/app/edit/live_edit.cpp
    src/app/edit/mcp_intents.cpp
    src/app/edit/box_select.cpp
    src/app/edit/transform.cpp
    src/app/mesh/mesh_import.cpp
    src/app/ui/ui_primitives.cpp
    src/app/ui/gizmo_math.cpp
    src/app/ui/theme.cpp
    src/app/ui/sidebar.cpp
    src/app/ui/panel_edit.cpp
    src/app/ui/panel_world.cpp
    src/app/ui/panel_render.cpp
    src/app/ui/panel_textures.cpp
    src/app/ui/panel_mesh.cpp
    src/app/ui/panel_ai.cpp
    src/app/ui/panel_animate.cpp
    src/app/ui/timeline.cpp
    src/app/ui/bone_gizmo.cpp
    src/app/ui/scene_overlays.cpp
    src/app/frame/run.cpp
    src/app/frame/loading.cpp
    src/app/frame/run_startup.cpp
    src/app/frame/run_poll.cpp
    src/app/frame/run_input.cpp
    src/app/frame/run_hooks.cpp
    src/app/frame/run_brush_preview.cpp
    src/app/frame/run_hotkeys.cpp
    src/app/frame/record_headless.cpp
    src/app/frame/record_interactive.cpp
    src/app/frame/record_fx.cpp
    src/app/frame/record_studio.cpp
    src/app/frame/selftest.cpp
    src/app/frame/profiler.cpp
    src/app/game/game_mode.cpp
    src/app/game/game_hud.cpp
    src/app/game/game_script.cpp
    src/app/game/game_audio.cpp
    src/audio/audio_engine.cpp)
target_compile_definitions(voxelforge PRIVATE
    VOXELFORGE_SHADER_DIR="${VF_SHADER_PATH}")
target_link_libraries(voxelforge PRIVATE vf_render vf_game vf_core imgui_core
                                         vf_miniaudio)
add_dependencies(voxelforge vf_shaders)
add_custom_target(world DEPENDS ${VF_HEIGHTMAP_PNG} ${VF_WORLD_LAYERS})

# ---- tests -------------------------------------------------------------------------
enable_testing()
add_executable(vf_tests tests/main.cpp tests/test_camera.cpp
                        tests/test_world.cpp tests/test_worldfile.cpp
                        tests/test_authoring.cpp tests/test_chat_tools.cpp
                        tests/test_picking.cpp tests/test_editable.cpp
                        tests/test_surfelize.cpp tests/test_store.cpp tests/test_lamp_shadow.cpp
                        tests/test_app_gizmo.cpp tests/test_app_cli_ui.cpp
                        tests/test_box_select.cpp tests/test_micro.cpp
                        tests/test_collision.cpp tests/test_selector.cpp
                        tests/test_mcp_tools.cpp tests/test_mcp_builders.cpp
                        tests/test_game_data.cpp tests/test_game_player.cpp
                        tests/test_game_state.cpp tests/test_game_dig.cpp
                        tests/test_game_audio.cpp tests/test_game_settings.cpp
                        tests/test_game_mixer.cpp
                        tests/test_mesh_lod.cpp tests/test_shader_rules.cpp
                        # The app's pure leaf logic, compiled in directly: before
                        # the src/app split these lived in the same translation
                        # unit as main() and could not be reached from a test.
                        src/app/cli/args.cpp
                        src/app/ui/gizmo_math.cpp
                        src/app/ui/ui_primitives.cpp
                        src/app/chat_ui.cpp
                        src/ai/ollama_client.cpp
                        tests/test_app_opencode.cpp)
target_link_libraries(vf_tests PRIVATE vf_game vf_core vf_doctest imgui_core)
target_compile_definitions(vf_tests PRIVATE DOCTEST_CONFIG_NO_MULTITHREADING
                                            VF_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(GROUP_GATE ${CMAKE_CURRENT_SOURCE_DIR}/tests/group_gate.py)
add_test(NAME unit_tests
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} unit
            $<TARGET_FILE:vf_tests>)
add_test(NAME unit_surfel_tests
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} unit,surfel
            $<TARGET_FILE:vf_tests> --test-case=*surfel*)
add_test(NAME unit_store_tests
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} unit,store,live-edit
            $<TARGET_FILE:vf_tests> --test-case=*chunk*)
add_test(NAME unit_world_tests
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} unit,world
            $<TARGET_FILE:vf_tests> --test-case=*world*)
add_test(NAME unit_worldfile_tests
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} unit,world,worldfile
            $<TARGET_FILE:vf_tests> --test-case=*worldfile*)
# The app's pure leaf logic (gizmo screen maths, the command line, the sidebar
# vocabulary). Selected by source file because the cases are named after the
# behaviour they pin, not after a subsystem prefix.
add_test(NAME unit_app_tests
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} unit,app
            $<TARGET_FILE:vf_tests> --source-file=*test_app_*)

# Game mode: the pure rules (vf_tests) and the scripted headless playthrough.
add_test(NAME unit_game_tests
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} unit,game
            $<TARGET_FILE:vf_tests> --source-file=*test_game_*)
add_test(NAME game_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} game
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/game_check.py
            $<TARGET_FILE:voxelforge>)
set_tests_properties(unit_game_tests
    PROPERTIES LABELS "unit;game" SKIP_RETURN_CODE 77)
set_tests_properties(game_check
    PROPERTIES LABELS "game" SKIP_RETURN_CODE 77)

# vf_mcp v2 functional gates: scratch scenery, hermetic /tmp overlays. They
# invoke the tools over stdio and the app headlessly, so they need vf_mcp AND
# voxelforge built. Enable with VOXELFORGE_TEST_GROUPS=mcp.
add_test(NAME mcp_v2_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} mcp
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_v2_check.py)
set_tests_properties(mcp_v2_check PROPERTIES LABELS "mcp" SKIP_RETURN_CODE 77)
add_test(NAME mcp_selector_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} mcp
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_v2_selector_check.py)
set_tests_properties(mcp_selector_check PROPERTIES LABELS "mcp" SKIP_RETURN_CODE 77)
add_test(NAME mcp_view_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} mcp
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_view_check.py)
set_tests_properties(mcp_view_check PROPERTIES LABELS "mcp" SKIP_RETURN_CODE 77)

# ---- material textures ----------------------------------------------------------
# The shipped photo set comes from tools/fetch_textures.py (ambientCG, CC0,
# mean-matched to the palette). This target regenerates the offline fallback
# set (assets/textures/proc_*.png); both appear in the in-app texture picker.
add_custom_target(vf_textures
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_textures.py
    COMMENT "gen_textures.py -> assets/textures/proc_*.png (offline set)")
add_test(NAME visual_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} visual
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/visual_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME live_edit_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} live-edit
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/live_edit_check.py
            $<TARGET_FILE:voxelforge>)
# Brush-preview visibility only (tint hue, Depth sensitivity, SVO parity).
# Split out of live_edit_check so a preview/shader tweak is verifiable with
# `ninja -C build test-preview` instead of the whole live-edit matrix, whose
# wall time is dominated by per-run world loads.
add_test(NAME preview_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} preview
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/live_edit_check.py
            $<TARGET_FILE:voxelforge> --only preview)
# Bounding-box selection: a stamp outside the box must change NOTHING, one
# inside must change the world, the tint clips with it, and the box contents
# report (cells + surfats) must exist. Labelled live-edit AND preview so
# either focused group runs it.
add_test(NAME box_select_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} live-edit,preview
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/live_edit_check.py
            $<TARGET_FILE:voxelforge> --only box)
# The micro-voxel overlay (separate SVO worlds on their own fine lattice).
# Measures what the feature PROMISES: the objects are visible, their material
# is bright and neutral (the bug's signature was a near-black green-ish
# object - the air filler's albedo), the silhouette is not a rectangle (the
# "hits the bounding box" failure produced a filled square, which a mean
# colour cannot see), one micro object shadows another, the world view is
# untouched, and the SVO reference backend draws them too.
add_test(NAME micro_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} visual,micro
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/micro_check.py
            $<TARGET_FILE:voxelforge>)
# The FUR cards: a translucent hair-card layer over the micro objects. The
# gate measures the noise floor first, then the signal (the alpaca's pixels
# must change), the confinement (the change must be a compact blob and the
# house view must be untouched), the backend-independence (the SVO
# reference must show it too) and the escape hatch (VF_FUR=0 must load no
# fur object and render the same frame).
add_test(NAME fur_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} visual,micro,fur
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fur_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME ssao_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} effects
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/ssao_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME texture_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} textures
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/texture_check.py
            $<TARGET_FILE:voxelforge>)
# Emissive textured panel reflected in a glossy floor, with and without an
# intervening wall. Pins both the texture->derived-light path and SSR depth
# occlusion on the splat and SVO backends.
add_test(NAME reflection_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} effects,textures
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/reflection_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME fog_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} fog
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fog_check.py
            $<TARGET_FILE:voxelforge>)
# Guidance lanes (splat attachments 3/4). Its own check rather than an arm of
# visual_check because it asserts something visual_check cannot see: that the
# lanes carry material, and that the visible frame did not move at all.
add_test(NAME gbuffer_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} visual
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/gbuffer_check.py
            $<TARGET_FILE:voxelforge>)
# --mode 3dgs edge-only OIT composite. Labelled visual; needs no baseline to
# run (the regression arm skips loudly without VF_BASELINE_BIN).
add_test(NAME dgs_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} visual
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/dgs_check.py
            $<TARGET_FILE:voxelforge>)
# Night phase. Its own thresholds because every visual_check metric is
# calibrated on daylight: is_sky's `b > 120` term reports 0.00% night sky (so
# obj_frac -> ~1.0 and coverage fails out of range), black-in-silhouette uses an
# absolute `lum < 30` that calls ~2/3 of a correct night frame black, and
# ownership_classes needs `b >= 90` / `r,g >= 100`, so night water matches no
# class. See .opencode/wiki/concepts/night-gate-thresholds.md.
add_test(NAME night_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} night
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/night_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME gpu_selftest
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} visual,surfel
            $<TARGET_FILE:voxelforge> --selftest --width 640 --height 360)
# A headless run reads AND re-writes assets/runtime_edits.vxw unless it is told
# not to: loadStoreOverlay re-derives chunks through LiveEditor::refreshRegion,
# which flags them `edited`, and the overlay writer then re-serializes just that
# subset - so a scratch run silently shrinks a real live-edit session (observed:
# 4 chunks/42969 surfels -> 1 chunk/9631). The file is gitignored, so the damage
# leaves no trace in git. The python harnesses already default to
# VF_NO_OVERLAY=1; this bare --selftest entry did not, and must.
#
# VF_NO_OVERLAY alone is NOT a read-only guard: it suppresses only the LOAD, so a
# run that also STAMPS still writes the default overlay path (measured 2026-10-06:
# a clean-env live_edit_check run rewrote a 64,907,610 B session to 980,100 B,
# unrecoverable, because live_edit_check.py's render() guarded only some call
# sites). Pin BOTH: the path goes to the build dir so this entry can never reach
# assets/ at all. It is belt-and-braces today - --selftest has no stamp path -
# which is exactly why it should not be left to chance.
set_tests_properties(gpu_selftest
    PROPERTIES LABELS "visual;surfel" SKIP_RETURN_CODE 77
                 ENVIRONMENT "VF_NO_OVERLAY=1;VF_OVERLAY_PATH=${CMAKE_CURRENT_BINARY_DIR}/gpu_selftest_runtime_edits.vxw")

# Every registered test is group-gated by tests/group_gate.py. A bare CTest
# invocation therefore skips the checks instead of starting an accidental
# all-tests run; use the focused test-<group> targets below.

set_tests_properties(unit_tests
    PROPERTIES LABELS "unit" SKIP_RETURN_CODE 77)
set_tests_properties(unit_surfel_tests
    PROPERTIES LABELS "unit;surfel" SKIP_RETURN_CODE 77)
set_tests_properties(unit_store_tests
    PROPERTIES LABELS "unit;store;live-edit" SKIP_RETURN_CODE 77)
set_tests_properties(unit_world_tests
    PROPERTIES LABELS "unit;world" SKIP_RETURN_CODE 77)
set_tests_properties(unit_worldfile_tests
    PROPERTIES LABELS "unit;world;worldfile" SKIP_RETURN_CODE 77)
# The app's pure leaf logic (gizmo screen maths, the command line, the sidebar
# vocabulary). Selected by source file because the cases are named after the
# behaviour they pin, not after a subsystem prefix. Also inside `unit`, so the
# existing entry point keeps covering them.
set_tests_properties(unit_app_tests
    PROPERTIES LABELS "unit;app" SKIP_RETURN_CODE 77)
set_tests_properties(visual_check
    PROPERTIES LABELS "visual" SKIP_RETURN_CODE 77)
set_tests_properties(live_edit_check
    PROPERTIES LABELS "live-edit" SKIP_RETURN_CODE 77)
set_tests_properties(preview_check
    PROPERTIES LABELS "preview" SKIP_RETURN_CODE 77)
set_tests_properties(box_select_check
    PROPERTIES LABELS "live-edit;preview;box-select" SKIP_RETURN_CODE 77)
set_tests_properties(micro_check
    PROPERTIES LABELS "visual;micro" SKIP_RETURN_CODE 77)
set_tests_properties(fur_check
    PROPERTIES LABELS "visual;micro;fur" SKIP_RETURN_CODE 77)
set_tests_properties(ssao_check
    PROPERTIES LABELS "effects;ssao" SKIP_RETURN_CODE 77)
set_tests_properties(texture_check
    PROPERTIES LABELS "textures" SKIP_RETURN_CODE 77)
set_tests_properties(reflection_check
    PROPERTIES LABELS "effects;textures" SKIP_RETURN_CODE 77)
set_tests_properties(fog_check
    PROPERTIES LABELS "fog" SKIP_RETURN_CODE 77)
set_tests_properties(gbuffer_check
    PROPERTIES LABELS "visual" SKIP_RETURN_CODE 77)
set_tests_properties(dgs_check
    PROPERTIES LABELS "visual" SKIP_RETURN_CODE 77)
set_tests_properties(night_check
    PROPERTIES LABELS "night" SKIP_RETURN_CODE 77)

add_test(NAME fast_unit_tests
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} unit,camera,smoke
            $<TARGET_FILE:vf_tests> --test-case=*camera*)
add_test(NAME fast_placement_tests
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} unit,placement,smoke
            $<TARGET_FILE:vf_tests> --test-case=*placement*)
add_test(NAME fast_visual_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} visual,surfel,smoke
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/visual_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME fast_live_edit_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} live-edit,store,surfel,smoke
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/live_edit_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME fast_ssao_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} effects,ssao,smoke
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/ssao_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME fast_texture_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} textures,smoke
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/texture_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME fast_fog_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} fog,effects,smoke
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fog_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME fast_night_check
    COMMAND ${Python3_EXECUTABLE} ${GROUP_GATE} night,effects,smoke
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/night_check.py
            $<TARGET_FILE:voxelforge>)
set_tests_properties(fast_unit_tests
    PROPERTIES LABELS "unit;camera;smoke" ENVIRONMENT "VF_FAST_TESTS=1"
                     SKIP_RETURN_CODE 77)
set_tests_properties(fast_placement_tests
    PROPERTIES LABELS "unit;placement;smoke" ENVIRONMENT "VF_FAST_TESTS=1"
                     SKIP_RETURN_CODE 77)
set_tests_properties(fast_visual_check
    PROPERTIES LABELS "visual;surfel;smoke" ENVIRONMENT "VF_FAST_TESTS=1"
                     SKIP_RETURN_CODE 77)
set_tests_properties(fast_live_edit_check
    PROPERTIES LABELS "live-edit;store;surfel;smoke" ENVIRONMENT "VF_FAST_TESTS=1"
                     SKIP_RETURN_CODE 77)
set_tests_properties(fast_ssao_check
    PROPERTIES LABELS "effects;ssao;smoke" ENVIRONMENT "VF_FAST_TESTS=1"
                     SKIP_RETURN_CODE 77)
set_tests_properties(fast_texture_check
    PROPERTIES LABELS "textures;smoke" ENVIRONMENT "VF_FAST_TESTS=1"
                     SKIP_RETURN_CODE 77)
set_tests_properties(fast_fog_check
    PROPERTIES LABELS "fog;effects;smoke" ENVIRONMENT "VF_FAST_TESTS=1"
                     SKIP_RETURN_CODE 77)
set_tests_properties(fast_night_check
    PROPERTIES LABELS "night;effects;smoke" ENVIRONMENT "VF_FAST_TESTS=1"
                     SKIP_RETURN_CODE 77)

function(vf_add_test_group group)
    add_custom_target(test-${group}
        COMMAND ${CMAKE_COMMAND} -E env VOXELFORGE_TEST_GROUPS=${group}
                ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
                --output-on-failure -L ${group}
        DEPENDS ${ARGN}
        USES_TERMINAL
        COMMENT "Voxelforge ${group} test group")
endfunction()

# Focused groups are the only supported test entry points. There is deliberately
# no test-all target: select the smallest group that covers the change.
vf_add_test_group(unit vf_tests)
vf_add_test_group(app vf_tests)
vf_add_test_group(surfel vf_tests voxelforge)
vf_add_test_group(store vf_tests voxelforge)
vf_add_test_group(world vf_tests)
# Game mode (--game): unit rules + tests/game_check.py.
vf_add_test_group(game vf_tests voxelforge)
vf_add_test_group(mcp vf_mcp voxelforge)
vf_add_test_group(live-edit vf_tests voxelforge)
# Brush preview only (no unit binary needed - it is all rendered frames).
vf_add_test_group(preview voxelforge)
vf_add_test_group(visual voxelforge)
# The micro-voxel overlay gate (micro_check.py) and the fur cards over it
# (fur_check.py, also labelled `fur`). AGENTS.md documents this entry point as
# `test-micro`, so it has to exist: without the group target the documented
# command failed with "unknown target 'test-micro'".
vf_add_test_group(micro voxelforge)
# The fur cards over the micro objects.
vf_add_test_group(fur voxelforge)
vf_add_test_group(effects voxelforge vf_mcp)
vf_add_test_group(textures voxelforge vf_mcp)
vf_add_test_group(fog voxelforge)
# Night phase: its own thresholds, because every visual_check metric is
# calibrated on daylight. Two extra world loads, so it is NOT in smoke --
# `ninja -C build test-night`.
vf_add_test_group(night voxelforge)
vf_add_test_group(smoke vf_tests voxelforge)

# Keep the historical spelling as a compatibility alias; both run only the
# smoke group, never the complete suite.
add_custom_target(test-fast DEPENDS test-smoke)
