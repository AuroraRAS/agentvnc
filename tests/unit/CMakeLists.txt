if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  message(FATAL_ERROR "cmake must be invoked with the top level directory")
endif()

include(GoogleTest)

# Google Test requires a new C++ standard
if(MSVC)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /std:c++17")
else()
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=gnu++17")
endif()

enable_testing()

include_directories(${CMAKE_SOURCE_DIR}/vncviewer)

add_executable(configargs configargs.cxx)
target_link_libraries(configargs PRIVATE rfb GTest::gtest_main)
gtest_discover_tests(configargs)

add_executable(conv conv.cxx)
target_link_libraries(conv PRIVATE rfb GTest::gtest_main)
gtest_discover_tests(conv)

add_executable(convertlf convertlf.cxx)
target_link_libraries(convertlf PRIVATE core GTest::gtest_main)
gtest_discover_tests(convertlf)

add_executable(gesturehandler gesturehandler.cxx ../../vncviewer/GestureHandler.cxx)
target_link_libraries(gesturehandler PRIVATE core GTest::gtest_main)
gtest_discover_tests(gesturehandler)

add_executable(hostport hostport.cxx)
target_link_libraries(hostport PRIVATE network GTest::gtest_main)
gtest_discover_tests(hostport)

add_executable(parameters parameters.cxx)
target_link_libraries(parameters PRIVATE core GTest::gtest_main)
gtest_discover_tests(parameters)

add_executable(pixelformat pixelformat.cxx)
target_link_libraries(pixelformat PRIVATE rfb GTest::gtest_main)
gtest_discover_tests(pixelformat)

add_executable(scale scale.cxx ../../vncviewer/Scale.cxx)
target_link_libraries(scale PRIVATE core GTest::gtest_main)
gtest_discover_tests(scale)

add_executable(shortcuthandler shortcuthandler.cxx ../../vncviewer/ShortcutHandler.cxx)
target_link_libraries(shortcuthandler PRIVATE core GTest::gtest_main)
gtest_discover_tests(shortcuthandler)

add_executable(unicode unicode.cxx)
target_link_libraries(unicode PRIVATE core GTest::gtest_main)
gtest_discover_tests(unicode)

add_executable(emulatemb emulatemb.cxx ../../vncviewer/EmulateMB.cxx)
target_link_libraries(emulatemb PRIVATE core GTest::gtest_main)
gtest_discover_tests(emulatemb)

add_executable(chat chat.cxx)
target_link_libraries(chat PRIVATE rfbclient GTest::gtest_main)
gtest_discover_tests(chat)

add_executable(filetransfer filetransfer.cxx)
target_link_libraries(filetransfer PRIVATE rfbclient ${ZLIB_LIBRARIES} GTest::gtest_main)
gtest_discover_tests(filetransfer)

add_executable(tightdecoder tightdecoder.cxx)
target_link_libraries(tightdecoder PRIVATE rfbclient GTest::gtest_main)
gtest_discover_tests(tightdecoder)

add_executable(ftpprotocol ftpprotocol.cxx ../../vncviewer/FtpProtocol.cxx)
target_link_libraries(ftpprotocol PRIVATE core GTest::gtest_main)
gtest_discover_tests(ftpprotocol)

if(NOT WIN32)
  add_executable(ftpbridge ftpbridge.cxx ../../vncviewer/FtpProtocol.cxx ../../vncviewer/FtpServer.cxx)
  target_link_libraries(ftpbridge PRIVATE rfbclient network rdr core ${ZLIB_LIBRARIES} GTest::gtest_main)
  gtest_discover_tests(ftpbridge)
endif()

add_executable(gii gii.cxx ../../vncviewer/GIIDeviceManager.cxx)
target_link_libraries(gii PRIVATE rfbclient rfbserver rfb network rdr core GTest::gtest_main)
gtest_discover_tests(gii)

if(ENABLE_H264)
  add_executable(h264decoder h264decoder.cxx)
  target_link_libraries(h264decoder PRIVATE rfbclient GTest::gtest_main)
  gtest_discover_tests(h264decoder)
endif()

if(UNIX AND NOT APPLE)
  add_executable(scrcpyvncserver_test scrcpyvncserver.cxx)
  target_link_libraries(scrcpyvncserver_test PRIVATE scrcpyvncserver_core rfbclient ${ZLIB_LIBRARIES} GTest::gtest_main)
  gtest_discover_tests(scrcpyvncserver_test)
endif()

if(BUILD_RDPVNCSERVER)
  add_executable(rdpvncserver_test rdpvncserver.cxx)
  target_link_libraries(rdpvncserver_test PRIVATE rdpvncserver_lib GTest::gtest_main)
  target_include_directories(rdpvncserver_test PRIVATE ${CMAKE_SOURCE_DIR}/unix/rdpvncserver)
  gtest_discover_tests(rdpvncserver_test)
endif()
