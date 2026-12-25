/* Copyright 2026 TigerVNC Team
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this software; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307,
 * USA.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <rdr/InStream.h>
#include <rdr/MemOutStream.h>
#include <rfb/CConnection.h>
#include <rfb/Exception.h>
#include <rfb/PixelBuffer.h>
#include <rfb/encodings.h>

namespace {

std::string u16(uint16_t value)
{
  return {char(value >> 8), char(value)};
}

std::string u32(uint32_t value)
{
  return u16(value >> 16) + u16(value);
}

std::string frame(uint16_t type, const std::string& body)
{
  return u16(0x8000 | (body.size() + 2)) + u16(type) + body;
}

std::string enable(const std::string& name, bool enabled = true)
{
  return frame(17, char(name.size()) + name + char(enabled));
}

std::string ultra(uint32_t length)
{
  return u32(11 << 24) + u32(length);
}

const std::string chat2 = "\005Chat2";
const std::string chat = "\004Chat";
const std::string serverMsg = chat2 + "\011ServerMsg";
const std::string viewerMsg = chat2 + "\011ViewerMsg";

// Expose one byte at a time, including within length fields and UTF-8.
class ChatInput : public rdr::InStream {
public:
  void receive(rfb::CConnection& conn, const std::string& bytes)
  {
    start = ptr = end = (const uint8_t*)bytes.data();
    for (size_t i = 0; i < bytes.size(); ++i) {
      ++end;
      while (conn.processMsg()) {}
    }
    EXPECT_EQ(pos(), bytes.size());
  }
  size_t pos() override { return ptr - start; }

private:
  bool overrun(size_t) override { return false; }
  const uint8_t* start;
};

class Chat : public testing::Test, public rfb::CConnection {
protected:
  ChatInput input;
  rdr::MemOutStream output;
  std::vector<std::string> notes;
  std::vector<bool> windows;
  int bells = 0;

  void SetUp() override
  {
    chatMode = ChatMode::Auto;
    setStreams(&input, &output);
    initialiseProtocol();
  }

  void initDone() override
  {
    setFramebuffer(new rfb::ManagedPixelBuffer(server.pf(), 2, 2));
  }
  void getUserPasswd(std::string*, std::string*) override { FAIL(); }
  bool verifyCertificate(unsigned, const uint8_t*, size_t) override
  { return false; }
  bool verifyHostKey(const uint8_t*, size_t, const char*) override
  { return false; }
  void bell() override { ++bells; }
  void handleChatState(bool open) override { windows.push_back(open); }
  void handleChatMessage(const std::string& text) override
  { notes.push_back(text); }

  void receive(const std::string& bytes) { input.receive(*this, bytes); }

  std::string sent()
  {
    std::string bytes((const char*)output.data(), output.length());
    output.clear();
    return bytes;
  }

  void handshake(bool real = false, bool ultraAuth = false)
  {
    receive(real ? "RFB 005.000\n" : "RFB 003.008\n");
    EXPECT_EQ(sent(), real ? "RFB 004.001\n" : "RFB 003.008\n");
    receive(ultraAuth ? "\002\021\001" : "\001\001");
    EXPECT_EQ(sent(), "\001");
    receive(u32(0));
    std::string init(1, 0);
    if (real) {
      init = enable("Chat") + enable("Chat2") + frame(16, init);
      if (supportsFileTransfer)
        init = enable("CFops") + enable("FileTransfer") + init;
    }
    EXPECT_EQ(sent(), init);
  }

  std::string initialise()
  {
    std::string body = u16(2) + u16(2) + u32(0x20180001) +
                       u16(255) + u16(255) + u16(255) + u16(0x1008) + char(0);
    if (!server.isVersion(4, 1))
      body += std::string(3, 0);
    body += u32(4) + "test";
    receive(server.isVersion(4, 1) ? frame(16, body) : body);
    EXPECT_EQ(state(), RFBSTATE_NORMAL);
    return sent();
  }
};

TEST_F(Chat, PlainServerAndSupportedMessages)
{
  handshake();
  std::string init = initialise();
  EXPECT_NE(init.find(u32(rfb::pseudoEncodingSupportedMessages)), std::string::npos);
  EXPECT_NE(init.find(u32(rfb::pseudoEncodingServerState) +
                      u32(rfb::pseudoEncodingUnicodeTextChat)), std::string::npos);
  EXPECT_EQ(init.find(u32(rfb::pseudoEncodingFTProtocolVersion)), std::string::npos);
  EXPECT_FALSE(chatAvailable());
  openChat();
  EXPECT_THROW(sendChat("test"), std::logic_error);
  EXPECT_TRUE(sent().empty());

  std::string caps(64, 0);
  caps[1] = 8; // client-to-server message 11
  receive(u32(1) + u32(0) + u32(0) + u32(0xfffe0001) + caps);
  EXPECT_TRUE(chatAvailable());
  sent();
  sendChat("café");
  EXPECT_EQ(sent(), ultra(-1) + ultra(5) + "caf\351\n");
  closeChat();
  closeChat();
  EXPECT_EQ(sent(), ultra(-2));
}

TEST_F(Chat, UltraOpenUnicodeAndClose)
{
  handshake(false, true);
  initialise();
  ASSERT_TRUE(chatAvailable());
  receive(ultra(-1) + ultra(-1));
  EXPECT_EQ(sent(), ultra(-1));
  EXPECT_EQ(windows, (std::vector<bool>{true}));
  EXPECT_THROW(sendChat("こんにちは"), std::invalid_argument);
  EXPECT_TRUE(sent().empty());

  receive(u32(173u << 24) + u32(4) + u32(1));
  sendChat("こんにちは");
  EXPECT_EQ(sent(), ultra(16) + "こんにちは\n");
  receive(ultra(0) + ultra(8) + "café\r\n" + char(0) +
          ultra(-2) + ultra(-3) + char(2));
  EXPECT_EQ(notes, (std::vector<std::string>{"café"}));
  EXPECT_EQ(windows, (std::vector<bool>{true, false}));
  EXPECT_EQ(bells, 1);
  sendChat("back");
  EXPECT_EQ(sent(), ultra(-1) + ultra(5) + "back\n");
}

TEST_F(Chat, RemoteInitiationAndViewOnly)
{
  chatReadOnly = true;
  handshake();
  initialise();
  receive(ultra(-1) + ultra(4) + "caf\351");
  EXPECT_TRUE(chatAvailable());
  EXPECT_EQ(notes, (std::vector<std::string>{"café"}));
  EXPECT_THROW(sendChat("reply"), std::logic_error);
  closeChat();
  EXPECT_TRUE(sent().empty());
}

TEST_F(Chat, DisabledConsumesWithoutReply)
{
  chatMode = ChatMode::Off;
  handshake(false, true);
  std::string init = initialise();
  EXPECT_EQ(init.find(u32(rfb::pseudoEncodingUnicodeTextChat)), std::string::npos);
  receive(ultra(-1) + ultra(2) + "hi" + char(2));
  EXPECT_FALSE(chatAvailable());
  EXPECT_TRUE(notes.empty());
  EXPECT_TRUE(windows.empty());
  EXPECT_TRUE(sent().empty());
  EXPECT_EQ(bells, 1);
}

TEST_F(Chat, UltraLimitsBeforeAnyOutput)
{
  chatMode = ChatMode::Ultra;
  handshake();
  initialise();
  EXPECT_THROW(sendChat(std::string(4095, 'x')), std::invalid_argument);
  EXPECT_THROW(sendChat(""), std::invalid_argument);
  EXPECT_THROW(sendChat(std::string("x\0y", 3)), std::invalid_argument);
  EXPECT_TRUE(sent().empty());
  EXPECT_THROW(receive(ultra(16385)), rfb::protocol_error);
}

TEST_F(Chat, RealVNCNegotiatesIndependentlyOfFiles)
{
  handshake(true);
  receive(enable("SFops") + enable("Chat") + enable("Chat2"));
  EXPECT_FALSE(chatAvailable());
  std::string init = initialise();
  EXPECT_EQ(init.find("SFops"), std::string::npos);
  ASSERT_TRUE(chatAvailable());
  EXPECT_FALSE(legacyRealVNCChat());
  sendChat("note");
  EXPECT_EQ(sent(), frame(18, viewerMsg + u32(4) + "note"));

  std::string body = serverMsg + u32(5) + "café";
  receive(frame(18, chat2 + "\024ServerPendingMessage\001") +
          u16(3) + u16(18) + body.substr(0, 1) +
          u16(0x8000 | (body.size() - 1)) + body.substr(1) + frame(2, ""));
  EXPECT_EQ(notes, (std::vector<std::string>{"café"}));
  EXPECT_EQ(bells, 1);

  receive(enable("Chat2", false));
  EXPECT_TRUE(legacyRealVNCChat());
  receive(enable("Chat", false));
  EXPECT_FALSE(chatAvailable());
  EXPECT_THROW(sendChat("test"), std::logic_error);
  receive(frame(18, body));
  EXPECT_EQ(notes.size(), 1u);
  EXPECT_TRUE(sent().empty());
}

TEST_F(Chat, LegacyRealVNCWindowAndFileTransfer)
{
  supportsFileTransfer = true;
  fileTransferClient().setAutoDetectRealVNC(true);
  handshake(true);
  receive(enable("Chat") + enable("SFops"));
  std::string init = initialise();
  EXPECT_NE(init.find("SFops"), std::string::npos);
  ASSERT_TRUE(legacyRealVNCChat());
  EXPECT_THROW(sendChat(std::string(1025, 'x')), std::invalid_argument);
  EXPECT_TRUE(sent().empty());
  openChat();
  EXPECT_EQ(sent(), frame(18, chat + char(0)));
  receive(frame(18, chat + char(2) + u32(3)));
  sendChat("hello");
  EXPECT_EQ(sent(), frame(18, chat + char(1) + u32(5) + "hello"));
  receive(frame(18, chat + char(2) + u32(0)));
  EXPECT_EQ(windows, (std::vector<bool>{false}));
  EXPECT_TRUE(notes.empty());
}

TEST_F(Chat, RealVNCRejectsTruncatedTextWithinFrame)
{
  handshake(true);
  receive(enable("Chat2"));
  initialise();
  EXPECT_THROW(sendChat(std::string(4097, 'x')), std::invalid_argument);
  EXPECT_THROW(receive(frame(18, serverMsg + u32(10) + "x")), rfb::protocol_error);
  EXPECT_TRUE(notes.empty());
}

TEST_F(Chat, RealVNCDoesNotAssumeChatFromVersion)
{
  handshake(true);
  initialise();
  EXPECT_FALSE(chatAvailable());
  receive(enable("Chat2"));
  EXPECT_TRUE(chatAvailable());
  close();
  EXPECT_FALSE(chatAvailable());
}

TEST_F(Chat, NewerBannersRequireExplicitOptIn)
{
  receive("RFB 006.000\n");
  EXPECT_EQ(sent(), "RFB 003.008\n");
}

TEST_F(Chat, AutoRespectsExplicitRFB3FileTransfer)
{
  supportsFileTransfer = true;
  fileTransferClient().setAutoDetectRealVNC(true);
  fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::Tight2);
  receive("RFB 005.000\n");
  EXPECT_EQ(sent(), "RFB 003.008\n");
}

TEST_F(Chat, CanRequestFramingForNewerRealVNC)
{
  chatMode = ChatMode::RealVNC;
  receive("RFB 006.000\n");
  EXPECT_EQ(sent(), "RFB 004.001\n");
}

}
