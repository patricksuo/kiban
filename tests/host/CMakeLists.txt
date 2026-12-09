# Host tests (no ESP-IDF). From the repository root:
#   cmake -S tests/host -B build/host && cmake --build build/host && ctest --test-dir build/host --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(kiban_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Werror)

set(KIBAN ${CMAKE_CURRENT_SOURCE_DIR}/../../components/kiban)
set(PANEL ${KIBAN}/src/panel)
enable_testing()

add_executable(test_battery_soc test_battery_soc.c ${KIBAN}/src/battery_soc.c)
target_include_directories(test_battery_soc PRIVATE ${KIBAN}/include)
target_link_libraries(test_battery_soc PRIVATE m)
add_test(NAME battery_soc COMMAND test_battery_soc)

# The charging voltage gate: stop / resume thresholds and the readings in a row.
add_executable(test_charge_gate test_charge_gate.c ${KIBAN}/src/charge_gate.c)
target_include_directories(test_charge_gate PRIVATE ${KIBAN}/src)
add_test(NAME charge_gate COMMAND test_charge_gate)

# Front light duties: the cap and the warmth mix (design/007).
add_executable(test_light_duty test_light_duty.c ${KIBAN}/src/light_duty.c)
target_include_directories(test_light_duty PRIVATE ${KIBAN}/src)
add_test(NAME light_duty COMMAND test_light_duty)

# Generator vs reference, once per bus pixel order (PHASE_BUS_PX0_MSB, design/004 §1.1).
foreach(msb 1 0)
    add_executable(test_phase_gen_msb${msb} test_phase_gen.c ${PANEL}/phase_gen.c ${PANEL}/plus_waveforms.c)
    target_include_directories(test_phase_gen_msb${msb} PRIVATE ${PANEL})
    target_compile_definitions(test_phase_gen_msb${msb} PRIVATE PHASE_BUS_PX0_MSB=${msb})
    add_test(NAME phase_gen_msb${msb} COMMAND test_phase_gen_msb${msb})
endforeach()

add_executable(test_wf_balance test_wf_balance.c ${PANEL}/plus_waveforms.c)
target_include_directories(test_wf_balance PRIVATE ${PANEL})
add_test(NAME wf_balance COMMAND test_wf_balance)

# Informative timing, no pass/fail on the numbers.
add_executable(bench_phase_gen bench_phase_gen.c ${PANEL}/phase_gen.c ${PANEL}/plus_waveforms.c)
target_include_directories(bench_phase_gen PRIVATE ${PANEL})
add_test(NAME bench_phase_gen COMMAND bench_phase_gen)

# S5 geometry image of the spike app through the generator, under both in-byte pixel-order models.
set(SPIKE ${CMAKE_CURRENT_SOURCE_DIR}/../../examples/panel_spike_s31/main)
add_executable(test_s5_pattern test_s5_pattern.c ${SPIKE}/s5_pattern.c ${PANEL}/phase_gen.c ${PANEL}/plus_waveforms.c)
target_include_directories(test_s5_pattern PRIVATE ${PANEL} ${SPIKE})
add_test(NAME s5_pattern COMMAND test_s5_pattern)

# S6 pictures and region of the spike app through the generator (region columns, no drive outside).
add_executable(test_s6_pattern test_s6_pattern.c ${SPIKE}/s6_pattern.c ${SPIKE}/s7_card.c ${PANEL}/phase_gen.c ${PANEL}/plus_waveforms.c)
target_include_directories(test_s6_pattern PRIVATE ${PANEL} ${SPIKE})
add_test(NAME s6_pattern COMMAND test_s6_pattern)
