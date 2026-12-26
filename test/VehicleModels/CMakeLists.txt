# ============================================================================
# Vehicle model tests (NX)
# ============================================================================

target_sources(${CMAKE_PROJECT_NAME}
    PRIVATE
        HttpAuthTest.cc
        HttpAuthTest.h
        MotorTelemetryMonitorTest.cc
        MotorTelemetryMonitorTest.h
        RcSpeedButtonTest.cc
        RcSpeedButtonTest.h
        RtspTalkSdpTest.cc
        RtspTalkSdpTest.h
        UdpRcLogicTest.cc
        UdpRcLogicTest.h
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

add_qgc_test(HttpAuthTest LABELS Unit)
add_qgc_test(MotorTelemetryMonitorTest LABELS Unit)
add_qgc_test(RcSpeedButtonTest LABELS Unit)
add_qgc_test(RtspTalkSdpTest LABELS Unit)
add_qgc_test(UdpRcLogicTest LABELS Unit Joystick)
