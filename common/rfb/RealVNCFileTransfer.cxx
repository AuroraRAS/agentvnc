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

#include <algorithm>

#include <core/LogWriter.h>
#include <core/string.h>
#include <rdr/InStream.h>
#include <rdr/MemOutStream.h>
#include <rfb/CMsgWriter.h>
#include <rfb/Exception.h>
#include <rfb/FileTransferClient.h>
#include <rfb/ServerParams.h>

using namespace rfb;

namespace {
core::LogWriter vlog("RealVNC");
const uint64_t fileTimeEpoch = 116444736000000000ULL;
const uint64_t ticksPerSecond = 10000000;

// Fops uses short strings for message names, errors and attribute tags,
// and 32-bit lengths for UTF-8 paths and filenames.
struct Message : rdr::MemOutStream {
  void number(uint64_t value) {
    writeU32(value >> 32);
    writeU32(value);
  }
  void path(const std::string& value) {
    writeU32(value.size());
    writeBytes((const uint8_t*)value.data(), value.size());
  }
  void send(CMsgWriter* writer, const char* name) {
    writer->writeRealVNCFileMessage(name, data(), length());
  }
};

uint64_t readNumber(rdr::InStream* in)
{
  if (in->avail() < 8)
    throw protocol_error("Missing RealVNC 64-bit field");
  uint64_t high = in->readU32();
  return (high << 32) | in->readU32();
}

std::string readString(rdr::InStream* in, bool shortLength = false)
{
  if (in->avail() < (shortLength ? 1u : 4u))
    throw protocol_error("Missing RealVNC string length");
  size_t length = shortLength ? in->readU8() : in->readU32();
  if (length > 65535 || length > in->avail())
    throw protocol_error("Invalid RealVNC string length");
  std::string value(length, '\0');
  if (length)
    in->readBytes((uint8_t*)&value[0], length);
  if (value.find('\0') != std::string::npos || !core::isValidUTF8(value.c_str()))
    throw protocol_error("Invalid RealVNC string");
  return value;
}

std::string readError(rdr::InStream* in)
{
  std::string message = readString(in, true);
  std::string code = readString(in, true);
  return message.empty() ? code : message;
}

FileEntry readEntry(rdr::InStream* in)
{
  FileEntry entry;
  entry.name = readString(in);
  if (in->avail() < 37)
    throw protocol_error("Truncated RealVNC entry");
  entry.size = readNumber(in);
  uint64_t time = readNumber(in);
  if (time >= fileTimeEpoch)
    entry.mtime = (time - fileTimeEpoch) / ticksPerSecond;
  in->skip(16); // creation and access time
  entry.isDir = (in->readU32() & 1) != 0;
  unsigned attributes = in->readU8();
  while (attributes--) {
    std::string tag = readString(in, true);
    if (in->avail() < 2)
      throw protocol_error("Missing RealVNC attribute size");
    size_t length = in->readU16();
    if (length > in->avail())
      throw protocol_error("Truncated RealVNC attribute");
    if (tag == "UNIX" && length == 2)
      entry.isExecutable = (in->readU16() & 0111) != 0;
    else
      in->skip(length);
  }
  return entry;
}

std::string wirePath(const std::string& path)
{
  // The root is the empty string, even on Windows. Drive names appear
  // as the first component of a slash-separated path.
  return !path.empty() && path[0] == '/' ? path.substr(1) : path;
}

std::string leaf(const std::string& path)
{
  return path.substr(path.rfind('/') + 1);
}
}

void FileTransferClient::validateRealVNCPath(const std::string& path, bool root)
{
  if (caps_.protocol != FileTransferProtocol::RealVNC)
    return;
  if (root && path == "/")
    return;
  if (path.empty() || path.size() > 65535 || path.front() != '/' ||
      path.back() == '/' || path.find("//") != std::string::npos ||
      path.find_first_of("\\\r\n\0", 0, 4) != std::string::npos ||
      (path + "/").find("/./") != std::string::npos ||
      (path + "/").find("/../") != std::string::npos ||
      !core::isValidUTF8(path.c_str()))
    throw std::invalid_argument("Invalid RealVNC file path");
}

bool FileTransferClient::useRealVNC() const
{
  if (preferredProtocol_ == FileTransferProtocol::RealVNC)
    return !server_->beforeVersion(4, 1);

  // Match known banners only. Other implementations also use nonstandard
  // version numbers and normally expect an RFB 3.x client.
  return autoDetectRealVNC_ &&
         preferredProtocol_ == FileTransferProtocol::Unsupported &&
         (server_->isVersion(4, 1) || server_->isVersion(5, 0));
}

void FileTransferClient::onRealVNCEnabled(bool enabled)
{
  // The viewer may refresh its FTP preferences in initDone(). The wire
  // dialect is already fixed, including for sessions selected by Auto.
  if (!server_->isVersion(4, 1))
    return;
  if (!enabled) {
    vlog.info("File Manager unavailable");
    ready_ = false;
    caps_ = FileTransferCaps();
    server_->fileTransferCaps = caps_;
    real.pending.clear();
    real.enabled = false;
    failActiveOp("RealVNC File Manager unavailable");
  } else if (!real.enabled) {
    real.enabled = true;
    startRealVNC();
  }
}

void FileTransferClient::startRealVNC()
{
  if (!real.enabled || !serverInitDone_ || !writer_ || ready_ ||
      opState_ != OpState::Idle)
    return;
  vlog.info("Server enabled SFops, requesting File Manager v3");
  opState_ = OpState::Probing;
  const uint8_t version = 3;
  writer_->writeRealVNCFileMessage("ClientInit", &version, 1);
}

void FileTransferClient::scanRealVNCDirectory(const std::string& path)
{
  real.pending = "DirScanResult";
  Message msg;
  msg.path(wirePath(path));
  msg.writeU8(1);
  msg.writeU8(1);
  msg.send(writer_, "DirScan");
}

void FileTransferClient::realVNCCommand(const char* name,
                                        const std::string& path,
                                        const std::string& other)
{
  real.pending = std::string(name) + "Result";
  Message msg;
  msg.path(wirePath(path));
  if (!other.empty())
    msg.path(wirePath(other));
  msg.send(writer_, name);
}

void FileTransferClient::realVNCListResult(rdr::InStream* in)
{
  if (in->avail() < 4)
    throw protocol_error("Missing RealVNC directory size");
  uint32_t count = in->readU32();
  // Even an empty name needs a length, four 64-bit fields, flags and
  // an attribute count. Check the enclosing message before allocating.
  if (count > 100000 || count > in->avail() / 41)
    throw protocol_error("Invalid RealVNC directory size");
  std::vector<FileEntry> entries;
  entries.reserve(count);
  while (count--) {
    FileEntry entry = readEntry(in);
    if (entry.name.empty() || entry.name == "." || entry.name == ".." ||
        entry.name.find_first_of("/\\\r\n") != std::string::npos)
      continue;
    entries.push_back(entry);
  }
  std::string error = readError(in);
  if (!error.empty()) {
    failActiveOp(error);
    return;
  }
  if (opState_ == OpState::Listing) {
    opState_ = OpState::Idle;
    if (handler_)
      handler_->onListComplete(true, entries, "");
    return;
  }

  // Fops silently chooses another name on conflicts. Check the parent
  // before creating anything. Its delete operation also accepts either
  // kind of entry, whereas FTP distinguishes DELE from RMD.
  std::string name = leaf(real.path);
  auto found = std::find_if(entries.begin(), entries.end(),
                            [&name](const FileEntry& e) { return e.name == name; });
  if (opState_ == OpState::Command && commandKind_ == CommandKind::Remove) {
    if (found == entries.end() || found->isDir != real.directory) {
      failActiveOp("No matching RealVNC file or directory");
      return;
    }
    realVNCCommand("DeleteFileOrFolder", real.path);
    return;
  }
  if (found != entries.end()) {
    failActiveOp("RealVNC destination already exists");
    return;
  }
  if (opState_ == OpState::Command) {
    realVNCCommand("CreateFolder", real.path.substr(0, real.path.rfind('/')), name);
    return;
  }

  // FTP STOR supplies no size. Fops requires it up front, then pulls
  // ranges. Keep memory bounded and close the spool on every exit.
  real.spool.reset(tmpfile());
  if (!real.spool) {
    failActiveOp("Cannot create RealVNC upload spool");
    return;
  }
  real.size = real.position = 0;
  uploadReady_ = true;
  if (handler_)
    handler_->onUploadReady(true, "");
}

void FileTransferClient::startRealVNCDownload(const std::string& path,
                                             uint64_t offset)
{
  if (offset) {
    failActiveOp("RealVNC does not support resuming downloads");
    return;
  }
  real.position = real.requested = 0;
  Message msg;
  msg.number(++real.id);
  msg.path(wirePath(path));
  msg.path("");
  msg.send(writer_, "DownloadFile");
}

void FileTransferClient::requestRealVNCData()
{
  if (!downloadStarted_ || real.position != real.requested ||
      real.position == real.size)
    return;
  real.requested += std::min<uint64_t>(65536, real.size - real.position);
  Message msg;
  msg.number(real.id);
  msg.number(real.requested); // exclusive end, not a starting offset
  msg.send(writer_, "DataReq");
}

void FileTransferClient::offerRealVNCUpload(uint64_t modTimeSec)
{
  if (!real.spool || real.offered)
    return;
  if (fflush(real.spool.get()) || fseek(real.spool.get(), 0, SEEK_SET)) {
    failActiveOp("Cannot rewind RealVNC upload spool");
    return;
  }
  real.offered = true;
  Message msg;
  msg.number(++real.id);
  std::string name = leaf(real.path);
  msg.path(name);
  msg.number(real.size);
  for (int i = 0; i < 3; ++i)
    msg.number(fileTimeEpoch + modTimeSec * ticksPerSecond);
  msg.writeU32(0);
  msg.writeU8(0);
  msg.path(name);
  msg.path(wirePath(real.path.substr(0, real.path.rfind('/'))));
  msg.send(writer_, "UploadFile");
}

void FileTransferClient::sendRealVNCChunks(uint64_t end)
{
  if (end <= real.position || end > real.size ||
      end - real.position > 1024 * 1024)
    throw protocol_error("Invalid RealVNC upload window");

  uint8_t data[16384];
  while (real.position < end) {
    size_t length = std::min<uint64_t>(sizeof(data), end - real.position);
    if (fread(data, 1, length, real.spool.get()) != length) {
      Message cancel;
      cancel.number(real.id);
      cancel.pad(2);
      cancel.send(writer_, "CancelBySender");
      failActiveOp("Cannot read RealVNC upload spool");
      return;
    }
    Message msg;
    msg.number(real.id);
    msg.number(real.position);
    msg.writeU32(length);
    msg.writeBytes(data, length);
    msg.send(writer_, "DataChunk");
    real.position += length;
  }
  if (handler_)
    handler_->onUploadProgress();
}

void FileTransferClient::cancelRealVNC()
{
  if (!real.pending.empty()) {
    opState_ = OpState::DrainingCancel;
    return;
  }
  if (opState_ == OpState::Downloading ||
      (opState_ == OpState::Uploading && real.offered)) {
    Message msg;
    msg.number(real.id);
    msg.pad(2);
    msg.send(writer_, opState_ == OpState::Downloading ?
                      "CancelByReceiver" : "CancelBySender");
  }
  real.spool.reset();
  opState_ = OpState::Idle;
  if (handler_)
    handler_->onCancelComplete();
}

void FileTransferClient::onRealVNCMessage(const std::string& name,
                                         rdr::InStream* in)
{
  if (!real.enabled)
    return;
  if (name == "FopsFailed" || name == "ClientClose") {
    onRealVNCEnabled(false);
    return;
  }
  if (name == "ServerInit" && opState_ == OpState::Probing) {
    if (!in->avail())
      throw protocol_error("Missing RealVNC File Manager version");
    uint8_t version = in->readU8();
    if (version != 3) {
      vlog.info("Unsupported File Manager version %u", (unsigned)version);
      onRealVNCEnabled(false);
      return;
    }
    if (in->avail() < 2)
      throw protocol_error("Truncated RealVNC File Manager initialisation");
    in->skip(2); // native separator and filesystem flags
    readString(in); // computer name
    readString(in); // home
    readString(in); // initial directory
    opState_ = OpState::Idle;
    ready_ = true;
    caps_.protocol = FileTransferProtocol::RealVNC;
    caps_.canList = caps_.canDownload = caps_.canUpload = true;
    caps_.canMkdir = caps_.canDelete = caps_.canRename = true;
    server_->fileTransferCaps = caps_;
    if (handler_)
      handler_->onFileTransferReady(caps_);
    return;
  }
  if (!ready_)
    return;

  if (!real.pending.empty() && name == real.pending) {
    real.pending.clear();
    if (opState_ == OpState::DrainingCancel) {
      opState_ = OpState::Idle;
      if (handler_)
        handler_->onCancelComplete();
    } else if (name == "DirScanResult") {
      realVNCListResult(in);
    } else {
      std::string error = readError(in);
      opState_ = OpState::Idle;
      commandKind_ = CommandKind::NoneOp;
      if (handler_)
        handler_->onCommandComplete(error.empty(), error);
    }
    return;
  }

  // Late replies to cancelled transfers must never touch a new transfer.
  if (name != "DownloadFileResult" && name != "DataChunk" &&
      name != "DataReq" && name != "Complete" &&
      name != "CancelBySender" && name != "CancelByReceiver")
    return;
  if (readNumber(in) != real.id)
    return;

  if (opState_ == OpState::Downloading) {
    if (name == "CancelBySender") {
      failActiveOp(readError(in));
      return;
    }
    if (name == "DownloadFileResult" && !downloadStarted_) {
      readString(in);
      readString(in);
      FileEntry entry = readEntry(in);
      std::string error = readError(in);
      if (!error.empty() || entry.isDir) {
        failActiveOp(error.empty() ? "Cannot download a directory" : error);
        return;
      }
      real.size = entry.size;
      downloadStarted_ = true;
      if (handler_)
        handler_->onDownloadStarted(true, real.size, true, "");
    } else if (name == "DataChunk" && downloadStarted_) {
      uint64_t offset = readNumber(in);
      if (in->avail() < 4)
        throw protocol_error("Missing RealVNC data length");
      size_t length = in->readU32();
      if (offset != real.position || !length || length != in->avail() ||
          length > real.requested - real.position)
        throw protocol_error("Invalid RealVNC download chunk");
      real.position += length;
      if (handler_)
        handler_->onDownloadData(in->getptr(length), length);
    } else {
      return;
    }
    if (opState_ == OpState::Downloading && real.position == real.size) {
      Message msg;
      msg.number(real.id);
      msg.send(writer_, "Complete");
      opState_ = OpState::Idle;
      if (handler_)
        handler_->onDownloadComplete(true, "");
    }
  } else if (opState_ == OpState::Uploading && real.offered) {
    if (name == "CancelByReceiver") {
      failActiveOp(readError(in));
    } else if (name == "DataReq") {
      sendRealVNCChunks(readNumber(in));
    } else if (name == "Complete") {
      if (real.position != real.size)
        throw protocol_error("Premature RealVNC upload completion");
      real.spool.reset();
      opState_ = OpState::Idle;
      if (handler_)
        handler_->onUploadComplete(true, "");
    }
  }
}
