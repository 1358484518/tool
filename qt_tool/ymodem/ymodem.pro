QT       += core gui serialport network

greaterThan(QT_MAJOR_VERSION, 4): QT += widgets

CONFIG += c++11
VERSION = 2.33
# 链接用的文件名必须是英文。中文或空格会让 Windows 的资源规则生成失败。
TARGET = TMX_$$VERSION
# 传给 C++ 的是带引号的字符串宏，main 里用 QLatin1String(APP_VERSION) 取
DEFINES += APP_VERSION=\\\"$$VERSION\\\"
# 程序下载页的脚本根目录，qmake 时按源码位置写死。斜杠避免进宏后被当成转义。
TFM_TOOLS_ROOT = $$clean_path($$PWD/../windows-tfm-tools)
TFM_TOOLS_ROOT ~= s,\\\\,/,g
DEFINES += TFM_TOOLS_DIR=\\\"$$TFM_TOOLS_ROOT\\\"
# G0 烧录脚本在源码旁的 ACSF。影子构建在别的盘时，运行目录往上找不到它。
ACSF_ROOT = $$clean_path($$PWD/../ACSF)
ACSF_ROOT ~= s,\\\\,/,g
DEFINES += ACSF_DIR=\\\"$$ACSF_ROOT\\\"

# 源码按模块分目录。串口、网络、固件、下载、FTP 各自一份。
# 两边都用的接收窗口放在 common，避免串口去引用网络目录。
INCLUDEPATH += $$PWD $$PWD/common $$PWD/serial $$PWD/network $$PWD/firmware $$PWD/download $$PWD/ftp $$PWD/ftp/tftp

DEFINES += QT_DEPRECATED_WARNINGS

SOURCES += \
    main.cpp \
    TMX_TOOL.cpp \
    AppLanguage.cpp \
    SettingsWidget.cpp \
    serial/SerialAssistant.cpp \
    serial/SerialManager.cpp \
    common/YmodemProtocol.cpp \
    common/FastTextView.cpp \
    common/AssistChannel.cpp \
    common/ModbusSlave.cpp \
    common/ModbusSlavePanel.cpp \
    network/NetAssistWidget.cpp \
    network/NetworkWorker.cpp \
    network/QTcpServerManager.cpp \
    network/QTcpSocketManager.cpp \
    network/TcpRelease.cpp \
    network/QUdpSocketManager.cpp \
    firmware/FirmwareWidget.cpp \
    firmware/EvlinkLoginDialog.cpp \
    firmware/FirmwarePassword.cpp \
    firmware/FileHashWidget.cpp \
    firmware/FirmwarePackWidget.cpp \
    download/ProgramDownloadWidget.cpp \
    download/DaObk.cpp \
    download/FwmpPack.cpp \
    download/FwmpSign.cpp \
    download/FwmpV1.cpp \
    download/FwmpDeflate.cpp \
    download/FwmpV2.cpp \
    download/FwmpCompressDialog.cpp \
    download/Gd32MblPackDialog.cpp \
    ftp/FtpCommand.cpp \
    ftp/DataConnection.cpp \
    ftp/FtpListCommand.cpp \
    ftp/FtpRetrCommand.cpp \
    ftp/FtpStorCommand.cpp \
    ftp/FtpControlConnection.cpp \
    ftp/FtpServer.cpp \
    ftp/FtpWorker.cpp \
    ftp/FtpClientWorker.cpp \
    ftp/qftp.cpp \
    ftp/qurlinfo.cpp \
    ftp/FtpWidget.cpp \
    ftp/TftpServerWorker.cpp \
    ftp/TftpClientWorker.cpp \
    ftp/tftp/TftpProtocol.cpp \
    ftp/tftp/TftpServer.cpp \
    ftp/tftp/TftpClient.cpp

HEADERS += \
    TMX_TOOL.h \
    AppLanguage.h \
    SettingsWidget.h \
    common/ProtocolUtils.h \
    common/IoData.h \
    serial/SerialAssistant.h \
    serial/SerialManager.h \
    common/YmodemProtocol.h \
    common/FastTextView.h \
    common/AssistChannel.h \
    common/ModbusSlave.h \
    common/ModbusSlavePanel.h \
    network/NetAssistWidget.h \
    network/NetCommon.h \
    network/NetworkWorker.h \
    network/QTcpServerManager.h \
    network/QTcpSocketManager.h \
    network/TcpRelease.h \
    network/QUdpSocketManager.h \
    firmware/FirmwareWidget.h \
    firmware/EvlinkLoginDialog.h \
    firmware/FirmwarePassword.h \
    firmware/FileHashWidget.h \
    firmware/FirmwarePackWidget.h \
    download/ProgramDownloadWidget.h \
    download/DaObk.h \
    download/FwmpPack.h \
    download/FwmpSign.h \
    download/FwmpV1.h \
    download/FwmpDeflate.h \
    download/FwmpV2.h \
    download/FwmpCompressDialog.h \
    download/Gd32MblPackDialog.h \
    ftp/FtpCommand.h \
    ftp/DataConnection.h \
    ftp/FtpListCommand.h \
    ftp/FtpRetrCommand.h \
    ftp/FtpStorCommand.h \
    ftp/FtpControlConnection.h \
    ftp/FtpServer.h \
    ftp/FtpWorker.h \
    ftp/FtpClientWorker.h \
    ftp/qftp.h \
    ftp/qurlinfo.h \
    ftp/FtpWidget.h \
    ftp/TftpServerWorker.h \
    ftp/TftpClientWorker.h \
    ftp/tftp/TftpProtocol.h \
    ftp/tftp/TftpServer.h \
    ftp/tftp/TftpClient.h

FORMS += \
    tmx_tool.ui

RESOURCES += \
    image.qrc

RC_ICONS = tmx.ico

qnx: target.path = /tmp/$${TARGET}/bin
else: unix:!android: target.path = /opt/$${TARGET}/bin
!isEmpty(target.path): INSTALLS += target

win32 {
    LIBS += -lws2_32 -lmswsock
    # 链接完成后另存一份中文名。名字在脚本里用字符码拼出，避免 Makefile 编码出错。
    QMAKE_POST_LINK += $$quote(C:/Windows/System32/WindowsPowerShell/v1.0/powershell.exe -NoProfile -ExecutionPolicy Bypass -File $$shell_path($$PWD/name_exe.ps1) $(DESTDIR_TARGET) $$VERSION)
}
