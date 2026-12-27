# Qt5 or above is required.

set(qite_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/qite.cpp
    ${CMAKE_CURRENT_LIST_DIR}/qiteanimation.cpp
    ${CMAKE_CURRENT_LIST_DIR}/qitemedia.cpp
    ${CMAKE_CURRENT_LIST_DIR}/qitevideo.cpp
    ${CMAKE_CURRENT_LIST_DIR}/qitevideoframe.cpp
    ${CMAKE_CURRENT_LIST_DIR}/qiteaudio.cpp
    ${CMAKE_CURRENT_LIST_DIR}/qiteprogress.cpp
    ${CMAKE_CURRENT_LIST_DIR}/qiteaudiorecorder.cpp
    )

set(qite_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/qite.h
    ${CMAKE_CURRENT_LIST_DIR}/qiteanimation.h
    ${CMAKE_CURRENT_LIST_DIR}/qitemedia.h
    ${CMAKE_CURRENT_LIST_DIR}/qitemedia_p.h
    ${CMAKE_CURRENT_LIST_DIR}/qitevideo.h
    ${CMAKE_CURRENT_LIST_DIR}/qitevideoframe_p.h
    ${CMAKE_CURRENT_LIST_DIR}/qiteaudio.h
    ${CMAKE_CURRENT_LIST_DIR}/qiteaudiodevices.h
    ${CMAKE_CURRENT_LIST_DIR}/qiteprogress.h
    ${CMAKE_CURRENT_LIST_DIR}/qiteaudiorecorder.h
    )

include_directories(
    ${CMAKE_CURRENT_LIST_DIR}
    )
