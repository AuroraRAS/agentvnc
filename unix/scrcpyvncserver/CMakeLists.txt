if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  message(FATAL_ERROR "cmake must be invoked with the top level directory")
endif()

add_library(scrcpyvncserver_core STATIC
  AdbClient.cxx
  AdbFileTransfer.cxx
  H264SpsParser.cxx
  ScrcpyStream.cxx
  ScrcpyControl.cxx
  ZeroCopyOutStream.cxx
  ScrcpyClient.cxx
  ScrcpyServer.cxx
  ScrcpyServerDownloader.cxx
  parameters.cxx
)

target_include_directories(scrcpyvncserver_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(scrcpyvncserver_core PUBLIC rfbserver rfb network rdr core pthread)

find_package(CURL QUIET)
if(CURL_FOUND)
  target_compile_definitions(scrcpyvncserver_core PUBLIC HAVE_LIBCURL)
  target_include_directories(scrcpyvncserver_core SYSTEM PRIVATE ${CURL_INCLUDE_DIRS})
  target_link_libraries(scrcpyvncserver_core PRIVATE ${CURL_LIBRARIES})
else()
  message(STATUS "CURL NOT found. Automatic scrcpy-server download disabled.")
endif()

if(NETTLE_FOUND)
  target_include_directories(scrcpyvncserver_core SYSTEM PRIVATE ${NETTLE_INCLUDE_DIRS})
  target_link_libraries(scrcpyvncserver_core PRIVATE ${NETTLE_LIBRARIES})
endif()

if(HAVE_LIBAV)
  target_sources(scrcpyvncserver_core PRIVATE ScrcpyVideoDecoder.cxx)
  target_include_directories(scrcpyvncserver_core SYSTEM PRIVATE
    ${AVCODEC_INCLUDE_DIRS} ${AVUTIL_INCLUDE_DIRS} ${SWSCALE_INCLUDE_DIRS})
  target_link_libraries(scrcpyvncserver_core PRIVATE
    ${AVCODEC_LIBRARIES} ${AVUTIL_LIBRARIES} ${SWSCALE_LIBRARIES})
endif()

add_executable(scrcpyvncserver
  scrcpyvncserver.cxx
)

target_link_libraries(scrcpyvncserver PRIVATE scrcpyvncserver_core)

if(SYSTEMD_FOUND)
  target_include_directories(scrcpyvncserver SYSTEM PRIVATE ${SYSTEMD_INCLUDE_DIRS})
  target_link_libraries(scrcpyvncserver PRIVATE ${SYSTEMD_LIBRARIES})
endif()

install(TARGETS scrcpyvncserver DESTINATION ${CMAKE_INSTALL_FULL_BINDIR})
install(FILES scrcpyvncserver.man DESTINATION ${CMAKE_INSTALL_FULL_MANDIR}/man1 RENAME scrcpyvncserver.1)
