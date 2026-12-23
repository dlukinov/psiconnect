set(SOURCES
    main.cpp

    # Core
    core/PdaProfile.cpp
    core/ProfileManager.cpp
    core/AppSettings.cpp
    core/PlpConnection.cpp
    core/ConnectionManager.cpp
    core/NcpdProcess.cpp
    core/DeviceDetector.cpp
    core/AppLibrary.cpp
    core/SisMetadata.cpp
    core/BackupManager.cpp
    core/DeviceManifest.cpp
    core/SsdReclaimer.cpp
    core/LogBridge.cpp
    core/OpenFileGuard.cpp
    core/InternetShareManager.cpp
    core/TranscodingProxy.cpp
    core/MailInterceptor.cpp
    core/MailMessageFilter.cpp
    core/DnsSniffer.cpp

    # Organizer
    organizer/OrganizerEntry.cpp
    organizer/SiboParser.cpp
    organizer/WordReader.cpp
    organizer/PsionText.cpp
    organizer/EpocParser.cpp
    organizer/VCalExporter.cpp
    organizer/OrganizerModel.cpp
    organizer/OrganizerStore.cpp
    organizer/VCardMapper.cpp

    # UI
    ui/MainWindow.cpp
    ui/ProfileDialog.cpp
    ui/SettingsDialog.cpp
    ui/EventEditorDialog.cpp
    ui/VCardFieldMapDialog.cpp
    ui/TodoListsDialog.cpp
    ui/ImportEncodingDialog.cpp
    ui/DateTimePickerDialog.cpp
    ui/EventCalendarWidget.cpp
    ui/CalendarPanel.cpp
    ui/DashboardWidget.cpp
    ui/DeviceInfoWidget.cpp
    ui/FileManagerWidget.cpp
    ui/FileTransferDialog.cpp
    ui/GetTransferDialog.cpp
    ui/MultiSelectFileDialog.cpp
    ui/BackupConfigDialog.cpp
    ui/BackupSelectionDialog.cpp
    ui/BackupTransferDialog.cpp
    ui/SsdReclaimDialog.cpp
    ui/FileListMessage.cpp
    ui/LogsWidget.cpp
    ui/InternetShareWidget.cpp
    ui/OrganizerWidget.cpp
    ui/AppManagerWidget.cpp
    ui/AppStoreWidget.cpp
    ui/SisInstaller.cpp

    # Resources
    resources/resources.qrc
)

set(HEADERS
    core/PdaProfile.h
    core/ProfileManager.h
    core/AppSettings.h
    core/PlpConnection.h
    core/ConnectionManager.h
    core/DeviceDetector.h
    core/AppLibrary.h
    core/SisMetadata.h
    core/BackupManager.h
    core/DeviceManifest.h
    core/SsdReclaimer.h
    core/LogBridge.h
    core/OpenFileGuard.h
    core/InternetShareManager.h
    core/TranscodingProxy.h
    core/MailInterceptor.h
    core/MailMessageFilter.h
    core/DnsSniffer.h

    organizer/OrganizerEntry.h
    organizer/SiboParser.h
    organizer/WordReader.h
    organizer/PsionText.h
    organizer/EpocParser.h
    organizer/VCalExporter.h
    organizer/OrganizerModel.h
    organizer/OrganizerStore.h
    organizer/VCardMapper.h

    ui/MainWindow.h
    ui/ProfileDialog.h
    ui/SettingsDialog.h
    ui/EventEditorDialog.h
    ui/VCardFieldMapDialog.h
    ui/TodoListsDialog.h
    ui/ImportEncodingDialog.h
    ui/DateTimePickerDialog.h
    ui/EventCalendarWidget.h
    ui/CalendarPanel.h
    ui/DashboardWidget.h
    ui/FileManagerWidget.h
    ui/OrganizerWidget.h
    ui/AppManagerWidget.h
    ui/AppStoreWidget.h
    ui/FileTransferDialog.h
    ui/GetTransferDialog.h
    ui/MultiSelectFileDialog.h
    ui/BackupConfigDialog.h
    ui/BackupSelectionDialog.h
    ui/BackupTransferDialog.h
    ui/SsdReclaimDialog.h
    ui/FileListMessage.h
    ui/LogsWidget.h
    ui/InternetShareWidget.h
    ui/ViewUtils.h
)

add_executable(psiconnect ${SOURCES} ${HEADERS})

target_include_directories(psiconnect PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${CMAKE_CURRENT_SOURCE_DIR}/organizer
    ${CMAKE_CURRENT_SOURCE_DIR}/ui
    ${PLPTOOLS_INCLUDE_DIR}
)

target_link_libraries(psiconnect PRIVATE
    Qt5::Core
    Qt5::Gui
    Qt5::Widgets
    Qt5::Network
    Qt5::SerialPort
    Qt5::Svg
    Qt5::Charts
    Qt5::Xml
    Qt5::Concurrent
    Qt5::Sql
    plp_static
)

target_compile_options(psiconnect PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

# Install
include(GNUInstallDirs)
install(TARGETS psiconnect
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(FILES ${CMAKE_SOURCE_DIR}/assets/psiconnect.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
    OPTIONAL
)
