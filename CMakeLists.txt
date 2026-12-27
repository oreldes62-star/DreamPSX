cmake_minimum_required(VERSION 3.16)

project(DreamPSX C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(dreampsx_core STATIC
    src/bus/bus.c
    src/bus/cdrom.c
    src/bus/dma.c
    src/bus/irq.c
    src/bus/irq_mmio.c
    src/bus/memory.c
    src/bus/spu.c
    src/bus/sio.c
    src/audio/spu_adpcm.c
    src/audio/audio_buffer.c
    src/audio/xa_resampler.c
    src/audio/dreamcast_audio_stream.c
    src/cpu/cop0.c
    src/cpu/cop0_irq.c
    src/cpu/cpu.c
    src/gte/gte.c
    src/gpu/gpu.c
    src/gpu/gpu_hw.c
    src/media/iso9660.c
    src/media/disc_image.c
    src/media/game_image.c
    src/media/xa_adpcm.c
    src/media/mdec.c
    src/media/boot_config.c
    src/media/psx_exe.c
    src/media/memcard.c
    src/machine/machine.c
    src/fast/fast_cpu.c
    src/jit/jit.c
    src/system/timers.c
    src/system/tweaks.c
    src/system/native.c
    src/system/native_crash2.c
)

# Lecture des CHD (libchdr, copie reduite)
file(GLOB DREAMPSX_CHD_SOURCES third_party/libchdr/src/*.c third_party/libchdr/lzma/*.c third_party/libchdr/zlib/*.c)
add_library(dreampsx_chd STATIC ${DREAMPSX_CHD_SOURCES})
target_include_directories(dreampsx_chd PUBLIC third_party/libchdr/include
    PRIVATE third_party/libchdr/shim third_party/libchdr/lzma third_party/libchdr/zlib)
target_compile_definitions(dreampsx_chd PRIVATE Z7_ST)
set_target_properties(dreampsx_chd PROPERTIES C_EXTENSIONS ON)
target_link_libraries(dreampsx_core PUBLIC dreampsx_chd)
target_compile_definitions(dreampsx_core PRIVATE DREAMPSX_CHD)

target_include_directories(dreampsx_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(dreampsx_core PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

enable_testing()

set(DREAMPSX_TESTS
    test_dma
    test_dma_cdrom_two_sector
    test_dma_irq
    test_cdrom
    test_iso9660
    test_disc_image
    test_disc_reader_failures
    test_xa_adpcm
    test_xa_resampler
    test_boot_config
    test_psx_exe
    test_bus
    test_cop0_exception
    test_cop0_irq
    test_cpu_context
    test_cpu_execution
    test_fast_cpu
    test_cpu_integer
    test_irq
    test_irq_cop0_integration
    test_irq_mmio
    test_gte
    test_gpu
    test_gpu_hw
    test_gte_fast
    test_tweaks
    test_memcard
    test_gte_reference
    test_native
    test_gpu_texture_clip
    test_gpu_texture_wrap
    test_gpu_raw_texture
    test_gpu_texture_opcodes
    test_gpu_texture_rasterization
    test_gpu_texture_shared_edges
    test_gpu_indexed_texture_boundaries
    test_gpu_rectangles
    test_gpu_textured_rectangles
    test_gpu_framebuffer
    test_gpu_display
    test_gpu_display_mode
    test_gpu_video_timing
    test_machine_video_irq
    test_machine_timer_vblank
    test_machine_hblank_reprogram
    test_machine_hblank_pal
    test_machine_hblank_ntsc
    test_machine_scheduler_chunking
    test_machine_interrupt_delay_slot
    test_timers
    test_timers_bus
    test_timers_irq
    test_gpu_scanout
    test_machine
    test_machine_bus
    test_machine_boot
    test_memory
    test_spu
    test_spu_cd_input_edges
    test_sio
    test_audio_buffer
    test_dreamcast_audio_stream
)

foreach(test_name IN LISTS DREAMPSX_TESTS)
    add_executable(${test_name} tests/${test_name}.c)
    target_link_libraries(${test_name} PRIVATE dreampsx_core)
    target_compile_options(${test_name} PRIVATE -UNDEBUG)   # les tests utilisent assert() : jamais desactive, meme en Release
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

add_executable(test_game_image tests/test_game_image.c)
target_link_libraries(test_game_image PRIVATE dreampsx_core)
target_compile_options(test_game_image PRIVATE -UNDEBUG)
add_test(NAME test_game_image COMMAND test_game_image ${CMAKE_CURRENT_SOURCE_DIR}/tests/data ${CMAKE_CURRENT_BINARY_DIR})

add_executable(game_image_check tools/game_image_check.c)
target_link_libraries(game_image_check PRIVATE dreampsx_core)

# If CI (or a developer) generated the redistributable test image first,
# boot that exact CUE/BIN payload through the machine's file-backed reader.
set(DREAMPSX_HOMEBREW_DISC_DIR "${CMAKE_CURRENT_BINARY_DIR}/homebrew-disc")
if(EXISTS "${DREAMPSX_HOMEBREW_DISC_DIR}/GAME.CUE" AND
   EXISTS "${DREAMPSX_HOMEBREW_DISC_DIR}/GAME.BIN")
    add_executable(test_homebrew_disc_payload
        tests/test_homebrew_disc_payload.c
    )
    target_link_libraries(test_homebrew_disc_payload PRIVATE dreampsx_core)
    add_test(NAME test_homebrew_disc_payload
        COMMAND test_homebrew_disc_payload "${DREAMPSX_HOMEBREW_DISC_DIR}")
endif()

# Host-test the Dreamcast KallistiOS wrapper against the documented stream API.
add_executable(test_kos_audio_backend
    tests/test_kos_audio_backend.c
    tests/kos_stub/kos_stream_stub.c
    src/platform/dreamcast/kos_audio_backend.c
)
target_include_directories(test_kos_audio_backend PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/kos_stub
)
target_link_libraries(test_kos_audio_backend PRIVATE dreampsx_core)
add_test(NAME test_kos_audio_backend COMMAND test_kos_audio_backend)

# Optional real KallistiOS backend target. Configure with the Dreamcast
# cross-toolchain and KOS_BASE set; the final executable must link against KOS.
option(DREAMPSX_BUILD_KOS_AUDIO_BACKEND "Build the real KallistiOS audio backend" OFF)
if(DREAMPSX_BUILD_KOS_AUDIO_BACKEND)
    find_path(KOS_INCLUDE_DIR dc/sound/stream.h
        HINTS "$ENV{KOS_BASE}/include"
        REQUIRED
    )
    add_library(dreampsx_kos_audio_backend STATIC
        src/platform/dreamcast/kos_audio_backend.c
    )
    target_include_directories(dreampsx_kos_audio_backend PRIVATE ${KOS_INCLUDE_DIR})
    target_link_libraries(dreampsx_kos_audio_backend PUBLIC dreampsx_core)
endif()

# Never let a stalled test block the complete CI job indefinitely. CTest
# reports the exact timed-out test, making regressions actionable.
get_property(DREAMPSX_REGISTERED_TESTS DIRECTORY PROPERTY TESTS)
if(DREAMPSX_REGISTERED_TESTS)
    set_tests_properties(${DREAMPSX_REGISTERED_TESTS} PROPERTIES TIMEOUT 120)
endif()

# Banc d'essai de vitesse du coeur (pas un test) : ./bench_cpu [nombre_de_pas]
add_executable(bench_cpu tools/bench_cpu.c)
target_link_libraries(bench_cpu PRIVATE dreampsx_core)
add_executable(boot_bios tools/boot_bios.c)
target_link_libraries(boot_bios PRIVATE dreampsx_core)
