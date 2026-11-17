QT += widgets network svg sql

CONFIG += c++17

TARGET = KPT

# ========================================================================
# INCLUDEPATH
# ========================================================================
INCLUDEPATH += ./core \
    ./core/public \
    ./core/protocol \
    ./core/framing \
    ./core/dev_business \
    ./core/transport \
    ./core/verify \
    ./core/utils \
    ./sqlite \
    ./ui_business

# ========================================================================
# HEADERS
# ========================================================================
HEADERS += ./UI/mainwindow.h \
    ./UI/DeviceManager/DeviceWidgets.h \
    ./UI/FunctionManager/FileManagerPage.h \
    ./UI/FunctionManager/LoginPage.h \
    ./UI/FunctionManager/ParameterPage.h \
    ./UI/FunctionManager/PlaybackPage.h \
    ./UI/FunctionManager/RadioFrequencyPage.h \
    ./UI/FunctionManager/ChassisControlPage.h \
    ./UI/FunctionManager/AdcControlPage.h \
    ./UI/FunctionManager/SelfTestPage.h \
    ./UI/FunctionManager/SystemManagerPage.h \
    ./UI/LogManager/LogWidgets.h \
    ./UI/LogManager/LogManagerPage.h \
    ./core/public/comm_types.h \
    ./core/public/client_module.h \
    ./core/protocol/protocol_interface.h \
    ./core/protocol/unified_protocol.h \
    ./core/protocol/spi_frame.h \
    ./core/framing/data_access.h \
    ./core/dev_business/request_manager.h \
    ./core/dev_business/transfer_engine.h \
    ./core/dev_business/device_service.h \
    ./core/transport/tcp_channel.h \
    ./core/transport/udp_receiver.h \
    ./core/transport/packet_framing.h \
    ./core/verify/decoder.h \
    ./core/utils/token_bucket.h \
    ./sqlite/DbManager.h \
    ./ui_business/AuthController.h \
    ./ui_business/DeviceController.h \
    ./ui_business/AppController.h

# ========================================================================
# SOURCES
# ========================================================================
SOURCES += ./main.cpp \
    ./UI/mainwindow.cpp \
    ./UI/DeviceManager/DeviceWidgets.cpp \
    ./UI/FunctionManager/FileManagerPage.cpp \
    ./UI/FunctionManager/LoginPage.cpp \
    ./UI/FunctionManager/ParameterPage.cpp \
    ./UI/FunctionManager/PlaybackPage.cpp \
    ./UI/FunctionManager/RadioFrequencyPage.cpp \
    ./UI/FunctionManager/ChassisControlPage.cpp \
    ./UI/FunctionManager/AdcControlPage.cpp \
    ./UI/FunctionManager/SelfTestPage.cpp \
    ./UI/FunctionManager/SystemManagerPage.cpp \
    ./UI/LogManager/LogWidgets.cpp \
    ./UI/LogManager/LogManagerPage.cpp \
    ./core/public/client_module.cpp \
    ./core/protocol/unified_protocol.cpp \
    ./core/framing/data_access.cpp \
    ./core/dev_business/request_manager.cpp \
    ./core/dev_business/transfer_engine.cpp \
    ./core/dev_business/device_service.cpp \
    ./core/transport/tcp_channel.cpp \
    ./core/transport/udp_receiver.cpp \
    ./core/verify/decoder.cpp \
    ./sqlite/DbManager.cpp \
    ./ui_business/AuthController.cpp \
    ./ui_business/DeviceController.cpp \
    ./ui_business/AppController.cpp
FORMS += ./UI/mainwindow.ui \
    ./UI/DeviceManager/DeviceWidgets.ui \
    ./UI/FunctionManager/FileManagerPage.ui \
    ./UI/FunctionManager/ParameterPage.ui \
    ./UI/FunctionManager/PlaybackPage.ui \
    ./UI/FunctionManager/RadioFrequencyPage.ui \
    ./UI/FunctionManager/ChassisControlPage.ui \
    ./UI/FunctionManager/AdcControlPage.ui \
    ./UI/FunctionManager/SelfTestPage.ui \
    ./UI/FunctionManager/LoginPage.ui \
    ./UI/FunctionManager/SystemManagerPage.ui \
    ./UI/LogManager/LogWidgets.ui \
    ./UI/LogManager/LogManagerPage.ui
RESOURCES += \
    Resources/icons/Resource.qrc
# Default rules for deployment.
qnx: target.path = /tmp/$${TARGET}/bin
else: unix:!android: target.path = /opt/$${TARGET}/bin
!isEmpty(target.path): INSTALLS += target
