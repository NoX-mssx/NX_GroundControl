# ============================================================================
# Video Manager Module
# Handles video streaming and subtitle generation
# ============================================================================

target_sources(${CMAKE_PROJECT_NAME}
    PRIVATE
        SubtitleWriter.cc
        SubtitleWriter.h
        VideoManager.cc
        VideoManager.h
        VideoTemplates.cc
        VideoTemplates.h
        WebRtcTrust.cc
        WebRtcTrust.h
        WebRtcVideoStatus.cc
        WebRtcVideoStatus.h
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

add_subdirectory(VideoReceiver)
