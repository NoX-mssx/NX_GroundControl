target_sources(${CMAKE_PROJECT_NAME}
    PRIVATE
        AdminWatch.cc
        AdminWatch.h
        AppUpdater.cc
        AppUpdater.h
        PritunlFolderTunnel.cc
        PritunlFolderTunnel.h
        RoomManager.cc
        RoomManager.h
        RoomRadio.cc
        RoomRadio.h
        RoomScope.cc
        RoomScope.h
        RoomTablePdf.cc
        RoomTablePdf.h
        RoomVideoSettings.cc
        RoomVideoSettings.h
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
