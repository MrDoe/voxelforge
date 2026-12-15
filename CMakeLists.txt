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

# ---- cgltf (binary glTF models, drawn as meshes) -----------------------------
FetchContent_Declare(cgltf GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
                     GIT_TAG v1.15 GIT_SHALLOW TRUE)
FetchContent_GetProperties(cgltf)
if(NOT cgltf_POPULATED)
    FetchContent_Populate(cgltf)
    add_library(vf_cgltf INTERFACE)
    target_include_directories(vf_cgltf SYSTEM INTERFACE ${cgltf_SOURCE_DIR})
endif()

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
    src/voxel/occluder_bits.cpp
                          src/voxel/layered_world.cpp src/voxel/voxel_field.cpp
                          src/voxel/chunk_store.cpp
                          src/voxel/collision.cpp
                          src/voxel/irradiance_volume.cpp
                          src/voxel/lamp_shadow.cpp
                          src/voxel/live_editor.cpp
                          src/voxel/surfelize.cpp
                          src/voxel/micro_field.cpp src/voxel/micro_svo.cpp
                          src/voxel/micro_behaviour.cpp src/voxel/micro_rig.cpp src/voxel/arm_reach.cpp
                          src/voxel/micro_clip.cpp
                          src/voxel/micro_mesh.cpp
                          src/voxel/mesh_lod.cpp
                          src/voxel/glb_mesh.cpp
                          src/voxel/fur_cards.cpp
                          src/voxel/grass_cards.cpp
                          src/voxel/heightmap.cpp src/voxel/worldfile.cpp
                          src/voxel/scenery.cpp
                          src/voxel/picking.cpp src/voxel/editable_world.cpp
                          src/ai/ollama_client.cpp
                          src/ai/opencode_client.cpp src/ai/chat_llm.cpp)
target_include_directories(vf_core PUBLIC src PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/external)
target_compile_definitions(vf_core PUBLIC
    VOXELFORGE_ASSET_DIR="${VF_ASSET_PATH}")
target_link_libraries(vf_core PUBLIC vf_glm spdlog::spdlog vf_platform)
target_link_libraries(vf_core PRIVATE vf_cgltf)
target_link_libraries(vf_core PRIVATE meshoptimizer)

# ---- game logic (pure: no Vulkan, no window; unit-tested directly) -------------
add_library(vf_game STATIC src/game/json.cpp
                          src/game/game_data.cpp
                          src/game/player.cpp
                          src/game/game_state.cpp src/game/dig.cpp src/game/settings.cpp
                          src/game/well.cpp src/game/gamepad.cpp src/game/sophia_intent.cpp
                          src/game/walk_path.cpp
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
add_executable(vf_mcp src/ai/mcp_server.cpp src/ai/mcp_core.cpp src/ai/mcp_authoring.cpp src/ai/mcp_inspection.cpp src/ai/mcp_placement.cpp src/ai/mcp_control.cpp)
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

add_library(vf_render STATIC src/render/svo_pass.cpp src/render/post_pass.cpp src/render/studio_ref_pass.cpp src/render/splat_pass.cpp
    src/render/micro_svo_pass.cpp
    src/render/fur_pass.cpp
    src/render/ssr_pass.cpp src/render/ssao_pass.cpp
    src/render/motion_blur_pass.cpp src/render/dof_pass.cpp src/render/exposure_pass.cpp src/render/oit_composite_pass.cpp src/render/environment_pass.cpp
    src/render/texture_atlas.cpp src/render/relight_pass.cpp)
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
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/studio_ref.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/exposure.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/oit_composite.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/micro_overlay.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/micro_mesh.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/micro_mesh.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/glb_mesh.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/glb_mesh.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/fur.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/fur.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/fur_composite.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/grass.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/grass.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/leaf.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/leaf.frag
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_cull.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_hiz.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_tile_bin.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_tile_scan.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_tile_base.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/splat_tile_render.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ssr.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ssao.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ssao_apply.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/motion_blur.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/depth_of_field.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/env_map.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/sun_relight.comp)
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
    src/app/frame/relight.cpp
    src/app/world/micro_load.cpp src/app/world/micro_pick.cpp
    src/app/world/micro_fur.cpp src/app/world/micro_behaviours.cpp
    src/app/world/micro_studio.cpp
    src/app/world/studio_lamps.cpp
    src/app/world/studio_reference.cpp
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
    src/app/frame/screenshot.cpp
    src/app/frame/profiler.cpp
    src/app/game/game_mode.cpp src/app/game/game_targets.cpp
    src/app/game/game_save.cpp src/app/game/game_update.cpp
    src/app/game/sophia_ai.cpp
    src/app/game/sophia_mind.cpp
    src/app/game/player_work.cpp
    src/app/game/game_chat.cpp
    src/app/game/game_hud.cpp
    src/app/game/game_ui.cpp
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
# A deliberately small, fast suite, run as a whole: `ninja -C build check`.
# Unit rules, one scripted playthrough and one render self-test.
enable_testing()
add_executable(vf_tests tests/main.cpp
                        tests/test_camera.cpp tests/test_collision.cpp
                        tests/test_worldfile.cpp tests/test_store.cpp
                        tests/test_surfelize.cpp tests/test_micro.cpp
                        tests/test_lamp_shadow.cpp tests/test_mesh_lod.cpp
                        tests/test_game_data.cpp tests/test_game_player.cpp
                        tests/test_game_state.cpp tests/test_game_dig.cpp
                        tests/test_game_pad.cpp
                        tests/test_game_audio.cpp tests/test_game_settings.cpp
                        tests/test_game_mixer.cpp tests/test_sophia.cpp
                        tests/test_shader_rules.cpp tests/test_sun_sweep.cpp tests/test_grass_cards.cpp
                        tests/test_occluder_bits.cpp tests/test_game_well.cpp)
target_link_libraries(vf_tests PRIVATE vf_game vf_core vf_doctest)
target_compile_definitions(vf_tests PRIVATE DOCTEST_CONFIG_NO_MULTITHREADING
                                            VF_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME unit COMMAND vf_tests)
# the cases that load a world must not follow whatever was played last
set_tests_properties(unit PROPERTIES ENVIRONMENT "VF_SCENERY=LakesideHamlet")
add_test(NAME game
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/game_check.py
            $<TARGET_FILE:voxelforge>)
add_test(NAME gpu_selftest
    COMMAND $<TARGET_FILE:voxelforge> --selftest --width 640 --height 360)
# A headless run may otherwise rewrite a real live-edit overlay (gitignored, so
# the loss leaves no trace). The scenery is pinned: the coverage bounds do not
# hold for every world, and the default follows whatever was played last.
set_tests_properties(gpu_selftest PROPERTIES
    ENVIRONMENT "VF_SCENERY=LakesideHamlet;VF_NO_OVERLAY=1;VF_OVERLAY_PATH=${CMAKE_CURRENT_BINARY_DIR}/gpu_selftest_runtime_edits.vxw")
add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR} --output-on-failure
    DEPENDS vf_tests voxelforge
    USES_TERMINAL)
# Per-tier targets: run only what the change touches (docs/testing.md).
add_custom_target(check-unit
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR} -R "^unit$" --output-on-failure
    DEPENDS vf_tests
    USES_TERMINAL)
add_custom_target(check-game
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR} -R "^game$" --output-on-failure
    DEPENDS voxelforge
    USES_TERMINAL)
add_custom_target(check-gpu
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR} -R "^gpu_selftest$" --output-on-failure
    DEPENDS voxelforge
    USES_TERMINAL)

# ---- material textures ----------------------------------------------------------
# The shipped photo set comes from tools/fetch_textures.py (ambientCG, CC0,
# mean-matched to the palette). This target regenerates the offline fallback
# set (assets/textures/proc_*.png); both appear in the in-app texture picker.
add_custom_target(vf_textures
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_textures.py
    COMMENT "gen_textures.py -> assets/textures/proc_*.png (offline set)")
