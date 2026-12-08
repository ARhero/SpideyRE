cmake_minimum_required(VERSION 3.24)
project(SpideyMod LANGUAGES C CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "SpideyMod must be built as 32-bit (x86). Configure with: -A Win32")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT so the DLL needs no VC++ redistributable next to the game.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
FetchContent_Declare(
  minhook
  GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
  GIT_TAG        v1.3.4
  GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(minhook)

add_library(dinput8 SHARED
  src/dllmain.cpp
  src/proxy.cpp
  src/log.cpp
  src/config.cpp
  src/game.cpp
  src/menubg.cpp
  src/modules/errorlog.cpp src/modules/alttab.cpp src/modules/hooktest.cpp src/modules/controller.cpp src/modules/sonypad.cpp src/modules/padscreen.cpp src/modules/camera.cpp src/modules/display.cpp src/modules/widemenu.cpp
  src/dinput8.def
)
target_include_directories(dinput8 PRIVATE src)
target_link_libraries(dinput8 PRIVATE minhook)
target_compile_definitions(dinput8 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(dinput8 PRIVATE /W4 /permissive-)
# Output must be named dinput8.dll so the game loads it from its own folder.
set_target_properties(dinput8 PROPERTIES OUTPUT_NAME "dinput8")

# Preview tool for the controller picture screen (not shipped): cmake --build build --target padpreview
add_executable(padpreview EXCLUDE_FROM_ALL tools/padpreview.cpp src/game.cpp src/log.cpp)
target_include_directories(padpreview PRIVATE src)
target_link_libraries(padpreview PRIVATE minhook)
target_compile_definitions(padpreview PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
