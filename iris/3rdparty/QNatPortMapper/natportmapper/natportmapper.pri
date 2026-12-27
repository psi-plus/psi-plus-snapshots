QT *= core network
CONFIG += c++17
SOURCES += $$PWD/natportmapper.cpp $$PWD/gateway.cpp $$PWD/igd.cpp
HEADERS += $$PWD/natportmapper.h $$PWD/igd_p.h
win32: LIBS += -liphlpapi -lws2_32
INCLUDEPATH += $$PWD
