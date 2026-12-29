# macOS specific settings

if(NOT APPLE)
    return()
endif()

option(BUILD_MACOS_APP "Deploy as a macOS .app" ON)

enable_language(OBJC)

list(APPEND SYSTEM_PLATFORM_SOURCES ${SOURCE_DIR}/sys/sys_osx.m)

list(APPEND COMMON_LIBRARIES "-framework Cocoa")

set(CMAKE_OSX_DEPLOYMENT_TARGET 26.0)
set(CMAKE_OSX_ARCHITECTURES arm64)

if(BUILD_CLIENT AND BUILD_MACOS_APP)
    set(CLIENT_EXECUTABLE_OPTIONS MACOSX_BUNDLE)
    list(APPEND POST_CONFIGURE_FUNCTIONS finish_macos_app)
endif()

function(finish_macos_app)
    get_filename_component(MACOS_ICON_FILE ${MACOS_ICON_PATH} NAME)

    # the name macOS shows (the app menu, "Quit MoHAA Reloaded"): q_shared.h's PRODUCT_NAME
    set(MACOS_APP_BUNDLE_NAME "MoHAA Reloaded")
    set(MACOS_APP_EXECUTABLE_NAME ${CLIENT_BINARY})
    set(MACOS_APP_GUI_IDENTIFIER ${MACOS_BUNDLE_ID})
    set(MACOS_APP_ICON_FILE ${MACOS_ICON_FILE})
    # The version (identity.cmake), the game's own too (q_version.h)
    set(MACOS_APP_SHORT_VERSION_STRING ${PROJECT_VERSION})
    set(MACOS_APP_BUNDLE_VERSION ${PROJECT_VERSION})
    set(MACOS_APP_DEPLOYMENT_TARGET ${CMAKE_OSX_DEPLOYMENT_TARGET})
    set(MACOS_APP_COPYRIGHT ${COPYRIGHT})

    configure_file(${CMAKE_SOURCE_DIR}/cmake/Info.plist.in
        ${CMAKE_BINARY_DIR}/Info.plist @ONLY)

    set_target_properties(${CLIENT_BINARY} PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_BINARY_DIR}/Info.plist)

    set(RESOURCES_DIR $<TARGET_FILE_DIR:${CLIENT_BINARY}>/../Resources)
    add_custom_command(TARGET ${CLIENT_BINARY} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${RESOURCES_DIR}
        COMMAND ${CMAKE_COMMAND} -E copy ${MACOS_ICON_PATH} ${RESOURCES_DIR})

    # Seal the installed bundle with an ad-hoc signature, and check the seal (game.v16.dylib and cgame.dylib inside it,
    # basegame.cmake). No hardened runtime: its library validation refuses ad-hoc-signed libraries (no team ID),
    # which the app's own are. (Upstream's Developer ID signing, APPLE_CERTIFICATE_ID, is gone: it signed each
    # target before the install put the dylibs in the bundle, and nothing here ever set it.)
    install(CODE "
        set(APP \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${INSTALL_BINDIR_FULL}/${CLIENT_BINARY}.app\")
        execute_process(COMMAND codesign --force --sign - \"\${APP}\" COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND codesign --verify --deep --strict \"\${APP}\" COMMAND_ERROR_IS_FATAL ANY)")
endfunction()

set(CPACK_GENERATOR "DragNDrop")

set(CPACK_DMG_VOLUME_NAME "${PROJECT_NAME} Installer")
set(CPACK_DMG_BACKGROUND_IMAGE "${CMAKE_SOURCE_DIR}/misc/macos/macos-dmg-background.png")
set(CPACK_DMG_SUBDIRECTORY "${CLIENT_NAME}")

configure_file(
  "${CMAKE_SOURCE_DIR}/misc/macos/macos-dmg-setup.applescript.in"
  "${CMAKE_BINARY_DIR}/macos-dmg-setup.applescript"
  @ONLY
)

set(CPACK_DMG_DS_STORE_SETUP_SCRIPT "${CMAKE_BINARY_DIR}/macos-dmg-setup.applescript")
