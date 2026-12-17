cmake_minimum_required(VERSION 3.22)
project(paddle_ocr_desktop LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(PADDLE_CPP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src" CACHE PATH "Directory containing manga_ocr_engine.*, manga_ocr_jni.cpp, clipper2/")
if(NOT EXISTS "${PADDLE_CPP_DIR}/manga_ocr_engine.cpp")
    message(FATAL_ERROR "Set PADDLE_CPP_DIR to directory with manga_ocr_engine.cpp")
endif()

set(NCNN_SOURCE_DIR "" CACHE PATH "Extracted Tencent/ncnn source tree")
if(NOT EXISTS "${NCNN_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set NCNN_SOURCE_DIR to extracted ncnn source tree")
endif()

if(NOT JAVA_HOME AND DEFINED ENV{JAVA_HOME})
    set(JAVA_HOME "$ENV{JAVA_HOME}")
endif()
if(NOT EXISTS "${JAVA_HOME}/include/jni.h")
    message(FATAL_ERROR "JAVA_HOME with include/jni.h is required")
endif()
if(WIN32)
    set(JNI_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/shim-win32" "${JAVA_HOME}/include")
else()
    set(JNI_INCLUDE_DIRS "${JAVA_HOME}/include" "${JAVA_HOME}/include/linux")
endif()

set(PADDLE_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/paddle-src")
file(MAKE_DIRECTORY "${PADDLE_GEN_DIR}")
foreach(_paddle_file manga_ocr_engine.h manga_ocr_engine.cpp manga_ocr_jni.cpp)
    file(READ "${PADDLE_CPP_DIR}/${_paddle_file}" _paddle_content)
    string(REPLACE "#include <android/asset_manager.h>"
        [=[#ifdef __ANDROID__
#include <android/asset_manager.h>
#endif]=] _paddle_content "${_paddle_content}")
    string(REPLACE "#include <android/asset_manager_jni.h>"
        [=[#ifdef __ANDROID__
#include <android/asset_manager_jni.h>
#endif]=] _paddle_content "${_paddle_content}")
    string(REPLACE "bool init(AAssetManager* mgr,"
        [=[#ifdef __ANDROID__
    bool init(AAssetManager* mgr,]=] _paddle_content "${_paddle_content}")
    string(REPLACE "    // File-system variant for models downloaded to app storage"
        [=[#endif

    // File-system variant for models downloaded to app storage]=] _paddle_content "${_paddle_content}")
    string(REPLACE "bool MangaOcrEngine::init(AAssetManager* mgr,"
        [=[#ifdef __ANDROID__
bool MangaOcrEngine::init(AAssetManager* mgr,]=] _paddle_content "${_paddle_content}")
    string(REPLACE "bool MangaOcrEngine::init(const char* det_param_path,"
        [=[#endif

bool MangaOcrEngine::init(const char* det_param_path,]=] _paddle_content "${_paddle_content}")
    string(REPLACE [=[JNIEXPORT jboolean JNICALL
Java_com_canopus_ocrtest_MangaOcrEngine_nativeInit(]=]
        [=[#ifdef __ANDROID__
JNIEXPORT jboolean JNICALL
Java_com_canopus_ocrtest_MangaOcrEngine_nativeInit(]=] _paddle_content "${_paddle_content}")
    string(REPLACE [=[    LOGI("Manga OCR Engine released");
}
]=]
        [=[    LOGI("Manga OCR Engine released");
}
#endif
]=] _paddle_content "${_paddle_content}")
    file(WRITE "${PADDLE_GEN_DIR}/${_paddle_file}" "${_paddle_content}")
endforeach()

set(NCNN_VULKAN OFF CACHE BOOL "" FORCE)
set(NCNN_OPENMP ON CACHE BOOL "" FORCE)
set(NCNN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(NCNN_SHARED_LIB OFF CACHE BOOL "" FORCE)
add_subdirectory("${NCNN_SOURCE_DIR}" ncnn-build EXCLUDE_FROM_ALL)

find_package(OpenMP REQUIRED)
add_library(paddle_ocr SHARED
    "${PADDLE_GEN_DIR}/manga_ocr_engine.cpp"
    "${PADDLE_GEN_DIR}/manga_ocr_jni.cpp"
    "${PADDLE_CPP_DIR}/clipper2/clipper.engine.cpp"
    "${PADDLE_CPP_DIR}/clipper2/clipper.offset.cpp"
    "${PADDLE_CPP_DIR}/clipper2/clipper.rectclip.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/bitmap_shim.cpp"
)
target_include_directories(paddle_ocr PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/shim"
    ${JNI_INCLUDE_DIRS}
    "${PADDLE_GEN_DIR}"
    "${PADDLE_CPP_DIR}"
)
target_link_libraries(paddle_ocr PRIVATE ncnn OpenMP::OpenMP_CXX)
if(MINGW)
    set_target_properties(paddle_ocr PROPERTIES PREFIX "" OUTPUT_NAME "libpaddle_ocr" SUFFIX ".dll")
    target_link_options(paddle_ocr PRIVATE -static-libgcc -static-libstdc++ -Wl,-Bstatic -lgomp -lwinpthread -Wl,-Bdynamic)
else()
    set_target_properties(paddle_ocr PROPERTIES PREFIX "" OUTPUT_NAME "libpaddle_ocr" SUFFIX ".so")
    target_link_options(paddle_ocr PRIVATE -static-libgcc -static-libstdc++)
endif()
