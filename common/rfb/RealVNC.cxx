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

#include <rdr/MemInStream.h>
#include <rfb/CConnection.h>
#include <rfb/CMsgReader.h>
#include <rfb/CMsgWriter.h>
#include <rfb/Exception.h>
#include <rfb/encodings.h>
#include <rfb/msgTypes.h>

using namespace rfb;

// RFB 4.1 uses the regular security handshake, then switches to a series
// of length-prefixed fragments. Never let a decoder read into the next
// message, even when a rectangle and an extension arrive together.
bool CConnection::processRealVNCMsg()
{
  if (!is->hasData(2))
    return false;
  is->setRestorePoint();
  uint16_t header = is->readU16();
  size_t length = header & 0x7fff;
  if (!is->hasDataOrRestore(length))
    return false;
  is->clearRestorePoint();

  size_t offset = realVNCMessage.size();
  size_t limit = 16 * 1024 * 1024;
  // A full-screen raw rectangle can be much larger than a file message.
  if (offset && (realVNCMessage[0] & 0x80))
    limit = 128 * 1024 * 1024;
  if (offset + length > limit)
    throw protocol_error("RealVNC message too large");
  if (length) {
    realVNCMessage.resize(offset + length);
    is->readBytes(realVNCMessage.data() + offset, length);
  }
  if (!(header & 0x8000))
    return true;

  if (realVNCMessage.size() < 2)
    throw protocol_error("Missing RealVNC message type");
  rdr::MemInStream input(realVNCMessage.data(), realVNCMessage.size());
  try {
    readRealVNCMsg(&input);
  } catch (const rdr::end_of_stream&) {
    throw protocol_error("Truncated RealVNC message");
  } catch (const std::out_of_range&) {
    throw protocol_error("Invalid RealVNC message length");
  }
  realVNCMessage.clear();
  return true;
}

static std::string readName(rdr::InStream* input)
{
  if (!input->avail())
    throw protocol_error("Missing RealVNC extension name");
  size_t length = input->readU8();
  if (length > input->avail())
    throw protocol_error("Truncated RealVNC extension name");
  std::string name(length, '\0');
  if (length)
    input->readBytes((uint8_t*)&name[0], length);
  return name;
}

void CConnection::readRealVNCMsg(rdr::InStream* input)
{
  uint16_t type = input->readU16();
  if (type == rfb4EnableExtension || type == rfb4Extension) {
    std::string name = readName(input);
    if (type == rfb4EnableExtension) {
      if (input->avail() != 1)
        throw protocol_error("Invalid RealVNC extension announcement");
      bool enabled = input->readU8() != 0;
      if (useRealChat() && (name == "Chat" || name == "Chat2")) {
        bool& supported = name == "Chat" ? realChat : realChat2;
        if (supported != enabled) {
          supported = enabled;
          chatOpen = false;
          if (state_ == RFBSTATE_NORMAL)
            handleChatState(false);
        }
      } else if (realVNCFileTransfer && name == "SFops")
        fileTransfer.onRealVNCEnabled(enabled);
      else if (realVNCFileTransfer && name == "FileTransfer")
        fileTransfer.onRealVNCLegacyEnabled(enabled);
    } else if (state_ == RFBSTATE_NORMAL) {
      if (realChat2 && name == "Chat2") {
        if (readName(input) == "ServerMsg")
          readRealVNCChat(input, false);
      } else if (legacyRealVNCChat() && name == "Chat") {
        readRealVNCChat(input, true);
      } else if (realVNCFileTransfer && name == "CFops") {
        fileTransfer.onRealVNCMessage(readName(input), input);
      } else if (realVNCFileTransfer && name == "FileTransfer") {
        fileTransfer.onRealVNCLegacyMessage(input);
      }
    }
    // Other extensions have independent, self-contained payloads.
    return;
  }

  CMsgReader reader(this, input);
  if (state_ == RFBSTATE_INITIALISATION) {
    if (type != rfb4Init || !reader.readServerInit())
      throw protocol_error("Expected RealVNC ServerInit");
    return;
  }

  switch (type) {
  case rfb4UpdateStart:
    if (realVNCUpdating)
      throw protocol_error("Nested RealVNC framebuffer update");
    realVNCUpdating = true;
    framebufferUpdateStart();
    break;
  case rfb4UpdateEnd:
    if (!realVNCUpdating)
      throw protocol_error("Unexpected RealVNC update end");
    realVNCUpdating = false;
    framebufferUpdateEnd();
    break;
  case rfb4Sync: {
    if (input->avail() != 5)
      throw protocol_error("Invalid RealVNC sync message");
    uint32_t id = input->readU32();
    if (!input->readU8())
      writer()->writeRealVNCSync(id);
    break;
  }
  default:
    if ((type & rfb4Rectangle) && !realVNCUpdating)
      throw protocol_error("RealVNC rectangle outside update");
    // DecodeManager reads the rectangle through getInStream().
    rectStream = input;
    try {
      reader.readRealVNCPayload(type);
    } catch (...) {
      rectStream = nullptr;
      throw;
    }
    rectStream = nullptr;
  }
}

void CMsgReader::readRealVNCPayload(uint16_t type)
{
  switch (type) {
  case msgTypeSetColourMapEntries:
    readSetColourMapEntries();
    return;
  case msgTypeBell:
    readBell();
    return;
  case msgTypeServerCutText:
    readServerCutText();
    return;
  default:
    if (!(type & rfb4Rectangle))
      throw protocol_error("Unexpected RealVNC message");
  }

  // Each rectangle is its own message. Its signed 15-bit encoding is
  // embedded in the message type instead of following the dimensions.
  int encoding = (type & 0x7fff) - ((type & 0x4000) ? 0x8000 : 0);
  if (is->avail() < 8)
    throw protocol_error("Truncated RealVNC rectangle");
  int x = is->readU16();
  int y = is->readU16();
  int w = is->readU16();
  int h = is->readU16();
  if (encoding == pseudoEncodingDesktopSize) {
    handler->setDesktopSize(w, h);
  } else if (encoding == pseudoEncodingCursor) {
    readSetCursor(w, h, {x, y});
  } else if (!readRect({x, y, x + w, y + h}, encoding)) {
    throw protocol_error("Incomplete RealVNC rectangle");
  }
}
