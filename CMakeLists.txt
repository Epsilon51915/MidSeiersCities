cmake_minimum_required(VERSION 3.16)
project(civ_net_server LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(civ_server
    src/server_main.cpp
    src/game_state.cpp
    src/net_socket.cpp
)
target_include_directories(civ_server PRIVATE include)

add_executable(civ_client
    src/client_main.cpp
    src/net_socket.cpp
)
target_include_directories(civ_client PRIVATE include)

option(BUILD_GUI_CLIENT "Build the raylib graphical client" ON)
if(BUILD_GUI_CLIENT)
    find_package(raylib QUIET)
    if(NOT raylib_FOUND)
        include(FetchContent)
        set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(BUILD_GAMES OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(
            raylib
            GIT_REPOSITORY https://github.com/raysan5/raylib.git
            GIT_TAG 5.5
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(raylib)
    endif()

    add_executable(civ_gui_client
        src/gui_client_main.cpp
        src/net_socket.cpp
    )
    target_include_directories(civ_gui_client PRIVATE include)
    target_link_libraries(civ_gui_client PRIVATE raylib)
endif()
