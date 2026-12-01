# ============================================================================
# Room tests (NX)
# ============================================================================

target_sources(${CMAKE_PROJECT_NAME}
    PRIVATE
        RoomTablePdfTest.cc
        RoomTablePdfTest.h
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

add_qgc_test(RoomTablePdfTest LABELS Unit RESOURCE_LOCK TempFiles)
