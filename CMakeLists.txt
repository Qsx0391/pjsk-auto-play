cmake_minimum_required(VERSION 3.16)
project(pjsk-auto-play LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network Concurrent)
find_package(OpenCV REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(Tesseract REQUIRED)

set(HEADERS
        "src/common/command.h" 
        "src/common/cv_utils.h"
        "src/common/finalizer.hpp" 
        "src/common/horizontal_segment.h"
        "src/common/interruptible_wait.h"
        "src/common/song_level.h"
        "src/common/time_utils.h"

        "src/mumu/external_renderer_ipc.h"
        "src/mumu/input_event_codes.h"
        "src/mumu/mumu_client.h"
        "src/mumu/mumu_lib_loader.h"

        "src/ocr/ocr_utils.h"

        "src/player/auto_player.h" 
        "src/player/auto_play_constant.h" 
        "src/player/difficulty_selection.h"
        "src/player/display_manager.h"
        "src/player/note_finder.h" 
        "src/player/note_sample.h" 
        "src/player/note_time_estimator.h"
        "src/player/song_utils.h"
        
        "src/scene/scenes.h"
        "src/scene/scene_definition.h"
        "src/scene/scene_editor.h"
        "src/scene/scene_stability.h"
        "src/scene/scene_navigation.h"
        "src/screen/i_screen.h"
        
        "src/story/story_auto_reader.h"

        "src/sus/hold_trajectory.h"
        "src/sus/score_touch.h"
        "src/sus/visual_sync.h"
        "src/sus/score_preview.h"
        "src/sus/sus_loader.h"

        "src/touch/i_touch.h"
        "src/touch/touch_log.h"
        "src/touch/mini_touch_client.h"
        
        "src/window/main_window.h" 
        "src/window/qt_log_sink.h"
)
set(SOURCES
        "src/common/command.cpp"
        "src/common/cv_utils.cpp"
        "src/common/horizontal_segment.cpp"

        "src/mumu/mumu_lib_loader.cpp"
        "src/mumu/mumu_client.cpp"

        "src/ocr/ocr_utils.cpp"

        "src/player/auto_player.cpp"
        "src/player/auto_player_playback.cpp"
        "src/player/display_manager.cpp"
        "src/player/note_finder.cpp" 
        "src/player/note_sample.cpp" 
        "src/player/note_time_estimator.cpp"
        "src/player/song_utils.cpp"
        
        "src/scene/scenes.cpp"
        "src/scene/scene_definition.cpp"
        "src/scene/scene_editor.cpp"
        "src/screen/i_screen.cpp"

        "src/story/story_auto_reader.cpp"
        
        "src/sus/hold_trajectory.cpp"
        "src/sus/score_touch.cpp"
        "src/sus/visual_sync.cpp"
        "src/sus/score_preview.cpp"
        "src/sus/sus_loader.cpp"

        "src/touch/i_touch.cpp"
        "src/touch/touch_log.cpp"
        "src/touch/mini_touch_client.cpp"

        "src/window/main_window.cpp" 
        "src/window/qt_log_sink.cpp"

        "src/main.cpp"
)
add_subdirectory(depends/MikuMikuWorld)

add_executable(display_manager_test EXCLUDE_FROM_ALL
        tests/display_manager_test.cpp
        src/player/display_manager.cpp
        src/touch/i_touch.cpp
)
target_include_directories(display_manager_test PRIVATE src)
target_link_libraries(display_manager_test PRIVATE Qt6::Widgets ${OpenCV_LIBS} spdlog::spdlog_header_only)

add_executable(scene_config_test EXCLUDE_FROM_ALL
        tests/scene_config_test.cpp
        src/scene/scenes.cpp
        src/scene/scene_definition.cpp
        src/common/cv_utils.cpp
        src/ocr/ocr_utils.cpp
)
target_include_directories(scene_config_test PRIVATE src)
target_link_libraries(scene_config_test PRIVATE Qt6::Widgets ${OpenCV_LIBS}
        spdlog::spdlog_header_only Tesseract::libtesseract)

add_executable(sus_sync_test EXCLUDE_FROM_ALL
        tests/sus_sync_test.cpp
        src/sus/visual_sync.cpp
        src/sus/score_touch.cpp
        src/sus/hold_trajectory.cpp
)
target_include_directories(sus_sync_test PRIVATE src)
target_link_libraries(sus_sync_test PRIVATE Qt6::Core ${OpenCV_LIBS} MikuMikuWorld)

add_executable(${PROJECT_NAME}
        ${HEADERS}
        ${SOURCES}
)

set(SCENES_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/resource/scenes")
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${SCENES_SOURCE_DIR}"
        "$<TARGET_FILE_DIR:${PROJECT_NAME}>/scenes"
        VERBATIM
)

target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_link_libraries(${PROJECT_NAME}
        PRIVATE
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        ${OpenCV_LIBS}
        spdlog::spdlog_header_only
        Tesseract::libtesseract
        MikuMikuWorld
)

if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        $<$<CONFIG:Debug>:/W3>
        $<$<CONFIG:Release>:/W3>
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        $<$<CONFIG:Release>:NDEBUG>
    )
else()
    set(CMAKE_CXX_FLAGS_DEBUG "-g -O0 -Wall -Wextra")
    set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG -Wall")
    set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "-g -O2 -DNDEBUG -Wall")
    set(CMAKE_CXX_FLAGS_MINSIZEREL "-Os -DNDEBUG -Wall")
endif()

if (WIN32)
    if (CMAKE_BUILD_TYPE STREQUAL "Release")
        set_target_properties(${PROJECT_NAME} PROPERTIES WIN32_EXECUTABLE TRUE)
    endif()

    find_program(WINDEPLOYQT_EXECUTABLE NAMES windeployqt HINTS "${Qt6_DIR}/../../../bin" "${Qt6_DIR}/../../../../bin")
    if (WINDEPLOYQT_EXECUTABLE)
        add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
                COMMAND ${WINDEPLOYQT_EXECUTABLE} --no-compiler-runtime --no-translations --no-system-d3d-compiler $<TARGET_FILE:${PROJECT_NAME}>
                WORKING_DIRECTORY $<TARGET_FILE_DIR:${PROJECT_NAME}>
        )
    endif ()

    if (MSVC)
        get_filename_component(_cl_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)      # .../bin/Hostx64/x64
        get_filename_component(_cl_dir "${_cl_dir}" DIRECTORY)                 # .../bin/Hostx64
        get_filename_component(_cl_dir "${_cl_dir}" DIRECTORY)                 # .../bin
        get_filename_component(_msvc_ver_dir "${_cl_dir}" DIRECTORY)           # .../VC/Tools/MSVC/<ver>
        get_filename_component(_msvc_tools_dir "${_msvc_ver_dir}" DIRECTORY)   # .../VC/Tools/MSVC
        get_filename_component(_msvc_tools_dir "${_msvc_tools_dir}" DIRECTORY) # .../VC/Tools
        get_filename_component(_vc_dir "${_msvc_tools_dir}" DIRECTORY)         # .../VC
        get_filename_component(_msvc_ver "${_msvc_ver_dir}" NAME)

        file(GLOB _msvc_crt_dirs "${_vc_dir}/Redist/MSVC/${_msvc_ver}/x64/Microsoft.VC*.CRT")
        if (_msvc_crt_dirs)
            list(GET _msvc_crt_dirs 0 _msvc_crt_dir)
            file(GLOB _msvc_crt_dlls "${_msvc_crt_dir}/*.dll")
            foreach (_crt_dll ${_msvc_crt_dlls})
                add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
                        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${_crt_dll}"
                        "$<TARGET_FILE_DIR:${PROJECT_NAME}>"
                )
            endforeach ()
        endif ()
    endif ()

    get_filename_component(OPENCV_ROOT_DIR ${OpenCV_DIR} DIRECTORY)
    get_filename_component(OPENCV_ROOT_DIR ${OPENCV_ROOT_DIR} DIRECTORY)
    set(OPENCV_BIN_DIR "${OPENCV_ROOT_DIR}/bin")
    if (EXISTS ${OPENCV_BIN_DIR})
        file(GLOB OPENCV_DLLS "${OPENCV_BIN_DIR}/opencv_world*.dll")
        foreach (OPENCV_DLL ${OPENCV_DLLS})
            add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${OPENCV_DLL}
                    $<TARGET_FILE_DIR:${PROJECT_NAME}>
            )
        endforeach ()
    endif ()

    set(TESSDATA_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/resource/tessdata")
    set(TESSDATA_TARGET_DIR "$<TARGET_FILE_DIR:${PROJECT_NAME}>/tessdata")
    if (EXISTS ${TESSDATA_SOURCE_DIR})
        add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory ${TESSDATA_TARGET_DIR}
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${TESSDATA_SOURCE_DIR}
                ${TESSDATA_TARGET_DIR}
        )
    endif ()
endif ()

install(TARGETS ${PROJECT_NAME}
        RUNTIME DESTINATION .
)
install(DIRECTORY "${SCENES_SOURCE_DIR}" DESTINATION .)

if (WIN32)
    install(CODE "
        set(_staging \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}\")

        # 顶层运行期 DLL（含 app-local 的 MSVC 运行库，不含子目录里的 Qt 插件）
        file(GLOB _runtime_dlls \"${CMAKE_BINARY_DIR}/*.dll\")
        if(_runtime_dlls)
            file(COPY \${_runtime_dlls} DESTINATION \"\${_staging}/\")
        endif()

        # Qt 插件目录 + tesseract 语言包（保留子目录结构）
        foreach(_dir generic iconengines imageformats networkinformation platforms styles tls tessdata)
            if(EXISTS \"${CMAKE_BINARY_DIR}/\${_dir}\")
                file(COPY \"${CMAKE_BINARY_DIR}/\${_dir}\" DESTINATION \"\${_staging}/\")
            endif()
        endforeach()
    ")
endif ()

set_target_properties(${PROJECT_NAME} PROPERTIES COMPILE_FLAGS "/EHsc")
