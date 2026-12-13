cmake_minimum_required(VERSION 3.15)
project(d3d8to9 CXX)

# XIris: static CRT so the DLL needs nothing beside it
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(D3D8TO9_SOURCE
  source/d3d8.hpp
  source/d3d8to9.cpp
  source/d3d8to9.hpp
  source/d3d8to9_base.cpp
  source/d3d8types.cpp
  source/d3d8types.hpp
  ../front/xi.hpp
  ../front/host.cpp
  ../front/game.hpp
  ../front/game.cpp
  ../native/native.hpp
  ../native/pipeline.hpp
  ../native/formats.cpp
  ../native/renderer.cpp
  ../native/rt_assets.cpp
  ../native/rt_pack.cpp
  ../native/crash_record.cpp
  ../native/shutdown_diagnostics.cpp
  ../native/resources.cpp
  ../native/pipeline.cpp
  ../native/vr/stereo.cpp
  ../native/vr/vr_producer.cpp
  ../native/vr/vr_camera.cpp
  ../native/vr/vr_labels.cpp
  ../native/vr/ui_windows.cpp
  ../native/vr/vr_pad.cpp
  ../native/pad_search.cpp
  ../native/driver_keys.cpp
  ../native/game_time.cpp
  ../native/game_smooth.cpp
  ../native/game_waits.cpp
  ../native/vr/vr_names.cpp
  ../native/vr/vr_cursor.cpp
  ../native/vr/vr_settings.cpp
  ../native/look_settings.cpp
  ../native/panel/panel.cpp
  ../native/panel/panel_i18n.cpp
  ../native/panel/panel_rows.cpp
  ../../third_party/imgui/imgui.cpp
  ../../third_party/imgui/imgui_draw.cpp
  ../../third_party/imgui/imgui_tables.cpp
  ../../third_party/imgui/imgui_widgets.cpp
  ../native/look_passes.cpp
  ../native/frame_presenter.cpp
  ../native/screen_hdr.cpp
  ../native/screen_vrr.cpp
  ../native/glow_pass.cpp
  ../native/look_motion.cpp
  ../native/look_link.cpp
  ../native/look_sun.cpp
  ../native/zone_environment.cpp
  ../native/scene_wind.cpp
  ../native/world_casters.cpp
  ../native/scene_registry.cpp
  ../native/actor_scheduler.cpp
  ../native/scene_view_query.cpp
  ../native/scenery_assets.cpp
  ../native/lamps.cpp
  ../native/scenery_renderer.cpp
  ../native/material_pack.cpp
  ../native/material_maps.cpp
  ../native/device.cpp
  ../native/client_discovery.cpp
  ../native/screen_visibility.cpp
  ../native/actor_handoff.cpp
  ../native/vr/character_eye_visibility.cpp
  ../native/actor_view_fade.cpp
  ../native/actor_client.cpp
  ../native/cpu_deform.cpp
  ../native/owned_actor_animation.cpp
  ../native/owned_actor_assets.cpp
  ../native/owned_actor_deformation.cpp
  ../native/owned_actor_gpu_skin.cpp
  ../native/owned_actor_renderer.cpp
  ../native/sun_body_pool.cpp
  ../scene/recipes.cpp
  ../scene/animation.cpp
  ../scene/cloth.cpp
  ../native/sm1.hpp
  ../native/sm1.cpp
  res/d3d8.def
  res/d3d8to9.rc
)

set_source_files_properties(../native/cpu_deform.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX;/fp:strict")
set_source_files_properties(../scene/animation.cpp PROPERTIES COMPILE_OPTIONS "/fp:strict")

set(CMAKE_CXX_STANDARD 17)

add_library(d3d8to9 SHARED ${D3D8TO9_SOURCE})
set_target_properties(d3d8to9 PROPERTIES PREFIX "")
set_target_properties(d3d8to9 PROPERTIES OUTPUT_NAME "d3d8")

target_compile_definitions(
  d3d8to9
  PRIVATE
    $<$<CONFIG:Debug>:D3D_DEBUG_INFO;_DEBUG>
)

if(MSVC)
  # One file per CPU thread: each compile takes under 1 GB (a braced 65536-element array in a header once made that
  # 10 GB, see frame_times.hpp, and 16 compiles at once then filled the RAM).
  target_compile_options(d3d8to9 PRIVATE /W3 /MP /utf-8)
  target_link_options(d3d8to9 PRIVATE /DEF:${CMAKE_CURRENT_SOURCE_DIR}/res/d3d8.def "/PDBALTPATH:%_PDB%")   # (the PDB's name only, not the build folder)
else()
  target_compile_options(d3d8to9 PRIVATE -Wall -Wno-delete-non-virtual-dtor -Wno-unknown-pragmas)
  target_link_options(d3d8to9 PRIVATE -Wl,--enable-stdcall-fixup)
endif()

# XIris: no static d3d9 import; the host loads the system's d3d9.dll by path
target_include_directories(d3d8to9 PRIVATE source ../front ../native ../native/vr ../../third_party/imgui)
# Bounce light's reading of the light meters is one text for both programs (src/rtworker/look_bounce_read.hlsli): the
# helper's dxc includes the file; our scenery's shader, compiled at run time, takes it as a string literal written here.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../rtworker/look_bounce_read.hlsli" XI12_BOUNCE_READ)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../rtworker/look_bounce_read.hlsli")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/look_bounce_read.inc" CONTENT "R\"xi12hlsl(${XI12_BOUNCE_READ})xi12hlsl\"\n" @ONLY)
target_include_directories(d3d8to9 PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
# The motion picture's programs, our characters' skinning and spells' haze steps are compiled here with the Windows SDK's
# fxc and embedded: Wine's own compiler cannot compile the first two (the statistics' buffer atomics, the skinning's
# doubles), the haze steps then cost no compile at a spell's first cast, and fxc makes the same code Windows'
# d3dcompiler_47 makes at run time. The flags match the ones these programs had at run time.
file(GLOB XI12_SDK_BINS LIST_DIRECTORIES true "C:/Program Files (x86)/Windows Kits/10/bin/10.*")
list(SORT XI12_SDK_BINS ORDER DESCENDING)
list(TRANSFORM XI12_SDK_BINS APPEND "/x64")
find_program(XI12_FXC fxc HINTS ${XI12_SDK_BINS} NO_DEFAULT_PATH)
if(NOT XI12_FXC)
  message(FATAL_ERROR "fxc not found in the Windows SDK")
endif()
set(XI12_FXC_HEADERS)
foreach(program "look_motion vs_full vs_5_0 kMotionVsFull /O3" "look_motion ps_camera ps_5_0 kMotionPsCamera /O3"
    "look_motion vs_replay vs_5_0 kMotionVsReplay /O3" "look_motion ps_replay ps_5_0 kMotionPsReplay /O3"
    "look_motion vs_rings vs_5_0 kMotionVsRings /O3" "look_motion ps_rings ps_5_0 kMotionPsRings /O3"
    "look_motion ps_view ps_5_0 kMotionPsView /O3" "look_motion cs_stats cs_5_0 kMotionCsStats /O3"
    "owned_actor_gpu_skin main cs_5_0 kGpuSkinCs /O3 /Ges"
    "distort_replay vs_fan vs_5_0 kReplayVsFan /O3" "distort_replay vs_copy vs_5_0 kReplayVsCopy /O3"
    "distort_replay ps_fan ps_5_0 kReplayPsFan /O3" "distort_replay ps_copy ps_5_0 kReplayPsCopy /O3")
  separate_arguments(program)
  list(POP_FRONT program file entry profile name)
  set(header "${CMAKE_CURRENT_BINARY_DIR}/generated/${name}.h")
  add_custom_command(OUTPUT "${header}"
    COMMAND "${XI12_FXC}" /nologo /T ${profile} /E ${entry} ${program} /Fh "${header}" /Vn ${name} "${CMAKE_CURRENT_SOURCE_DIR}/../native/${file}.hlsl"
    DEPENDS ../native/${file}.hlsl VERBATIM)
  list(APPEND XI12_FXC_HEADERS "${header}")
endforeach()
target_sources(d3d8to9 PRIVATE ${XI12_FXC_HEADERS})
target_compile_definitions(d3d8to9 PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(d3d8to9 d3d12 dxgi d3dcompiler psapi dxguid version)

option(XI12_SCENE_DEBUG "Build M1 registry inspection and detached flat camera" OFF)
if(XI12_SCENE_DEBUG)
  target_compile_definitions(d3d8to9 PRIVATE XI12_SCENE_DEBUG)
  target_sources(d3d8to9 PRIVATE ../native/scene_debug_view.cpp)
  add_executable(m1-scene-registry-tests ../../tests/scene-registry-test.cpp
    ../native/scene_registry.cpp ../native/scene_view_query.cpp ../native/scenery_assets.cpp ../native/lamps.cpp ../native/world_casters.cpp ../native/client_discovery.cpp ../front/game.cpp
    ../native/actor_view_fade.cpp ../native/owned_actor_animation.cpp ../native/owned_actor_assets.cpp ../native/owned_actor_deformation.cpp ../native/cpu_deform.cpp ../scene/recipes.cpp ../scene/animation.cpp ../scene/cloth.cpp)
  target_include_directories(m1-scene-registry-tests PRIVATE source ../front ../native ../native/vr)
  target_compile_definitions(m1-scene-registry-tests PRIVATE _CRT_SECURE_NO_WARNINGS XI12_SCENE_DEBUG XI12_TEST_ACTOR_ANIMATION)
  add_executable(native-processor-tests ../../tests/native-processor-test.cpp ../native/client_discovery.cpp ../native/game_smooth.cpp ../native/game_time.cpp ../native/game_waits.cpp ../front/game.cpp)
  target_include_directories(native-processor-tests PRIVATE ../front ../native source)
  target_compile_definitions(native-processor-tests PRIVATE _CRT_SECURE_NO_WARNINGS)
  add_executable(body-fade-tests ../../tests/body-fade-test.cpp)
  add_executable(actor-outlines-tests ../../tests/actor-outlines-test.cpp)
  target_include_directories(actor-outlines-tests PRIVATE ../native)
  add_executable(vr-camera-tests ../../tests/vr-camera-test.cpp)
  target_include_directories(vr-camera-tests PRIVATE ../native ../native/vr)
  add_executable(look-settings-tests ../../tests/look-settings-test.cpp ../native/look_settings.cpp ../native/vr/vr_settings.cpp ../native/panel/panel_i18n.cpp ../native/panel/panel_rows.cpp)
  target_include_directories(look-settings-tests PRIVATE ../native)
  target_compile_definitions(look-settings-tests PRIVATE _CRT_SECURE_NO_WARNINGS)
  add_executable(vr-settings-tests ../../tests/vr-settings-test.cpp ../native/vr/vr_settings.cpp)
  target_include_directories(vr-settings-tests PRIVATE ../native ../native/vr)
  target_compile_definitions(vr-settings-tests PRIVATE _CRT_SECURE_NO_WARNINGS)
  #: the settings panel: its tabs and rows, and what it saves, sends at login and brings over, on a stand-in renderer, offline.
  add_executable(panel-tests ../../tests/panel-test.cpp ../native/panel/panel.cpp ../native/panel/panel_i18n.cpp ../native/panel/panel_rows.cpp ../../third_party/imgui/imgui.cpp
    ../../third_party/imgui/imgui_draw.cpp ../../third_party/imgui/imgui_tables.cpp ../../third_party/imgui/imgui_widgets.cpp)
  target_include_directories(panel-tests PRIVATE source ../front ../native ../../third_party/imgui)
  target_compile_definitions(panel-tests PRIVATE _CRT_SECURE_NO_WARNINGS
    "XI12_LANG_DIR=L\"${CMAKE_CURRENT_SOURCE_DIR}/../../lang\""
    "XI12_PANEL_CPP=L\"${CMAKE_CURRENT_SOURCE_DIR}/../native/panel/panel.cpp\"")
  if(MSVC)
    target_compile_options(panel-tests PRIVATE /utf-8)
  endif()
  #: the real look helper driven by the renderer's own link code (run with the helper's path).
  add_executable(look-helper-tests ../../tests/look-helper-test.cpp ../native/look_link.cpp)
  target_include_directories(look-helper-tests PRIVATE ../native)
  target_compile_definitions(look-helper-tests PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(look-helper-tests d3d12 dxgi dxguid)
  #: a model packed for the sun's helper (offsets, poses, records, textures, refusals), offline.
  add_executable(rt-pack-tests ../../tests/rt-pack-test.cpp ../native/rt_pack.cpp)
  target_include_directories(rt-pack-tests PRIVATE source ../front ../native)
  target_compile_definitions(rt-pack-tests PRIVATE _CRT_SECURE_NO_WARNINGS)
  #: the material pack's keys, index and map files (Vana Client's), offline.
  add_executable(material-maps-tests ../../tests/material-maps-test.cpp ../native/material_pack.cpp)
  target_include_directories(material-maps-tests PRIVATE ../native)
  #: which casters go to the sun's helper (every opaque one, the nearest cut-outs), offline.
  add_executable(sun-casters-tests ../../tests/sun-casters-test.cpp)
  target_include_directories(sun-casters-tests PRIVATE ../native)
  #: the search of the game's code by byte patterns gives the old search's answer, offline.
  add_executable(matcher-tests ../../tests/matcher-test.cpp ../front/game.cpp)
  target_include_directories(matcher-tests PRIVATE ../front)
  #: which of a character draw's lights are its copies of the sun (the angle, the share, lamps), offline.
  add_executable(sun-bodies-tests ../../tests/sun-bodies-test.cpp)
  target_include_directories(sun-bodies-tests PRIVATE ../native)
  #: the crash record's line (the fault, its place, the calls found on the stack), offline.
  add_executable(crash-record-tests ../../tests/crash-record-test.cpp ../native/crash_record.cpp)
  target_include_directories(crash-record-tests PRIVATE ../native)
  #: the graphics drivers' key checks pointed past add-ons' hooks (this program's own import table), offline.
  add_executable(driver-keys-tests ../../tests/driver-keys-test.cpp ../native/driver_keys.cpp)
  target_include_directories(driver-keys-tests PRIVATE ../native)
  target_link_libraries(driver-keys-tests psapi)
  add_executable(native-frame-times-tests ../../tests/frame-times-test.cpp)
  target_include_directories(native-frame-times-tests PRIVATE ../native)
  target_compile_definitions(native-frame-times-tests PRIVATE _CRT_SECURE_NO_WARNINGS)
  #: the shadow maps' axes: on the sun's tilted path the maps' columns stay put as it moves, offline.
  add_executable(map-axes-tests ../../tests/map-axes-test.cpp)
  target_include_directories(map-axes-tests PRIVATE ../rtworker)
  #: the sun and moon's clock (every millisecond of a day) and the live switch's minute rule, offline.
  add_executable(celestial-time-tests ../../tests/celestial-time-test.cpp)
  target_include_directories(celestial-time-tests PRIVATE ../native)
  #: the game's 2D art (fonts, the title logo) shrunk with 16x filtering where the game asks for linear (issue 79), offline.
  add_executable(screen-art-tests ../../tests/screen-art-test.cpp)
  target_include_directories(screen-art-tests PRIVATE ../native)
  #: the logs' size limit (past 10 MB, the newest 8 MB kept in the same file), offline.
  add_executable(log-trim-tests ../../tests/log-trim-test.cpp)
  target_include_directories(log-trim-tests PRIVATE ../front)
  #: the headset program's view read mid-write: the last view kept up to 100 ms, then none (flat), offline.
  add_executable(vr-host-read-tests ../../tests/vr-host-read-test.cpp)
  target_include_directories(vr-host-read-tests PRIVATE ../native/vr)
  #: XIris's files in the game folder: what an older version left beside d3d8.dll is brought into the xiris folder, offline.
  add_executable(file-layout-tests ../../tests/file-layout-test.cpp)
  target_include_directories(file-layout-tests PRIVATE ../front)
  #: reading upload memory with streaming loads (spell light's effect corners): the same bytes, no read past the buffer, offline.
  add_executable(upload-read-tests ../../tests/upload-read-test.cpp)
  target_include_directories(upload-read-tests PRIVATE ../native)
  #: the models left to the game's own drawing and the lines written when the card is lost (issue 46), offline.
  add_executable(left-models-tests ../../tests/left-models-test.cpp)
  target_include_directories(left-models-tests PRIVATE ../native)
  #: the game's clock as XIris keeps it (the tick at steady and uneven rates, a stall) and the frame limit's rate, offline.
  add_executable(game-time-tests ../../tests/game-time-test.cpp)
  target_include_directories(game-time-tests PRIVATE ../native)
  #: your character among the game's entities: never what you select, kept through a cutscene and a new index, offline.
  add_executable(local-player-tests ../../tests/local-player-test.cpp)
  target_include_directories(local-player-tests PRIVATE ../native)
  #: light from the game's effects: a spell's pieces as one light, each character's weapon glow its own, the nearest kept.
  add_executable(effect-lights-tests ../../tests/effect-lights-test.cpp)
  target_include_directories(effect-lights-tests PRIVATE ../native)
  #: which of the game's effects give light (spells and abilities, crafting by its crystal effect), offline.
  add_executable(effect-kinds-tests ../../tests/effect-kinds-test.cpp)
  target_include_directories(effect-kinds-tests PRIVATE ../native)
endif()
