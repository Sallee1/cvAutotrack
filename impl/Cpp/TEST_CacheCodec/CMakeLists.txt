#=============================================================================
# TEST_CacheCodec — 单文件压缩缓存无损往返验证
#
# 用法（构建后）:
#   TEST_CacheCodec.exe <cvAutoTrack_Cache.xml> <cvAutoTrack_Cache.faiss> <out.zstd>
#=============================================================================
add_executable(TEST_CacheCodec
    TEST_CacheCodec.cpp
    ${CMAKE_SOURCE_DIR}/cvAutoTrack/src/resources/CacheCodec.cpp
)

target_include_directories(TEST_CacheCodec PRIVATE
    ${CMAKE_SOURCE_DIR}/cvAutoTrack/src
)

target_link_libraries(TEST_CacheCodec PRIVATE
    opencv_core
    zstd::libzstd_static
    faiss
)

set_target_properties(TEST_CacheCodec PROPERTIES VS_GLOBAL_VcpkgEnabled "false")
