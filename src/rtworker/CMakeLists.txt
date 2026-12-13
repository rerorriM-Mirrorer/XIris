cmake_minimum_required(VERSION 3.15)
project(xiris-helper LANGUAGES CXX RC)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Build xiris-helper for x64")
endif()
# The helper's version details (company, product, version), the same as d3d8.dll's and read from its resource file.
set(XI12_VERSION_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/../d3d8/res/d3d8to9.rc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${XI12_VERSION_SOURCE}")
file(STRINGS "${XI12_VERSION_SOURCE}" XI12_VERSION_LINE REGEX "^ *FILEVERSION [0-9]+,[0-9]+,[0-9]+,[0-9]+")
string(REGEX MATCH "[0-9]+,[0-9]+,[0-9]+,[0-9]+" XI12_VERSION_COMMAS "${XI12_VERSION_LINE}")
if(NOT XI12_VERSION_COMMAS)
  message(FATAL_ERROR "No FILEVERSION in ${XI12_VERSION_SOURCE}")
endif()
string(REPLACE "," "." XI12_VERSION_FILE "${XI12_VERSION_COMMAS}")
string(REGEX REPLACE "\\.[0-9]+$" "" XI12_VERSION_PRODUCT "${XI12_VERSION_FILE}")
configure_file(xiris-helper.rc.in "${CMAKE_CURRENT_BINARY_DIR}/xiris-helper.rc" @ONLY)
# The renderer's 64-bit helper: the look role.
add_executable(xiris-helper main.cpp look_protocol.hpp look_role.cpp look_role.hpp look_upscale.hpp look_framegen.hpp protocol.hpp
  "${CMAKE_CURRENT_BINARY_DIR}/xiris-helper.rc")
target_compile_features(xiris-helper PRIVATE cxx_std_17)
target_compile_definitions(xiris-helper PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(xiris-helper PRIVATE d3d12 dxgi dxguid d3dcompiler delayimp)
target_link_options(xiris-helper PRIVATE "/PDBALTPATH:%_PDB%"   # (the PDB's name only, not the build folder)
  # Loaded late, after main.cpp has loaded each by hand and logged any that cannot load (#8).
  /DELAYLOAD:d3d12.dll /DELAYLOAD:dxgi.dll /DELAYLOAD:D3DCOMPILER_47.dll)
set_property(TARGET xiris-helper PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(MSVC)
  target_compile_options(xiris-helper PRIVATE /W3)
endif()

# the sun pass (look_sun.hlsl, look_scene.cpp; the bodies that cast, look_bodies.cpp): inline ray queries
# need shader model 6.5, compiled here with the Windows SDK's dxc (its dxil.dll signs the code) and embedded, so the
# helper needs no compiler at run time. Without dxc the helper builds without the sun (it then reports it unavailable).
file(GLOB XI12_SDK_BINS LIST_DIRECTORIES true "C:/Program Files (x86)/Windows Kits/10/bin/10.*")
list(SORT XI12_SDK_BINS ORDER DESCENDING)
list(TRANSFORM XI12_SDK_BINS APPEND "/x64")
find_program(XI12_DXC dxc HINTS ${XI12_SDK_BINS} NO_DEFAULT_PATH)
if(XI12_DXC)
  set(XI12_SUN_HEADER "${CMAKE_CURRENT_BINARY_DIR}/look_sun_cs.h")
  add_custom_command(OUTPUT "${XI12_SUN_HEADER}"
    COMMAND "${XI12_DXC}" -T cs_6_5 -E main -O3 -Fh "${XI12_SUN_HEADER}" -Vn kLookSunCs "${CMAKE_CURRENT_SOURCE_DIR}/look_sun.hlsl"
    DEPENDS look_sun.hlsl look_common.hlsli look_lamps.hlsli VERBATIM)
  # Lamps and torches as our own lights: the same file's second program.
  set(XI12_SUN_LAMPS_HEADER "${CMAKE_CURRENT_BINARY_DIR}/look_sun_lamps_cs.h")
  add_custom_command(OUTPUT "${XI12_SUN_LAMPS_HEADER}"
    COMMAND "${XI12_DXC}" -T cs_6_5 -E lamps -O3 -Fh "${XI12_SUN_LAMPS_HEADER}" -Vn kLookSunLampsCs "${CMAKE_CURRENT_SOURCE_DIR}/look_sun.hlsl"
    DEPENDS look_sun.hlsl look_common.hlsli look_lamps.hlsli VERBATIM)
  # Contact shading's ray pass (look_sun.hlsl's `occlusion`), the same way.
  set(XI12_SUN_AO_HEADER "${CMAKE_CURRENT_BINARY_DIR}/look_sun_occlusion_cs.h")
  add_custom_command(OUTPUT "${XI12_SUN_AO_HEADER}"
    COMMAND "${XI12_DXC}" -T cs_6_5 -E occlusion -O3 -Fh "${XI12_SUN_AO_HEADER}" -Vn kLookSunOcclusionCs "${CMAKE_CURRENT_SOURCE_DIR}/look_sun.hlsl"
    DEPENDS look_sun.hlsl look_common.hlsli look_lamps.hlsli VERBATIM)
  # Light shafts' walk through the air (look_sun.hlsl's `shafts`), the same way.
  set(XI12_SUN_SHAFTS_HEADER "${CMAKE_CURRENT_BINARY_DIR}/look_sun_shafts_cs.h")
  add_custom_command(OUTPUT "${XI12_SUN_SHAFTS_HEADER}"
    COMMAND "${XI12_DXC}" -T cs_6_5 -E shafts -O3 -Fh "${XI12_SUN_SHAFTS_HEADER}" -Vn kLookSunShaftsCs "${CMAKE_CURRENT_SOURCE_DIR}/look_sun.hlsl"
    DEPENDS look_sun.hlsl look_common.hlsli look_lamps.hlsli VERBATIM)
  # Without rays (look_maps.hpp): the sun pass and light shafts' walk asking the shadow maps (look_sun.hlsl built with
  # SHADOW_MAPS, shader model 6.0, so a card without ray tracing can run them), and the maps' own drawing (look_maps.hlsl).
  set(XI12_MAPS_HEADERS)
  foreach(entry main shafts)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/look_sun_maps_${entry}_cs.h")
    add_custom_command(OUTPUT "${header}"
      COMMAND "${XI12_DXC}" -T cs_6_0 -E ${entry} -O3 -D SHADOW_MAPS -Fh "${header}" -Vn kLookSunMaps_${entry} "${CMAKE_CURRENT_SOURCE_DIR}/look_sun.hlsl"
      DEPENDS look_sun.hlsl look_common.hlsli look_lamps.hlsli VERBATIM)
    list(APPEND XI12_MAPS_HEADERS "${header}")
  endforeach()
  foreach(pair solid:vs card:vs cut:ps body:vs body_cut:ps)
    string(REPLACE ":" ";" pair "${pair}")
    list(GET pair 0 entry)
    list(GET pair 1 stage)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/look_maps_${entry}_${stage}.h")
    add_custom_command(OUTPUT "${header}"
      COMMAND "${XI12_DXC}" -T ${stage}_6_0 -E ${entry} -O3 -Fh "${header}" -Vn kLookMaps_${entry} "${CMAKE_CURRENT_SOURCE_DIR}/look_maps.hlsl"
      DEPENDS look_maps.hlsl look_common.hlsli VERBATIM)
    list(APPEND XI12_MAPS_HEADERS "${header}")
  endforeach()
  # Soft shadow edges' programs (look_soft.hlsl), the same way.
  set(XI12_SOFT_HEADERS)
  foreach(entry tidy spread across occlude_across compose air)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/look_soft_${entry}_cs.h")
    add_custom_command(OUTPUT "${header}"
      COMMAND "${XI12_DXC}" -T cs_6_0 -E ${entry} -O3 -Fh "${header}" -Vn kLookSoft_${entry} "${CMAKE_CURRENT_SOURCE_DIR}/look_soft.hlsl"
      DEPENDS look_soft.hlsl VERBATIM)
    list(APPEND XI12_SOFT_HEADERS "${header}")
  endforeach()
  # Bounce light's programs (look_bounce.hlsl: the meters' pass, the wipe, the check views), the same way.
  set(XI12_BOUNCE_HEADERS)
  foreach(entry meters wipe view truth traced mirrors)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/look_bounce_${entry}_cs.h")
    add_custom_command(OUTPUT "${header}"
      COMMAND "${XI12_DXC}" -T cs_6_5 -E ${entry} -O3 -Fh "${header}" -Vn kLookBounce_${entry} "${CMAKE_CURRENT_SOURCE_DIR}/look_bounce.hlsl"
      DEPENDS look_bounce.hlsl look_common.hlsli look_bounce_read.hlsli look_lamps.hlsli VERBATIM)
    list(APPEND XI12_BOUNCE_HEADERS "${header}")
  endforeach()
  # Path tracing's own grain remover (look_clean.hlsl), the same way.
  set(XI12_CLEAN_HEADERS)
  foreach(entry gather spread smooth finish prepare add)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/look_clean_${entry}_cs.h")
    add_custom_command(OUTPUT "${header}"
      COMMAND "${XI12_DXC}" -T cs_6_5 -E ${entry} -O3 -Fh "${header}" -Vn kLookClean_${entry} "${CMAKE_CURRENT_SOURCE_DIR}/look_clean.hlsl"
      DEPENDS look_clean.hlsl look_common.hlsli VERBATIM)
    list(APPEND XI12_CLEAN_HEADERS "${header}")
  endforeach()
  # An HDR world's result in HDR10's form, for NVIDIA's frame generation (look_pq.hlsl).
  set(XI12_PQ_HEADER "${CMAKE_CURRENT_BINARY_DIR}/look_pq_cs.h")
  add_custom_command(OUTPUT "${XI12_PQ_HEADER}"
    COMMAND "${XI12_DXC}" -T cs_6_0 -E main -O3 -Fh "${XI12_PQ_HEADER}" -Vn kLookPq "${CMAKE_CURRENT_SOURCE_DIR}/look_pq.hlsl"
    DEPENDS look_pq.hlsl VERBATIM)
  target_sources(xiris-helper PRIVATE look_scene.cpp look_scene.hpp look_bodies.cpp look_bodies.hpp look_maps.cpp look_maps.hpp look_map_axes.hpp ${XI12_MAPS_HEADERS} "${XI12_SUN_HEADER}" "${XI12_SUN_LAMPS_HEADER}" "${XI12_SUN_AO_HEADER}" "${XI12_SUN_SHAFTS_HEADER}" ${XI12_BOUNCE_HEADERS} ${XI12_SOFT_HEADERS} ${XI12_CLEAN_HEADERS} "${XI12_PQ_HEADER}")
  target_include_directories(xiris-helper PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(xiris-helper PRIVATE XI12_SUN=1)
  message(STATUS "xiris-helper: the sun pass on (dxc ${XI12_DXC})")
else()
  message(STATUS "xiris-helper: the sun pass off (no dxc in the Windows SDK)")
endif()

# NVIDIA's NGX (look_ngx.cpp), DLSS Super Resolution (look_sr.cpp), Ray Reconstruction (look_rr.cpp) and Frame Generation
# (look_fg.cpp): the public DLSS SDK, outside the
# repository. Without it the helper builds without DLSS (it then reports DLSS unavailable and copies).
set(XIRIS_DLSS_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/dlss" CACHE PATH "NVIDIA DLSS SDK (NGX headers and static library)")
if(EXISTS "${XIRIS_DLSS_SDK}/include/nvsdk_ngx.h")
  target_sources(xiris-helper PRIVATE look_ngx.cpp look_ngx.hpp look_sr.cpp look_sr.hpp look_rr.cpp look_rr.hpp look_fg.cpp look_fg.hpp
    look_nr.cpp look_nr.hpp)   # (DLSS 5, a trial: NVIDIA's nvngx_dlssnr.dll is in none of its SDKs and is never shipped)
  target_include_directories(xiris-helper PRIVATE "${XIRIS_DLSS_SDK}/include")
  target_compile_definitions(xiris-helper PRIVATE XI12_NGX=1)
  target_link_libraries(xiris-helper PRIVATE
    "$<IF:$<CONFIG:Debug>,${XIRIS_DLSS_SDK}/lib/Windows_x86_64/x64/nvsdk_ngx_s_dbg.lib,${XIRIS_DLSS_SDK}/lib/Windows_x86_64/x64/nvsdk_ngx_s.lib>")
  message(STATUS "xiris-helper: DLSS on (NGX SDK ${XIRIS_DLSS_SDK})")
  # DLSS 5 on a saved picture (xiris-helper.exe --nr-probe, look_nr_probe.cpp): a developer's tool, never in a release.
  option(XIRIS_NR_PROBE "Build the DLSS 5 picture probe into the helper" OFF)
  if(XIRIS_NR_PROBE)
    target_sources(xiris-helper PRIVATE look_nr_probe.cpp)
    target_compile_definitions(xiris-helper PRIVATE XI12_NR_PROBE=1)
    target_link_libraries(xiris-helper PRIVATE windowscodecs ole32)
  endif()
else()
  message(STATUS "xiris-helper: DLSS off (no NGX SDK)")
endif()

# AMD's FSR, the upscaler and frame generation (look_fsr.cpp): the FidelityFX API's headers from AMD's SDK, outside the repository (scripts\Get-Fsr.ps1).
# Nothing is linked: AMD's signed loader DLL is loaded beside the helper at run time. Without the headers the helper
# builds without FSR (it then reports FSR unavailable and copies).
set(XIRIS_FFX_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/fidelityfx/Kits/FidelityFX" CACHE PATH "AMD FidelityFX SDK (its Kits/FidelityFX folder)")
if(EXISTS "${XIRIS_FFX_SDK}/upscalers/include/ffx_upscale.h")
  target_sources(xiris-helper PRIVATE look_fsr.cpp look_fsr.hpp)
  target_include_directories(xiris-helper PRIVATE "${XIRIS_FFX_SDK}/api/include" "${XIRIS_FFX_SDK}/upscalers/include"
                             "${XIRIS_FFX_SDK}/framegeneration/include")
  target_compile_definitions(xiris-helper PRIVATE XI12_FFX=1)
  message(STATUS "xiris-helper: FSR on (FidelityFX SDK ${XIRIS_FFX_SDK})")
  # AMD's Ray Regeneration (path tracing's grain, Radeon RX 9000 and newer): its header where the SDK copy has it (an
  # older copy without it: Get-Fsr.ps1's sparse-checkout line adds it).
  if(EXISTS "${XIRIS_FFX_SDK}/denoisers/include/ffx_denoiser.h")
    target_include_directories(xiris-helper PRIVATE "${XIRIS_FFX_SDK}/denoisers/include")
    target_compile_definitions(xiris-helper PRIVATE XI12_FFX_REGEN=1)
    message(STATUS "xiris-helper: AMD Ray Regeneration on")
  endif()
else()
  message(STATUS "xiris-helper: FSR off (no FidelityFX SDK)")
endif()
