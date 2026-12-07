find_package(Threads REQUIRED)
set(THREADS_PREFER_PTHREAD_FLAG ON)

file(GLOB_RECURSE ${PROJECT}_SOURCES "*.cpp" "*.h" "*.rc")
if(PSP)
    # only the PSP platform layer and audio backend
    list(FILTER ${PROJECT}_SOURCES EXCLUDE REGEX "/skel/(win|glfw)/")
    list(FILTER ${PROJECT}_SOURCES EXCLUDE REGEX "/extras/custompipes")
    list(FILTER ${PROJECT}_SOURCES EXCLUDE REGEX "/audio/(oal|eax)/")
    list(FILTER ${PROJECT}_SOURCES EXCLUDE REGEX "/audio/sampman_(oal|miles|null)\\.cpp")
    list(FILTER ${PROJECT}_SOURCES EXCLUDE REGEX "\\.rc$")
else()
    list(FILTER ${PROJECT}_SOURCES EXCLUDE REGEX "/skel/psp/")
    list(FILTER ${PROJECT}_SOURCES EXCLUDE REGEX "/audio/sampman_psp\\.cpp")
endif()

function(header_directories RETURN_LIST)
    file(GLOB_RECURSE ALL_SRCS *.h *.cpp *.c)
    set(RELDIRS)
    foreach(SRC ${ALL_SRCS})
        file(RELATIVE_PATH RELSRC "${CMAKE_CURRENT_SOURCE_DIR}" "${SRC}")
        get_filename_component(RELDIR "${RELSRC}" DIRECTORY)
        list(APPEND RELDIRS ${RELDIR})
    endforeach()
    list(REMOVE_DUPLICATES RELDIRS)
    set(${RETURN_LIST} ${RELDIRS} PARENT_SCOPE)
endfunction()

header_directories(${PROJECT}_INCLUDES)

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/extras/GitSHA1.cpp.in" "${CMAKE_CURRENT_BINARY_DIR}/extras/GitSHA1.cpp" @ONLY)
list(APPEND ${PROJECT}_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/extras/GitSHA1.cpp")

add_executable(${EXECUTABLE} WIN32
    ${${PROJECT}_SOURCES}
)

target_link_libraries(${EXECUTABLE} PRIVATE
    librw::librw
    Threads::Threads
)

target_include_directories(${EXECUTABLE}
    PRIVATE
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/vendor/pl_mpeg>
        $<BUILD_INTERFACE:${${PROJECT}_INCLUDES}>
)

target_compile_definitions(${EXECUTABLE}
    PRIVATE
        $<IF:$<CONFIG:DEBUG>,DEBUG,NDEBUG>
        LIBRW
        CMAKE_NO_AUTOLINK
)

if(LIBRW_PLATFORM_D3D9)
    target_compile_definitions(${EXECUTABLE}
        PUBLIC
            USE_D3D9
    )
endif()

target_compile_definitions(${EXECUTABLE} PRIVATE CMAKE_BUILD)
target_compile_definitions(${EXECUTABLE} PRIVATE USE_OUR_VERSIONING)

if(${PROJECT}_AUDIO STREQUAL "OAL")
    find_package(OpenAL REQUIRED)
    if(TARGET OpenAL::OpenAL)
        target_link_libraries(${EXECUTABLE} PRIVATE OpenAL::OpenAL)
    else()
        target_include_directories(${EXECUTABLE} PRIVATE ${OPENAL_INCLUDE_DIR})
        target_link_libraries(${EXECUTABLE} PRIVATE ${OPENAL_LIBRARY})
        target_compile_definitions(${EXECUTABLE} PRIVATE ${OPENAL_DEFINITIONS})
    endif()
    target_compile_definitions(${EXECUTABLE} PRIVATE AUDIO_OAL)
elseif(${PROJECT}_AUDIO STREQUAL "MSS")
    find_package(MilesSDK REQUIRED)
    target_compile_definitions(${EXECUTABLE} PRIVATE AUDIO_MSS)
    target_link_libraries(${EXECUTABLE} PRIVATE MilesSDK::MilesSDK)
elseif(${PROJECT}_AUDIO STREQUAL "PSP")
    target_compile_definitions(${EXECUTABLE} PRIVATE AUDIO_PSP)
endif()

if(NOT PSP)
    find_package(mpg123 REQUIRED)
    target_link_libraries(${EXECUTABLE} PRIVATE
        MPG123::libmpg123
    )
endif()
if(${PROJECT}_WITH_OPUS)
    find_package(opusfile REQUIRED)
    target_link_libraries(${EXECUTABLE} PRIVATE
        opusfile::opusfile
    )
    target_compile_definitions(${EXECUTABLE} PRIVATE AUDIO_OPUS)
endif()
if(${PROJECT}_WITH_LIBSNDFILE)
    find_package(SndFile REQUIRED)
    target_link_libraries(${EXECUTABLE} PRIVATE
        SndFile::SndFile
    )
    target_compile_definitions(${EXECUTABLE} PRIVATE AUDIO_OAL_USE_SNDFILE)
endif()

target_compile_definitions(${EXECUTABLE} PRIVATE )

option(${PROJECT}_WITH_SANITIZERS "Use UB sanitizers (better crash log)" OFF)
option(${PROJECT}_WITH_ASAN "Use Address sanitizer (better crash log)" OFF)

if(${PROJECT}_WITH_SANITIZERS)
    target_compile_options(${EXECUTABLE} PUBLIC
            -fsanitize=undefined,float-divide-by-zero,integer,implicit-conversion,implicit-integer-truncation,implicit-integer-arithmetic-value-change,local-bounds,nullability
            -g3 -fno-omit-frame-pointer)
    target_link_options(${EXECUTABLE} PUBLIC -fsanitize=undefined,float-divide-by-zero,integer,implicit-conversion,implicit-integer-truncation,implicit-integer-arithmetic-value-change,local-bounds,nullability)
endif()

if(${PROJECT}_WITH_ASAN)
    target_compile_options(${EXECUTABLE} PUBLIC -fsanitize=address -g3 -fno-omit-frame-pointer)
    target_link_options(${EXECUTABLE} PUBLIC -fsanitize=address)
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    target_compile_options(${EXECUTABLE}
        PRIVATE
            "-Wall"
    )
    if (NOT LIBRW_PLATFORM_PS2)
        target_compile_options(${EXECUTABLE}
            PRIVATE
                -Wextra
                -Wdouble-promotion
                -Wpedantic
        )
    endif()
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(${EXECUTABLE}
        PUBLIC
            /Zc:sizedDealloc-
    )
endif()

if(NINTENDO_SWITCH OR PSP)
    set(${PROJECT}_C_CXX_EXTENSIONS ON)
else()
    set(${PROJECT}_C_CXX_EXTENSIONS OFF)
endif()

if(LIBRW_PLATFORM_GL3 AND LIBRW_GL3_GFXLIB STREQUAL "GLFW")
	include(CheckSymbolExists)

	set(CMAKE_REQUIRED_LIBRARIES glfw)
	set(CMAKE_REQUIRED_DEFINITIONS -DGLFW_EXPOSE_NATIVE_X11)
	check_symbol_exists(glfwGetX11Display "GLFW/glfw3.h;GLFW/glfw3native.h" GLFW_HAS_X11)
	unset(CMAKE_REQUIRED_DEFINITIONS)
	unset(CMAKE_REQUIRED_LIBRARIES)

	if (GLFW_HAS_X11)
		find_package(X11 REQUIRED)
		target_link_libraries(${EXECUTABLE} PRIVATE X11::X11)
		target_compile_definitions(${EXECUTABLE} PRIVATE GET_KEYBOARD_INPUT_FROM_X11)
	endif (GLFW_HAS_X11)
endif()

set_target_properties(${EXECUTABLE}
    PROPERTIES
        C_STANDARD 11
        C_EXTENSIONS ${${PROJECT}_C_CXX_EXTENSIONS}
        C_STANDARD_REQUIRED ON
        CXX_STANDARD 11
        CXX_EXTENSIONS ${${PROJECT}_C_CXX_EXTENSIONS}
        CXX_STANDARD_REQUIRED ON
)

if(${PROJECT}_INSTALL)
    install(
        TARGETS ${EXECUTABLE}
        EXPORT ${EXECUTABLE}-targets
        RUNTIME DESTINATION "."
    )
    if(MSVC)
        install(FILES $<TARGET_PDB_FILE:${EXECUTABLE}> DESTINATION "." OPTIONAL)
    endif()
endif()

if(PSP)
    target_compile_definitions(${EXECUTABLE} PRIVATE PSP_PORT _GNU_SOURCE)
    target_compile_options(${EXECUTABLE} PRIVATE
        -G0 -ffast-math -fsingle-precision-constant -fno-exceptions -fno-rtti
        -fno-strict-aliasing -Wno-narrowing -Wno-pedantic -Wno-double-promotion)
    target_link_libraries(${EXECUTABLE} PRIVATE
        pspgum_vfpu pspvfpu pspgu pspge pspdisplay pspctrl psppower psprtc
        pspvram pspfpu psputility pspaudio pspaudiocodec)
    # memory guard and thread hooks in skel/psp/psp.cpp
    target_link_options(${EXECUTABLE} PRIVATE
        -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=memalign
        -Wl,--wrap=sinf -Wl,--wrap=cosf -Wl,--wrap=sceKernelCreateThread -Wl,--wrap=sceGeListUpdateStallAddr
        # paths on the disc when started from an ISO or CSO (skel/psp/psp.cpp, discPath)
        -Wl,--wrap=sceIoOpen -Wl,--wrap=sceIoGetstat -Wl,--wrap=sceIoDopen -Wl,--wrap=sceIoChdir)
    if(${PROJECT}_PSP_LITE)
        # PSP-1000: the program is loaded into the same 24 MB as the heap, so the
        # game logic is compiled for size (about 0.9 MB less). The code that runs
        # for every object every frame keeps the speed options (librw is a
        # separate target and keeps them too).
        foreach(SRC ${${PROJECT}_SOURCES})
            if(SRC MATCHES "\\.cpp$" AND NOT SRC MATCHES "/(renderer|collision|math|animation|entities|vehicles|skel/psp)/|/core/(World|Camera|Cam|ZoneCull|Timer|Placeable)\\.cpp$")
                set_property(SOURCE ${SRC} APPEND PROPERTY COMPILE_OPTIONS -Os)
            endif()
        endforeach()
        set(PSP_TITLE "GTA III - liberty-port PSP-1000")
        set(PSP_MEMSIZE 0)
    else()
        set(PSP_TITLE "GTA III")
        set(PSP_MEMSIZE 1)
    endif()
    # XMB icon, icon video, background and music: res/psp. A res/psp-art
    # folder (not in git) with any of these files replaces them in a local build.
    set(PSP_ART_DIRS "${PROJECT_SOURCE_DIR}/res/psp-art" "${PROJECT_SOURCE_DIR}/res/psp")
    foreach(F ICON0.PNG PIC1.PNG ICON1.PMF SND0.AT3)
        set(PSP_${F} NULL)
        foreach(D ${PSP_ART_DIRS})
            if(PSP_${F} STREQUAL "NULL" AND EXISTS "${D}/${F}")
                set(PSP_${F} "${D}/${F}")
            endif()
        endforeach()
    endforeach()
    create_pbp_file(
        TARGET ${EXECUTABLE}
        TITLE "${PSP_TITLE}"
        MEMSIZE ${PSP_MEMSIZE}
        ICON_PATH "${PSP_ICON0.PNG}"
        BACKGROUND_PATH "${PSP_PIC1.PNG}"
        ANIM_PATH "${PSP_ICON1.PMF}"
        MUSIC_PATH "${PSP_SND0.AT3}"
        PREVIEW_PATH NULL
        BUILD_PRX
    )
endif()

re3_platform_target(${EXECUTABLE} INSTALL)
