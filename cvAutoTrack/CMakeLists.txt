project(cvAutoTrack LANGUAGES CXX C RC)

set(CVAT_INCLUDE_DIRS
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

set(CVAT_SOURCES
    src/AutoTrack.cpp
    src/cvAutoTrack.cpp
    src/dllmain.cpp
    src/ErrorCode.cpp

    src/filter/Filter.cpp
    src/filter/kalman/Kalman.cpp
    src/filter/smooth/Smooth.cpp
    src/filter/untouched/Untouched.cpp

    src/frame/capture/capture.window_graphics.cpp
    src/frame/frame.include.cpp

    src/genshin/genshin.handle.cpp
    src/genshin/genshin.minimap.cpp
    src/genshin/genshin.screen.cpp
    src/genshin/match/position/genshin.match.position.cpp

    src/match/IMatcher.cpp
    src/match/algorithm/FlannIndexedMatcher.cpp
    src/match/algorithm/FaissIndexedMatcher.cpp
    src/match/algorithm/OpenCVBFMatcher.cpp
    src/match/LinearSolve.cpp
    src/match/detector/FASTFeatureDetector.cpp
    src/match/tracking.cpp

    src/resources/binary/resources.binary.h
    src/resources/binary/resources.binary.cpp
    src/resources/gimap_downloader.cpp
    src/resources/import/resources.import.cpp
    src/resources/KeypointsCache.cpp
    src/resources/CacheCodec.cpp
    src/resources/Resources.cpp
    src/resources/resources.load.cpp

    src/utils/log/cvat_logger.cpp
    src/utils/utils.progress.cpp
    src/utils/utils.userenv.cpp
    src/utils/Utils.cpp

)

# 头文件列表（用于 IDE 大纲/项目视图展示）
set(CVAT_HEADERS
    include/cvAutoTrack.h
    src/AutoTrack.h
    src/pch.h
    src/resource.h
    src/Ver.h
    src/ErrorCode.h

    src/algorithms/algorithms.direction.h
    src/algorithms/algorithms.include.h
    src/algorithms/algorithms.rotation.h

    src/downloader/cfiledownloader.h
    src/downloader/cfiledownloaderasync.h

    src/filter/Filter.h
    src/filter/kalman/Kalman.h
    src/filter/smooth/Smooth.h
    src/filter/untouched/Untouched.h

    src/frame/capture/capture.bitblt.h
    src/frame/capture/capture.dxgi.h
    src/frame/capture/capture.include.h
    src/frame/capture/capture.window_graphics.h
    src/frame/capture/utils/utils.window_graphics.h
    src/frame/capture/utils/utils.window_scale.h
    src/frame/frame.include.h

    src/genshin/genshin.h
    src/genshin/genshin.handle.h
    src/genshin/genshin.include.h
    src/genshin/genshin.minimap.h
    src/genshin/genshin.screen.h
    src/genshin/match/position/genshin.match.position.h

    src/match/IMatcher.h
    src/match/match.include.h
    src/match/match.uid.h
    src/match/tracking.h
    
    src/match/algorithm/FlannIndexedMatcher.h
    src/match/algorithm/FaissIndexedMatcher.h
    src/match/algorithm/HnswPruner.h
    src/match/algorithm/IIndexedMatchAlgorithm.h
    src/match/algorithm/OpenCVBFMatcher.h
    src/match/detector/FASTFeatureDetector.h
    src/match/type/MatchType.h
    src/match/LinearSolve.h

    src/resources/KeypointsCache.h
    src/resources/CacheCodec.h
    src/resources/Resources.h
    src/resources/gimap_downloader.h
    src/resources/map_mapper_config.h
    src/resources/resources.load.h
    src/resources/serialize.h
    src/resources/import/resources.import.h

    src/utils/Utils.h
    src/utils/utils.progress.h
    src/utils/utils.userenv.h
    src/utils/log/cvat_logger.h
)

# HNSW level-0 剪枝器：独立静态库，避免拖入 OpenCV/PCH，便于独立测试
add_library(cvat_hnsw_prune STATIC
    src/match/algorithm/HnswPruner.cpp
)
target_include_directories(cvat_hnsw_prune PRIVATE ${CVAT_INCLUDE_DIRS})
target_link_libraries(cvat_hnsw_prune PUBLIC faiss OpenMP::OpenMP_CXX)
set_target_properties(cvat_hnsw_prune PROPERTIES VS_GLOBAL_VcpkgEnabled "false")

add_library(cvAutoTrack SHARED ${CVAT_HEADERS} ${CVAT_SOURCES})

target_include_directories(cvAutoTrack PRIVATE ${CVAT_INCLUDE_DIRS})

# 导出宏
target_compile_definitions(cvAutoTrack PRIVATE CVAUTOTRACK_EXPORTS)

# 可选日志宏
set(WITH_CVAT_DEBUG_LOG OFF CACHE BOOL "run with DEBUG_LOG")

if(WITH_CVAT_DEBUG_LOG)
    target_compile_definitions(cvAutoTrack PRIVATE _CVAT_DEBUG_LOG)
endif()

# RELEASE_NO_OPTIMIZE 模式下注入 _CVAT_DEBUG（关闭优化，增加调试宏）
if(RELEASE_NO_OPTIMIZE)
    target_compile_definitions(cvAutoTrack PRIVATE _CVAT_DEBUG)
endif()

# 预编译头
target_precompile_headers(cvAutoTrack PRIVATE src/pch.h)

set(CVAT_LIB_DIRS
    "${OPENCV_STATIC_DIR}/staticlib"
)

target_link_directories(cvAutoTrack PRIVATE ${CVAT_LIB_DIRS})

target_link_libraries(cvAutoTrack PRIVATE
    opencv_core   
    opencv_imgproc
    opencv_imgcodecs
    opencv_flann  
    opencv_features2d
    opencv_xfeatures2d
    opencv_video

    # faiss
    faiss
    cvat_hnsw_prune

    # zstd（单文件缓存压缩）
    zstd::libzstd_static

    # 网络
    CURL::libcurl  OpenSSL::SSL

    # 纯头库（仅传递 include 路径）
    nlohmann_json::nlohmann_json

    # 日志（spdlog header-only + fmt 静态库）
    spdlog::spdlog  fmt::fmt

    # Windows
    dxgi  windowsapp   Rpcrt4
)

# 屏蔽系统 vcpkg 全局集成（避免灌入 C:\vcpkg\installed\*.lib 等无关库）
set_target_properties(cvAutoTrack PROPERTIES VS_GLOBAL_VcpkgEnabled "false")

# ============================================================================
# 生成前后置脚本（PRE_BUILD，合并为一个命令避免换行问题）
# 1. 版本信息 Version.h
# 2. 图片二进制嵌入头文件
# ============================================================================
set(VERSION_SCRIPT "${CMAKE_SOURCE_DIR}/cmake/generate_version.cmake")
set(IMG2BIN_BAT "${CMAKE_CURRENT_SOURCE_DIR}/src/resources/binary/image_to_binary.bat")

add_custom_command(TARGET cvAutoTrack PRE_BUILD
    COMMAND "${CMAKE_COMMAND}" -E echo [PRE_BUILD 1/2] Generate Version.h ...
    COMMAND "${CMAKE_COMMAND}" -DCMAKE_BUILD_TYPE=$<CONFIG> -P "${VERSION_SCRIPT}"
    COMMAND "${CMAKE_COMMAND}" -E echo [PRE_BUILD 2/2] Generate Binary Resources ...
    COMMAND "${IMG2BIN_BAT}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

# ============================================================================
# 安装/部署（POST_BUILD，可选）
# ============================================================================
option(CVAT_COPY_TO_GAMEDIR "编译后自动复制 DLL 到游戏目录" OFF)

if(CVAT_COPY_TO_GAMEDIR)
    set(CVAT_GAMEDIR "$ENV{USERPROFILE}/AppData/LocalLow/空荧酒馆/Map" CACHE PATH "游戏 DLL 输出目录")
    set(DEPLOY_SCRIPT "${CMAKE_SOURCE_DIR}/cmake/deploy.ps1")

    add_custom_command(TARGET cvAutoTrack POST_BUILD
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File
            "${DEPLOY_SCRIPT}"
            -DllPath "$<TARGET_FILE:cvAutoTrack>"
            -PdbPath "$<TARGET_PDB_FILE:cvAutoTrack>"
            -GameDir "${CVAT_GAMEDIR}"
            -Config "$<CONFIG>"
        COMMENT "复制 DLL/PDB 到游戏目录 ……"
    )
endif()


install(TARGETS cvAutoTrack 
    RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin
)
