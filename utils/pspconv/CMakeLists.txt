# The converter. Builds on Windows (Visual Studio or MinGW) and Linux:
#   cmake -S utils/pspconv -B build-pspconv && cmake --build build-pspconv --config Release
# pspconv: command line. GTA3PSPConverter: the window (Windows only).
cmake_minimum_required(VERSION 3.8)
project(pspconv CXX C)
if(MSVC)
	# the C runtime inside the .exe (no Visual C++ redistributable needed),
	# for librw too (so before add_subdirectory)
	foreach(f CMAKE_C_FLAGS CMAKE_C_FLAGS_DEBUG CMAKE_C_FLAGS_RELEASE CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_C_FLAGS_MINSIZEREL
		CMAKE_CXX_FLAGS CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELEASE CMAKE_CXX_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_MINSIZEREL)
		string(REPLACE "/MD" "/MT" ${f} "${${f}}")
	endforeach()
endif()
set(LIBRW_PLATFORM "NULL" CACHE STRING "" FORCE)
set(LIBRW_TOOLS OFF CACHE BOOL "" FORCE)
set(LIBRW_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../vendor/librw librw)

add_library(re3pspconv STATIC conv.cpp animconv.cpp fsutil.cpp modelconv.cpp colconv.cpp sfxconv.cpp deflate.cpp isowrite.cpp)
target_link_libraries(re3pspconv PUBLIC librw::librw)
set_target_properties(re3pspconv PROPERTIES CXX_STANDARD 11)
if(MSVC)
	# (UTF-8 sources; no warnings about fopen and friends)
	target_compile_options(re3pspconv PUBLIC /utf-8)
	target_compile_definitions(re3pspconv PUBLIC _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(pspconv pspconv.cpp)
target_link_libraries(pspconv PRIVATE re3pspconv)
set_target_properties(pspconv PROPERTIES CXX_STANDARD 11)

if(WIN32)
	add_executable(GTA3PSPConverter WIN32 gui.cpp gui.rc)
	target_link_libraries(GTA3PSPConverter PRIVATE re3pspconv comctl32 comdlg32 shell32 ole32 uuid)
	set_target_properties(GTA3PSPConverter PROPERTIES CXX_STANDARD 11)
	target_compile_definitions(GTA3PSPConverter PRIVATE UNICODE _UNICODE)
	if(MSVC)
		# (gui.rc has the manifest; the linker's own would be a second one)
		target_link_options(GTA3PSPConverter PRIVATE /MANIFEST:NO)
	endif()
	if(MINGW)
		# one .exe without the MinGW runtime DLLs
		target_link_options(GTA3PSPConverter PRIVATE -static -municode)
		target_link_options(pspconv PRIVATE -static)
	endif()
endif()
