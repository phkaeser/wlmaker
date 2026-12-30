# Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
# Copyright 2024 Google LLC
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
cmake_minimum_required(VERSION 3.13)
include(EmbedBinary)
embedbinary_add_library(
  embedded_theme
  "theme"
  "${CMAKE_CURRENT_SOURCE_DIR}/Themes/Default.plist")
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.desktop.in"
  @ONLY)
embedbinary_add_library(
  embedded_wlmaker_svg
  "wlmaker_svg"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.svg")

configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmbattery.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmbattery.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmclock.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmclock.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmcpugraph.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmcpugraph.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmeyes.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmeyes.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmmemgraph.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmmemgraph.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmnetgraph.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmnetgraph.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmaclock.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmaclock.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmbubble.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmbubble.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmchess.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmchess.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmcube.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmcube.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmhdplop.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmhdplop.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmnetmon.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmnetmon.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmtimemon.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmtimemon.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmweather.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmaker.wlmweather.desktop.in"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_BINARY_DIR}/wlmdock.desktop"
  "${CMAKE_CURRENT_SOURCE_DIR}/wlmdock.desktop.in"
  @ONLY)

install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmaclock.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmbattery.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmbubble.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmchess.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmclock.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmcpugraph.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmcube.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmeyes.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmhdplop.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmmemgraph.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmnetgraph.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmnetmon.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmtimemon.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmweather.desktop"
  "${CMAKE_CURRENT_BINARY_DIR}/wlmdock.desktop"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/applications")

# Install `wlmaker.desktop` both to wayland-sessions/ and applications/ -- it
# can run both as main compositor, and in windowed mode.
install(
  FILES "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.desktop"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/wayland-sessions")

find_program(DESKTOP_FILE_VALIDATOR NAMES desktop-file-validate OPTIONAL)
if(DESKTOP_FILE_VALIDATOR)
  add_test(
    NAME wlmaker_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmaker_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmbattery_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmbattery.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmbattery_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmclock_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmclock.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmclock_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmdock_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmdock.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmdock_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmcpugraph_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmcpugraph.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmcpugraph_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmnetgraph_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmnetgraph.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmnetgraph_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmmemgraph_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmmemgraph.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmmemgraph_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmeyes_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmeyes.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmeyes_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmaclock_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmaclock.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmaclock_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmbubble_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmbubble.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmbubble_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmchess_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmchess.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmchess_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmcube_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmcube.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmcube_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmhdplop_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmhdplop.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmhdplop_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmnetmon_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmnetmon.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmnetmon_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmtimemon_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmtimemon.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmtimemon_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
  add_test(
    NAME wlmweather_desktop_test
    COMMAND "${DESKTOP_FILE_VALIDATOR}" "${CMAKE_CURRENT_BINARY_DIR}/wlmaker.wlmweather.desktop")
  # We also want to report errors that are not "fatal" yet.
  set_property(
    TEST wlmweather_desktop_test
    PROPERTY FAIL_REGULAR_EXPRESSION " error: ")
else()
  message(STATUS "Skipping .desktop file validation -- `desktop-file-validate` not found")
endif()

find_program(APPSTREAMCLI NAMES appstreamcli OPTIONAL)
if(APPSTREAMCLI)
  add_test(
    NAME wlmaker_metainfo_test
    COMMAND "${APPSTREAMCLI}" validate "${CMAKE_CURRENT_SOURCE_DIR}/org.wlmaker.wlmaker.metainfo.xml")
else()
  message(STATUS "Skipping AppStream metadata validation -- `appstreamcli` not found")
endif()

# Found in Debian's gnustep-base-runtime. Using to keep plist format consistent
# with what GNUstep expects. Optional.
find_program(PLDES pldes)
if(PLDES)
  add_test(
    NAME theme_default_plist_test
    COMMAND "${PLDES}" "${CMAKE_CURRENT_SOURCE_DIR}/Themes/Default.plist")
  set_property(
    TEST theme_default_plist_test
    PROPERTY FAIL_REGULAR_EXPRESSION "${pldes_failure_regex}")
  add_test(
    NAME theme_debian_plist_test
    COMMAND "${PLDES}" "${CMAKE_CURRENT_SOURCE_DIR}/Themes/Debian.plist")
  set_property(
    TEST theme_debian_plist_test
    PROPERTY FAIL_REGULAR_EXPRESSION "${pldes_failure_regex}")
  add_test(
    NAME theme_debian_larger_plist_test
    COMMAND "${PLDES}" "${CMAKE_CURRENT_SOURCE_DIR}/Themes/DebianLarger.plist")
  set_property(
    TEST theme_debian_larger_plist_test
    PROPERTY FAIL_REGULAR_EXPRESSION "${pldes_failure_regex}")
  add_test(
    NAME theme_debian_double_plist_test
    COMMAND "${PLDES}" "${CMAKE_CURRENT_SOURCE_DIR}/Themes/DebianDouble.plist")
  set_property(
    TEST theme_debian_double_plist_test
    PROPERTY FAIL_REGULAR_EXPRESSION "${pldes_failure_regex}")
endif()
install(FILES
  "wlmaker.svg"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps")
install(FILES
  "wlmaker-48x48.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/48x48/apps"
  RENAME "wlmaker.png")

install(FILES
  "wlmaker-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmaker.png")
install(FILES
  "wlmbattery-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmbattery.png")
install(FILES
  "wlmclock-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmclock.png")
install(FILES
  "wlmcpugraph-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmcpugraph.png")
install(FILES
  "wlmdock-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmdock.png")
install(FILES
  "wlmeyes-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmeyes.png")
install(FILES
  "wlmmemgraph-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmmemgraph.png")
install(FILES
  "wlmnetgraph-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmnetgraph.png")

install(FILES
  "wlmaclock-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmaclock.png")
install(FILES
  "wlmbubble-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmbubble.png")
install(FILES
  "wlmchess-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmchess.png")
install(FILES
  "wlmcube-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmcube.png")
install(FILES
  "wlmhdplop-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmhdplop.png")
install(FILES
  "wlmnetmon-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmnetmon.png")
install(FILES
  "wlmtimemon-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmtimemon.png")
install(FILES
  "wlmweather-64x64.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/64x64/apps"
  RENAME "wlmweather.png")

install(FILES
  "wlmaker/icons/chrome-56x56.png"
  "wlmaker/icons/chromium-56x56.png"
  "wlmaker/icons/clip-56x56.png"
  "wlmaker/icons/firefox-56x56.png"
  "wlmaker/icons/terminal-56x56.png"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/wlmaker/icons")
install(
  FILES
  "Themes/Default.plist"
  "Themes/Debian.plist"
  "Themes/DebianLarger.plist"
  "Themes/DebianDouble.plist"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/wlmaker/Themes")

install(
  FILES "org.wlmaker.wlmaker.metainfo.xml"
  DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/metainfo")
