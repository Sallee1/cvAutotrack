#=============================================================================
# TEST_HnswPrune — 验证 HNSW level-0 剪枝器与 faiss 序列化往返
#
# 用法（构建后）:
#   TEST_HnswPrune.exe
#=============================================================================
add_executable(TEST_HnswPrune
    TEST_HnswPrune.cpp
)

target_include_directories(TEST_HnswPrune PRIVATE
    ${CMAKE_SOURCE_DIR}/cvAutoTrack/src
)

target_link_libraries(TEST_HnswPrune PRIVATE
    cvat_hnsw_prune
    faiss
    OpenMP::OpenMP_CXX
)

set_target_properties(TEST_HnswPrune PROPERTIES VS_GLOBAL_VcpkgEnabled "false")
