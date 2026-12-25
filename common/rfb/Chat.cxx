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

#include <core/i18n.h>
#include <core/string.h>
#include <rdr/InStream.h>
#include <rdr/OutStream.h>
#include <rfb/CConnection.h>
#include <rfb/CMsgReader.h>
#include <rfb/CMsgWriter.h>
#include <rfb/Exception.h>
#include <rfb/msgTypes.h>

using namespace rfb;

namespace {
  // UltraVNC TextChat uses the length field for window control.
  const uint32_t textChatOpen = 0xffffffff;
  const uint32_t textChatClose = 0xfffffffe;
  const uint32_t textChatFinished = 0xfffffffd;

  // LibVNCServer requires a payload strictly smaller than 4 KiB.
  // Newer UltraVNC senders use a 16 KiB buffer.
  const size_t ultraSendLimit = 4095;
  const size_t ultraReceiveLimit = 16384;
  const size_t realChatLimit = 1024;
  const size_t realChat2Limit = 4096;
}

bool CConnection::useUltraChat() const
{
  return !server.isVersion(4, 1) &&
         (chatMode == ChatMode::Auto || chatMode == ChatMode::Ultra);
}

bool CConnection::useRealChat() const
{
  return server.isVersion(4, 1) &&
         (chatMode == ChatMode::Auto || chatMode == ChatMode::RealVNC);
}

bool CConnection::chatAvailable() const
{
  if (state_ != RFBSTATE_NORMAL)
    return false;
  if (useUltraChat())
    return ultraChatSupported || chatMode == ChatMode::Ultra;
  return useRealChat() && (realChat || realChat2);
}

void CConnection::openChat()
{
  if (!chatAvailable() || chatReadOnly || chatOpen)
    return;
  if (useUltraChat())
    writer()->writeUltraChatOpen(true);
  else if (legacyRealVNCChat())
    writer()->writeRealVNCChatOpen();
  chatOpen = true;
}

void CConnection::closeChat()
{
  if (chatOpen && chatAvailable() && useUltraChat() && !chatReadOnly)
    writer()->writeUltraChatOpen(false);
  chatOpen = false;
}

void CConnection::sendChat(const std::string& text)
{
  if (!chatAvailable() || chatReadOnly)
    throw std::logic_error("Chat is unavailable");
  if (text.empty() || text.find('\0') != std::string::npos ||
      !core::isValidUTF8(text.c_str()))
    throw std::invalid_argument(_("Enter a valid note."));

  std::string payload = text;
  if (useUltraChat()) {
    if (!unicodeChat) {
      payload = core::utf8ToLatin1(text.c_str());
      if (core::latin1ToUTF8(payload.c_str()) != text)
        throw std::invalid_argument(_("This server cannot display these characters."));
    }
    payload += '\n';
  }
  size_t limit = useUltraChat() ? ultraSendLimit :
                 (legacyRealVNCChat() ? realChatLimit : realChat2Limit);
  if (payload.size() > limit)
    throw std::invalid_argument(_("The note is too long for this server."));

  // Validate before opening the peer's window or writing any bytes.
  openChat();
  if (useUltraChat())
    writer()->writeUltraChat(payload);
  else
    writer()->writeRealVNCChat(payload, legacyRealVNCChat());
}

bool CMsgReader::readUltraChat()
{
  if (!is->hasData(7))
    return false;
  is->setRestorePoint();
  is->skip(3);
  uint32_t length = is->readU32();
  if (length >= textChatFinished) {
    is->clearRestorePoint();
    handler->ultraChat(length, nullptr);
    return true;
  }
  if (length > ultraReceiveLimit)
    throw protocol_error(_("Invalid UltraVNC chat length"));
  if (!is->hasDataOrRestore(length))
    return false;
  is->clearRestorePoint();

  if (length) {
    handler->ultraChat(length, is->getptr(length));
    is->setptr(length);
  }
  return true;
}

bool CMsgReader::readUltraServerState()
{
  if (!is->hasData(11))
    return false;
  is->skip(3);
  uint32_t id = is->readU32();
  uint32_t value = is->readU32();
  handler->ultraServerState(id, value);
  return true;
}

void CConnection::ultraServerState(uint32_t id, uint32_t value)
{
  if (useUltraChat() && id == 4) { // rfbUnicodeTextChatState
    unicodeChat = value == 1;
    if (unicodeChat)
      ultraChatSupported = true;
  }
}

void CConnection::ultraChat(uint32_t length, const uint8_t* data)
{
  if (!useUltraChat())
    return;

  ultraChatSupported = true;
  if (length == textChatOpen) {
    if (!chatOpen) {
      openChat(); // Acknowledge an incoming request once.
      handleChatState(true);
    }
    return;
  }
  if (length == textChatClose || length == textChatFinished) {
    if (chatOpen) {
      chatOpen = false;
      handleChatState(false);
    }
    return;
  }

  // Some implementations include the final NUL and/or newline in length.
  std::string text((const char*)data, length);
  if (!text.empty() && text.back() == '\0')
    text.pop_back();
  if (text.find('\0') != std::string::npos)
    throw protocol_error(_("Invalid UltraVNC chat text"));
  if (!core::isValidUTF8(text.c_str()))
    text = core::latin1ToUTF8(text.c_str());
  text = core::convertLF(text.c_str());
  if (!text.empty() && text.back() == '\n')
    text.pop_back();
  if (!text.empty())
    handleChatMessage(text);
}

void CConnection::readRealVNCChat(rdr::InStream* input, bool legacy)
{
  if (legacy) {
    // Legacy Chat renders replies on the shared desktop. The server
    // sends state (bit 1 = running, bit 0 = focused) to the viewer.
    if (input->readU8() != 2)
      return;
    if (input->avail() != 4)
      throw protocol_error(_("Invalid RealVNC chat state"));
    bool open = (input->readU32() & 2) != 0;
    if (open != chatOpen) {
      chatOpen = open;
      handleChatState(open);
    }
    return;
  }

  uint32_t length = input->readU32();
  if (length > realChat2Limit || length != input->avail())
    throw protocol_error(_("Invalid RealVNC chat length"));
  if (!length)
    return;
  std::string text(length, '\0');
  input->readBytes((uint8_t*)&text[0], length);
  if (text.find('\0') != std::string::npos || !core::isValidUTF8(text.c_str()))
    throw protocol_error(_("Invalid RealVNC chat text"));
  handleChatMessage(core::convertLF(text.c_str()));
}

void CMsgWriter::writeUltraChatOpen(bool open)
{
  startMsg(msgTypeTextChat);
  os->pad(3);
  os->writeU32(open ? textChatOpen : textChatClose);
  endMsg();
}

void CMsgWriter::writeUltraChat(const std::string& text)
{
  startMsg(msgTypeTextChat);
  os->pad(3);
  os->writeU32(text.size());
  os->writeBytes((const uint8_t*)text.data(), text.size());
  endMsg();
}

void CMsgWriter::writeRealVNCChatOpen()
{
  startRealVNCExtension("Chat");
  os->writeU8(0);
  endMsg();
}

void CMsgWriter::writeRealVNCChat(const std::string& text, bool legacy)
{
  if (legacy) {
    startRealVNCExtension("Chat");
    os->writeU8(1);
  } else {
    startRealVNCExtension("Chat2", "ViewerMsg");
  }
  os->writeU32(text.size());
  os->writeBytes((const uint8_t*)text.data(), text.size());
  endMsg();
}
