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

enum LegacyOperation : uint32_t {
  shareControl = 1,
  requestManifest = 2,
  shareManifest = 3,
  requestStream = 4,
  extendWindow = 5,
  streamData = 6,
  senderAbort = 7,
  receiverAbort = 8,
  releaseShare = 9
};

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

FileEntry readEntry(rdr::InStream* in, bool legacy = false)
{
  FileEntry entry;
  entry.name = readString(in);
  if (in->avail() < (legacy ? 40u : 37u))
    throw protocol_error("Truncated RealVNC entry");
  entry.size = readNumber(in);
  uint64_t time = readNumber(in);
  if (time >= fileTimeEpoch)
    entry.mtime = (time - fileTimeEpoch) / ticksPerSecond;
  in->skip(16); // creation and access time
  entry.isDir = (in->readU32() & 1) != 0;
  unsigned attributes = legacy ? in->readU32() : in->readU8();
  while (attributes--) {
    std::string tag = readString(in, true);
    if (in->avail() < (legacy ? 4u : 2u))
      throw protocol_error("Missing RealVNC attribute size");
    size_t length = legacy ? in->readU32() : in->readU16();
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
    real.enabled = false;
    if (caps_.realVNCLegacy)
      return;
    vlog.info("File Manager unavailable");
    ready_ = false;
    caps_ = FileTransferCaps();
    server_->fileTransferCaps = caps_;
    real.pending.clear();
    failActiveOp("RealVNC File Manager unavailable");
    startRealVNC();
  } else if (!real.enabled) {
    real.enabled = true;
    startRealVNC();
  }
}

void FileTransferClient::startRealVNC()
{
  if (!serverInitDone_ || !writer_ || ready_ || opState_ != OpState::Idle)
    return;
  if (!real.enabled) {
    if (legacy.enabled) {
      vlog.info("Legacy FileTransfer enabled. FTP root lists offered files only");
      realVNCReady(true);
    }
    return;
  }
  vlog.info("Server enabled SFops, requesting File Manager v3");
  opState_ = OpState::Probing;
  const uint8_t version = 3;
  writer_->writeRealVNCFileMessage("ClientInit", &version, 1);
}

void FileTransferClient::scanRealVNCDirectory(const std::string& path)
{
  if (caps_.realVNCLegacy) {
    if (opState_ == OpState::Uploading) {
      if (!path.empty() || real.path.find(':') != std::string::npos) {
        failActiveOp("Legacy File Transfer accepts only a filename at FTP root");
        return;
      }
      prepareRealVNCUpload();
      return;
    }
    if (path != "/") {
      failActiveOp("Legacy File Transfer has no remote directories");
      return;
    }
    std::vector<FileEntry> files;
    for (const auto& share : legacy.shares) {
      if (share.second.complete)
        files.insert(files.end(), share.second.files.begin(), share.second.files.end());
    }
    opState_ = OpState::Idle;
    if (handler_)
      handler_->onListComplete(true, files, "");
    return;
  }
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

  prepareRealVNCUpload();
}

void FileTransferClient::prepareRealVNCUpload()
{
  // FTP STOR supplies no size. Both RealVNC protocols require it up front.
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
  if (caps_.realVNCLegacy) {
    startLegacyDownload(path);
    return;
  }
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
  if (caps_.realVNCLegacy) {
    msg.writeU32(extendWindow);
    msg.writeU32(legacy.share);
    msg.writeU32(legacy.stream);
    // The sender needs credit beyond the last byte to detect EOF.
    msg.number(real.requested + (real.requested == real.size));
    msg.send(writer_, nullptr);
    return;
  }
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
  if (caps_.realVNCLegacy) {
    legacy.share = ++legacy.sequence;
    legacy.requested = false;
    legacy.modTime = modTimeSec;
    msg.writeU32(shareControl);
    msg.writeU32(legacy.share);
    msg.writeU32(0);
    msg.writeU8(1);
    msg.send(writer_, nullptr);
    return;
  }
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
  if (caps_.realVNCLegacy) {
    cancelLegacyTransfer();
  } else if (!real.pending.empty()) {
    opState_ = OpState::DrainingCancel;
    return;
  } else if (opState_ == OpState::Downloading ||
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
  if (!real.enabled || caps_.realVNCLegacy)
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
    realVNCReady(false);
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

void FileTransferClient::realVNCReady(bool legacyMode)
{
  opState_ = OpState::Idle;
  ready_ = true;
  caps_.protocol = FileTransferProtocol::RealVNC;
  caps_.realVNCLegacy = legacyMode;
  caps_.canList = caps_.canDownload = caps_.canUpload = true;
  caps_.canMkdir = caps_.canDelete = caps_.canRename = !legacyMode;
  server_->fileTransferCaps = caps_;
  if (handler_)
    handler_->onFileTransferReady(caps_);
}

void FileTransferClient::onRealVNCLegacyEnabled(bool enabled)
{
  legacy.enabled = enabled;
  if (enabled) {
    startRealVNC();
  } else if (caps_.realVNCLegacy) {
    legacy.shares.clear();
    ready_ = false;
    caps_ = FileTransferCaps();
    server_->fileTransferCaps = caps_;
    failActiveOp("RealVNC File Transfer disabled");
    startRealVNC();
  }
}

// Legacy FileTransfer exchanges offers, not remote paths. The sender
// advertises a share, the receiver asks for its manifest, then pulls
// each file through a separately numbered stream with a sliding window.
void FileTransferClient::startLegacyDownload(const std::string& path)
{
  for (const auto& share : legacy.shares) {
    if (!share.second.complete)
      continue;
    for (const auto& file : share.second.files) {
      if ("/" + file.name != path)
        continue;
      legacy.share = share.first;
      legacy.stream = ++legacy.sequence;
      real.size = file.size;
      real.path = file.name;
      real.requested = std::min<uint64_t>(65536, real.size);
      Message request;
      request.writeU32(requestStream);
      request.path(file.name);
      request.writeU32(legacy.share);
      request.writeU32(legacy.stream);
      // Leave room for EOF even if the file fills the initial window.
      request.number(real.requested + (real.requested == real.size));
      request.number(0);
      request.number(UINT64_MAX);
      request.writeU8(0); // uncompressed
      request.send(writer_, nullptr);
      downloadStarted_ = true;
      if (handler_)
        handler_->onDownloadStarted(true, real.size, true, "");
      return;
    }
  }
  failActiveOp("File has not been offered by the RealVNC server");
}

void FileTransferClient::releaseLegacyShare(uint32_t id)
{
  legacy.shares.erase(id);
  Message release;
  release.writeU32(releaseShare);
  release.writeU32(id);
  release.send(writer_, nullptr);
}

void FileTransferClient::cancelLegacyTransfer()
{
  Message cancel;
  if (opState_ == OpState::Uploading && real.offered) {
    cancel.writeU32(shareControl);
    cancel.writeU32(legacy.share);
    cancel.writeU32(1); // withdraw the share
    cancel.send(writer_, nullptr);
  } else if (opState_ == OpState::Downloading && downloadStarted_) {
    cancel.writeU32(receiverAbort);
    cancel.writeU32(legacy.share);
    cancel.writeU32(legacy.stream);
    cancel.send(writer_, nullptr);
  }
}

void FileTransferClient::sendLegacyData(uint64_t end)
{
  end = std::min(end, real.size);
  if (end < real.position || end - real.position > 1024 * 1024) {
    cancelLegacyTransfer();
    failActiveOp("Invalid RealVNC File Transfer window");
    return;
  }
  uint8_t buffer[8192];
  while (real.position < end) {
    size_t n = std::min<uint64_t>(sizeof(buffer), end - real.position);
    if (fread(buffer, 1, n, real.spool.get()) != n) {
      cancelLegacyTransfer();
      failActiveOp("Cannot read RealVNC upload spool");
      return;
    }
    Message data;
    data.writeU32(streamData);
    data.writeU32(legacy.share);
    data.writeU32(legacy.stream);
    data.writeU16(n);
    data.writeBytes(buffer, n);
    data.send(writer_, nullptr);
    real.position += n;
  }
  if (real.position == real.size) {
    Message eof;
    eof.writeU32(streamData);
    eof.writeU32(legacy.share);
    eof.writeU32(legacy.stream);
    eof.writeU16(0);
    eof.send(writer_, nullptr);
  }
  if (handler_)
    handler_->onUploadProgress();
}

void FileTransferClient::onRealVNCLegacyMessage(rdr::InStream* in)
{
  if (!caps_.realVNCLegacy)
    return;
  uint32_t op = in->readU32();
  std::string path;
  if (op == requestStream)
    path = readString(in);
  uint32_t id = in->readU32();
  bool downloading = opState_ == OpState::Downloading && id == legacy.share;
  if (op == shareControl) {
    if (in->readU32() != 0) {
      legacy.shares.erase(id);
      if (downloading)
        failActiveOp("RealVNC file offer withdrawn");
      return;
    }
    in->readU8(); // offer flags
    if (legacy.shares.count(id))
      return;
    if (legacy.shares.size() >= 64) {
      releaseLegacyShare(id);
      return;
    }
    legacy.shares.emplace(id, LegacyShare());
    Message list;
    list.writeU32(requestManifest);
    list.writeU32(id);
    list.path("");
    list.writeU32(0);
    list.send(writer_, nullptr);
    return;
  }
  if (op == shareManifest) {
    auto it = legacy.shares.find(id);
    if (it == legacy.shares.end() || it->second.complete)
      return;
    LegacyShare& share = it->second;
    uint32_t count = in->readU32();
    if (!count) {
      share.complete = true;
      if (share.files.empty())
        releaseLegacyShare(id);
      return;
    }
    if (count > 1024 - share.files.size() || count > in->avail() / 44) {
      releaseLegacyShare(id);
      return;
    }
    while (count--) {
      FileEntry file = readEntry(in, true);
      if (!file.isDir && file.size < UINT64_MAX &&
          !file.name.empty() && file.name.size() <= 255 &&
          file.name != "." && file.name != ".." &&
          file.name.find_first_of("/\\:\r\n") == std::string::npos)
        share.files.push_back(file);
    }
    return;
  }
  if (downloading && (op == streamData || op == senderAbort)) {
    if (in->readU32() != legacy.stream)
      return;
    if (op == senderAbort) {
      failActiveOp("RealVNC sender aborted download");
      return;
    }
    size_t length = in->readU16();
    if (length != in->avail() || length > real.requested - real.position ||
        (!length && real.position != real.size)) {
      cancelLegacyTransfer();
      failActiveOp("Invalid RealVNC file data");
      return;
    }
    if (length) {
      real.position += length;
      if (handler_)
        handler_->onDownloadData(in->getptr(length), length);
      return;
    }
    auto& files = legacy.shares.at(id).files;
    files.erase(std::remove_if(files.begin(), files.end(), [&](const FileEntry& f) {
      return f.name == real.path;
    }), files.end());
    if (files.empty())
      releaseLegacyShare(id);
    opState_ = OpState::Idle;
    if (handler_)
      handler_->onDownloadComplete(true, "");
    return;
  }
  if (opState_ != OpState::Uploading || !real.offered || id != legacy.share)
    return;

  if (op == requestManifest) {
    Message list;
    list.writeU32(shareManifest);
    list.writeU32(id);
    list.writeU32(1);
    list.path(leaf(real.path));
    list.number(real.size);
    for (int i = 0; i < 3; ++i)
      list.number(fileTimeEpoch + legacy.modTime * ticksPerSecond);
    list.writeU32(0);
    list.writeU32(0);
    list.send(writer_, nullptr);
    Message eof;
    eof.writeU32(shareManifest);
    eof.writeU32(id);
    eof.writeU32(0);
    eof.send(writer_, nullptr);
  } else if (op == requestStream) {
    uint32_t stream = in->readU32();
    uint64_t window = readNumber(in);
    uint64_t start = readNumber(in);
    uint64_t end = readNumber(in);
    in->readU8(); // the receiver permits compression, raw chunks are valid
    if (legacy.requested || path != leaf(real.path) || start || end < real.size) {
      cancelLegacyTransfer();
      failActiveOp("Unexpected RealVNC file request");
      return;
    }
    legacy.stream = stream;
    legacy.requested = true;
    sendLegacyData(window);
  } else if (op == extendWindow && legacy.requested) {
    if (in->readU32() == legacy.stream && real.position < real.size)
      sendLegacyData(readNumber(in));
  } else if (op == receiverAbort && legacy.requested) {
    if (in->readU32() == legacy.stream)
      failActiveOp("RealVNC receiver cancelled upload");
  } else if (op == releaseShare) {
    if (!legacy.requested || real.position != real.size) {
      failActiveOp("RealVNC receiver declined upload");
      return;
    }
    real.spool.reset();
    opState_ = OpState::Idle;
    if (handler_)
      handler_->onUploadComplete(true, "");
  }
}
