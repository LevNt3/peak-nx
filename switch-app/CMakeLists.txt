cmake_minimum_required(VERSION 3.16)
project(peak_nx LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(peak-nx
    src/main.cpp
)

target_include_directories(peak-nx PRIVATE src)
target_compile_options(peak-nx PRIVATE -O2 -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(peak-nx PRIVATE deko3d nx m)

# Compile GLSL 4.60 shaders to Maxwell .dksh binaries via uam
nx_add_shader_program(basic_vsh shaders/basic.vert vert OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/basic_vsh.dksh")
nx_add_shader_program(basic_fsh shaders/basic.frag frag OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/basic_fsh.dksh")
nx_add_shader_program(shadow_vsh shaders/shadow.vert vert OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/shadow_vsh.dksh")
nx_add_shader_program(shadow_fsh shaders/shadow.frag frag OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/shadow_fsh.dksh")
nx_add_shader_program(sky_vsh shaders/sky.vert vert OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/sky_vsh.dksh")
nx_add_shader_program(sky_fsh shaders/sky.frag frag OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/sky_fsh.dksh")
nx_add_shader_program(ui_vsh shaders/ui.vert vert OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/ui_vsh.dksh")
nx_add_shader_program(ui_fsh shaders/ui.frag frag OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/ui_fsh.dksh")

dkp_add_asset_target(peak_romfs "${CMAKE_CURRENT_BINARY_DIR}/romfs")
dkp_install_assets(peak_romfs DESTINATION shaders TARGETS basic_vsh basic_fsh shadow_vsh shadow_fsh sky_vsh sky_fsh ui_vsh ui_fsh)

nx_generate_nacp(
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/peak-nx.nacp"
    NAME "PEAK-NX"
    AUTHOR "peak-nx"
    VERSION "0.2.0"
)

nx_create_nro(peak-nx
    NACP "${CMAKE_CURRENT_BINARY_DIR}/peak-nx.nacp"
    ROMFS peak_romfs
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/peak-nx.nro"
)
